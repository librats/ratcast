// The capture's thread holds a connection of its own to the X server, opened
// as it starts: XCB's connections may be shared between threads, but one per
// reader keeps its requests and replies apart from anything else's, and a
// window's redirection goes with it.

#include "linux/x11_capture.h"

#include <sys/ipc.h>
#include <sys/shm.h>
#include <xcb/composite.h>
#include <xcb/randr.h>
#include <xcb/shm.h>
#include <xcb/xcb.h>
#include <xcb/xfixes.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "linux/x11_windows.h"
#include "linux/xcb.h"
#include "ratcast/engine/video_convert.h"
#include "sleeper.h"

#include "librats/util/logger.h"

namespace ratcast::x11 {
namespace {

using std::chrono::steady_clock;
using xcb::Connection;
using xcb::reply;
using xcb::Reply;

/// What a monitor's restore token starts with; its output's name follows.
constexpr std::string_view kMonitorToken = "x11-monitor:";
/// What a window's starts with; its program's name follows.
constexpr std::string_view kWindowToken = "x11-window:";
/// How often a capture looks for its monitor again, in case it moved, and
/// for a window's shadow, which it may change (maximised, it has none).
constexpr auto kRecheckEvery = std::chrono::seconds(1);
/// The frame rate when none is set: X11 sends no picture by itself.
constexpr uint32_t kDefaultFrameRate = 60;

// X11's errors that say a window is not there.
constexpr uint8_t kBadWindow = 3;
constexpr uint8_t kBadDrawable = 9;

// ── Monitors ────────────────────────────────────────────────────────────────

/// The screen's size as it is now: the setup's is that of when we connected.
std::pair<uint32_t, uint32_t> screen_size(const Connection& connection) {
    const auto geometry =
        reply(connection.get(), xcb_get_geometry(connection.get(), connection.root()),
              xcb_get_geometry_reply);
    if (!geometry) {
        return {connection.screen().width_in_pixels, connection.screen().height_in_pixels};
    }
    return {geometry->width, geometry->height};
}

/// RandR's monitors, each kept within the screen; none where RandR has
/// none (before 1.5, or not there at all).
std::vector<ScreenChoice> randr_monitors(const Connection& connection, uint32_t screen_width,
                                         uint32_t screen_height) {
    std::vector<ScreenChoice> monitors;
    if (!connection.has(&xcb_randr_id)) return monitors;
    const auto version = reply(connection.get(), xcb_randr_query_version(connection.get(), 1, 5),
                               xcb_randr_query_version_reply);
    if (!version || (version->major_version == 1 && version->minor_version < 5)) return monitors;
    const auto listed =
        reply(connection.get(), xcb_randr_get_monitors(connection.get(), connection.root(), 1),
              xcb_randr_get_monitors_reply);
    if (!listed) return monitors;
    for (xcb_randr_monitor_info_iterator_t it =
             xcb_randr_get_monitors_monitors_iterator(listed.get());
         it.rem; xcb_randr_monitor_info_next(&it)) {
        const xcb_randr_monitor_info_t& info = *it.data;
        const int32_t left = std::max<int32_t>(info.x, 0);
        const int32_t top = std::max<int32_t>(info.y, 0);
        const int32_t right = std::min<int32_t>(info.x + info.width, int32_t(screen_width));
        const int32_t bottom = std::min<int32_t>(info.y + info.height, int32_t(screen_height));
        if (right <= left || bottom <= top) continue;
        ScreenChoice monitor;
        monitor.name = xcb::atom_name(connection, info.name);
        if (monitor.name.empty()) monitor.name = "monitor " + std::to_string(monitors.size() + 1);
        monitor.x = left;
        monitor.y = top;
        monitor.width = uint32_t(right - left);
        monitor.height = uint32_t(bottom - top);
        monitor.primary = info.primary != 0;
        monitors.push_back(std::move(monitor));
    }
    return monitors;
}

/// The display's monitors: RandR's, or the whole screen as one.
std::vector<ScreenChoice> monitors_of(const Connection& connection) {
    const auto [width, height] = screen_size(connection);
    std::vector<ScreenChoice> monitors = randr_monitors(connection, width, height);
    if (monitors.empty()) {
        monitors.push_back({.name = "screen", .width = width, .height = height, .primary = true});
    }
    for (ScreenChoice& monitor : monitors) {
        monitor.token = std::string(kMonitorToken) + monitor.name;
    }
    return monitors;
}

/// The monitor named `name` among `monitors`; none if it is not there.
const ScreenChoice* find_monitor(const std::vector<ScreenChoice>& monitors, std::string_view name) {
    const auto found = std::ranges::find(monitors, name, &ScreenChoice::name);
    return found == monitors.end() ? nullptr : &*found;
}

// ── Windows ─────────────────────────────────────────────────────────────────

/// A window as the user chooses among them.
ScreenChoice choice_of(const WindowInfo& info) {
    return {
        .token = info.program.empty() ? std::string() : std::string(kWindowToken) + info.program,
        .name = info.title,
        .window = true,
        .program = info.program,
        .x = info.x,
        .y = info.y,
        .width = info.width,
        .height = info.height,
    };
}

// ── Reading ─────────────────────────────────────────────────────────────────

/// Where a picture is read from, as things are now.
struct Area {
    xcb_drawable_t drawable = XCB_NONE;
    int32_t x = 0;  ///< within the drawable
    int32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    int32_t screen_x = 0;  ///< where its top left is on the screen: for the pointer
    int32_t screen_y = 0;

    friend bool operator==(const Area&, const Area&) = default;
};

/// Memory shared with the X server, which it writes pictures into.
class SharedSegment {
public:
    explicit SharedSegment(xcb_connection_t* connection) : connection_(connection) {}
    SharedSegment(const SharedSegment&) = delete;
    SharedSegment& operator=(const SharedSegment&) = delete;
    ~SharedSegment() { release(); }

    /// Room for `size` bytes, shared anew if there is less. False when the
    /// server will not share it (it is on another machine).
    bool reserve(size_t size) {
        if (size <= size_) return true;
        release();
        const int id = shmget(IPC_PRIVATE, size, IPC_CREAT | 0600);
        if (id < 0) return false;
        void* memory = shmat(id, nullptr, 0);
        if (memory == reinterpret_cast<void*>(-1)) {
            shmctl(id, IPC_RMID, nullptr);
            return false;
        }
        const xcb_shm_seg_t segment = xcb_generate_id(connection_);
        Reply<xcb_generic_error_t> error(
            xcb_request_check(connection_, xcb_shm_attach_checked(connection_, segment, id, 0)));
        shmctl(id, IPC_RMID, nullptr);  // gone once both have let it go
        if (error) {
            shmdt(memory);
            return false;
        }
        memory_ = static_cast<uint8_t*>(memory);
        segment_ = segment;
        size_ = size;
        return true;
    }

    uint8_t* data() const noexcept { return memory_; }
    xcb_shm_seg_t segment() const noexcept { return segment_; }

private:
    void release() {
        if (!memory_) return;
        xcb_shm_detach(connection_, segment_);
        xcb_flush(connection_);
        shmdt(memory_);
        memory_ = nullptr;
        size_ = 0;
    }

    xcb_connection_t* connection_;
    uint8_t* memory_ = nullptr;
    xcb_shm_seg_t segment_ = 0;
    size_t size_ = 0;
};

/// The pointer's image drawn over a BGRx picture of what is on the screen at
/// (`left`, `top`): its pixels are ARGB, premultiplied.
void draw_pointer(const xcb_xfixes_get_cursor_image_reply_t& pointer, uint8_t* pixels,
                  size_t stride, int32_t left, int32_t top, uint32_t width, uint32_t height) {
    const uint32_t* image = xcb_xfixes_get_cursor_image_cursor_image(&pointer);
    if (size_t(xcb_xfixes_get_cursor_image_cursor_image_length(&pointer)) <
        size_t{pointer.width} * pointer.height) {
        return;
    }
    const int32_t x0 = pointer.x - pointer.xhot - left;
    const int32_t y0 = pointer.y - pointer.yhot - top;
    for (int32_t row = 0; row < pointer.height; ++row) {
        const int32_t y = y0 + row;
        if (y < 0 || y >= int32_t(height)) continue;
        for (int32_t column = 0; column < pointer.width; ++column) {
            const int32_t x = x0 + column;
            if (x < 0 || x >= int32_t(width)) continue;
            const uint32_t argb = image[size_t(row) * pointer.width + size_t(column)];
            const uint32_t alpha = argb >> 24;
            if (alpha == 0) continue;
            uint8_t* pixel = pixels + size_t(y) * stride + size_t(x) * 4;
            const uint32_t rest = 255 - alpha;
            for (int channel = 0; channel < 3; ++channel) {
                const uint32_t source = (argb >> (8 * channel)) & 0xff;
                pixel[channel] = uint8_t(source + (pixel[channel] * rest + 127) / 255);
            }
        }
    }
}

/// What reads the pictures, on the capture's thread.
class Reader {
public:
    /// Fails with Unavailable when the display cannot be reached or read.
    static Result<std::unique_ptr<Reader>> open(const ScreenCaptureOptions& options) {
        Result<Connection> connection = Connection::open();
        if (!connection) return fail(connection.error());
        if (!connection->reads_bgrx()) {
            LOG_WARN("engine", "the X server's pixels are not 32-bit BGRx: cannot read them");
            return fail(Errc::Unavailable);
        }
        auto reader = std::unique_ptr<Reader>(new Reader(std::move(*connection), options));
        reader->shared_ = reader->connection_.has(&xcb_shm_id);
        if (options.cursor && reader->connection_.has(&xcb_xfixes_id)) {
            // XFixes answers nothing before its version is asked.
            xcb_connection_t* c = reader->connection_.get();
            const auto version = reply(
                c, xcb_xfixes_query_version(c, XCB_XFIXES_MAJOR_VERSION, XCB_XFIXES_MINOR_VERSION),
                xcb_xfixes_query_version_reply);
            reader->pointer_ = version && version->major_version >= 1;
        }
        return reader;
    }

    const Connection& connection() const noexcept { return connection_; }

    /// The picture of `area` as it is now; none when the server would not
    /// give it (the monitor moved off the screen, the window is minimised or
    /// smaller than it was).
    std::optional<VideoFrame> read(const Area& area, Timestamp now) {
        uint32_t width = area.width;
        uint32_t height = area.height;
        if (format_ != PixelFormat::BGRA) {  // 4:2:0 wants even sizes
            width &= ~1u;
            height &= ~1u;
        }
        if (width == 0 || height == 0) return std::nullopt;
        const size_t stride = size_t{width} * 4;
        const size_t size = stride * height;
        if (shared_ && !segment_.reserve(size)) {
            LOG_INFO("engine", "the X server shares no memory here: reading over requests");
            shared_ = false;
        }

        xcb_connection_t* c = connection_.get();
        // Both asked at once: one round trip for the two.
        const auto x = int16_t(area.x);
        const auto y = int16_t(area.y);
        const auto w = uint16_t(width);
        const auto h = uint16_t(height);
        xcb_shm_get_image_cookie_t shared_image{};
        xcb_get_image_cookie_t image{};
        if (shared_) {
            shared_image = xcb_shm_get_image(c, area.drawable, x, y, w, h, ~0u,
                                             XCB_IMAGE_FORMAT_Z_PIXMAP, segment_.segment(), 0);
        } else {
            image = xcb_get_image(c, XCB_IMAGE_FORMAT_Z_PIXMAP, area.drawable, x, y, w, h, ~0u);
        }
        std::optional<xcb_xfixes_get_cursor_image_cookie_t> pointer;
        if (pointer_) pointer = xcb_xfixes_get_cursor_image(c);

        uint8_t* pixels = nullptr;
        Reply<xcb_get_image_reply_t> image_reply;
        if (shared_) {
            if (reply(c, shared_image, xcb_shm_get_image_reply)) pixels = segment_.data();
        } else {
            image_reply = reply(c, image, xcb_get_image_reply);
            if (image_reply && size_t(xcb_get_image_data_length(image_reply.get())) >= size) {
                pixels = xcb_get_image_data(image_reply.get());
            }
        }
        Reply<xcb_xfixes_get_cursor_image_reply_t> pointer_reply;
        if (pointer) pointer_reply = reply(c, *pointer, xcb_xfixes_get_cursor_image_reply);
        if (!pixels) return std::nullopt;

        if (pointer_reply) {
            draw_pointer(*pointer_reply, pixels, stride, area.screen_x, area.screen_y, width,
                         height);
        }
        const VideoFrame::Plane plane{pixels, stride};
        const VideoFrame view(PixelFormat::BGRA, width, height, {&plane, 1}, nullptr, now);
        Result<VideoFrame> picture = convert_frame(view, format_, color_space_);
        if (!picture) return std::nullopt;
        return std::move(*picture);
    }

private:
    Reader(Connection connection, const ScreenCaptureOptions& options)
        : connection_(std::move(connection)),
          segment_(connection_.get()),
          format_(options.format),
          color_space_(options.color_space) {}

    Connection connection_;
    SharedSegment segment_;  ///< after the connection: detached before it closes
    const PixelFormat format_;
    const ColorSpace color_space_;
    bool shared_ = false;   ///< reading through MIT-SHM
    bool pointer_ = false;  ///< drawing the pointer in
};

// ── What is followed ────────────────────────────────────────────────────────

/// A monitor or a window, followed as it moves, on the capture's thread.
class Target {
public:
    enum class Change : uint8_t { None, Moved, Gone };

    virtual ~Target() = default;

    /// Ready to be read on the capture's connection; fails when it cannot be.
    virtual Result<void> prepare(const Connection& connection) = 0;
    /// Where it is after a read, `read` whether that gave a picture.
    virtual Change follow(const Connection& connection, bool read,
                          steady_clock::time_point now) = 0;

    const Area& area() const noexcept { return area_; }

protected:
    Area area_;
};

class MonitorTarget final : public Target {
public:
    explicit MonitorTarget(ScreenChoice monitor) : monitor_(std::move(monitor)) {}

    Result<void> prepare(const Connection& connection) override {
        place(connection);
        recheck_ = steady_clock::now() + kRecheckEvery;
        return {};
    }

    Change follow(const Connection& connection, bool read, steady_clock::time_point now) override {
        if (read && now < recheck_) return Change::None;
        recheck_ = now + kRecheckEvery;
        const std::vector<ScreenChoice> monitors = monitors_of(connection);
        const ScreenChoice* found = find_monitor(monitors, monitor_.name);
        if (!found) return Change::Gone;
        if (found->x == monitor_.x && found->y == monitor_.y && found->width == monitor_.width &&
            found->height == monitor_.height) {
            return Change::None;
        }
        monitor_ = *found;
        place(connection);
        return Change::Moved;
    }

private:
    void place(const Connection& connection) {
        area_ = {.drawable = connection.root(),
                 .x = monitor_.x,
                 .y = monitor_.y,
                 .width = monitor_.width,
                 .height = monitor_.height,
                 .screen_x = monitor_.x,
                 .screen_y = monitor_.y};
    }

    ScreenChoice monitor_;
    steady_clock::time_point recheck_;
};

class WindowTarget final : public Target {
public:
    explicit WindowTarget(xcb_window_t window) : window_(window) {}

    Result<void> prepare(const Connection& connection) override {
        xcb_connection_t* c = connection.get();
        const auto attributes =
            reply(c, xcb_get_window_attributes(c, window_), xcb_get_window_attributes_reply);
        const auto geometry = reply(c, xcb_get_geometry(c, window_), xcb_get_geometry_reply);
        if (!attributes || !geometry) {
            LOG_WARN("engine", "the window to capture is gone");
            return fail(Errc::Unavailable);
        }
        if (!connection.reads_bgrx(attributes->visual, geometry->depth)) {
            LOG_WARN("engine", "the window's pixels (depth " << int(geometry->depth)
                                                             << ") are not BGRx: cannot read them");
            return fail(Errc::Unavailable);
        }
        // Its frame's picture kept apart: the window all there whatever is
        // over it, for as long as this connection lasts.
        if (connection.has(&xcb_composite_id)) {
            const auto version =
                reply(c, xcb_composite_query_version(c, 0, 4), xcb_composite_query_version_reply);
            const Reply<xcb_generic_error_t> refused(xcb_request_check(
                c, xcb_composite_redirect_window_checked(c, toplevel_of(connection, window_),
                                                         XCB_COMPOSITE_REDIRECT_AUTOMATIC)));
            if (!version || refused) {
                LOG_INFO("engine", "the window is read as it shows: Composite would not keep it");
            }
        } else {
            LOG_INFO("engine", "the window is read as it shows: the X server has no Composite");
        }
        shadow_ = frame_extents(connection, window_);
        recheck_ = steady_clock::now() + kRecheckEvery;
        if (locate(connection) == Change::Gone) return fail(Errc::Unavailable);
        return {};
    }

    Change follow(const Connection& connection, bool, steady_clock::time_point now) override {
        if (now >= recheck_) {
            shadow_ = frame_extents(connection, window_);
            recheck_ = now + kRecheckEvery;
        }
        return locate(connection);
    }

private:
    /// Its size and place now: both asked at once.
    Change locate(const Connection& connection) {
        xcb_connection_t* c = connection.get();
        const xcb_get_geometry_cookie_t geometry_asked = xcb_get_geometry(c, window_);
        const xcb_translate_coordinates_cookie_t position_asked =
            xcb_translate_coordinates(c, window_, connection.root(), 0, 0);
        uint8_t error = 0;
        const auto geometry = reply(c, geometry_asked, xcb_get_geometry_reply, &error);
        const auto position = reply(c, position_asked, xcb_translate_coordinates_reply);
        if (!geometry) {
            return error == kBadWindow || error == kBadDrawable ? Change::Gone : Change::None;
        }
        if (!position) return Change::None;
        Area area{.drawable = window_};
        if (shadow_.left + shadow_.right < geometry->width &&
            shadow_.top + shadow_.bottom < geometry->height) {
            area.x = int32_t(shadow_.left);
            area.y = int32_t(shadow_.top);
            area.width = geometry->width - shadow_.left - shadow_.right;
            area.height = geometry->height - shadow_.top - shadow_.bottom;
        } else {
            area.width = geometry->width;
            area.height = geometry->height;
        }
        area.screen_x = position->dst_x + area.x;
        area.screen_y = position->dst_y + area.y;
        if (area == area_) return Change::None;
        const bool resized = area.width != area_.width || area.height != area_.height;
        area_ = area;
        return resized ? Change::Moved : Change::None;  // moved alone: only the pointer cares
    }

    const xcb_window_t window_;
    FrameExtents shadow_;
    steady_clock::time_point recheck_;
};

// ── The capture ─────────────────────────────────────────────────────────────

class X11Capture final : public ScreenCapture {
public:
    using MakeTarget = std::function<std::unique_ptr<Target>()>;

    X11Capture(std::string name, std::string token, MakeTarget make,
               const ScreenCaptureOptions& options, Clock& clock)
        : name_(std::move(name)),
          token_(std::move(token)),
          make_(std::move(make)),
          options_(options),
          clock_(clock) {
        options_.choose = {};  // asked already
        if (options_.max_frame_rate == 0) options_.max_frame_rate = kDefaultFrameRate;
    }
    ~X11Capture() override { stop(); }

    Result<void> start(Sink sink, EndHandler ended) override {
        std::lock_guard lock(mutex_);
        if (thread_.joinable()) return fail(Errc::InvalidArgument);
        Result<std::unique_ptr<Reader>> reader = Reader::open(options_);
        if (!reader) return fail(reader.error());
        std::unique_ptr<Target> target = make_();
        if (Result<void> prepared = target->prepare((*reader)->connection()); !prepared) {
            return prepared;
        }
        LOG_INFO("engine", "capturing " << name_ << " from the X server, " << target->area().width
                                        << "x" << target->area().height);
        thread_ = std::jthread([this, reader = std::move(*reader), target = std::move(target),
                                sink = std::move(sink),
                                ended = std::move(ended)](std::stop_token stop) mutable {
            run(*reader, *target, sink, ended, stop);
        });
        return {};
    }

    void stop() override {
        std::lock_guard lock(mutex_);
        if (!thread_.joinable()) return;
        thread_.request_stop();
        thread_.join();
        thread_ = {};
    }

    const std::string& restore_token() const noexcept override { return token_; }

private:
    void run(Reader& reader, Target& target, const Sink& sink, const EndHandler& ended,
             std::stop_token stop) {
        const auto interval = std::chrono::duration_cast<steady_clock::duration>(
            std::chrono::duration<double>(1.0 / options_.max_frame_rate));
        Sleeper sleeper;
        steady_clock::time_point next = steady_clock::now();
        bool failing = false;  ///< reads giving nothing: said once
        const auto end = [&](Result<void> outcome) {
            if (ended) ended(std::move(outcome));
        };

        while (!stop.stop_requested()) {
            std::optional<VideoFrame> picture = reader.read(target.area(), clock_.now());
            const Target::Change change =
                target.follow(reader.connection(), picture.has_value(), steady_clock::now());
            if (reader.connection().broken()) {
                LOG_WARN("engine", "the X server went: the capture of " << name_ << " ends");
                return end(fail(Errc::Unavailable));
            }
            if (change == Target::Change::Gone) {
                LOG_INFO("engine", name_ << " went: its capture ends");
                return end({});
            }
            if (change == Target::Change::Moved) {
                LOG_INFO("engine",
                         name_ << " is now " << target.area().width << "x" << target.area().height);
            }
            if (picture) {
                failing = false;
                sink(std::move(*picture));
            } else if (change == Target::Change::None && !failing) {
                // Where it was, and still none: a window minimised.
                LOG_INFO("engine", "the X server gives no picture of " << name_ << " for now");
                failing = true;
            }
            // Due on the grid while the sink keeps up; from now on when it
            // fell behind, skipping what was missed.
            next = std::max(next + interval, steady_clock::now());
            sleeper.until(next);
        }
    }

    const std::string name_;   ///< for the log
    const std::string token_;  ///< its restore token
    const MakeTarget make_;    ///< a target anew each start
    ScreenCaptureOptions options_;
    Clock& clock_;
    std::mutex mutex_;  ///< serialises start() and stop()
    std::jthread thread_;
};

/// The one of `choices` that `options` chooses: what its token names (with
/// `matches`), else what its chooser picks, else `fallback`'s. None when the
/// user declined or `stop` was requested.
Result<size_t> choose(const std::vector<ScreenChoice>& choices, const ScreenCaptureOptions& options,
                      std::stop_token stop, size_t fallback) {
    if (!options.restore_token.empty()) {
        const auto named = std::ranges::find(choices, options.restore_token, &ScreenChoice::token);
        if (named != choices.end()) return size_t(named - choices.begin());
    }
    if (options.choose && choices.size() > 1) {
        const std::optional<size_t> index = options.choose(choices, stop);
        if (stop.stop_requested() || !index) return fail(Errc::Cancelled);
        if (*index >= choices.size()) return fail(Errc::InvalidArgument);
        return *index;
    }
    return fallback;
}

/// A connection to a display whose pixels can be read.
Result<Connection> open_readable(std::stop_token stop) {
    if (stop.stop_requested()) return fail(Errc::Cancelled);
    Result<Connection> connection = Connection::open();
    if (!connection) return fail(connection.error());
    if (!connection->reads_bgrx()) {
        LOG_WARN("engine", "the X server's pixels are not 32-bit BGRx: cannot read them");
        return fail(Errc::Unavailable);
    }
    return connection;
}

}  // namespace

bool session() {
    const char* display = std::getenv("DISPLAY");
    const char* wayland = std::getenv("WAYLAND_DISPLAY");
    return display && *display && !(wayland && *wayland);
}

Result<std::vector<ScreenChoice>> list_monitors() {
    Result<Connection> connection = Connection::open();
    if (!connection) return fail(connection.error());
    return monitors_of(*connection);
}

Result<std::vector<ScreenChoice>> list_windows() {
    Result<Connection> connection = Connection::open();
    if (!connection) return fail(connection.error());
    std::vector<ScreenChoice> choices;
    for (const WindowInfo& window : x11::list_windows(*connection)) {
        choices.push_back(choice_of(window));
    }
    return choices;
}

Result<std::unique_ptr<ScreenCapture>> open_monitor(const ScreenCaptureOptions& options,
                                                    std::stop_token stop, Clock& clock) {
    Result<Connection> connection = open_readable(stop);
    if (!connection) return fail(connection.error());
    const std::vector<ScreenChoice> monitors = monitors_of(*connection);
    const auto primary = std::ranges::find_if(monitors, &ScreenChoice::primary);
    const Result<size_t> index =
        choose(monitors, options, stop,
               primary != monitors.end() ? size_t(primary - monitors.begin()) : 0);
    if (!index) return fail(index.error());
    const ScreenChoice& chosen = monitors[*index];
    LOG_INFO("engine", "the screen " << chosen.name << " chosen, of " << monitors.size()
                                     << " the X server has");
    return std::unique_ptr<ScreenCapture>(std::make_unique<X11Capture>(
        "the screen " + chosen.name, chosen.token,
        [chosen] { return std::make_unique<MonitorTarget>(chosen); }, options, clock));
}

Result<std::unique_ptr<ScreenCapture>> open_window(const ScreenCaptureOptions& options,
                                                   std::stop_token stop, Clock& clock) {
    Result<Connection> connection = open_readable(stop);
    if (!connection) return fail(connection.error());
    const std::vector<WindowInfo> windows = x11::list_windows(*connection);
    if (windows.empty()) {
        LOG_WARN("engine", "the X server has no window to capture");
        return fail(Errc::Unavailable);
    }
    std::vector<ScreenChoice> choices;
    for (const WindowInfo& window : windows) choices.push_back(choice_of(window));
    const Result<size_t> index = choose(choices, options, stop, 0);  // the top one
    if (!index) return fail(index.error());
    const WindowInfo& chosen = windows[*index];
    // The title stays out of the log: it may say what the user would not.
    LOG_INFO("engine", "a window of " << (chosen.program.empty() ? "a program" : chosen.program)
                                      << " chosen, of " << windows.size() << " the X server has");
    const xcb_window_t window = chosen.window;
    return std::unique_ptr<ScreenCapture>(std::make_unique<X11Capture>(
        "a window of " + (chosen.program.empty() ? std::string("a program") : chosen.program),
        choices[*index].token, [window] { return std::make_unique<WindowTarget>(window); }, options,
        clock));
}

}  // namespace ratcast::x11

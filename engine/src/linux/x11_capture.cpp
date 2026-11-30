// The capture's thread holds a connection of its own to the X server, opened
// as it starts: XCB's connections may be shared between threads, but one per
// reader keeps its requests and replies apart from anything else's.

#include "linux/x11_capture.h"

#include <sys/ipc.h>
#include <sys/shm.h>
#include <xcb/randr.h>
#include <xcb/shm.h>
#include <xcb/xcb.h>
#include <xcb/xfixes.h>

#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <thread>
#include <utility>

#include "ratcast/engine/video_convert.h"
#include "sleeper.h"

#include "librats/util/logger.h"

namespace ratcast::x11 {
namespace {

/// What a monitor's restore token starts with; its output's name follows.
constexpr std::string_view kTokenPrefix = "x11-monitor:";
/// How often a capture looks for its monitor again, in case it moved.
constexpr auto kRecheckEvery = std::chrono::seconds(1);
/// The frame rate when none is set: X11 sends no picture by itself.
constexpr uint32_t kDefaultFrameRate = 60;

/// A reply XCB allocated, freed with free() as it asks.
struct FreeDeleter {
    void operator()(void* reply) const noexcept { std::free(reply); }
};
template <typename T>
using Reply = std::unique_ptr<T, FreeDeleter>;

/// The reply to the request of `cookie`, through XCB's `get`; none where the
/// server answered with an error, which is let go here: never left to the
/// event queue, which nothing reads.
template <typename T, typename Cookie>
Reply<T> reply(xcb_connection_t* connection, Cookie cookie,
               T* (*get)(xcb_connection_t*, Cookie, xcb_generic_error_t**)) {
    xcb_generic_error_t* error = nullptr;
    Reply<T> answer(get(connection, cookie, &error));
    std::free(error);
    return answer;
}

/// A connection to the display named by DISPLAY, and its screen.
class Connection {
public:
    /// Fails with Unavailable when the display cannot be reached.
    static Result<Connection> open() {
        int number = 0;
        xcb_connection_t* connection = xcb_connect(nullptr, &number);
        Connection opened(connection);  // disconnected on any return
        if (xcb_connection_has_error(connection)) {
            LOG_WARN("engine", "cannot connect to the X server");
            return fail(Errc::Unavailable);
        }
        xcb_screen_iterator_t screens = xcb_setup_roots_iterator(xcb_get_setup(connection));
        for (int i = 0; i < number && screens.rem; ++i) xcb_screen_next(&screens);
        if (!screens.rem) return fail(Errc::Unavailable);
        opened.screen_ = screens.data;
        return opened;
    }

    xcb_connection_t* get() const noexcept { return connection_.get(); }
    const xcb_screen_t& screen() const noexcept { return *screen_; }
    xcb_window_t root() const noexcept { return screen_->root; }
    bool broken() const noexcept { return xcb_connection_has_error(get()) != 0; }

    /// Whether the extension is there, as the server said when asked.
    bool has(xcb_extension_t* extension) const {
        const xcb_query_extension_reply_t* reply = xcb_get_extension_data(get(), extension);
        return reply && reply->present;
    }

    /// Whether the screen's pixels read as BGRx: 32 bits each, little
    /// endian, red, green and blue in the low three bytes from the top.
    bool reads_bgrx() const {
        const xcb_setup_t* setup = xcb_get_setup(get());
        if (setup->image_byte_order != XCB_IMAGE_ORDER_LSB_FIRST) return false;
        bool packed = false;
        for (xcb_format_iterator_t formats = xcb_setup_pixmap_formats_iterator(setup); formats.rem;
             xcb_format_next(&formats)) {
            if (formats.data->depth == screen_->root_depth) {
                packed = formats.data->bits_per_pixel == 32 && formats.data->scanline_pad == 32;
            }
        }
        if (!packed) return false;
        for (xcb_depth_iterator_t depths = xcb_screen_allowed_depths_iterator(screen_); depths.rem;
             xcb_depth_next(&depths)) {
            for (xcb_visualtype_iterator_t visuals = xcb_depth_visuals_iterator(depths.data);
                 visuals.rem; xcb_visualtype_next(&visuals)) {
                const xcb_visualtype_t& visual = *visuals.data;
                if (visual.visual_id != screen_->root_visual) continue;
                return visual.red_mask == 0xff0000 && visual.green_mask == 0xff00 &&
                       visual.blue_mask == 0xff;
            }
        }
        return false;
    }

private:
    struct Disconnect {
        void operator()(xcb_connection_t* connection) const noexcept { xcb_disconnect(connection); }
    };

    explicit Connection(xcb_connection_t* connection) : connection_(connection) {}

    std::unique_ptr<xcb_connection_t, Disconnect> connection_;
    const xcb_screen_t* screen_ = nullptr;
};

/// The name of `atom`; empty if the server says none.
std::string atom_name(const Connection& connection, xcb_atom_t atom) {
    const auto name =
        reply(connection.get(), xcb_get_atom_name(connection.get(), atom), xcb_get_atom_name_reply);
    if (!name) return {};
    return {xcb_get_atom_name_name(name.get()),
            static_cast<size_t>(xcb_get_atom_name_name_length(name.get()))};
}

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
        monitor.name = atom_name(connection, info.name);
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
    for (ScreenChoice& monitor : monitors) monitor.token = std::string(kTokenPrefix) + monitor.name;
    return monitors;
}

/// The monitor named `name` among `monitors`; none if it is not there.
const ScreenChoice* find_monitor(const std::vector<ScreenChoice>& monitors, std::string_view name) {
    const auto found = std::ranges::find(monitors, name, &ScreenChoice::name);
    return found == monitors.end() ? nullptr : &*found;
}

/// Memory shared with the X server, which it writes pictures into.
class SharedSegment {
public:
    SharedSegment(xcb_connection_t* connection) : connection_(connection) {}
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

/// The pointer's image drawn over a BGRx picture of the screen's part at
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

/// What reads a monitor's pictures, on the capture's thread.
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

    /// The monitor's part of the screen as it is now; none when the server
    /// would not give it (it moved off the screen, the screen shrank).
    std::optional<VideoFrame> read(const ScreenChoice& monitor, Timestamp now) {
        uint32_t width = monitor.width;
        uint32_t height = monitor.height;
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
        const auto x = int16_t(monitor.x);
        const auto y = int16_t(monitor.y);
        const auto w = uint16_t(width);
        const auto h = uint16_t(height);
        xcb_shm_get_image_cookie_t shared_image{};
        xcb_get_image_cookie_t image{};
        if (shared_) {
            shared_image = xcb_shm_get_image(c, connection_.root(), x, y, w, h, ~0u,
                                             XCB_IMAGE_FORMAT_Z_PIXMAP, segment_.segment(), 0);
        } else {
            image =
                xcb_get_image(c, XCB_IMAGE_FORMAT_Z_PIXMAP, connection_.root(), x, y, w, h, ~0u);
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
            draw_pointer(*pointer_reply, pixels, stride, monitor.x, monitor.y, width, height);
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

class MonitorCapture final : public ScreenCapture {
public:
    MonitorCapture(ScreenChoice monitor, const ScreenCaptureOptions& options, Clock& clock)
        : monitor_(std::move(monitor)), options_(options), clock_(clock) {
        options_.choose = {};  // asked already
        if (options_.max_frame_rate == 0) options_.max_frame_rate = kDefaultFrameRate;
    }
    ~MonitorCapture() override { stop(); }

    Result<void> start(Sink sink, EndHandler ended) override {
        std::lock_guard lock(mutex_);
        if (thread_.joinable()) return fail(Errc::InvalidArgument);
        Result<std::unique_ptr<Reader>> reader = Reader::open(options_);
        if (!reader) return fail(reader.error());
        LOG_INFO("engine", "capturing " << monitor_.name << " from the X server, " << monitor_.width
                                        << "x" << monitor_.height);
        thread_ = std::jthread([this, reader = std::move(*reader), sink = std::move(sink),
                                ended = std::move(ended)](std::stop_token stop) mutable {
            run(*reader, sink, ended, stop);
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

    const std::string& restore_token() const noexcept override { return monitor_.token; }

private:
    void run(Reader& reader, const Sink& sink, const EndHandler& ended, std::stop_token stop) {
        using std::chrono::steady_clock;
        const auto interval = std::chrono::duration_cast<steady_clock::duration>(
            std::chrono::duration<double>(1.0 / options_.max_frame_rate));
        // The monitor where it is now; its name and token stay.
        ScreenChoice monitor = monitor_;
        Sleeper sleeper;
        steady_clock::time_point next = steady_clock::now();
        steady_clock::time_point recheck = next + kRecheckEvery;
        bool failing = false;  ///< reads failing: said once
        const auto end = [&](Result<void> outcome) {
            if (ended) ended(std::move(outcome));
        };

        while (!stop.stop_requested()) {
            std::optional<VideoFrame> picture = reader.read(monitor, clock_.now());
            if (reader.connection().broken()) {
                LOG_WARN("engine", "the X server went: the screen's capture ends");
                return end(fail(Errc::Unavailable));
            }
            const steady_clock::time_point now = steady_clock::now();
            bool moved = false;
            if (!picture || now >= recheck) {
                const std::vector<ScreenChoice> monitors = monitors_of(reader.connection());
                const ScreenChoice* found = find_monitor(monitors, monitor.name);
                if (!found) {
                    LOG_INFO("engine", "the screen " << monitor.name << " went: its capture ends");
                    return end({});
                }
                if (found->x != monitor.x || found->y != monitor.y ||
                    found->width != monitor.width || found->height != monitor.height) {
                    LOG_INFO("engine", "the screen " << monitor.name << " is now " << found->width
                                                     << "x" << found->height);
                    monitor = *found;
                    moved = true;
                }
                recheck = now + kRecheckEvery;
            }
            if (picture) {
                failing = false;
                sink(std::move(*picture));
            } else if (!moved && !failing) {  // where it is, and still none
                LOG_WARN("engine", "the X server gave no picture of " << monitor.name);
                failing = true;
            }
            // Due on the grid while the sink keeps up; from now on when it
            // fell behind, skipping what was missed.
            next = std::max(next + interval, steady_clock::now());
            sleeper.until(next);
        }
    }

    const ScreenChoice monitor_;  ///< as chosen
    ScreenCaptureOptions options_;
    Clock& clock_;
    std::mutex mutex_;  ///< serialises start() and stop()
    std::jthread thread_;
};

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

Result<std::unique_ptr<ScreenCapture>> open_monitor(const ScreenCaptureOptions& options,
                                                    std::stop_token stop, Clock& clock) {
    if (stop.stop_requested()) return fail(Errc::Cancelled);
    Result<Connection> connection = Connection::open();
    if (!connection) return fail(connection.error());
    if (!connection->reads_bgrx()) {
        LOG_WARN("engine", "the X server's pixels are not 32-bit BGRx: cannot read them");
        return fail(Errc::Unavailable);
    }
    const std::vector<ScreenChoice> monitors = monitors_of(*connection);

    const ScreenChoice* chosen = nullptr;
    if (options.restore_token.starts_with(kTokenPrefix)) {
        chosen = find_monitor(monitors,
                              std::string_view(options.restore_token).substr(kTokenPrefix.size()));
    }
    if (!chosen && options.choose && monitors.size() > 1) {
        const std::optional<size_t> index = options.choose(monitors, stop);
        if (stop.stop_requested() || !index) return fail(Errc::Cancelled);
        if (*index >= monitors.size()) return fail(Errc::InvalidArgument);
        chosen = &monitors[*index];
    }
    if (!chosen) {
        const auto primary = std::ranges::find_if(monitors, &ScreenChoice::primary);
        chosen = primary != monitors.end() ? &*primary : &monitors.front();
    }
    LOG_INFO("engine", "the screen " << chosen->name << " chosen, of " << monitors.size()
                                     << " the X server has");
    return std::unique_ptr<ScreenCapture>(
        std::make_unique<MonitorCapture>(*chosen, options, clock));
}

}  // namespace ratcast::x11

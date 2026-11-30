// A screen or a window read from the X server: an Xvfb of the tests' own, its
// monitors made with RandR's SetMonitor, its root window and windows of the
// test's painted in known colours and read back; the choice among them, the
// token that stands for it, the pointer drawn in, and a monitor or a window
// that moves, is resized, hides or goes. The test stands in for a window
// manager where one is wanted, listing the windows as EWMH says. Skipped where
// Xvfb is missing.

#include "linux/x11_capture.h"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>
#include <xcb/randr.h>
#include <xcb/xcb.h>
#include <xcb/xcbext.h>
#include <xcb/xfixes.h>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "ratcast/engine/screen_capture.h"

extern char** environ;

using namespace ratcast;
using namespace std::chrono_literals;

namespace {

constexpr uint32_t kWidth = 640;
constexpr uint32_t kHeight = 480;
constexpr uint32_t kRed = 0xff0000;
constexpr uint32_t kBlue = 0x0000ff;
constexpr uint32_t kBlack = 0x000000;

/// An environment variable set (or unset, given none) while this lives.
class ScopedEnv {
public:
    ScopedEnv(const char* name, const char* value) : name_(name) {
        if (const char* was = std::getenv(name)) saved_ = was;
        if (value) {
            setenv(name, value, 1);
        } else {
            unsetenv(name);
        }
    }
    ScopedEnv(const ScopedEnv&) = delete;
    ScopedEnv& operator=(const ScopedEnv&) = delete;
    ~ScopedEnv() {
        if (saved_) {
            setenv(name_, saved_->c_str(), 1);
        } else {
            unsetenv(name_);
        }
    }

private:
    const char* name_;
    std::optional<std::string> saved_;
};

/// The pictures a capture sends, and how it ended, for a test to wait on.
class Received {
public:
    VideoSource::Sink sink() {
        return [this](VideoFrame picture) {
            std::lock_guard lock(mutex_);
            pictures_.push_back(std::move(picture));
            changed_.notify_all();
        };
    }
    VideoSource::EndHandler ended() {
        return [this](Result<void> outcome) {
            std::lock_guard lock(mutex_);
            if (!outcome) ended_ = outcome.error();
            ended_at_all_ = true;
            changed_.notify_all();
        };
    }

    /// The first picture sent after `after` were, if one comes in time.
    std::optional<VideoFrame> picture(size_t after = 0) {
        std::unique_lock lock(mutex_);
        if (!changed_.wait_for(lock, 5s, [&] { return pictures_.size() > after; })) return {};
        return pictures_[after];
    }
    /// The first picture of `width` x `height`, if one comes in time.
    std::optional<VideoFrame> picture_of(uint32_t width, uint32_t height) {
        std::unique_lock lock(mutex_);
        std::optional<VideoFrame> found;
        changed_.wait_for(lock, 5s, [&] {
            for (const VideoFrame& picture : pictures_) {
                if (picture.width() == width && picture.height() == height) {
                    found = picture;
                    return true;
                }
            }
            return false;
        });
        return found;
    }
    size_t count() {
        std::lock_guard lock(mutex_);
        return pictures_.size();
    }
    /// Whether the capture ended in time; `outcome` what it ended with.
    bool wait_ended(std::optional<Errc>& outcome, std::chrono::milliseconds patience = 5s) {
        std::unique_lock lock(mutex_);
        if (!changed_.wait_for(lock, patience, [&] { return ended_at_all_; })) return false;
        outcome = ended_;
        return true;
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    std::vector<VideoFrame> pictures_;
    bool ended_at_all_ = false;
    std::optional<Errc> ended_;
};

/// The BGRA pixel at (`x`, `y`) of `picture`, as 0xRRGGBB.
uint32_t pixel(const VideoFrame& picture, uint32_t x, uint32_t y) {
    const uint8_t* p = picture.plane(0).data + size_t{y} * picture.plane(0).stride + size_t{x} * 4;
    return uint32_t{p[2]} << 16 | uint32_t{p[1]} << 8 | p[0];
}

class X11Capture : public ::testing::Test {
protected:
    static void SetUpTestSuite() {
        // The server says which display it took on a pipe of ours.
        int fds[2];
        if (pipe(fds) != 0) return;
        fcntl(fds[0], F_SETFD, FD_CLOEXEC);
        const std::string fd = std::to_string(fds[1]);
        const std::string screen = std::to_string(kWidth) + "x" + std::to_string(kHeight) + "x24";
        // -noreset: the monitors set stay as clients come and go.
        const char* argv[] = {"Xvfb",         "-displayfd", fd.c_str(), "-screen",  "0",
                              screen.c_str(), "-nolisten",  "tcp",      "-noreset", nullptr};
        // Its chatter (displays it found taken on the way) kept out of the output.
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
        pid_t pid = 0;
        const int spawned =
            posix_spawnp(&pid, "Xvfb", &actions, nullptr, const_cast<char* const*>(argv), environ);
        posix_spawn_file_actions_destroy(&actions);
        close(fds[1]);
        if (spawned != 0) {
            close(fds[0]);
            return;
        }
        server_ = pid;
        std::string number;
        pollfd readable{fds[0], POLLIN, 0};
        while (poll(&readable, 1, 10'000) > 0) {
            char c = 0;
            if (read(fds[0], &c, 1) != 1 || c == '\n') break;
            number += c;
        }
        close(fds[0]);
        if (number.empty()) return;
        display_ = ":" + number;
        display_env_.emplace("DISPLAY", display_.c_str());
        wayland_env_.emplace("WAYLAND_DISPLAY", nullptr);
        connection_ = xcb_connect(display_.c_str(), nullptr);
        if (xcb_connection_has_error(connection_)) {
            xcb_disconnect(connection_);
            connection_ = nullptr;
            return;
        }
        root_ = xcb_setup_roots_iterator(xcb_get_setup(connection_)).data->root;
        std::free(xcb_randr_query_version_reply(
            connection_, xcb_randr_query_version(connection_, 1, 5), nullptr));
        std::free(xcb_xfixes_query_version_reply(
            connection_, xcb_xfixes_query_version(connection_, 4, 0), nullptr));
    }

    static void TearDownTestSuite() {
        if (connection_) xcb_disconnect(connection_);
        connection_ = nullptr;
        display_env_.reset();
        wayland_env_.reset();
        if (server_) {
            kill(*server_, SIGTERM);
            waitpid(*server_, nullptr, 0);
            server_.reset();
        }
    }

    void SetUp() override {
        if (!connection_) GTEST_SKIP() << "no Xvfb here";
        fill(0, 0, kWidth, kHeight, kBlack);
    }

    void TearDown() override {
        if (!connection_) return;
        for (const char* name : {"LEFT", "RIGHT"}) delete_monitor(name);
        for (const xcb_window_t window : windows_) xcb_destroy_window(connection_, window);
        windows_.clear();
        for (const char* list : {"_NET_CLIENT_LIST_STACKING", "_NET_CLIENT_LIST"}) {
            xcb_delete_property(connection_, root_, atom(list));
        }
        sync();
    }

    /// A window of the test's, filled with `rgb`, titled and of `program`;
    /// shown unless asked not to be.
    static xcb_window_t make_window(int16_t x, int16_t y, uint16_t width, uint16_t height,
                                    uint32_t rgb, const std::string& title,
                                    const std::string& program, bool shown = true) {
        const xcb_window_t window = xcb_generate_id(connection_);
        const xcb_screen_t* screen = xcb_setup_roots_iterator(xcb_get_setup(connection_)).data;
        xcb_create_window(connection_, XCB_COPY_FROM_PARENT, window, root_, x, y, width, height, 0,
                          XCB_WINDOW_CLASS_INPUT_OUTPUT, screen->root_visual, XCB_CW_BACK_PIXEL,
                          &rgb);
        set_text(window, "_NET_WM_NAME", "UTF8_STRING", title);
        const std::string wm_class = program + '\0' + program + '\0';
        xcb_change_property(connection_, XCB_PROP_MODE_REPLACE, window, XCB_ATOM_WM_CLASS,
                            XCB_ATOM_STRING, 8, uint32_t(wm_class.size()), wm_class.data());
        if (shown) xcb_map_window(connection_, window);
        windows_.push_back(window);
        sync();
        return window;
    }

    static void set_text(xcb_window_t window, const char* name, const char* type,
                         const std::string& text) {
        xcb_change_property(connection_, XCB_PROP_MODE_REPLACE, window, atom(name), atom(type), 8,
                            uint32_t(text.size()), text.data());
    }

    static void set_words(xcb_window_t window, const char* name, xcb_atom_t type,
                          const std::vector<uint32_t>& words) {
        xcb_change_property(connection_, XCB_PROP_MODE_REPLACE, window, atom(name), type, 32,
                            uint32_t(words.size()), words.data());
        sync();
    }

    /// What a window manager says of the windows it manages, bottom to top.
    static void manage(const std::vector<xcb_window_t>& stacking) {
        set_words(root_, "_NET_CLIENT_LIST_STACKING", XCB_ATOM_WINDOW,
                  std::vector<uint32_t>(stacking.begin(), stacking.end()));
    }

    static ScreenCaptureOptions window_bgra() {
        ScreenCaptureOptions options = bgra();
        options.monitors = false;
        options.windows = true;
        return options;
    }

    /// The server done with everything asked of it so far.
    static void sync() {
        std::free(
            xcb_get_input_focus_reply(connection_, xcb_get_input_focus(connection_), nullptr));
    }

    static void fill(int16_t x, int16_t y, uint32_t width, uint32_t height, uint32_t rgb) {
        const xcb_gcontext_t gc = xcb_generate_id(connection_);
        xcb_create_gc(connection_, gc, root_, XCB_GC_FOREGROUND, &rgb);
        const xcb_rectangle_t rectangle{x, y, uint16_t(width), uint16_t(height)};
        xcb_poly_fill_rectangle(connection_, root_, gc, 1, &rectangle);
        xcb_free_gc(connection_, gc);
        sync();
    }

    static void fill_window(xcb_window_t window, int16_t x, int16_t y, uint16_t width,
                            uint16_t height, uint32_t rgb) {
        const xcb_gcontext_t gc = xcb_generate_id(connection_);
        xcb_create_gc(connection_, gc, window, XCB_GC_FOREGROUND, &rgb);
        const xcb_rectangle_t rectangle{x, y, width, height};
        xcb_poly_fill_rectangle(connection_, window, gc, 1, &rectangle);
        xcb_free_gc(connection_, gc);
        sync();
    }

    static xcb_atom_t atom(const char* name) {
        xcb_intern_atom_reply_t* reply = xcb_intern_atom_reply(
            connection_, xcb_intern_atom(connection_, 0, uint16_t(std::strlen(name)), name),
            nullptr);
        const xcb_atom_t atom = reply ? reply->atom : xcb_atom_t{XCB_ATOM_NONE};
        std::free(reply);
        return atom;
    }

    /// A monitor of RandR's, made by this name (the server replaces none in place).
    ///
    /// Sent by hand: libxcb before 1.16 (Ubuntu 24.04's) sizes SetMonitor
    /// wrong, failing an assertion or sending what the server refuses or
    /// misreads.
    static void set_monitor(const char* name, int16_t x, int16_t y, uint16_t width, uint16_t height,
                            bool primary = false) {
        struct {
            uint8_t major_opcode = 0;  // libxcb's to fill in
            uint8_t minor_opcode = 0;
            uint16_t length = 0;
            xcb_window_t window = 0;
            xcb_randr_monitor_info_t info{};  // no outputs
        } request;
        static_assert(sizeof(request) == 32);
        request.window = root_;
        request.info.name = atom(name);
        request.info.primary = primary;
        request.info.x = x;
        request.info.y = y;
        request.info.width = width;
        request.info.height = height;
        request.info.width_in_millimeters = width / 4u;
        request.info.height_in_millimeters = height / 4u;
        iovec parts[3] = {};  // the first two libxcb's own
        parts[2] = {.iov_base = &request, .iov_len = sizeof(request)};
        xcb_protocol_request_t protocol{
            .count = 1, .ext = &xcb_randr_id, .opcode = XCB_RANDR_SET_MONITOR, .isvoid = 1};
        const xcb_void_cookie_t sent{
            xcb_send_request(connection_, XCB_REQUEST_CHECKED, parts + 2, &protocol)};
        xcb_generic_error_t* error = xcb_request_check(connection_, sent);
        EXPECT_EQ(error, nullptr) << "SetMonitor " << name << ": error "
                                  << int(error ? error->error_code : 0);
        std::free(error);
    }

    static void delete_monitor(const char* name) {
        std::free(xcb_request_check(
            connection_, xcb_randr_delete_monitor_checked(connection_, root_, atom(name))));
    }

    static void left_red_right_blue() {
        set_monitor("LEFT", 0, 0, kWidth / 2, kHeight);
        set_monitor("RIGHT", kWidth / 2, 0, kWidth / 2, kHeight);
        fill(0, 0, kWidth / 2, kHeight, kRed);
        fill(kWidth / 2, 0, kWidth / 2, kHeight, kBlue);
    }

    static ScreenCaptureOptions bgra() {
        ScreenCaptureOptions options;
        options.windows = false;
        options.format = PixelFormat::BGRA;
        options.cursor = false;
        options.max_frame_rate = 30;
        return options;
    }

    /// The chooser that picks the monitor named `name`.
    static ScreenChooser choosing(std::string name) {
        return [name](const std::vector<ScreenChoice>& choices,
                      std::stop_token) -> std::optional<size_t> {
            for (size_t i = 0; i < choices.size(); ++i) {
                if (choices[i].name == name) return i;
            }
            return std::nullopt;
        };
    }

    inline static std::optional<pid_t> server_;
    inline static std::string display_;
    inline static std::optional<ScopedEnv> display_env_;
    inline static std::optional<ScopedEnv> wayland_env_;
    inline static xcb_connection_t* connection_ = nullptr;
    inline static xcb_window_t root_ = 0;
    inline static std::vector<xcb_window_t> windows_;  ///< made by a test, gone after it
};

}  // namespace

TEST_F(X11Capture, IsTheSessionOnlyWithADisplayAndNoWayland) {
    EXPECT_TRUE(x11::session());
    {
        const ScopedEnv wayland("WAYLAND_DISPLAY", "wayland-0");
        EXPECT_FALSE(x11::session());  // XWayland's: it sees only its own windows
    }
    const ScopedEnv display("DISPLAY", nullptr);
    EXPECT_FALSE(x11::session());
}

TEST_F(X11Capture, ListsTheMonitorsRandRHas) {
    left_red_right_blue();
    Result<std::vector<ScreenChoice>> monitors = x11::list_monitors();
    ASSERT_TRUE(monitors) << to_string(monitors.error());
    const auto right = std::ranges::find(*monitors, "RIGHT", &ScreenChoice::name);
    ASSERT_NE(right, monitors->end());
    EXPECT_EQ(right->token, "x11-monitor:RIGHT");
    EXPECT_EQ(right->x, int32_t(kWidth / 2));
    EXPECT_EQ(right->y, 0);
    EXPECT_EQ(right->width, kWidth / 2);
    EXPECT_EQ(right->height, kHeight);
    EXPECT_NE(std::ranges::find(*monitors, "LEFT", &ScreenChoice::name), monitors->end());
}

TEST_F(X11Capture, ReadsTheMonitorChosen) {
    left_red_right_blue();
    ScreenCaptureOptions options = bgra();
    size_t offered = 0;
    options.choose = [&offered, choose = choosing("RIGHT")](
                         const std::vector<ScreenChoice>& choices, std::stop_token stop) {
        offered = choices.size();
        return choose(choices, std::move(stop));
    };
    Result<std::unique_ptr<ScreenCapture>> capture = open_screen_capture(options);
    ASSERT_TRUE(capture) << to_string(capture.error());
    EXPECT_GE(offered, 2u);
    EXPECT_EQ((*capture)->restore_token(), "x11-monitor:RIGHT");

    Received received;
    ASSERT_TRUE((*capture)->start(received.sink(), received.ended()));
    const std::optional<VideoFrame> picture = received.picture();
    ASSERT_TRUE(picture);
    EXPECT_EQ(picture->format(), PixelFormat::BGRA);
    EXPECT_EQ(picture->width(), kWidth / 2);
    EXPECT_EQ(picture->height(), kHeight);
    EXPECT_EQ(pixel(*picture, 0, 0), kBlue);
    EXPECT_EQ(pixel(*picture, kWidth / 2 - 1, kHeight - 1), kBlue);

    // What is painted next comes next, at the frame rate whether or not it
    // changed.
    fill(kWidth / 2, 0, kWidth / 2, kHeight, kRed);
    const size_t seen = received.count();
    std::optional<VideoFrame> later;
    for (size_t i = seen; i < seen + 10; ++i) {
        later = received.picture(i);
        if (!later || pixel(*later, 10, 10) == kRed) break;
    }
    ASSERT_TRUE(later);
    EXPECT_EQ(pixel(*later, 10, 10), kRed);
    (*capture)->stop();
}

TEST_F(X11Capture, ATokenStandsForTheChoice) {
    left_red_right_blue();
    ScreenCaptureOptions options = bgra();
    options.restore_token = "x11-monitor:LEFT";
    options.choose = [](const std::vector<ScreenChoice>&, std::stop_token) {
        ADD_FAILURE() << "asked, with a token that stands for the choice";
        return std::optional<size_t>();
    };
    Result<std::unique_ptr<ScreenCapture>> capture = open_screen_capture(options);
    ASSERT_TRUE(capture) << to_string(capture.error());
    EXPECT_EQ((*capture)->restore_token(), "x11-monitor:LEFT");
    Received received;
    ASSERT_TRUE((*capture)->start(received.sink(), received.ended()));
    const std::optional<VideoFrame> picture = received.picture();
    ASSERT_TRUE(picture);
    EXPECT_EQ(pixel(*picture, 0, 0), kRed);
}

TEST_F(X11Capture, ATokenOfAMonitorGoneAsksAgain) {
    left_red_right_blue();
    ScreenCaptureOptions options = bgra();
    options.restore_token = "x11-monitor:DP-9";
    options.choose = choosing("RIGHT");
    Result<std::unique_ptr<ScreenCapture>> capture = open_screen_capture(options);
    ASSERT_TRUE(capture) << to_string(capture.error());
    EXPECT_EQ((*capture)->restore_token(), "x11-monitor:RIGHT");
}

TEST_F(X11Capture, WithNobodyToAskThePrimaryMonitor) {
    set_monitor("LEFT", 0, 0, kWidth / 2, kHeight);
    set_monitor("RIGHT", kWidth / 2, 0, kWidth / 2, kHeight, true);
    Result<std::unique_ptr<ScreenCapture>> capture = open_screen_capture(bgra());
    ASSERT_TRUE(capture) << to_string(capture.error());
    EXPECT_EQ((*capture)->restore_token(), "x11-monitor:RIGHT");
}

TEST_F(X11Capture, DecliningIsCancelled) {
    left_red_right_blue();
    ScreenCaptureOptions options = bgra();
    options.choose = [](const std::vector<ScreenChoice>&, std::stop_token) {
        return std::optional<size_t>();
    };
    Result<std::unique_ptr<ScreenCapture>> declined = open_screen_capture(options);
    ASSERT_FALSE(declined);
    EXPECT_EQ(declined.error(), Errc::Cancelled);

    // Called off while the user is asked: the chooser hears it and returns.
    std::stop_source stop;
    options.choose = [&stop](const std::vector<ScreenChoice>&, std::stop_token asked) {
        stop.request_stop();
        EXPECT_TRUE(asked.stop_requested());
        return std::optional<size_t>(0);
    };
    Result<std::unique_ptr<ScreenCapture>> called_off =
        open_screen_capture(options, stop.get_token());
    ASSERT_FALSE(called_off);
    EXPECT_EQ(called_off.error(), Errc::Cancelled);
}

TEST_F(X11Capture, ConvertsIntoNV12OfEvenSize) {
    set_monitor("LEFT", 0, 0, 101, 75);
    fill(0, 0, kWidth, kHeight, kRed);
    ScreenCaptureOptions options = bgra();
    options.format = PixelFormat::NV12;
    options.restore_token = "x11-monitor:LEFT";
    Result<std::unique_ptr<ScreenCapture>> capture = open_screen_capture(options);
    ASSERT_TRUE(capture) << to_string(capture.error());
    Received received;
    ASSERT_TRUE((*capture)->start(received.sink(), received.ended()));
    const std::optional<VideoFrame> picture = received.picture();
    ASSERT_TRUE(picture);
    EXPECT_EQ(picture->format(), PixelFormat::NV12);
    EXPECT_EQ(picture->width(), 100u);
    EXPECT_EQ(picture->height(), 74u);
    // Red's luma, BT.709 at limited range: 16 + 219 * 0.2126.
    EXPECT_NEAR(picture->plane(0).data[0], 63, 2);
}

TEST_F(X11Capture, DrawsThePointerIn) {
    std::free(xcb_request_check(
        connection_, xcb_warp_pointer_checked(connection_, XCB_NONE, root_, 0, 0, 0, 0, 100, 100)));
    ScreenCaptureOptions options = bgra();
    const auto pointer_pixels = [&](bool cursor) {
        options.cursor = cursor;
        Result<std::unique_ptr<ScreenCapture>> capture = open_screen_capture(options);
        EXPECT_TRUE(capture);
        if (!capture) return size_t{0};
        Received received;
        EXPECT_TRUE((*capture)->start(received.sink(), received.ended()));
        const std::optional<VideoFrame> picture = received.picture();
        EXPECT_TRUE(picture);
        if (!picture) return size_t{0};
        size_t drawn = 0;  // around where the pointer is: anything not black
        for (uint32_t y = 68; y < 132; ++y) {
            for (uint32_t x = 68; x < 132; ++x) drawn += pixel(*picture, x, y) != kBlack;
        }
        return drawn;
    };
    EXPECT_EQ(pointer_pixels(false), 0u);
    EXPECT_GT(pointer_pixels(true), 0u);
}

TEST_F(X11Capture, FollowsItsMonitorAsItChanges) {
    left_red_right_blue();
    ScreenCaptureOptions options = bgra();
    options.restore_token = "x11-monitor:RIGHT";
    Result<std::unique_ptr<ScreenCapture>> capture = open_screen_capture(options);
    ASSERT_TRUE(capture) << to_string(capture.error());
    Received received;
    ASSERT_TRUE((*capture)->start(received.sink(), received.ended()));
    ASSERT_TRUE(received.picture());

    // Moved onto the red, and smaller: made anew at once, as the server
    // replaces none in place.
    xcb_grab_server(connection_);
    delete_monitor("RIGHT");
    set_monitor("RIGHT", 0, 0, 200, 100);
    xcb_ungrab_server(connection_);
    sync();
    const std::optional<VideoFrame> moved = received.picture_of(200, 100);
    ASSERT_TRUE(moved);
    EXPECT_EQ(pixel(*moved, 0, 0), kRed);
}

TEST_F(X11Capture, EndsAsItsMonitorGoes) {
    left_red_right_blue();
    ScreenCaptureOptions options = bgra();
    options.restore_token = "x11-monitor:RIGHT";
    Result<std::unique_ptr<ScreenCapture>> capture = open_screen_capture(options);
    ASSERT_TRUE(capture) << to_string(capture.error());
    Received received;
    ASSERT_TRUE((*capture)->start(received.sink(), received.ended()));
    ASSERT_TRUE(received.picture());

    delete_monitor("RIGHT");  // unplugged
    std::optional<Errc> outcome;
    ASSERT_TRUE(received.wait_ended(outcome));
    EXPECT_FALSE(outcome) << to_string(*outcome);  // nothing more to show
    (*capture)->stop();
}

TEST_F(X11Capture, StartsAgainAfterAStop) {
    left_red_right_blue();
    ScreenCaptureOptions options = bgra();
    options.restore_token = "x11-monitor:LEFT";
    Result<std::unique_ptr<ScreenCapture>> capture = open_screen_capture(options);
    ASSERT_TRUE(capture) << to_string(capture.error());
    for (int run = 0; run < 2; ++run) {
        Received received;
        ASSERT_TRUE((*capture)->start(received.sink(), received.ended()));
        EXPECT_FALSE((*capture)->start(received.sink(), received.ended()));  // started already
        ASSERT_TRUE(received.picture());
        (*capture)->stop();
    }
}

// ── Windows ─────────────────────────────────────────────────────────────────

TEST_F(X11Capture, ListsTheWindowsTheWindowManagerLists) {
    const xcb_window_t bottom = make_window(10, 20, 200, 100, kBlue, "Bottom — нижнее", "Lower");
    const xcb_window_t panel = make_window(0, 0, 640, 24, kRed, "Panel", "Panel");
    set_words(panel, "_NET_WM_WINDOW_TYPE", XCB_ATOM_ATOM, {atom("_NET_WM_WINDOW_TYPE_DOCK")});
    const xcb_window_t own = make_window(30, 30, 100, 100, kRed, "This process's", "Ratcast");
    set_words(own, "_NET_WM_PID", XCB_ATOM_CARDINAL, {uint32_t(getpid())});
    const xcb_window_t top = make_window(300, 200, 120, 90, kRed, "Top", "Upper");
    set_words(top, "_NET_WM_WINDOW_TYPE", XCB_ATOM_ATOM, {atom("_NET_WM_WINDOW_TYPE_DIALOG")});
    manage({bottom, panel, own, top});

    Result<std::vector<ScreenChoice>> windows = x11::list_windows();
    ASSERT_TRUE(windows) << to_string(windows.error());
    ASSERT_EQ(windows->size(), 2u);  // no panel, none of this process's
    const ScreenChoice& first = (*windows)[0];
    EXPECT_TRUE(first.window);
    EXPECT_EQ(first.name, "Top");
    EXPECT_EQ(first.program, "Upper");
    EXPECT_EQ(first.token, "x11-window:Upper");
    EXPECT_EQ(first.x, 300);
    EXPECT_EQ(first.y, 200);
    EXPECT_EQ(first.width, 120u);
    EXPECT_EQ(first.height, 90u);
    EXPECT_EQ((*windows)[1].name, "Bottom — нижнее");
    EXPECT_EQ((*windows)[1].program, "Lower");
}

TEST_F(X11Capture, WithNoWindowManagerTheShownWindowsThatHaveAName) {
    make_window(10, 10, 100, 100, kBlue, "Named", "Program");
    make_window(20, 20, 100, 100, kBlue, "", "");
    make_window(30, 30, 100, 100, kBlue, "Hidden", "Program", false);
    Result<std::vector<ScreenChoice>> windows = x11::list_windows();
    ASSERT_TRUE(windows) << to_string(windows.error());
    ASSERT_EQ(windows->size(), 1u);
    EXPECT_EQ(windows->front().name, "Named");
}

TEST_F(X11Capture, ReadsTheWindowChosenWhateverIsOverIt) {
    const xcb_window_t under = make_window(50, 50, 200, 100, kBlue, "Under", "Under");
    const xcb_window_t over = make_window(100, 80, 200, 100, kRed, "Over", "Over");
    manage({under, over});
    ScreenCaptureOptions options = window_bgra();
    options.choose = choosing("Under");
    Result<std::unique_ptr<ScreenCapture>> capture = open_screen_capture(options);
    ASSERT_TRUE(capture) << to_string(capture.error());
    EXPECT_EQ((*capture)->restore_token(), "x11-window:Under");

    Received received;
    ASSERT_TRUE((*capture)->start(received.sink(), received.ended()));
    const std::optional<VideoFrame> picture = received.picture();
    ASSERT_TRUE(picture);
    EXPECT_EQ(picture->width(), 200u);
    EXPECT_EQ(picture->height(), 100u);
    EXPECT_EQ(pixel(*picture, 0, 0), kBlue);
    EXPECT_EQ(pixel(*picture, 199, 99), kBlue);  // under the other one
    EXPECT_EQ(pixel(*picture, 100, 50), kBlue);
}

TEST_F(X11Capture, ATokenNamesAWindowByItsProgram) {
    const xcb_window_t first = make_window(0, 0, 100, 100, kBlue, "First", "Wanted");
    const xcb_window_t second = make_window(200, 0, 100, 100, kRed, "Second", "Other");
    manage({first, second});
    ScreenCaptureOptions options = window_bgra();
    options.restore_token = "x11-window:Wanted";
    options.choose = [](const std::vector<ScreenChoice>&, std::stop_token) {
        ADD_FAILURE() << "asked, with a token that stands for the choice";
        return std::optional<size_t>();
    };
    Result<std::unique_ptr<ScreenCapture>> capture = open_screen_capture(options);
    ASSERT_TRUE(capture) << to_string(capture.error());
    Received received;
    ASSERT_TRUE((*capture)->start(received.sink(), received.ended()));
    const std::optional<VideoFrame> picture = received.picture();
    ASSERT_TRUE(picture);
    EXPECT_EQ(pixel(*picture, 0, 0), kBlue);
}

TEST_F(X11Capture, WithNobodyToAskTheTopWindow) {
    const xcb_window_t first = make_window(0, 0, 100, 100, kBlue, "First", "First");
    const xcb_window_t second = make_window(200, 0, 100, 100, kRed, "Second", "Second");
    manage({first, second});
    Result<std::unique_ptr<ScreenCapture>> capture = open_screen_capture(window_bgra());
    ASSERT_TRUE(capture) << to_string(capture.error());
    EXPECT_EQ((*capture)->restore_token(), "x11-window:Second");
}

TEST_F(X11Capture, NoWindowIsUnavailable) {
    Result<std::unique_ptr<ScreenCapture>> capture = open_screen_capture(window_bgra());
    ASSERT_FALSE(capture);
    EXPECT_EQ(capture.error(), Errc::Unavailable);
}

TEST_F(X11Capture, LeavesOutTheShadowAWindowDrawsAroundItself) {
    const xcb_window_t window = make_window(0, 0, 200, 100, kBlack, "Shadowed", "Gtk");
    fill_window(window, 10, 5, 1, 1, kRed);  // where the window itself begins
    set_words(window, "_GTK_FRAME_EXTENTS", XCB_ATOM_CARDINAL, {10, 20, 5, 15});
    manage({window});
    Result<std::vector<ScreenChoice>> windows = x11::list_windows();
    ASSERT_TRUE(windows);
    ASSERT_EQ(windows->size(), 1u);
    EXPECT_EQ(windows->front().x, 10);
    EXPECT_EQ(windows->front().y, 5);
    EXPECT_EQ(windows->front().width, 170u);
    EXPECT_EQ(windows->front().height, 80u);

    Result<std::unique_ptr<ScreenCapture>> capture = open_screen_capture(window_bgra());
    ASSERT_TRUE(capture) << to_string(capture.error());
    Received received;
    ASSERT_TRUE((*capture)->start(received.sink(), received.ended()));
    const std::optional<VideoFrame> picture = received.picture();
    ASSERT_TRUE(picture);
    EXPECT_EQ(picture->width(), 170u);
    EXPECT_EQ(picture->height(), 80u);
    EXPECT_EQ(pixel(*picture, 0, 0), kRed);
}

TEST_F(X11Capture, FollowsTheWindowAsItIsResized) {
    const xcb_window_t window = make_window(0, 0, 200, 100, kBlue, "Resized", "Resized");
    manage({window});
    Result<std::unique_ptr<ScreenCapture>> capture = open_screen_capture(window_bgra());
    ASSERT_TRUE(capture) << to_string(capture.error());
    Received received;
    ASSERT_TRUE((*capture)->start(received.sink(), received.ended()));
    ASSERT_TRUE(received.picture());

    const uint32_t size[] = {120, 60};
    xcb_configure_window(connection_, window, XCB_CONFIG_WINDOW_WIDTH | XCB_CONFIG_WINDOW_HEIGHT,
                         size);
    sync();
    const std::optional<VideoFrame> resized = received.picture_of(120, 60);
    ASSERT_TRUE(resized);
    EXPECT_EQ(pixel(*resized, 119, 59), kBlue);
}

TEST_F(X11Capture, AWindowHiddenSendsNothingUntilItIsBack) {
    const xcb_window_t window = make_window(0, 0, 200, 100, kBlue, "Hidden", "Hidden");
    manage({window});
    Result<std::unique_ptr<ScreenCapture>> capture = open_screen_capture(window_bgra());
    ASSERT_TRUE(capture) << to_string(capture.error());
    Received received;
    ASSERT_TRUE((*capture)->start(received.sink(), received.ended()));
    ASSERT_TRUE(received.picture());

    xcb_unmap_window(connection_, window);  // minimised
    sync();
    std::this_thread::sleep_for(200ms);  // what was on its way, come
    const size_t hidden = received.count();
    std::this_thread::sleep_for(300ms);
    EXPECT_EQ(received.count(), hidden);
    std::optional<Errc> outcome;
    EXPECT_FALSE(received.wait_ended(outcome, 0ms));  // hidden is not gone

    xcb_map_window(connection_, window);
    sync();
    EXPECT_TRUE(received.picture(hidden));
}

TEST_F(X11Capture, EndsAsItsWindowCloses) {
    const xcb_window_t window = make_window(0, 0, 200, 100, kBlue, "Closed", "Closed");
    manage({window});
    Result<std::unique_ptr<ScreenCapture>> capture = open_screen_capture(window_bgra());
    ASSERT_TRUE(capture) << to_string(capture.error());
    Received received;
    ASSERT_TRUE((*capture)->start(received.sink(), received.ended()));
    ASSERT_TRUE(received.picture());

    xcb_destroy_window(connection_, window);
    sync();
    std::optional<Errc> outcome;
    ASSERT_TRUE(received.wait_ended(outcome));
    EXPECT_FALSE(outcome) << to_string(*outcome);  // nothing more to show
}

// A screen read from the X server: an Xvfb of the tests' own, its monitors
// made with RandR's SetMonitor, its root window painted in known colours and
// read back; the choice among the monitors, the token that stands for it, the
// pointer drawn in, and a monitor that moves or goes. Skipped where Xvfb is
// missing.

#include "linux/x11_capture.h"

#include <fcntl.h>
#include <gtest/gtest.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/wait.h>
#include <unistd.h>
#include <xcb/randr.h>
#include <xcb/xcb.h>
#include <xcb/xfixes.h>

#include <chrono>
#include <condition_variable>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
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
    bool wait_ended(std::optional<Errc>& outcome) {
        std::unique_lock lock(mutex_);
        if (!changed_.wait_for(lock, 5s, [&] { return ended_at_all_; })) return false;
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

    static xcb_atom_t atom(const char* name) {
        xcb_intern_atom_reply_t* reply = xcb_intern_atom_reply(
            connection_, xcb_intern_atom(connection_, 0, uint16_t(std::strlen(name)), name),
            nullptr);
        const xcb_atom_t atom = reply ? reply->atom : xcb_atom_t{XCB_ATOM_NONE};
        std::free(reply);
        return atom;
    }

    /// A monitor of RandR's, made by this name (the server replaces none in place).
    static void set_monitor(const char* name, int16_t x, int16_t y, uint16_t width, uint16_t height,
                            bool primary = false) {
        xcb_randr_monitor_info_t info{};
        info.name = atom(name);
        info.primary = primary;
        info.x = x;
        info.y = y;
        info.width = width;
        info.height = height;
        info.width_in_millimeters = width / 4;
        info.height_in_millimeters = height / 4;
        std::free(xcb_request_check(connection_,
                                    xcb_randr_set_monitor_checked(connection_, root_, &info)));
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

TEST_F(X11Capture, AWindowWithNoPortalThatCastsIsUnsupported) {
    const ScopedEnv bus("DBUS_SESSION_BUS_ADDRESS", "unix:path=/nonexistent/ratcast-test-bus");
    ScreenCaptureOptions options = bgra();
    options.monitors = false;
    options.windows = true;
    Result<std::unique_ptr<ScreenCapture>> capture = open_screen_capture(options);
    ASSERT_FALSE(capture);
    EXPECT_EQ(capture.error(), Errc::Unsupported);
}

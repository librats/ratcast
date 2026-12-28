// Windows.Graphics.Capture on this desktop, against a window the test draws
// itself on a thread of its own: its pictures come in its colour, at its size
// as it changes, no faster than asked; the capture ends when it closes; its
// restore token finds it again, unasked. And the primary screen, captured
// likewise. Skipped where this system cannot capture.

#include "windows/graphics_capture.h"

#include <gtest/gtest.h>

#include <windows.h>

#include <dwmapi.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <future>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "ratcast/engine/screen_capture.h"
#include "ratcast/engine/video_convert.h"
#include "windows/com.h"

using namespace ratcast;
using namespace std::chrono_literals;

namespace {

constexpr auto kPatience = 5s;
/// A class of this process's own: test processes side by side each find
/// their own window by its token.
const std::wstring kClassName = L"RatcastCaptureTest" + std::to_wstring(GetCurrentProcessId());

/// A window filled with one colour — or, flickering, a new one every few
/// milliseconds — drawn on a thread of its own.
class TestWindow {
public:
    explicit TestWindow(COLORREF colour, bool flickering = false)
        : colour_(colour), flickering_(flickering) {
        std::promise<HWND> made;
        std::future<HWND> window = made.get_future();
        thread_ = std::thread([this, made = std::move(made)]() mutable { run(made); });
        window_ = window.get();
    }
    ~TestWindow() {
        close();
        thread_.join();
    }

    HWND get() const { return window_; }
    void close() { PostMessageW(window_, WM_CLOSE, 0, 0); }
    void resize(int width, int height) {
        SetWindowPos(window_, nullptr, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER);
    }

    /// The window's size on screen, its frame included: what is captured. In
    /// physical pixels, as the capture's are, whatever this thread's DPI
    /// awareness and the screen's scale (GetWindowRect would give a
    /// DPI-unaware thread logical ones, and the frame's invisible borders).
    SIZE size() const {
        RECT bounds{};
        if (FAILED(DwmGetWindowAttribute(window_, DWMWA_EXTENDED_FRAME_BOUNDS, &bounds,
                                         sizeof(bounds)))) {
            GetWindowRect(window_, &bounds);
        }
        return {bounds.right - bounds.left, bounds.bottom - bounds.top};
    }

private:
    void run(std::promise<HWND>& made) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = &TestWindow::procedure;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = kClassName.c_str();
        RegisterClassW(&wc);  // fails harmlessly once registered
        const HWND window =
            CreateWindowExW(0, kClassName.c_str(), L"ratcast capture test", WS_OVERLAPPEDWINDOW,
                            100, 100, 400, 300, nullptr, nullptr, wc.hInstance, this);
        ShowWindow(window, SW_SHOWNOACTIVATE);
        UpdateWindow(window);
        if (flickering_) SetTimer(window, 1, 5, nullptr);
        made.set_value(window);
        MSG message;
        while (GetMessageW(&message, nullptr, 0, 0) > 0) {
            TranslateMessage(&message);
            DispatchMessageW(&message);
        }
    }

    static LRESULT CALLBACK procedure(HWND window, UINT message, WPARAM w, LPARAM l) {
        if (message == WM_NCCREATE) {
            SetWindowLongPtrW(window, GWLP_USERDATA,
                              LONG_PTR(reinterpret_cast<CREATESTRUCTW*>(l)->lpCreateParams));
        }
        auto* self = reinterpret_cast<TestWindow*>(GetWindowLongPtrW(window, GWLP_USERDATA));
        switch (message) {
            case WM_PAINT: {
                PAINTSTRUCT paint;
                const HDC dc = BeginPaint(window, &paint);
                const HBRUSH brush = CreateSolidBrush(self->colour_);
                FillRect(dc, &paint.rcPaint, brush);
                DeleteObject(brush);
                EndPaint(window, &paint);
                return 0;
            }
            case WM_ERASEBKGND: return 1;
            case WM_TIMER:
                self->colour_ = RGB(GetRValue(self->colour_) ^ 1, GetGValue(self->colour_),
                                    GetBValue(self->colour_));
                InvalidateRect(window, nullptr, FALSE);
                return 0;
            case WM_DESTROY: PostQuitMessage(0); return 0;
        }
        return DefWindowProcW(window, message, w, l);
    }

    COLORREF colour_;
    const bool flickering_;
    HWND window_ = nullptr;
    std::thread thread_;
};

/// The calling thread in physical pixels, as the app's are, for as long as it
/// lives; then as it was, so that the tests after are not changed.
class PhysicalPixels {
public:
    PhysicalPixels()
        : previous_(SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2)) {}
    ~PhysicalPixels() {
        if (previous_) SetThreadDpiAwarenessContext(previous_);
    }
    PhysicalPixels(const PhysicalPixels&) = delete;
    PhysicalPixels& operator=(const PhysicalPixels&) = delete;

private:
    DPI_AWARENESS_CONTEXT previous_;
};

/// What a capture handed out, for the test thread to wait on.
class Seen {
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
            outcome_ = outcome;
            changed_.notify_all();
        };
    }

    /// The first picture `good` says yes to, waiting kPatience at most.
    template <typename Good>
    std::optional<VideoFrame> wait_for(Good good) {
        std::unique_lock lock(mutex_);
        std::optional<VideoFrame> found;
        changed_.wait_for(lock, kPatience, [&] {
            for (const VideoFrame& picture : pictures_) {
                if (good(picture)) {
                    found = picture;
                    return true;
                }
            }
            return false;
        });
        return found;
    }
    std::optional<VideoFrame> wait_for_any() {
        return wait_for([](const VideoFrame&) { return true; });
    }

    std::optional<Result<void>> wait_for_end(std::chrono::milliseconds patience = kPatience) {
        std::unique_lock lock(mutex_);
        changed_.wait_for(lock, patience, [&] { return outcome_.has_value(); });
        return outcome_;
    }

    size_t count() {
        std::lock_guard lock(mutex_);
        return pictures_.size();
    }

    /// "WxH" of the latest picture, for a failure to say.
    std::string last_size() {
        std::lock_guard lock(mutex_);
        if (pictures_.empty()) return "none";
        const VideoFrame& picture = pictures_.back();
        return std::to_string(picture.width()) + "x" + std::to_string(picture.height());
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    std::vector<VideoFrame> pictures_;
    std::optional<Result<void>> outcome_;
};

/// The pixel at the middle of a BGRA picture: blue, green, red.
std::array<int, 3> middle(const VideoFrame& picture) {
    const VideoFrame::Plane& plane = picture.plane(0);
    const uint8_t* pixel =
        plane.data + plane.stride * (picture.height() / 2) + size_t{picture.width() / 2} * 4;
    return {pixel[0], pixel[1], pixel[2]};
}

class GraphicsCaptureTest : public ::testing::Test {
protected:
    void SetUp() override {
        if (!wgc::supported()) GTEST_SKIP() << "this system cannot capture the screen";
    }

    std::unique_ptr<ScreenCapture> capture(HWND window, ScreenCaptureOptions options = {}) {
        Result<std::unique_ptr<ScreenCapture>> capture = wgc::capture_window(window, options);
        EXPECT_TRUE(capture);
        return capture ? std::move(*capture) : nullptr;
    }
};

}  // namespace

TEST_F(GraphicsCaptureTest, AWindowComesInItsColourAndSize) {
    TestWindow window(RGB(200, 40, 90));
    auto source = capture(window.get(), {.format = PixelFormat::BGRA});
    ASSERT_TRUE(source);
    Seen seen;
    ASSERT_TRUE(source->start(seen.sink(), seen.ended()));
    const std::optional<VideoFrame> picture = seen.wait_for([](const VideoFrame& picture) {
        const std::array<int, 3> bgr = middle(picture);
        return std::abs(bgr[2] - 200) <= 2 && std::abs(bgr[1] - 40) <= 2 &&
               std::abs(bgr[0] - 90) <= 2;
    });
    ASSERT_TRUE(picture) << "never in the window's colour";
    EXPECT_EQ(picture->format(), PixelFormat::BGRA);
    // The frame drawn around it is the system's; the size is within it.
    const SIZE size = window.size();
    EXPECT_NEAR(int(picture->width()), size.cx, 16);
    EXPECT_NEAR(int(picture->height()), size.cy, 16);
    EXPECT_LE(picture->capture_time(), SteadyClock::instance().now());
}

TEST_F(GraphicsCaptureTest, GpuPicturesComeInTheWindowsColour) {
    TestWindow window(RGB(200, 40, 90));
    // The colour as the CPU would convert it: Y, then Cb and Cr.
    const uint8_t bgra[16] = {90, 40, 200, 255, 90, 40, 200, 255,
                              90, 40, 200, 255, 90, 40, 200, 255};
    const VideoFrame::Plane pixels{bgra, 8};
    const VideoFrame one(PixelFormat::BGRA, 2, 2, {&pixels, 1}, nullptr, Timestamp{});
    const Result<VideoFrame> expected = convert_frame(one, PixelFormat::NV12);
    ASSERT_TRUE(expected);
    const std::array<int, 3> yuv = {expected->plane(0).data[0], expected->plane(1).data[0],
                                    expected->plane(1).data[1]};

    auto source = capture(window.get(), {.gpu = true});
    ASSERT_TRUE(source);
    // Each picture read as it comes and let go: the GPU's go back to its pool.
    std::mutex mutex;
    std::condition_variable changed;
    std::optional<bool> matched;  ///< and whether that picture was in GPU memory
    ASSERT_TRUE(source->start(
        [&](VideoFrame picture) {
            const Result<VideoFrame> read = download_frame(picture);
            if (!read) return;
            const VideoFrame::Plane& luma = read->plane(0);
            const VideoFrame::Plane& chroma = read->plane(1);
            const size_t x = read->width() / 4 * 2;
            const size_t y = read->height() / 4 * 2;
            const int at[3] = {luma.data[luma.stride * y + x],
                               chroma.data[chroma.stride * y / 2 + x],
                               chroma.data[chroma.stride * y / 2 + x + 1]};
            for (int i = 0; i < 3; ++i) {
                if (std::abs(at[i] - yuv[i]) > 3) return;
            }
            std::lock_guard lock(mutex);
            matched = picture.gpu() != nullptr;
            changed.notify_all();
        },
        {}));
    std::unique_lock lock(mutex);
    ASSERT_TRUE(changed.wait_for(lock, kPatience, [&] { return matched.has_value(); }))
        << "never in the window's colour";
    if (!*matched) GTEST_SKIP() << "the GPU cannot convert here: the pictures came in memory";
}

TEST_F(GraphicsCaptureTest, FourTwoZeroComesInEvenSizes) {
    TestWindow window(RGB(30, 160, 30));
    window.resize(401, 301);
    auto source = capture(window.get());
    ASSERT_TRUE(source);
    Seen seen;
    ASSERT_TRUE(source->start(seen.sink(), seen.ended()));
    const std::optional<VideoFrame> picture = seen.wait_for_any();
    ASSERT_TRUE(picture);
    EXPECT_EQ(picture->format(), PixelFormat::NV12);
    EXPECT_EQ(picture->width() % 2, 0u);
    EXPECT_EQ(picture->height() % 2, 0u);
}

TEST_F(GraphicsCaptureTest, AResizedWindowComesAtItsNewSize) {
    TestWindow window(RGB(30, 30, 160));
    auto source = capture(window.get(), {.format = PixelFormat::BGRA});
    ASSERT_TRUE(source);
    Seen seen;
    ASSERT_TRUE(source->start(seen.sink(), seen.ended()));
    ASSERT_TRUE(seen.wait_for_any());

    window.resize(640, 480);
    const SIZE size = window.size();
    const std::optional<VideoFrame> resized = seen.wait_for([&](const VideoFrame& picture) {
        return std::abs(int(picture.width()) - size.cx) <= 16 &&
               std::abs(int(picture.height()) - size.cy) <= 16;
    });
    EXPECT_TRUE(resized) << "never at " << size.cx << "x" << size.cy << ", the latest at "
                         << seen.last_size() << " of " << seen.count();
}

TEST_F(GraphicsCaptureTest, AWindowThatClosesEndsTheCapture) {
    TestWindow window(RGB(90, 90, 90));
    auto source = capture(window.get());
    ASSERT_TRUE(source);
    Seen seen;
    ASSERT_TRUE(source->start(seen.sink(), seen.ended()));
    ASSERT_TRUE(seen.wait_for_any());
    window.close();
    const std::optional<Result<void>> outcome = seen.wait_for_end();
    ASSERT_TRUE(outcome);
    EXPECT_TRUE(*outcome);
}

TEST_F(GraphicsCaptureTest, PicturesComeNoFasterThanAsked) {
    TestWindow window(RGB(100, 50, 50), true);  // a new picture every 5 ms
    auto source = capture(window.get(), {.max_frame_rate = 10});
    ASSERT_TRUE(source);
    Seen seen;
    ASSERT_TRUE(source->start(seen.sink(), seen.ended()));
    ASSERT_TRUE(seen.wait_for_any());
    const size_t before = seen.count();
    std::this_thread::sleep_for(1s);
    const size_t taken = seen.count() - before;
    EXPECT_LE(taken, 12u);
    EXPECT_GE(taken, 5u) << "the window changed all along";
}

TEST_F(GraphicsCaptureTest, StopsAndStartsAgain) {
    TestWindow window(RGB(10, 120, 200));
    auto source = capture(window.get());
    ASSERT_TRUE(source);
    for (int round = 0; round < 2; ++round) {
        Seen seen;
        ASSERT_TRUE(source->start(seen.sink(), seen.ended()));
        EXPECT_FALSE(source->start(seen.sink(), seen.ended()));  // already started
        EXPECT_TRUE(seen.wait_for_any()) << "round " << round;
        source->stop();
    }
}

// Windows 10 tells of a frame holding the capture's Direct3D device, which a
// capture that stops needs too: neither may wait for the other.
TEST_F(GraphicsCaptureTest, StopsWhileTheWindowDrawsItself) {
    TestWindow window(RGB(60, 60, 180), true);
    for (int round = 0; round < 20; ++round) {
        // Held by the thread stopping it: left behind, should it never stop.
        std::shared_ptr<ScreenCapture> source = capture(window.get());
        ASSERT_TRUE(source);
        const auto pictures = std::make_shared<std::atomic<int>>(0);
        // Taking its time, as one that makes them smaller does: the next
        // picture is there by the time the capture is stopped.
        const auto sink = [pictures](const VideoFrame&) {
            ++*pictures;
            std::this_thread::sleep_for(40ms);
        };
        ASSERT_TRUE(source->start(sink, {}));
        const auto waited = std::chrono::steady_clock::now() + kPatience;
        while (*pictures == 0 && std::chrono::steady_clock::now() < waited)
            std::this_thread::sleep_for(1ms);
        EXPECT_GT(*pictures, 0);
        auto stopped = std::make_shared<std::promise<void>>();
        std::future<void> stop = stopped->get_future();
        std::thread([source, stopped] {
            source->stop();
            stopped->set_value();
        }).detach();
        ASSERT_EQ(stop.wait_for(kPatience), std::future_status::ready) << "round " << round;
    }
}

// Made on one thread and started and stopped on a UI's, single-threaded, as
// the app does with what the picker handed out: on Windows 10 the capture's
// objects answer only in the apartment they were made in.
TEST_F(GraphicsCaptureTest, StartsAndStopsOnAUisThread) {
    TestWindow window(RGB(120, 200, 40));
    auto source = capture(window.get());
    ASSERT_TRUE(source);
    Seen seen;
    std::thread([&] {
        ASSERT_TRUE(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
        EXPECT_TRUE(source->start(seen.sink(), seen.ended()));
        EXPECT_TRUE(seen.wait_for_any());
        source.reset();  // stopped
        CoUninitialize();
    }).join();
}

TEST(ComTest, RunsInTheMultithreadedApartmentFromAUisThread) {
    win::keep_multithreaded_apartment();
    const std::thread::id here = std::this_thread::get_id();
    EXPECT_EQ(win::in_multithreaded_apartment([] { return std::this_thread::get_id(); }), here)
        << "this thread is in it already";
    std::thread([] {
        ASSERT_TRUE(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
        EXPECT_FALSE(win::multithreaded_here());
        EXPECT_TRUE(win::in_multithreaded_apartment([] { return win::multithreaded_here(); }));
        bool ran = false;
        win::in_multithreaded_apartment([&] { ran = true; });
        EXPECT_TRUE(ran);
        CoUninitialize();
    }).join();
}

TEST_F(GraphicsCaptureTest, ARestoreTokenFindsTheWindowUnasked) {
    TestWindow window(RGB(220, 220, 20));
    const std::string token = wgc::restore_token(window.get());
    ASSERT_FALSE(token.empty());
    EXPECT_EQ(wgc::find_window(token), window.get());
    EXPECT_EQ(wgc::find_monitor(token), nullptr) << "a window's token names no screen";

    Result<std::unique_ptr<ScreenCapture>> capture = open_screen_capture(
        {.monitors = false, .windows = true, .format = PixelFormat::BGRA, .restore_token = token});
    ASSERT_TRUE(capture);
    EXPECT_EQ((*capture)->restore_token(), token);
    Seen seen;
    ASSERT_TRUE((*capture)->start(seen.sink(), seen.ended()));
    EXPECT_TRUE(seen.wait_for([](const VideoFrame& picture) {
        const std::array<int, 3> bgr = middle(picture);
        return std::abs(bgr[2] - 220) <= 2 && std::abs(bgr[0] - 20) <= 2;
    })) << "another window than the test's";
}

TEST_F(GraphicsCaptureTest, TheScreenIsCapturedAndItsTokenFindsItAgain) {
    const HMONITOR primary = MonitorFromPoint({0, 0}, MONITOR_DEFAULTTOPRIMARY);
    const std::string token = wgc::restore_token(primary);
    ASSERT_FALSE(token.empty());
    EXPECT_EQ(wgc::find_monitor(token), primary);

    Result<std::unique_ptr<ScreenCapture>> capture =
        open_screen_capture({.monitors = true, .windows = false, .restore_token = token});
    ASSERT_TRUE(capture);
    Seen seen;
    ASSERT_TRUE((*capture)->start(seen.sink(), seen.ended()));
    const std::optional<VideoFrame> picture = seen.wait_for_any();
    ASSERT_TRUE(picture) << "a screen sends its first picture at once";
    EXPECT_GT(picture->width(), 0u);
    EXPECT_EQ(picture->width() % 2, 0u);
}

TEST_F(GraphicsCaptureTest, TheScreensAreOfferedAloneAndTheOneChosenCaptured) {
    const std::vector<HMONITOR> monitors = wgc::list_monitors();
    ASSERT_FALSE(monitors.empty());
    if (monitors.size() < 2) GTEST_SKIP() << "one screen: taken unasked";
    std::vector<ScreenChoice> offered;
    ScreenCaptureOptions options{.windows = false};
    options.choose = [&](const std::vector<ScreenChoice>& choices, std::stop_token) {
        offered = choices;
        return std::optional<size_t>(choices.size() - 1);
    };
    Result<std::unique_ptr<ScreenCapture>> capture = open_screen_capture(options);
    ASSERT_TRUE(capture);
    ASSERT_EQ(offered.size(), monitors.size());
    EXPECT_EQ((*capture)->restore_token(), offered.back().token);
    EXPECT_EQ(std::ranges::count_if(offered, &ScreenChoice::primary), 1);
    for (const ScreenChoice& screen : offered) {
        EXPECT_FALSE(screen.window);
        EXPECT_FALSE(screen.name.empty());
        EXPECT_GT(screen.width, 0u);
        EXPECT_GT(screen.height, 0u);
    }

    options.choose = [](const std::vector<ScreenChoice>&, std::stop_token) {
        return std::optional<size_t>();
    };
    capture = open_screen_capture(options);
    ASSERT_FALSE(capture);
    EXPECT_EQ(capture.error(), Errc::Cancelled);
}

TEST_F(GraphicsCaptureTest, TheWindowsAreOfferedAloneLessThisProcesssOwn) {
    TestWindow window(RGB(20, 90, 200));
    const std::vector<HWND> all = wgc::list_windows(0);
    EXPECT_EQ(std::ranges::count(all, window.get()), 1);
    const std::vector<HWND> others = wgc::list_windows();
    EXPECT_EQ(std::ranges::count(others, window.get()), 0) << "a window of this process's own";

    const ScreenChoice choice = wgc::describe(window.get());
    EXPECT_TRUE(choice.window);
    EXPECT_EQ(choice.name, "ratcast capture test");
    EXPECT_EQ(choice.program, "engine_tests") << "with no version resource, its file's name";
    EXPECT_EQ(choice.token, wgc::restore_token(window.get()));
    EXPECT_EQ(int(choice.width), window.size().cx);
    EXPECT_EQ(int(choice.height), window.size().cy);

    if (others.size() < 2) return;  // one alone is taken unasked, none refused
    std::vector<ScreenChoice> offered;
    ScreenCaptureOptions options{.monitors = false};
    options.choose = [&](const std::vector<ScreenChoice>& choices, std::stop_token) {
        offered = choices;
        return std::optional<size_t>();
    };
    Result<std::unique_ptr<ScreenCapture>> capture = open_screen_capture(options);
    ASSERT_FALSE(capture);
    EXPECT_EQ(capture.error(), Errc::Cancelled);
    EXPECT_FALSE(offered.empty());
    EXPECT_TRUE(std::ranges::all_of(offered, &ScreenChoice::window));
}

TEST_F(GraphicsCaptureTest, AScreenAndAWindowArePreviewedSmallAsTheyMove) {
    TestWindow window(RGB(30, 170, 80), true);
    const ScreenChoice choice = wgc::describe(window.get());
    const ScreenChoice screen = wgc::describe(wgc::list_monitors().front());
    for (const ScreenChoice* offered : {&choice, &screen}) {
        ASSERT_TRUE(offered->preview);
        Result<std::unique_ptr<VideoSource>> preview = offered->preview();
        ASSERT_TRUE(preview);
        Seen seen;
        ASSERT_TRUE((*preview)->start(seen.sink(), seen.ended()));
        const std::optional<VideoFrame> picture = seen.wait_for_any();
        ASSERT_TRUE(picture);
        EXPECT_EQ(picture->format(), PixelFormat::NV12);
        // Where the GPU makes them: in memory they come as large as they are.
        if (picture->gpu()) EXPECT_LE(picture->height(), 360u);
        if (offered == &choice && !seen.wait_for_end(0s)) {  // Windows 11: they go on
            std::this_thread::sleep_for(1s);
            EXPECT_GE(seen.count(), 4u);
            EXPECT_LE(seen.count(), 14u) << "a few a second";
        }
        (*preview)->stop();
    }

    window.close();
    const auto closed = std::chrono::steady_clock::now() + kPatience;
    while (IsWindow(window.get()) && std::chrono::steady_clock::now() < closed)
        std::this_thread::sleep_for(5ms);
    const Result<std::unique_ptr<VideoSource>> gone = choice.preview();
    ASSERT_FALSE(gone);
    EXPECT_EQ(gone.error(), Errc::Unavailable);
}

TEST_F(GraphicsCaptureTest, AMinimisedWindowIsOfferedAndSendsPicturesOnceItIsBack) {
    // Where a minimised window goes back to is told in the thread's own pixels.
    const PhysicalPixels physical;
    TestWindow window(RGB(200, 160, 30), true);
    const SIZE size = window.size();
    ShowWindow(window.get(), SW_SHOWMINNOACTIVE);
    ASSERT_TRUE(IsIconic(window.get()));
    EXPECT_EQ(std::ranges::count(wgc::list_windows(0), window.get()), 1);
    const ScreenChoice choice = wgc::describe(window.get());
    EXPECT_GE(int(choice.width), size.cx) << "its size once back";

    auto source = capture(window.get(), {.format = PixelFormat::BGRA});
    ASSERT_TRUE(source);
    Seen seen;
    ASSERT_TRUE(source->start(seen.sink(), seen.ended()));
    std::this_thread::sleep_for(300ms);
    ShowWindow(window.get(), SW_SHOWNOACTIVATE);
    EXPECT_TRUE(seen.wait_for([&](const VideoFrame& picture) {
        return std::abs(int(picture.width()) - int(size.cx)) <= 16 &&
               std::abs(middle(picture)[1] - 160) <= 2;
    })) << "last "
        << seen.last_size();
}

TEST_F(GraphicsCaptureTest, AWindowsSoundIsItsProcesssUnlessTheListenersIsHeardWithIt) {
    TestWindow window(RGB(30, 160, 200));
    constexpr DWORD kSystem = 4;  // started by none of a user's
    EXPECT_EQ(wgc::sound_process(window.get(), kSystem), GetCurrentProcessId());
    EXPECT_EQ(wgc::sound_process(window.get()), 0u) << "the listener's own window";
    auto source = capture(window.get(), {});
    ASSERT_TRUE(source);
    EXPECT_EQ(source->sound_process(), 0u);

    STARTUPINFOW startup{};
    startup.cb = sizeof startup;
    PROCESS_INFORMATION child{};
    std::wstring command = L"ping.exe -n 60 127.0.0.1";
    ASSERT_TRUE(CreateProcessW(nullptr, command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW,
                               nullptr, nullptr, &startup, &child));
    const win::Handle process(child.hProcess);
    const win::Handle thread(child.hThread);
    EXPECT_EQ(wgc::sound_process(window.get(), child.dwProcessId), 0u)
        << "a listener started from the window's process";
    TerminateProcess(process.get(), 0);

    const HWND closed = window.get();
    window.close();
    for (int i = 0; i < 100 && IsWindow(closed); ++i) std::this_thread::sleep_for(20ms);
    EXPECT_EQ(wgc::sound_process(closed, kSystem), 0u);
}

TEST(ScreenCaptureTest, AScreenIsBorderedBeforeWindows11) {
    using GetVersion = LONG(WINAPI*)(OSVERSIONINFOW*);
    const auto get_version = reinterpret_cast<GetVersion>(
        reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"ntdll.dll"), "RtlGetVersion")));
    ASSERT_NE(get_version, nullptr);
    OSVERSIONINFOW version{};
    version.dwOSVersionInfoSize = sizeof version;
    ASSERT_EQ(get_version(&version), 0);
    // Windows Server 2022's build, the first that can go without.
    const bool bordered = version.dwBuildNumber < 20348;
    EXPECT_EQ(screen_capture_bordered(), bordered);
    // As the app asks, on a UI's thread.
    std::thread([bordered] {
        ASSERT_TRUE(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)));
        EXPECT_EQ(screen_capture_bordered(), bordered);
        CoUninitialize();
    }).join();
}

TEST(ScreenCaptureTest, CalledOffBeforeAskingIsCancelled) {
    std::stop_source stop;
    stop.request_stop();
    Result<std::unique_ptr<ScreenCapture>> capture = open_screen_capture({}, stop.get_token());
    ASSERT_FALSE(capture);
    EXPECT_EQ(capture.error(), Errc::Cancelled);
}

TEST(ScreenCaptureTest, OptionsThatOfferNothingAreRefused) {
    Result<std::unique_ptr<ScreenCapture>> capture =
        open_screen_capture({.monitors = false, .windows = false});
    ASSERT_FALSE(capture);
    EXPECT_EQ(capture.error(), Errc::InvalidArgument);
}

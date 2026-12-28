#pragma once

/**
 * @file screen_capture.h
 * @brief Capturing a screen or a single window.
 *
 * What is captured is the user's choice, made in the system's own picker —
 * on Linux the desktop portal's dialog, the only way under Wayland; under X11,
 * where most desktops have no portal that hands screens out, the application's
 * own (ScreenCaptureOptions::choose) among the screens or the windows, each
 * read from the X server; on
 * Windows the application's own too, or, where it has none,
 * Windows.Graphics.Capture's, which offers screens and windows alike
 * whatever the options say; on macOS ScreenCaptureKit's, in an application
 * (a process with none captures the main screen); on Android MediaProjection's
 * consent, the whole screen — or one application where Android 14 offers it —
 * whatever the options say, in an application only — so opening a capture can
 * take as long as the user takes to choose. Run it off the UI thread; `stop` calls it off.
 *
 * A restore token from an earlier capture stands in for the picker: pass it
 * back to capture the same screen or window again without asking, where the
 * system supports that (GNOME and KDE do; under X11 a token names a screen by
 * its output, "HDMI-1", a window by its program; on Windows a token names a screen by
 * its display, a window by its program and class; on macOS a screen by its
 * display's UUID, a window by its application, from macOS 15.2 on; Android
 * asks every time).
 *
 * Pictures come converted into the format asked for, with the pointer drawn
 * in, no faster than `max_frame_rate`. A compositor sends a picture only when
 * the screen changes, so a still screen sends none. The capture ends by
 * itself — the EndHandler hears it — when the window closes or the user stops
 * sharing from the desktop. Under X11 a screen or a window is read at the
 * frame rate, still or not — a window hidden behind others too, one minimised
 * sending nothing until it is back —, a screen ending as it is unplugged.
 */

#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <optional>
#include <stop_token>
#include <string>
#include <vector>

#include "ratcast/core/result.h"
#include "ratcast/engine/video_frame.h"
#include "ratcast/engine/video_source.h"

namespace ratcast {

/// A screen or a window the application offers the user itself, where the
/// system has no picker of its own (Linux under X11) or one that does not tell
/// screens from windows (Windows).
struct ScreenChoice {
    std::string token = {};  ///< a restore token for it: captured unasked
    /// As the system names it: a screen by its output, "HDMI-1", on Windows
    /// by its model, "DELL U2720Q"; a window by its title.
    std::string name = {};
    bool window = false;
    std::string program = {};  ///< a window's, as it names itself: "Firefox"
    int32_t x = 0;             ///< where it is on the desktop
    int32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    bool primary = false;  ///< the one the system calls its main screen
    /// Opens what it shows, for the user to know it by: NV12 pictures small
    /// and a few a second, without the pointer, in GPU memory where they are
    /// made there; a window minimised sends none until it is back. The source
    /// may end after the first, with success: where the system draws a border
    /// around whatever is captured (Windows 10). Takes as long as a capture
    /// takes to open: off the UI thread, from any other. Fails with
    /// Unavailable when it is gone. None where the system gives none (X11, for
    /// now).
    std::function<Result<std::unique_ptr<VideoSource>>()> preview = {};
};

/// The application's own picker: the index of the one of `choices` the user
/// chose, none if they declined. Called on open_screen_capture()'s thread,
/// which waits for it, only when there is more than one to choose from;
/// `stop` is requested as open_screen_capture()'s is, and then it returns.
using ScreenChooser = std::function<std::optional<size_t>(const std::vector<ScreenChoice>& choices,
                                                          std::stop_token stop)>;

struct ScreenCaptureOptions {
    bool monitors = true;  ///< offer whole screens
    bool windows = true;   ///< offer single windows
    bool cursor = true;    ///< draw the pointer into the pictures

    PixelFormat format = PixelFormat::NV12;
    ColorSpace color_space;  ///< of YUV pictures
    /// NV12 pictures may stay in GPU memory (VideoFrame::gpu()), for an
    /// encoder that reads them there (macOS: the capture's own IOSurfaces;
    /// Android: the screen's own RGBA, whatever `format` says, which
    /// MediaCodec's encoder draws into its surface; Linux: VA-API's surfaces
    /// made from the compositor's DMA-BUFs, BT.709 only); where the GPU
    /// cannot convert them (Windows' software device; Linux with no VA-API, a
    /// compositor that shares none, X11) they come in memory.
    bool gpu = false;
    uint32_t max_frame_rate = 60;  ///< 0 for as many as the screen sends

    /// Windows, a screen named by its restore token: DXGI Desktop Duplication
    /// in place of Windows.Graphics.Capture — whichever desktop takes input,
    /// the secure one (the lock and login screens, UAC) too for a process
    /// running as SYSTEM, and no border on Windows 10; the pointer never drawn
    /// in, whatever `cursor` says (cursor_source.h tells it apart). Unavailable
    /// where the system will not duplicate the screen. Ignored elsewhere.
    bool desktop_duplication = false;

    /// From an earlier capture's restore_token(): the same choice, unasked.
    std::string restore_token;

    /// Where the system has no picker of its own (Linux under X11), and in
    /// place of its picker on Windows, what chooses among the screens — or the
    /// windows, `monitors` false —; none: the primary screen, the top window;
    /// on Windows, the picker. A restore token naming one that is there stands
    /// for it.
    ScreenChooser choose;
};

class ScreenCapture : public VideoSource {
public:
    /// What to pass as ScreenCaptureOptions::restore_token next time to
    /// capture the same thing without asking; empty when there is none.
    virtual const std::string& restore_token() const noexcept = 0;

    /// The process whose sound, with its children's, is that of the window's
    /// application now: what AudioCaptureOptions::node takes to hear it alone.
    /// 0 for a screen; for a window whose process is not known (every one but
    /// on Windows, for now); and where this process is one of those children —
    /// a file manager's or a terminal's window it was started from —, whose
    /// own sound would be heard too.
    virtual uint32_t sound_process() const { return 0; }
};

/// Let the user choose a screen or window and get ready to capture it. Fails
/// with Cancelled when the user declined or `stop` was requested, Unavailable
/// when this system cannot capture the screen (or there is no window to),
/// InvalidArgument for options that offer nothing to choose.
Result<std::unique_ptr<ScreenCapture>> open_screen_capture(const ScreenCaptureOptions& options,
                                                           std::stop_token stop = {});

/// Whether the system draws a border around a screen for as long as it is
/// captured, which only ScreenCaptureOptions::desktop_duplication leaves out:
/// Windows 10's yellow one. From any thread.
#ifdef _WIN32
bool screen_capture_bordered();
#else
inline bool screen_capture_bordered() { return false; }
#endif

}  // namespace ratcast

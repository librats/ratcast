// Screen capture on Windows: Windows.Graphics.Capture, what the restore token
// names if it is still there, else what the user chooses: in the application's
// own dialog if it has one, else in the system's picker.

#include "ratcast/engine/screen_capture.h"

#include "windows/desktop_duplication.h"
#include "windows/graphics_capture.h"

namespace ratcast {

Result<std::unique_ptr<ScreenCapture>> open_screen_capture(const ScreenCaptureOptions& options,
                                                           std::stop_token stop) {
    if (!options.monitors && !options.windows) return fail(Errc::InvalidArgument);
    if (stop.stop_requested()) return fail(Errc::Cancelled);
    if (options.desktop_duplication && options.monitors) {
        // The desktop app asks afresh on every share. Keep its monitor picker
        // and open DXGI only after the user has selected a valid monitor.
        if (options.restore_token.empty() && options.choose) return wgc::choose(options, stop);
        return dxgi::duplicate_monitor(options.restore_token, options);
    }
    if (!wgc::supported()) return fail(Errc::Unavailable);
    if (options.monitors) {
        if (HMONITOR monitor = wgc::find_monitor(options.restore_token))
            return wgc::capture_monitor(monitor, options);
    }
    if (options.windows) {
        if (HWND window = wgc::find_window(options.restore_token))
            return wgc::capture_window(window, options);
    }
    if (options.choose) return wgc::choose(options, std::move(stop));
    return wgc::pick(options, std::move(stop));
}

bool screen_capture_bordered() { return !wgc::borderless(); }

}  // namespace ratcast

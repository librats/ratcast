// Built without XCB: no screen or window is read from the X server, and every
// session is taken for one the portal serves.

#include "linux/x11_capture.h"

namespace ratcast::x11 {

bool session() { return false; }

Result<std::vector<ScreenChoice>> list_monitors() { return fail(Errc::Unavailable); }

Result<std::vector<ScreenChoice>> list_windows() { return fail(Errc::Unavailable); }

Result<std::unique_ptr<ScreenCapture>> open_monitor(const ScreenCaptureOptions&, std::stop_token,
                                                    Clock&) {
    return fail(Errc::Unavailable);
}

Result<std::unique_ptr<ScreenCapture>> open_window(const ScreenCaptureOptions&, std::stop_token,
                                                   Clock&) {
    return fail(Errc::Unavailable);
}

}  // namespace ratcast::x11

#pragma once

/**
 * @file x11_capture.h
 * @brief A screen read from the X server, where no portal hands one out.
 *
 * Most X11 desktops (XFCE, MATE, Cinnamon, a window manager alone) have no
 * screen cast portal, and under any of them every client may read the
 * screen: so a screen is read as Chrome and OBS read it there. Its monitors
 * are RandR's (1.5: what `xrandr --listmonitors` lists, each named by its
 * output), or the whole screen as one where RandR has none.
 *
 * A thread of its own reads the monitor's part of the screen at the frame
 * rate — still or not: X11 says nothing of what changed that holds everywhere
 * — into memory shared with the server (MIT-SHM; over a plain request where
 * the server is not on this machine), draws the pointer in (XFixes) and
 * converts the picture into the format asked for. Every second, and as a
 * read fails, it looks for its monitor again: moved or resized, it is read
 * where it is now; gone (unplugged), the capture ends with success. The
 * server gone ends it with Unavailable.
 *
 * Only a display of 32-bit pixels in BGRx order is read: every X server on
 * a little-endian machine at depth 24 or 32.
 */

#include <memory>
#include <stop_token>
#include <vector>

#include "ratcast/core/result.h"
#include "ratcast/core/time.h"
#include "ratcast/engine/screen_capture.h"

namespace ratcast::x11 {

/// Whether this is an X11 session: a display and no Wayland compositor
/// (under one, the X server is XWayland, which sees only its own windows).
bool session();

/// The monitors of the display, as the user would choose among them. Fails
/// with Unavailable when the display cannot be reached or read.
Result<std::vector<ScreenChoice>> list_monitors();

/// A capture of the monitor `options.restore_token` names if it is there,
/// else of the one `options.choose` picks (asked only when there are more
/// than one), else of the primary one; ready to start. Fails with Cancelled
/// when the user declined or `stop` was requested, Unavailable when the
/// display cannot be reached or read.
Result<std::unique_ptr<ScreenCapture>> open_monitor(const ScreenCaptureOptions& options,
                                                    std::stop_token stop = {},
                                                    Clock& clock = SteadyClock::instance());

}  // namespace ratcast::x11

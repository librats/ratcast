#pragma once

/**
 * @file x11_capture.h
 * @brief A screen or a window read from the X server, where no portal hands
 * one out.
 *
 * Most X11 desktops (XFCE, MATE, Cinnamon, a window manager alone) have no
 * screen cast portal, and under any of them every client may read the
 * screen: so a screen or a window is read as Chrome and OBS read it there.
 * The monitors are RandR's (1.5: what `xrandr --listmonitors` lists, each
 * named by its output), or the whole screen as one where RandR has none; the
 * windows those x11_windows.h lists.
 *
 * A thread of its own reads the picture at the frame rate — still or not:
 * X11 says nothing of what changed that holds everywhere — into memory shared
 * with the server (MIT-SHM; over a plain request where the server is not on
 * this machine), draws the pointer in (XFixes) and converts the picture into
 * the format asked for.
 *
 * A monitor is the screen's part it covers. Every second, and as a read
 * fails, it is looked for again: moved or resized, it is read where it is
 * now; gone (unplugged), the capture ends with success.
 *
 * A window is read from its own picture, which the server keeps apart while
 * the capture asks it to (Composite's automatic redirection of its frame, let
 * go with the capture's connection): all of it, whatever lies over it or
 * however far it is off the screen. Where the server has no Composite, it is
 * what shows of it on the screen. Its size and place are asked with each
 * picture, so it is read as it is resized; minimised, it sends nothing until
 * it is back; closed, the capture ends with success.
 *
 * The server gone ends either with Unavailable. Only pixels of 32 bits in
 * BGRx order are read: every X server on a little-endian machine at depth 24
 * or 32.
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

/// The windows of the display, the top one first, as the user would choose
/// among them. Fails with Unavailable when the display cannot be reached.
Result<std::vector<ScreenChoice>> list_windows();

/// A capture of the monitor `options.restore_token` names if it is there,
/// else of the one `options.choose` picks (asked only when there are more
/// than one), else of the primary one; ready to start. Fails with Cancelled
/// when the user declined or `stop` was requested, Unavailable when the
/// display cannot be reached or read.
Result<std::unique_ptr<ScreenCapture>> open_monitor(const ScreenCaptureOptions& options,
                                                    std::stop_token stop = {},
                                                    Clock& clock = SteadyClock::instance());

/// A capture of a window, chosen as open_monitor() chooses a monitor — a
/// token names its program, the top window of it taken —, the top one where
/// nothing chooses. Fails as open_monitor() does, and with Unavailable when
/// there is no window, or the one chosen is gone or cannot be read.
Result<std::unique_ptr<ScreenCapture>> open_window(const ScreenCaptureOptions& options,
                                                   std::stop_token stop = {},
                                                   Clock& clock = SteadyClock::instance());

}  // namespace ratcast::x11

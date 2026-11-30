#pragma once

/**
 * @file x11_windows.h
 * @brief The windows an X11 desktop shows, as a user would choose among them.
 *
 * The window manager lists them (EWMH's `_NET_CLIENT_LIST_STACKING`, else
 * `_NET_CLIENT_LIST`), the top one first; with none, the root's mapped
 * children that have a name. Left out: a panel's, the desktop's, menus,
 * tooltips, notifications (by `_NET_WM_WINDOW_TYPE`), and this process's own
 * (`_NET_WM_PID`). Each is named by its title (`_NET_WM_NAME`, else
 * `WM_NAME`) and its program by its class (`WM_CLASS`).
 *
 * A window drawn with its decorations itself (GTK's) leaves room around them
 * for a shadow, which it says in `_GTK_FRAME_EXTENTS`: what is shown is the
 * window within.
 */

#include <xcb/xcb.h>

#include <cstdint>
#include <string>
#include <vector>

#include "linux/xcb.h"

namespace ratcast::x11 {

/// Where a window's shadow ends and the window begins, on each side.
struct FrameExtents {
    uint32_t left = 0;
    uint32_t right = 0;
    uint32_t top = 0;
    uint32_t bottom = 0;
};

struct WindowInfo {
    xcb_window_t window = 0;   ///< the application's
    std::string title = {};    ///< UTF-8
    std::string program = {};  ///< WM_CLASS's class: "Firefox"
    int32_t x = 0;             ///< where what is shown is on the screen
    int32_t y = 0;
    uint32_t width = 0;  ///< what is shown, the shadow left out
    uint32_t height = 0;
};

/// The windows to choose among, the top one first.
std::vector<WindowInfo> list_windows(const xcb::Connection& connection);

/// The window of root's that holds `window`: its frame, where the window
/// manager puts it in one; `window` itself where it does not.
xcb_window_t toplevel_of(const xcb::Connection& connection, xcb_window_t window);

/// The shadow `window` draws around itself; none where it says none.
FrameExtents frame_extents(const xcb::Connection& connection, xcb_window_t window);

}  // namespace ratcast::x11

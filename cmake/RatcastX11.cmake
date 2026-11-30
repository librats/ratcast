# Screen capture under X11, where no portal hands a screen out (XFCE, MATE,
# Cinnamon, a window manager alone): a screen or a window read from the X
# server through XCB — MIT-SHM for the pictures, RandR for the monitors,
# Composite for a window's own picture, XFixes for the pointer. The libraries
# are the system's, as every X11 desktop has them.
#
# RATCAST_WITH_X11: AUTO (use it if found), ON (require it), OFF (never).
# Defines the imported target ratcast::xcb when used.

set(RATCAST_WITH_X11 AUTO CACHE STRING "Build Linux screen capture under X11 (XCB): AUTO, ON or OFF")
set_property(CACHE RATCAST_WITH_X11 PROPERTY STRINGS AUTO ON OFF)

set(RATCAST_X11_FOUND FALSE)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT RATCAST_WITH_X11 STREQUAL "OFF")
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(RATCAST_XCB QUIET IMPORTED_TARGET GLOBAL
            xcb xcb-shm xcb-randr>=1.12 xcb-xfixes xcb-composite)
    endif()
    if(RATCAST_XCB_FOUND)
        set(RATCAST_X11_FOUND TRUE)
        add_library(ratcast::xcb ALIAS PkgConfig::RATCAST_XCB)
        message(STATUS "XCB: ${RATCAST_XCB_xcb_VERSION}")
    elseif(RATCAST_WITH_X11 STREQUAL "ON")
        message(FATAL_ERROR "RATCAST_WITH_X11=ON but xcb, xcb-shm, xcb-randr, xcb-xfixes or xcb-composite was not found")
    else()
        message(WARNING "XCB not found: the engine is built without screen capture under X11")
    endif()
endif()

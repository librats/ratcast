# OpenH264 for the engine's software H.264 encoder, found through pkg-config:
# BSD-2. FFmpeg's wrapper of it (libopenh264) leaves the encoder's scene-change
# detection on — a keyframe at each large change, every 17 pictures on noise —
# never changes its bitrate in flight and never passes the pictures' times, so
# the engine opens it on its own API (engine/src/openh264/) and keeps FFmpeg's
# wrapper only for builds without it.
#
# RATCAST_WITH_OPENH264: AUTO (use it if found), ON (require it), OFF (never).
# Defines the imported target ratcast::openh264 when OpenH264 is used.

set(RATCAST_WITH_OPENH264 AUTO CACHE STRING
    "Build the engine's H.264 encoder on OpenH264's own API: AUTO, ON or OFF")
set_property(CACHE RATCAST_WITH_OPENH264 PROPERTY STRINGS AUTO ON OFF)

set(RATCAST_OPENH264_FOUND FALSE)
if(NOT RATCAST_WITH_OPENH264 STREQUAL "OFF")
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        # 2.0 is the API the encoder is written against (SEncParamExt's
        # sSliceArgument, ENCODER_OPTION_MAX_BITRATE).
        pkg_check_modules(RATCAST_LIBOPENH264 QUIET IMPORTED_TARGET GLOBAL openh264>=2.0)
    endif()
    if(RATCAST_LIBOPENH264_FOUND)
        set(RATCAST_OPENH264_FOUND TRUE)
        # Its static build names the C++ runtime it was built with (-lc++,
        # -lstdc++), which pkg-config's module turns into whatever file of that
        # name it finds first: with the NDK, the host's libc++.so among the
        # toolchain's own. The compiler links the runtime itself (on Android
        # the one ANDROID_STL asks for), so it is left out.
        get_target_property(libraries PkgConfig::RATCAST_LIBOPENH264 INTERFACE_LINK_LIBRARIES)
        if(libraries)
            list(FILTER libraries EXCLUDE REGEX "(^-l|^|/)(lib)?(c|stdc)\\+\\+(\\.[^/]*)?$")
            set_target_properties(PkgConfig::RATCAST_LIBOPENH264 PROPERTIES
                INTERFACE_LINK_LIBRARIES "${libraries}")
        endif()
        add_library(ratcast::openh264 ALIAS PkgConfig::RATCAST_LIBOPENH264)
        ratcast_pkg_config_per_config(PkgConfig::RATCAST_LIBOPENH264)
        message(STATUS "OpenH264: ${RATCAST_LIBOPENH264_VERSION}")
    elseif(RATCAST_WITH_OPENH264 STREQUAL "ON")
        message(FATAL_ERROR "RATCAST_WITH_OPENH264=ON but OpenH264 2.0+ was not found")
    else()
        message(STATUS "OpenH264 2.0+ not found: H.264 in software through FFmpeg's "
                       "libopenh264, if it has it")
    endif()
endif()

# The GPU path on Linux: a screen's DMA-BUFs imported into VA-API, turned into
# NV12 by the GPU's video processor and handed to VAAPI's encoders as they
# are. libva (and its DRM backend) for the surfaces and the video processor,
# libdrm for the formats' names, GBM and EGL for the modifiers the GPU reads,
# and FFmpeg's VAAPI frames (libavutil/hwcontext_vaapi.h) for the encoders.
# Found through pkg-config, as the system has them; FFmpeg first
# (RatcastFFmpeg).
#
# RATCAST_WITH_VAAPI: AUTO (use it if found), ON (require it), OFF (never).
# Defines the imported target ratcast::vaapi when used.

set(RATCAST_WITH_VAAPI AUTO CACHE STRING "Build the Linux GPU path (VA-API, DMA-BUF): AUTO, ON or OFF")
set_property(CACHE RATCAST_WITH_VAAPI PROPERTY STRINGS AUTO ON OFF)

set(RATCAST_VAAPI_FOUND FALSE)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT RATCAST_WITH_VAAPI STREQUAL "OFF")
    find_package(PkgConfig QUIET)
    if(PkgConfig_FOUND)
        pkg_check_modules(RATCAST_LIBVA QUIET IMPORTED_TARGET GLOBAL
            libva>=1.8 libva-drm>=1.8 libdrm gbm egl)
    endif()
    set(_ffmpeg_vaapi FALSE)
    if(RATCAST_LIBVA_FOUND AND RATCAST_FFMPEG_FOUND)
        include(CheckIncludeFileCXX)
        set(CMAKE_REQUIRED_INCLUDES ${RATCAST_FFMPEG_INCLUDE_DIRS} ${RATCAST_LIBVA_INCLUDE_DIRS})
        set(CMAKE_REQUIRED_QUIET TRUE)
        check_include_file_cxx("libavutil/hwcontext_vaapi.h" RATCAST_HAVE_HWCONTEXT_VAAPI)
        unset(CMAKE_REQUIRED_INCLUDES)
        unset(CMAKE_REQUIRED_QUIET)
        set(_ffmpeg_vaapi ${RATCAST_HAVE_HWCONTEXT_VAAPI})
    endif()
    if(RATCAST_LIBVA_FOUND AND _ffmpeg_vaapi)
        set(RATCAST_VAAPI_FOUND TRUE)
        add_library(ratcast::vaapi ALIAS PkgConfig::RATCAST_LIBVA)
        message(STATUS "VA-API: libva ${RATCAST_LIBVA_libva_VERSION}")
    elseif(RATCAST_WITH_VAAPI STREQUAL "ON")
        message(FATAL_ERROR "RATCAST_WITH_VAAPI=ON but libva, libva-drm, libdrm, gbm, egl or "
                            "FFmpeg's VAAPI frames were not found")
    else()
        message(WARNING "VA-API not found: a screen's pictures on Linux pass through memory")
    endif()
endif()

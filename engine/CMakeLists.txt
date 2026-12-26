# engine — media I/O: pictures in and out of sources, encoders and decoders.
# Knows nothing of the network: what it produces is what MediaSession sends.

include(RatcastFFmpeg)
include(RatcastOpenH264)
include(RatcastOpus)
include(RatcastPipeWire)
include(RatcastVaapi)
include(RatcastWebRtcApm)
include(RatcastX11)

add_library(ratcast_engine STATIC
    src/about/libraries.cpp
    src/audio/audio_codec.cpp
    src/audio/audio_device.cpp
    src/capture/camera_capture.cpp
    src/audio/audio_frame.cpp
    src/audio/audio_mixer.cpp
    src/audio/switchable_output.cpp
    src/pattern/pattern.cpp
    src/pattern/pattern_source.cpp
    src/pattern/tone_source.cpp
    src/pattern/virtual_output.cpp
    src/video/video_codec.cpp
    src/video/video_convert.cpp
    src/video/video_frame.cpp
)
add_library(ratcast::engine ALIAS ratcast_engine)

# Pixel loops written for the vectoriser, which GCC runs in full only at -O3:
# twice as fast as -O2 for BGRA into NV12.
if(NOT MSVC)
    set_source_files_properties(src/video/video_convert.cpp
        PROPERTIES COMPILE_OPTIONS "$<$<NOT:$<CONFIG:Debug>>:-O3>")
endif()

# Pictures in GPU memory made smaller where they are (FrameScaler): Direct3D
# 11's and VA-API's by the GPU's video processor, Android's through OpenGL ES,
# macOS's IOSurfaces by VideoToolbox's pixel transfer; elsewhere read into
# memory.
if(WIN32)
    target_sources(ratcast_engine PRIVATE src/windows/gpu_scaler.cpp)
elseif(ANDROID)
    target_sources(ratcast_engine PRIVATE src/android/gpu_scaler.cpp)
elseif(APPLE)
    target_sources(ratcast_engine PRIVATE src/macos/gpu_scaler.cpp)
    target_link_libraries(ratcast_engine PRIVATE
        "-framework CoreFoundation" "-framework CoreVideo" "-framework VideoToolbox")
elseif(RATCAST_VAAPI_FOUND)
    target_sources(ratcast_engine PRIVATE src/linux/gpu_scaler.cpp src/linux/vaapi.cpp)
    target_link_libraries(ratcast_engine PRIVATE ratcast::vaapi)
else()
    target_sources(ratcast_engine PRIVATE src/video/gpu_scaler_none.cpp)
endif()
# VA-API's pictures handed out as DMA-BUFs (ratcast/engine/dma_buf.h), in
# vaapi.cpp; no picture is anywhere else.
if(WIN32 OR ANDROID OR APPLE OR NOT RATCAST_VAAPI_FOUND)
    target_sources(ratcast_engine PRIVATE src/video/dma_buf_none.cpp)
endif()

if(RATCAST_FFMPEG_FOUND)
    target_sources(ratcast_engine PRIVATE
        src/ffmpeg/av.cpp
        src/ffmpeg/file_source.cpp
        src/ffmpeg/frame_scaler.cpp
        src/ffmpeg/hw_frames.cpp
        src/ffmpeg/media_writer.cpp
        src/ffmpeg/video_decoder.cpp
        src/ffmpeg/video_encoder.cpp
    )
    # Pictures in GPU memory into encoders: Direct3D 11's on Windows. macOS's
    # IOSurfaces go to VideoToolbox on its own API, below, not through FFmpeg.
    # VAAPI's encoders take frames of a device FFmpeg opens (hw_frames.cpp),
    # or the VA-API device's surfaces as they are where the build has it;
    # its decoders decode on the same device (hw_decoding.h), as D3D11VA's do
    # on Direct3D 11's.
    if(WIN32)
        target_sources(ratcast_engine PRIVATE src/ffmpeg/hw_frames_d3d11.cpp)
        target_link_libraries(ratcast_engine PRIVATE dxguid)  # the decoders' profiles
    elseif(RATCAST_VAAPI_FOUND)
        target_sources(ratcast_engine PRIVATE src/ffmpeg/hw_frames_vaapi.cpp)
    else()
        target_sources(ratcast_engine PRIVATE
            src/ffmpeg/hw_frames_none.cpp src/ffmpeg/hw_decoding_none.cpp)
    endif()
    # VideoToolbox's and MediaCodec's encoders, in the encoder table, on the
    # system's own API; OpenH264's on its own.
    if(ANDROID)
        target_sources(ratcast_engine PRIVATE src/android/mediacodec_encoder.cpp)
    endif()
    if(RATCAST_OPENH264_FOUND)
        target_sources(ratcast_engine PRIVATE src/openh264/openh264_encoder.cpp)
        target_compile_definitions(ratcast_engine PRIVATE RATCAST_HAS_OPENH264)
        target_link_libraries(ratcast_engine PRIVATE ratcast::openh264)
    endif()
    if(APPLE)
        target_sources(ratcast_engine PRIVATE src/macos/videotoolbox_encoder.cpp)
        target_link_libraries(ratcast_engine PRIVATE
            "-framework CoreFoundation" "-framework CoreMedia" "-framework CoreVideo"
            "-framework VideoToolbox")
    endif()
    target_link_libraries(ratcast_engine PRIVATE ratcast::ffmpeg)
else()
    target_sources(ratcast_engine PRIVATE src/ffmpeg_unavailable.cpp)
endif()

if(RATCAST_OPUS_FOUND)
    target_sources(ratcast_engine PRIVATE
        src/opus/audio_decoder.cpp
        src/opus/audio_encoder.cpp
    )
    target_link_libraries(ratcast_engine PRIVATE ratcast::opus)
else()
    target_sources(ratcast_engine PRIVATE src/opus_unavailable.cpp)
endif()

if(RATCAST_WEBRTC_APM_FOUND)
    target_sources(ratcast_engine PRIVATE src/webrtc/audio_processor.cpp)
    # Its version as the build found it: the library has no word of its own.
    set_source_files_properties(src/webrtc/audio_processor.cpp PROPERTIES
        COMPILE_DEFINITIONS "RATCAST_WEBRTC_APM_VERSION=\"${RATCAST_LIBWEBRTC_APM_VERSION}\"")
    target_link_libraries(ratcast_engine PRIVATE ratcast::webrtc_apm)
else()
    target_sources(ratcast_engine PRIVATE src/webrtc_apm_unavailable.cpp)
endif()

if(RATCAST_PIPEWIRE_FOUND)
    target_sources(ratcast_engine PRIVATE
        src/linux/audio_device.cpp
        src/linux/camera_capture.cpp
        src/linux/pipewire_applications.cpp
        src/linux/pipewire_audio.cpp
        src/linux/pipewire_capture.cpp
        src/linux/pipewire_registry.cpp
        src/linux/pipewire_stream.cpp
        src/linux/portal.cpp
        src/linux/screen_awake.cpp
        src/linux/screen_capture.cpp
    )
    target_link_libraries(ratcast_engine PRIVATE ratcast::pipewire ratcast::gio)
    # A screen's DMA-BUFs read by the GPU (VA-API), turned into NV12 there.
    if(RATCAST_VAAPI_FOUND)
        target_sources(ratcast_engine PRIVATE src/linux/vaapi_importer.cpp)
    else()
        target_sources(ratcast_engine PRIVATE src/linux/dma_buf_unavailable.cpp)
    endif()
    # A screen or a window under X11, where most desktops have no portal that
    # casts.
    if(RATCAST_X11_FOUND)
        target_sources(ratcast_engine PRIVATE
            src/linux/x11_capture.cpp
            src/linux/x11_windows.cpp
            src/linux/xcb.cpp
        )
        target_link_libraries(ratcast_engine PRIVATE ratcast::xcb)
    else()
        target_sources(ratcast_engine PRIVATE src/linux/x11_capture_unavailable.cpp)
    endif()
elseif(WIN32)
    target_sources(ratcast_engine PRIVATE
        src/windows/audio_device.cpp
        src/windows/camera_capture.cpp
        src/windows/d3d11.cpp
        src/windows/desktop_duplication.cpp
        src/windows/graphics_capture.cpp
        src/windows/nv12_converter.cpp
        src/windows/screen_awake.cpp
        src/windows/screen_capture.cpp
        src/windows/shared_pictures.cpp
        src/windows/texture_reader.cpp
        src/windows/wasapi_audio.cpp
    )
    target_link_libraries(ratcast_engine PRIVATE
        avrt d3d11 dwmapi dxgi mf mfplat mfreadwrite mfuuid mmdevapi ole32 version windowsapp)
elseif(APPLE)
    target_sources(ratcast_engine PRIVATE
        src/macos/audio_device.cpp
        src/macos/camera_capture.mm
        src/macos/core_audio.mm
        src/macos/pixel_buffer.cpp
        src/macos/screen_awake.cpp
        src/macos/screen_capture.mm
    )
    # Objective-C's objects counted by the compiler (ARC), as Apple's own code is.
    set_source_files_properties(
        src/macos/camera_capture.mm src/macos/core_audio.mm src/macos/screen_capture.mm
        PROPERTIES COMPILE_OPTIONS -fobjc-arc)
    target_link_libraries(ratcast_engine PRIVATE
        "-framework AppKit" "-framework AudioToolbox" "-framework AVFoundation"
        "-framework CoreAudio"
        "-framework CoreFoundation" "-framework CoreGraphics" "-framework CoreMedia"
        "-framework CoreVideo" "-framework Foundation" "-framework IOKit"
        "-framework ScreenCaptureKit")
elseif(ANDROID)
    target_sources(ratcast_engine PRIVATE
        src/android/aaudio.cpp
        src/android/audio_device.cpp
        src/android/call_route.cpp
        src/android/camera_capture.cpp
        src/android/camera_picture.cpp
        src/android/hardware_picture.cpp
        src/android/in_call.cpp
        src/android/java.cpp
        src/android/mediacodec.cpp
        src/android/mediacodec_decoder.cpp
        src/android/playback_capture.cpp
        src/android/projection.cpp
        src/android/screen_awake.cpp
        src/android/screen_capture.cpp
        src/android/surface_drawer.cpp
    )
    target_link_libraries(ratcast_engine PRIVATE
        aaudio android camera2ndk EGL GLESv3 mediandk nativewindow)
    # The Java the engine calls, for an application to build into its package
    # (app/CMakeLists.txt): each file's path under java/ is its class's.
    set_target_properties(ratcast_engine PROPERTIES RATCAST_ANDROID_JAVA_DIR
        "${CMAKE_CURRENT_SOURCE_DIR}/src/android/java")
    set_property(TARGET ratcast_engine PROPERTY RATCAST_ANDROID_JAVA
        ratcast/engine/CallService.java
        ratcast/engine/InCall.java
        ratcast/engine/ScreenConsent.java
        ratcast/engine/ScreenShare.java)
else()
    target_sources(ratcast_engine PRIVATE
        src/audio/audio_device_unavailable.cpp
        src/capture/camera_capture_unavailable.cpp
        src/capture/screen_capture_unavailable.cpp
        src/screen_awake_unavailable.cpp
    )
endif()

# The platform's media library, where it is not the system's own: PipeWire's
# version, said by its code above.
if(NOT RATCAST_PIPEWIRE_FOUND)
    target_sources(ratcast_engine PRIVATE src/about/platform_library_none.cpp)
endif()

# The pointer apart from the pictures: Windows' for now.
if(WIN32)
    target_sources(ratcast_engine PRIVATE src/windows/cursor_source.cpp)
else()
    target_sources(ratcast_engine PRIVATE src/capture/cursor_source_unavailable.cpp)
endif()

# Only Android's system is told of a call.
if(NOT ANDROID)
    target_sources(ratcast_engine PRIVATE src/in_call_none.cpp)
endif()

# Real-time waits: Windows' own timer, as Sleep() steps in 15.6 ms.
if(WIN32)
    target_sources(ratcast_engine PRIVATE src/windows/sleeper.cpp)
else()
    target_sources(ratcast_engine PRIVATE src/sleeper.cpp)
endif()

# Threads that keep time: macOS lets other threads' timers end late.
if(APPLE)
    target_sources(ratcast_engine PRIVATE src/macos/real_time.cpp)
else()
    target_sources(ratcast_engine PRIVATE src/real_time.cpp)
endif()

if(UNIX)
    target_sources(ratcast_engine PRIVATE src/posix/ts_io.cpp)
elseif(WIN32)
    target_sources(ratcast_engine PRIVATE src/windows/ts_io.cpp)
    target_link_libraries(ratcast_engine PRIVATE ws2_32)
else()
    target_sources(ratcast_engine PRIVATE src/ts/ts_io_unavailable.cpp)
endif()

target_include_directories(ratcast_engine
    PUBLIC  "${CMAKE_CURRENT_SOURCE_DIR}/include"
    PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src"
)
target_link_libraries(ratcast_engine PUBLIC ratcast::ratcast)
set_target_properties(ratcast_engine PROPERTIES POSITION_INDEPENDENT_CODE ON)
ratcast_target_defaults(ratcast_engine)

if(RATCAST_BUILD_TESTS)
    add_subdirectory(tests)
endif()

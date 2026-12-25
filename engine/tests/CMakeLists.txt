ratcast_add_test(engine_tests
    SOURCES
        test_audio_codec.cpp
        test_audio_mixer.cpp
        test_audio_processing.cpp
        test_file_source.cpp
        test_frame_pacer.cpp
        test_pattern.cpp
        test_audio_source.cpp
        test_switchable_output.cpp
        test_video_codec.cpp
        test_video_convert.cpp
        test_video_frame.cpp
    LIBS
        ratcast::engine
    # A GPU's encoder sessions, the sound devices, the desktop, the cameras.
    EXCLUSIVE "Encoders/*:Codecs/GpuDecodingTest.*:MediaWriterTest.PicturesAndSoundIntoMatroska:CursorSource*:DesktopDuplication*:Wasapi*:AudioDevices.*:PipeWireAudioTest.*:PipeWireApplicationsTest.*:GraphicsCapture*:CameraTest.*:CoreAudio*:MacScreenCapture*:MacCamera*:AAudio*:AndroidCamera*:GpuScalerTest.AnEncoderDrawsAPictureMadeSmaller:MacGpuScalerTest.VideoToolboxTakesAPictureMadeSmallerAsItIs"
)
# Private headers, for the parts tested on their own, and the tests' own.
target_include_directories(engine_tests PRIVATE
    "${PROJECT_SOURCE_DIR}/engine/src"
    "${CMAKE_CURRENT_SOURCE_DIR}"
)

# Recordings read back by FFmpeg itself.
if(RATCAST_FFMPEG_FOUND)
    target_sources(engine_tests PRIVATE test_media_writer.cpp)
    target_link_libraries(engine_tests PRIVATE ratcast::ffmpeg)
endif()

# Decoding on the GPU: VAAPI's and D3D11VA's.
if(RATCAST_FFMPEG_FOUND AND (WIN32 OR RATCAST_VAAPI_FOUND))
    target_sources(engine_tests PRIVATE test_gpu_decoding.cpp)
endif()

# For RATCAST_OPUS_HAS_LBRR: whether the decoder can tell recovery from concealment.
if(RATCAST_OPUS_FOUND)
    target_link_libraries(engine_tests PRIVATE ratcast::opus)
endif()

# Pictures in VA-API's memory: a screen's DMA-BUFs, made through GBM as a
# compositor makes them, into NV12 and into encoders.
if(RATCAST_VAAPI_FOUND)
    target_sources(engine_tests PRIVATE
        linux/gbm_buffer.cpp
        linux/test_vaapi.cpp
        linux/test_vaapi_encoding.cpp
    )
    target_link_libraries(engine_tests PRIVATE ratcast::vaapi)
    # The stand-in screen shares DMA-BUFs too.
    target_compile_definitions(engine_tests PRIVATE RATCAST_TESTS_WITH_GBM)
endif()

# TS feeds are read and written on POSIX and Windows; elsewhere they are Unavailable.
if(UNIX OR WIN32)
    target_sources(engine_tests PRIVATE test_ts_io.cpp)
endif()
if(WIN32)
    target_link_libraries(engine_tests PRIVATE ws2_32)
endif()

if(RATCAST_PIPEWIRE_FOUND)
    target_sources(engine_tests PRIVATE
        linux/fake_portal.cpp
        linux/test_audio_devices.cpp
        linux/test_audio_node.cpp
        linux/test_camera_capture.cpp
        linux/test_pipewire_audio.cpp
        linux/test_pipewire_capture.cpp
        linux/test_portal.cpp
        linux/test_video_node.cpp
    )
    target_link_libraries(engine_tests PRIVATE ratcast::pipewire ratcast::gio)
    if(RATCAST_X11_FOUND)
        target_sources(engine_tests PRIVATE linux/test_x11_capture.cpp)
        target_link_libraries(engine_tests PRIVATE ratcast::xcb)
    endif()
elseif(WIN32)
    target_sources(engine_tests PRIVATE
        windows/test_camera_capture.cpp
        windows/test_cursor_source.cpp
        windows/test_d3d11.cpp
        windows/test_desktop_duplication.cpp
        windows/test_graphics_capture.cpp
        windows/test_wasapi_audio.cpp
    )
    if(RATCAST_FFMPEG_FOUND)
        target_sources(engine_tests PRIVATE windows/test_gpu_encoding.cpp)
    endif()
    target_link_libraries(engine_tests PRIVATE d3d11 dwmapi mfplat mfuuid)
elseif(APPLE)
    target_sources(engine_tests PRIVATE
        macos/test_camera_capture.cpp
        macos/test_core_audio.cpp
        macos/test_gpu_pictures.cpp
        macos/test_gpu_scaler.cpp
        macos/test_screen_capture.cpp
    )
    target_link_libraries(engine_tests PRIVATE "-framework CoreFoundation" "-framework CoreVideo")
elseif(ANDROID)
    target_sources(engine_tests PRIVATE android/test_aaudio.cpp android/test_camera_capture.cpp
        android/test_gpu_encoding.cpp android/test_gpu_scaler.cpp android/test_screen_capture.cpp)
endif()

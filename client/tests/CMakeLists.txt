ratcast_add_test(client_tests
    SOURCES
        test_over_librats.cpp
        test_audio_pipeline.cpp
        test_call.cpp
        test_call_monitor.cpp
        test_camera_choice.cpp
        test_chat_files.cpp
        test_data_pipeline.cpp
        test_group.cpp
        test_identity.cpp
        test_known_servers.cpp
        test_people.cpp
        test_log_file.cpp
        test_playback_meter.cpp
        test_playout_clock.cpp
        test_playout_schedule.cpp
        test_preview.cpp
        test_quality_log.cpp
        test_rats_url.cpp
        test_simulcast.cpp
        test_simulcast_pipeline.cpp
        test_size_adapter.cpp
        test_system_info.cpp
        test_ts_probe.cpp
        test_video_pipeline.cpp
        test_voice.cpp
        test_voice_meter.cpp
    LIBS
        ratcast::client
    # A GPU's encoder sessions.
    EXCLUSIVE "RecorderTest.Pictures*:RecorderTest.WhatComes*"
)
# The engine's Sleeper: waits that end on time, which Windows' own do not.
target_include_directories(client_tests PRIVATE "${PROJECT_SOURCE_DIR}/engine/src")

# Recordings read back by FFmpeg itself, their sound decoded by Opus.
if(TARGET ratcast::ffmpeg AND TARGET ratcast::opus)
    target_sources(client_tests PRIVATE test_recorder.cpp)
    target_link_libraries(client_tests PRIVATE ratcast::ffmpeg)
endif()

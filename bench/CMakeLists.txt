# Benchmarks, on librats' harness (external/librats/bench/framework): a header-only
# timing loop plus global allocation counters. Build with -DRATCAST_BUILD_BENCH=ON
# and run from a Release build:
#
#   cmake --preset release -DRATCAST_BUILD_BENCH=ON
#   cmake --build --preset release && ./build/release/bin/bench_core

set(RATCAST_BENCH_FRAMEWORK "${RATCAST_LIBRATS_DIR}/bench")

function(ratcast_add_bench name)
    cmake_parse_arguments(ARG "" "" "SOURCES;LIBS" ${ARGN})
    add_executable(${name}
        ${ARG_SOURCES}
        "${RATCAST_BENCH_FRAMEWORK}/framework/alloc_track.cpp"
    )
    target_include_directories(${name} PRIVATE "${RATCAST_BENCH_FRAMEWORK}")
    target_link_libraries(${name} PRIVATE ${ARG_LIBS})
    ratcast_target_defaults(${name})
endfunction()

# Media bytes and frame headers: libratcast's per-frame hot path.
ratcast_add_bench(bench_core
    SOURCES bench_core.cpp
    LIBS    ratcast::ratcast
)
target_include_directories(bench_core PRIVATE "${PROJECT_SOURCE_DIR}/libratcast/src")

# MediaSession's own per-frame costs, over a network that does nothing.
ratcast_add_bench(bench_session
    SOURCES bench_session.cpp
    LIBS    ratcast::ratcast
)
target_include_directories(bench_session PRIVATE "${PROJECT_SOURCE_DIR}/libratcast/src")

# Engine codecs: milliseconds per picture at 720p and 1080p, per encoder; and
# encoding alone at a screen's sizes, paced as a share is (the engine's Sleeper)
# and, on Windows, from Direct3D 11's memory (its d3d11.h).
ratcast_add_bench(bench_codec
    SOURCES bench_codec.cpp
    LIBS    ratcast::engine
)
target_include_directories(bench_codec PRIVATE "${PROJECT_SOURCE_DIR}/engine/src")

# Android's share paths on the device: the screen made smaller on the GPU (and
# on the CPU where it cannot), MediaCodec from the GPU's memory and from memory,
# decoding by size, a share in two layers at once (its engine's android/ headers).
if(ANDROID)
    ratcast_add_bench(bench_android
        SOURCES bench_android.cpp
        LIBS    ratcast::engine
    )
    target_include_directories(bench_android PRIVATE "${PROJECT_SOURCE_DIR}/engine/src")
endif()

# Capture's pixel conversion (BGRA into NV12 / I420) per screen size, with
# libswscale alongside for scale when FFmpeg is there.
ratcast_add_bench(bench_convert
    SOURCES bench_convert.cpp
    LIBS    ratcast::engine
)
if(TARGET ratcast::ffmpeg)
    target_link_libraries(bench_convert PRIVATE ratcast::ffmpeg)
    target_compile_definitions(bench_convert PRIVATE RATCAST_BENCH_SWSCALE)
endif()

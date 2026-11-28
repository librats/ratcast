#pragma once

/**
 * @file libraries.h
 * @brief What this build of the engine stands on, as it runs: for a log.
 */

#include <string>
#include <vector>

namespace ratcast {

/// Each library the engine was built with and its version where it says —
/// "FFmpeg 7.1.1 (libavcodec 61.19.100)", "libopus 1.6.1", "WebRTC
/// AudioProcessing 1.3", "PipeWire 1.4.7" — and "no FFmpeg" and the like for
/// those it was built without. The system's own APIs (Windows', macOS',
/// Android's) are the system's version, and not here.
std::vector<std::string> engine_libraries();

}  // namespace ratcast

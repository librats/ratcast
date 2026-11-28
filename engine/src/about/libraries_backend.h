#pragma once

/**
 * @file libraries_backend.h
 * @brief What each library's code says of it, behind libraries.h: each in
 * the library's own folder, and the build without it saying so.
 */

#include <string>

namespace ratcast::backend {

/// "FFmpeg 7.1.1 (libavcodec 61.19.100)", or "no FFmpeg".
std::string codec_library();
/// "libopus 1.6.1", or "no libopus".
std::string audio_codec_library();
/// "WebRTC AudioProcessing 1.3", or "no WebRTC AudioProcessing".
std::string audio_processing_library();
/// The platform's media library where it is one apart from the system —
/// "PipeWire 1.4.7" — or nothing.
std::string platform_library();

}  // namespace ratcast::backend

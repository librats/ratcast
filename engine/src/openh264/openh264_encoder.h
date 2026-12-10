#pragma once

/**
 * @file openh264_encoder.h
 * @brief H.264 in software through OpenH264's own API.
 *
 * FFmpeg's wrapper of OpenH264 leaves the encoder's scene-change detection
 * on, which makes a keyframe of a large change (every 17 pictures on noise,
 * at each cut of a film), takes a new bitrate only by being opened anew
 * (a keyframe more), and hands the encoder no times. Here the encoder is set
 * up for live use: keyframes only when asked (`ForceIntraFrame`), none of its
 * own, the bitrate changed in flight, no frame skipped, one picture in and
 * its frame out of the same call. Like VideoToolbox's, it spends its bitrate
 * / frame rate on each picture whatever the times say, so it is told as much
 * more as pictures come further apart (video/picture_spacing.h). Constrained
 * Baseline, which every H.264 decoder takes; frames in Annex B with a
 * keyframe's parameter sets ahead of it. The encoder table
 * (ffmpeg/video_encoder.cpp) opens it under FFmpeg's name, libopenh264.
 */

#include <memory>

#include "ratcast/core/result.h"
#include "ratcast/engine/video_codec.h"

namespace ratcast::openh264 {

/// An H.264 encoder for `config`. Fails with Unavailable for another codec,
/// or a config the library refuses.
Result<std::unique_ptr<VideoEncoder>> open_openh264_encoder(const VideoEncoderConfig& config);

}  // namespace ratcast::openh264

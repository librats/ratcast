#pragma once

/**
 * @file hw_decoding.h
 * @brief Decoding on the GPU through FFmpeg's hardware accelerators.
 *
 * FFmpeg's own decoders parse the stream and hand each picture's decoding to
 * the GPU, on a device given them (VAAPI's: the engine's VA-API device,
 * hw_frames_vaapi.cpp, so that its pictures are the capture's and the
 * encoders' kind). Their pictures come out as hardware frames, which stay in
 * GPU memory as VideoFrames of that device or are read into memory. Where the
 * build has no such device (hw_decoding_none.cpp), every decoder is the CPU's.
 */

#include <cstdint>
#include <optional>

#include "ffmpeg/hw_frames.h"
#include "ratcast/core/result.h"
#include "ratcast/core/time.h"
#include "ratcast/engine/video_frame.h"
#include "ratcast/stream/stream_description.h"

namespace ratcast::av {

/// Whether the GPU here decodes `codec`'s streams as senders code them
/// (8-bit 4:2:0: H.264 Constrained Baseline to High, HEVC Main, AV1 Main).
/// Found once.
bool decodes_on_gpu(Codec codec);

/// The device a decoder of `codec` decodes on, for its hw_device_ctx;
/// Unavailable where the GPU does not decode it.
Result<BufferRefPtr> hw_decoding_device(Codec codec);

/// The top-left `width` x `height` of the picture in hardware frame `frame`,
/// a decoder's, decoded by the time this returns: kept where it is if `gpu`
/// (a GpuPicture holding the frame), read into memory otherwise. The
/// reference moves out of `frame`. Nullopt for a picture that cannot be had
/// either way.
std::optional<VideoFrame> take_hw_picture(AVFrame& frame, uint32_t width, uint32_t height,
                                          Timestamp capture_time, bool gpu);

}  // namespace ratcast::av

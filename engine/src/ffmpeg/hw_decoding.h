#pragma once

/**
 * @file hw_decoding.h
 * @brief Decoding on the GPU through FFmpeg's hardware accelerators.
 *
 * FFmpeg's own decoders parse the stream and hand each picture's decoding to
 * the GPU, on a device of the engine's given them, so that its pictures are
 * the capture's and the encoders' kind: D3D11VA's on Direct3D 11's
 * (hw_frames_d3d11.cpp), VAAPI's on VA-API's (hw_frames_vaapi.cpp). Their
 * pictures come out as hardware frames, which stay in GPU memory as
 * VideoFrames of that device or are read into memory. Where the build has no
 * such device (hw_decoding_none.cpp), every decoder is the CPU's.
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

/// What decodes a codec on the GPU.
struct HwDecoding {
    const AVCodec* decoder = nullptr;  ///< FFmpeg's own, which the GPU decodes for
    BufferRefPtr device;               ///< for its hw_device_ctx
    /// Whether the pictures it keeps in GPU memory are the decoder's own
    /// surfaces, of which it has only so many, rather than copies of them.
    bool hands_out_surfaces = false;
};

/// What decodes `codec`; Unavailable where the GPU does not.
Result<HwDecoding> hw_decoding(Codec codec);

/// Whether the GPU went from under `device`, a decoder's (its driver
/// replaced or reset): it decodes nothing more, though another may.
bool is_lost(const AVBufferRef& device) noexcept;

/// The top-left `width` x `height` of the picture in hardware frame `frame`,
/// a decoder's, decoded by the time this returns: kept in GPU memory if `gpu`
/// (and the GPU can), read into memory otherwise. The reference moves out of
/// `frame`. Nullopt for a picture that cannot be had either way.
std::optional<VideoFrame> take_hw_picture(AVFrame& frame, uint32_t width, uint32_t height,
                                          Timestamp capture_time, bool gpu);

}  // namespace ratcast::av

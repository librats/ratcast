#pragma once

/**
 * @file nv12_converter.h
 * @brief BGRA or NV12 textures into NV12 pictures, on the GPU.
 *
 * The device's video processor (ID3D11VideoProcessor: fixed-function hardware
 * every GPU with a video engine has) turns what Windows.Graphics.Capture
 * gives into what hardware encoders take, in the colour space asked for and
 * made smaller when asked, without the picture leaving the GPU; and makes an
 * NV12 picture smaller as it is, in its own colour space (gpu_scaler.h: a
 * share's smaller layers). Each picture is drawn into a
 * texture of a small pool, given back when the last frame that carries it goes; with every one of
 * them still held, there is no picture — the source drops it, as capture APIs do whose buffers are
 * not returned.
 */

#include <cstdint>
#include <memory>

#include "ratcast/core/result.h"
#include "ratcast/core/time.h"
#include "ratcast/engine/video_frame.h"
#include "windows/d3d11.h"

namespace ratcast::d3d11 {

/// Whether `picture`, NV12 in memory, was drawn at all: chroma of nothing but
/// zeros is no colour RGB has — black's is 128 — but memory never written,
/// which shows as dark green.
bool is_drawn(const VideoFrame& picture) noexcept;

class Nv12Converter {
public:
    /// Pictures alive at once, at most: one with the source, one waiting to
    /// be encoded, one being encoded and the one kept for a keyframe, and a
    /// spare or two.
    static constexpr size_t kPictures = 6;

    /// A converter on `device` of textures in `input` — BGRA, or NV12 in
    /// `color_space` already — into NV12 in `color_space`. Fails with
    /// InvalidArgument for another input, and Unavailable where the device
    /// has no video processor that reads it and writes NV12 (WARP).
    static Result<std::unique_ptr<Nv12Converter>> create(std::shared_ptr<Device> device,
                                                         ColorSpace color_space,
                                                         PixelFormat input = PixelFormat::BGRA);
    ~Nv12Converter();

    /// The top-left `width` x `height` of slice `slice` of `in`, a texture of
    /// the input format, as an NV12 picture of `out_width` x `out_height` —
    /// all even; made smaller where they are less — captured at `captured`;
    /// an empty frame when every picture of the pool is still held. The first
    /// is read back: some drivers (a virtual machine's) say it is drawn and
    /// draw nothing, which fails with Unsupported.
    Result<VideoFrame> convert(ID3D11Texture2D& in, uint32_t width, uint32_t height,
                               uint32_t out_width, uint32_t out_height, Timestamp captured,
                               uint32_t slice = 0);

private:
    struct State;
    explicit Nv12Converter(std::unique_ptr<State> state) noexcept;

    std::unique_ptr<State> state_;
};

}  // namespace ratcast::d3d11

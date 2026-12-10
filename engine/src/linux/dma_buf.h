#pragma once

/**
 * @file dma_buf.h
 * @brief A screen's pictures as the compositor shares them: DMA-BUFs, read
 *        where they are by the GPU.
 *
 * What pipewire::Capture asks of a GPU without knowing which API reads it:
 * the DRM modifiers it reads pictures of a format in — the layouts in GPU
 * memory a compositor may draw the screen in — and each picture turned into
 * NV12 in GPU memory, made smaller if asked, without leaving the GPU. VA-API
 * is what does it (vaapi_importer.cpp: the buffers imported as surfaces, the
 * video processor drawing them into NV12), where the build has it; elsewhere
 * open_importer() says Unavailable and pictures come in shared memory.
 */

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

#include "ratcast/core/result.h"
#include "ratcast/core/time.h"
#include "ratcast/engine/video_frame.h"

namespace ratcast::dmabuf {

/// DRM's names for formats (drm_fourcc.h): four characters, little-endian.
constexpr uint32_t fourcc(char a, char b, char c, char d) noexcept {
    return uint32_t(uint8_t(a)) | uint32_t(uint8_t(b)) << 8 | uint32_t(uint8_t(c)) << 16 |
           uint32_t(uint8_t(d)) << 24;
}
/// Blue, green, red and a byte unused, in that order in memory: PipeWire's
/// BGRx. A screen's.
constexpr uint32_t kXrgb8888 = fourcc('X', 'R', '2', '4');
/// The same with alpha: PipeWire's BGRA.
constexpr uint32_t kArgb8888 = fourcc('A', 'R', '2', '4');

/// DRM's "no modifier said": a layout the driver knows by other means.
constexpr uint64_t kModifierInvalid = 0x00ffffffffffffffULL;

/// A picture in DMA-BUFs: a plane each, or one buffer's planes at offsets
/// (a compressed layout's metadata among them). The fds stay the sender's.
struct Picture {
    struct Plane {
        int fd = -1;
        uint32_t offset = 0;
        uint32_t stride = 0;
    };

    uint32_t fourcc = kXrgb8888;
    uint64_t modifier = 0;
    uint32_t width = 0;  ///< the whole buffer's
    uint32_t height = 0;
    std::array<Plane, 4> planes{};
    uint32_t plane_count = 0;
};

/// A part of a picture.
struct Region {
    uint32_t x = 0;
    uint32_t y = 0;
    uint32_t width = 0;
    uint32_t height = 0;
};

class Importer {
public:
    virtual ~Importer() = default;

    /// The modifiers of `fourcc` pictures it reads; none for a format it
    /// does not read.
    virtual std::vector<uint64_t> modifiers(uint32_t fourcc) const = 0;

    /// `region` of `picture` as an NV12 picture in GPU memory of `width` x
    /// `height` (even: made smaller where it is less) in `color_space`,
    /// captured at `time`; the GPU done with `picture` when this returns. An
    /// empty frame while every picture made is still held. `buffer` names
    /// the buffer the picture is in for as long as it is the same, so that
    /// what is made of it is made once — until forget(). Fails where the GPU
    /// will not read it (Unsupported: a layout it does not take after all)
    /// or fails at it.
    virtual Result<VideoFrame> import(const void* buffer, const Picture& picture, Region region,
                                      uint32_t width, uint32_t height, ColorSpace color_space,
                                      Timestamp time) = 0;

    /// The buffer `buffer` names is gone: what was made of it goes too.
    virtual void forget(const void* buffer) = 0;
};

/// VA-API's on the process's VA device (vaapi.h): Unavailable where there is
/// none that converts pictures, or the build has no VA-API.
Result<std::shared_ptr<Importer>> open_importer();

}  // namespace ratcast::dmabuf

#pragma once

/**
 * @file dma_buf.h
 * @brief A picture in Linux's GPU memory as the DMA-BUFs it lies in, for a
 * view that draws it where it is.
 *
 * A VA-API picture (a decoder's, VideoDecoderConfig::gpu; the screen's) is
 * NV12 in two planes, each a buffer a graphics API imports as a texture of
 * its own — EGL's EGL_EXT_image_dma_buf_import: luma as DRM's R8, the
 * interleaved chroma as GR88 (U in red, V in green) — read by the same
 * shader as a picture's planes from memory.
 */

#include <array>
#include <cstdint>
#include <memory>

#include "ratcast/core/result.h"
#include "ratcast/engine/video_frame.h"

namespace ratcast {

struct DmaBufPlane {
    int fd = -1;            ///< the picture's: open as long as DmaBufPicture::keep is held
    uint32_t fourcc = 0;    ///< DRM's format: R8 or GR88
    uint64_t modifier = 0;  ///< DRM's layout; DRM_FORMAT_MOD_INVALID if the driver says none
    uint32_t offset = 0;    ///< bytes into the buffer
    uint32_t pitch = 0;     ///< bytes a row
    uint32_t width = 0;     ///< of the plane in its buffer: the picture's or more
    uint32_t height = 0;
};

struct DmaBufPicture {
    std::array<DmaBufPlane, 2> planes;  ///< luma, chroma
    /// Holds the descriptors open and the picture alive: the GPU may read the
    /// planes for as long as it is held.
    std::shared_ptr<const void> keep;
};

/// The planes of `picture`, an NV12 picture in VA-API's memory, done drawing:
/// the GPU may read them at once. Unsupported for any other picture, or one
/// the driver will not hand out so; Unavailable in a build without VA-API.
Result<DmaBufPicture> export_dma_buf(const VideoFrame& picture);

}  // namespace ratcast

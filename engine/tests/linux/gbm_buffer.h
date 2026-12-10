#pragma once

/**
 * @file gbm_buffer.h
 * @brief DMA-BUFs as a compositor makes them, for tests: BGRx pictures in
 *        GPU memory, in a layout of the GPU's (a modifier), drawn from
 *        memory.
 */

#include <cstdint>
#include <memory>
#include <span>

#include "linux/dma_buf.h"
#include "ratcast/engine/video_frame.h"

struct gbm_device;
struct gbm_bo;

namespace ratcast::test {

class GbmBuffer;

/// GBM on the first render node; nullptr where there is none.
class GbmDevice {
public:
    static std::unique_ptr<GbmDevice> open();
    ~GbmDevice();
    GbmDevice(const GbmDevice&) = delete;
    GbmDevice& operator=(const GbmDevice&) = delete;

    /// A `width` x `height` picture of `fourcc` (dma_buf.h's) in one of
    /// `modifiers`, GBM's choice — LINEAR alone for none; nullptr where it
    /// will allocate none of them.
    std::unique_ptr<GbmBuffer> allocate(uint32_t width, uint32_t height, uint32_t fourcc,
                                        std::span<const uint64_t> modifiers);

private:
    GbmDevice() = default;
    int fd_ = -1;
    gbm_device* device_ = nullptr;
};

class GbmBuffer {
public:
    ~GbmBuffer();
    GbmBuffer(const GbmBuffer&) = delete;
    GbmBuffer& operator=(const GbmBuffer&) = delete;

    /// The buffer as the screen's sender shares it; its fds are this one's.
    const dmabuf::Picture& picture() const noexcept { return picture_; }

    /// Draw `bgra`, of the buffer's size, into it.
    bool write(const VideoFrame& bgra);

private:
    friend class GbmDevice;
    GbmBuffer() = default;
    gbm_bo* bo_ = nullptr;
    dmabuf::Picture picture_;
};

}  // namespace ratcast::test

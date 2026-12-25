#pragma once

/**
 * @file shared_pictures.h
 * @brief A decoder's pictures copied, on the GPU, into textures other devices
 * of the same GPU open.
 *
 * What a decoder decodes into is an array of textures that only its device
 * reads and that it needs back, larger than the pictures as its codec codes
 * them. Each picture is copied out of it into a texture of its own size,
 * shared (ratcast/engine/shared_texture.h), from a pool that grows with how
 * many are held — a player may hold a good part of a second — and gives up
 * what it no longer needs.
 */

#include <cstdint>
#include <memory>

#include "ratcast/core/result.h"
#include "ratcast/core/time.h"
#include "ratcast/engine/video_frame.h"
#include "windows/d3d11.h"

namespace ratcast::d3d11 {

class SharedPictures {
public:
    explicit SharedPictures(std::shared_ptr<Device> device);
    ~SharedPictures();
    SharedPictures(const SharedPictures&) = delete;
    SharedPictures& operator=(const SharedPictures&) = delete;

    /// Whether the device's GPU shares NV12 textures between devices at all.
    bool available() const noexcept { return available_; }

    /// The top-left `width` x `height` of slice `index` of `from`, an NV12
    /// texture of the device's, as a picture of its own, drawn by the time
    /// this returns: whoever opens its texture waits for nothing. Not
    /// thread-safe; the pictures go from any thread.
    Result<VideoFrame> copy(ID3D11Texture2D& from, uint32_t index, uint32_t width, uint32_t height,
                            Timestamp captured, ColorSpace color_space);

private:
    struct Pool;

    std::shared_ptr<Device> device_;
    bool available_ = false;
    std::shared_ptr<Pool> pool_;
};

}  // namespace ratcast::d3d11

#pragma once

/**
 * @file shared_texture.h
 * @brief A picture in Direct3D 11's memory as a texture another device opens,
 * for a view that draws it where it is. Windows only.
 *
 * A decoder's pictures (VideoDecoderConfig::gpu) belong to the engine's
 * device; what a window is drawn with is a device of its own. Each picture
 * lies in an NV12 texture both can use: the other device opens it by its
 * handle (ID3D11Device::OpenSharedResource, on the same GPU) and reads its
 * planes through views of R8 (luma) and R8G8 (chroma, U in red, V in green),
 * by the same shader as a picture's planes from memory.
 */

#include <cstdint>
#include <optional>

#include "ratcast/engine/video_frame.h"

namespace ratcast {

struct SharedTexture {
    /// The HANDLE to open; the picture's, never closed, good while it lives.
    void* handle = nullptr;
    uint32_t width = 0;  ///< of the texture: the picture's or more
    uint32_t height = 0;
};

/// The texture `picture` lies in, done drawing: it may be read at once, for as
/// long as a copy of `picture` is held. Nullopt for a picture in memory, or in
/// a texture that is not shared (the screen's).
std::optional<SharedTexture> shared_texture_of(const VideoFrame& picture) noexcept;

}  // namespace ratcast

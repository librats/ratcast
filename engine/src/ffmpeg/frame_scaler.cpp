// FrameScaler through libswscale: one 4:2:0 picture into another of a
// different size, its format and values as they are (no colour conversion:
// the same matrix and range on both sides). One in GPU memory is made smaller
// where it is if the GPU can (GpuScaler), else read into memory first — an
// RGBA one made NV12 on the way. Where the GPU fails at it, the picture goes
// the CPU's way all the same, and after a few failures in a row every one
// does: a layer is never sent at the size it was to be made smaller from.

#include <memory>
#include <utility>

extern "C" {
#include <libswscale/swscale.h>
}

#include "ffmpeg/av.h"
#include "librats/util/logger.h"
#include "ratcast/engine/video_convert.h"
#include "video/gpu_scaler.h"

namespace ratcast {
namespace {

/// The GPU's failures in a row after which it is asked no more.
constexpr int kGpuFailuresAtMost = 3;

}  // namespace

struct FrameScaler::State {
    struct ContextDeleter {
        void operator()(SwsContext* context) const noexcept { sws_freeContext(context); }
    };
    std::unique_ptr<SwsContext, ContextDeleter> context;
    GpuScaler gpu;
    int gpu_failures = 0;   ///< in a row
    bool gpu_off = false;   ///< failed too often: the CPU's way only
    bool gpu_told = false;  ///< a failure logged: the first only
};

FrameScaler::FrameScaler() : state_(std::make_unique<State>()) {}

FrameScaler::~FrameScaler() = default;

Result<VideoFrame> FrameScaler::scale(const VideoFrame& picture, uint32_t width, uint32_t height) {
    if (picture.empty() || width == 0 || height == 0 || width % 2 != 0 || height % 2 != 0)
        return fail(Errc::InvalidArgument);
    // RGBA only in GPU memory (Android's screen), which becomes YUV in its
    // colour space.
    const bool rgba = picture.gpu() && picture.format() == PixelFormat::RGBA;
    if (picture.format() != PixelFormat::NV12 && picture.format() != PixelFormat::I420 && !rgba)
        return fail(Errc::Unsupported);
    if (picture.gpu() && !state_->gpu_off) {
        Result<VideoFrame> scaled = state_->gpu.scale(picture, width, height);
        if (scaled) {
            state_->gpu_failures = 0;
            return scaled;
        }
        // Unsupported: not the GPU's to do, the CPU's way as it should be.
        // Anything else failed: the CPU's way this time, and for good after
        // a few in a row.
        if (scaled.error() != Errc::Unsupported) {
            if (++state_->gpu_failures >= kGpuFailuresAtMost) {
                state_->gpu_off = true;
                LOG_WARN("engine", "pictures made smaller on the CPU from now on: the GPU failed "
                                       << kGpuFailuresAtMost << " times in a row ("
                                       << to_string(scaled.error()) << ")");
            } else if (!std::exchange(state_->gpu_told, true)) {
                LOG_WARN("engine", "a picture made smaller on the CPU: the GPU failed ("
                                       << to_string(scaled.error()) << ")");
            }
        }
    }
    // Read out of the GPU's memory, then an RGBA one made NV12.
    Result<VideoFrame> in_memory = download_frame(picture, BufferPool::shared());
    if (in_memory && rgba)
        in_memory = convert_frame(*in_memory, PixelFormat::NV12, picture.color_space());
    if (!in_memory) return fail(in_memory.error());
    const VideoFrame& source = *in_memory;

    const AVPixelFormat format = av::pixel_format(source.format());
    // Area-weighted: each sample made of all those it covers, as a picture
    // made two or three times smaller wants.
    state_->context.reset(sws_getCachedContext(
        state_->context.release(), int(source.width()), int(source.height()), format, int(width),
        int(height), format, SWS_AREA, nullptr, nullptr, nullptr));
    if (!state_->context) return fail(Errc::Unsupported);
    const ColorSpace colors = source.color_space();
    const int* table =
        sws_getCoefficients(colors.matrix == ColorMatrix::BT601 ? SWS_CS_ITU601 : SWS_CS_ITU709);
    const int full = colors.range == ColorRange::Full ? 1 : 0;
    sws_setColorspaceDetails(state_->context.get(), table, full, table, full, 0, 1 << 16, 1 << 16);

    const uint8_t* from[VideoFrame::kMaxPlanes] = {};
    int from_strides[VideoFrame::kMaxPlanes] = {};
    for (size_t i = 0; i < source.plane_count(); ++i) {
        from[i] = source.plane(i).data;
        from_strides[i] = int(source.plane(i).stride);
    }
    MutableVideoFrame out =
        MutableVideoFrame::allocate(source.format(), width, height, BufferPool::shared());
    uint8_t* to[VideoFrame::kMaxPlanes] = {};
    int to_strides[VideoFrame::kMaxPlanes] = {};
    for (size_t i = 0; i < source.plane_count(); ++i) {
        to[i] = out.plane(i).data;
        to_strides[i] = int(out.plane(i).stride);
    }
    sws_scale(state_->context.get(), from, from_strides, 0, int(source.height()), to, to_strides);
    return std::move(out).freeze(source.capture_time(), colors);
}

}  // namespace ratcast

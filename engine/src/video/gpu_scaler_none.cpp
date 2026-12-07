// GpuScaler where no GPU makes pictures smaller where they are: every picture
// is read into memory by whoever asks.

#include "video/gpu_scaler.h"

namespace ratcast {

struct GpuScaler::State {};

GpuScaler::GpuScaler() = default;

GpuScaler::~GpuScaler() = default;

Result<VideoFrame> GpuScaler::scale(const VideoFrame&, uint32_t, uint32_t) {
    return fail(Errc::Unsupported);
}

}  // namespace ratcast

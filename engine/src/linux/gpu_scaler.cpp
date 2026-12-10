// GpuScaler on VA-API: an NV12 picture of a device's made smaller by that
// device's video processor, into a pool of its own (vaapi::Converter).

#include "video/gpu_scaler.h"

#include <utility>

#include "linux/vaapi.h"

namespace ratcast {

struct GpuScaler::State {
    /// The device the converter is for; another picture's makes another. A
    /// device with no video processor is not asked again.
    std::shared_ptr<vaapi::Device> device;
    std::unique_ptr<vaapi::Converter> converter;
    std::shared_ptr<const vaapi::Device> unavailable;
};

GpuScaler::GpuScaler() : state_(std::make_unique<State>()) {}

GpuScaler::~GpuScaler() = default;

Result<VideoFrame> GpuScaler::scale(const VideoFrame& picture, uint32_t width, uint32_t height) {
    const vaapi::Picture* gpu = vaapi::picture_of(picture);
    if (!gpu || picture.format() != PixelFormat::NV12) return fail(Errc::Unsupported);
    if (width == 0 || height == 0 || width % 2 != 0 || height % 2 != 0)
        return fail(Errc::InvalidArgument);
    State& state = *state_;
    auto device = std::static_pointer_cast<vaapi::Device>(gpu->device());
    if (state.unavailable == device) return fail(Errc::Unsupported);
    if (!state.converter || state.device != device) {
        state.converter.reset();
        state.device.reset();
        Result<std::unique_ptr<vaapi::Converter>> converter = vaapi::Converter::create(device);
        if (!converter) {
            state.unavailable = std::move(device);
            return fail(Errc::Unsupported);
        }
        state.converter = std::move(*converter);
        state.device = std::move(device);
    }
    return state.converter->convert(gpu->surface(), false,
                                    {0, 0, picture.width(), picture.height()}, width, height,
                                    picture.color_space(), picture.capture_time());
}

}  // namespace ratcast

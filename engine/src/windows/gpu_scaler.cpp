// GpuScaler on Direct3D 11: an NV12 picture of a device's made smaller by
// that device's video processor, into a pool of its own (Nv12Converter).

#include "video/gpu_scaler.h"

#include <utility>

#include "windows/d3d11.h"
#include "windows/nv12_converter.h"

namespace ratcast {

struct GpuScaler::State {
    /// The device and colours the converter is for; another picture's
    /// makes another. A device with no video processor that reads NV12 is
    /// not asked again.
    std::shared_ptr<d3d11::Device> device;
    ColorSpace color_space;
    std::unique_ptr<d3d11::Nv12Converter> converter;
    std::shared_ptr<const d3d11::Device> unavailable;
};

GpuScaler::GpuScaler() : state_(std::make_unique<State>()) {}

GpuScaler::~GpuScaler() = default;

Result<VideoFrame> GpuScaler::scale(const VideoFrame& picture, uint32_t width, uint32_t height) {
    const d3d11::Picture* gpu = d3d11::picture_of(picture);
    if (!gpu || picture.format() != PixelFormat::NV12) return fail(Errc::Unsupported);
    if (width == 0 || height == 0 || width % 2 != 0 || height % 2 != 0)
        return fail(Errc::InvalidArgument);
    State& state = *state_;
    auto device = std::static_pointer_cast<d3d11::Device>(gpu->device());
    if (state.unavailable == device) return fail(Errc::Unsupported);
    if (!state.converter || state.device != device || state.color_space != picture.color_space()) {
        state.converter.reset();
        state.device.reset();
        Result<std::unique_ptr<d3d11::Nv12Converter>> converter =
            d3d11::Nv12Converter::create(device, picture.color_space(), PixelFormat::NV12);
        if (!converter) {
            state.unavailable = std::move(device);
            return fail(Errc::Unsupported);
        }
        state.converter = std::move(*converter);
        state.device = std::move(device);
        state.color_space = picture.color_space();
    }
    return state.converter->convert(*gpu->texture(), picture.width(), picture.height(), width,
                                    height, picture.capture_time(), gpu->index());
}

}  // namespace ratcast

#include "windows/nv12_converter.h"

#include <algorithm>
#include <mutex>
#include <utility>
#include <vector>

#include "ratcast/log.h"

namespace ratcast::d3d11 {
namespace {

using win::ComPtr;

/// A texture pictures are drawn into, and the processor's view of it.
struct Slot {
    ComPtr<ID3D11Texture2D> texture;
    ComPtr<ID3D11VideoProcessorOutputView> view;
};

/// The slots of one size; frames give theirs back from any thread, and slots
/// of a size given up since are let go.
struct Pool {
    std::mutex mutex;
    uint64_t generation = 0;
    size_t out = 0;  ///< slots of this generation held by frames
    std::vector<std::unique_ptr<Slot>> free;

    void give_back(Slot* slot, uint64_t of) {
        std::unique_ptr<Slot> owned(slot);
        std::lock_guard lock(mutex);
        if (of != generation) return;
        --out;
        free.push_back(std::move(owned));
    }
};

/// `width` x `height` in, `out_width` x `out_height` out: a picture made
/// smaller is drawn for quality, one of its size for speed.
D3D11_VIDEO_PROCESSOR_CONTENT_DESC content(uint32_t width, uint32_t height, uint32_t out_width,
                                           uint32_t out_height) {
    D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc{};
    desc.InputFrameFormat = D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE;
    desc.InputFrameRate = {60, 1};
    desc.InputWidth = width;
    desc.InputHeight = height;
    desc.OutputFrameRate = {60, 1};
    desc.OutputWidth = out_width;
    desc.OutputHeight = out_height;
    desc.Usage = out_width == width && out_height == height ? D3D11_VIDEO_USAGE_OPTIMAL_SPEED
                                                            : D3D11_VIDEO_USAGE_OPTIMAL_QUALITY;
    return desc;
}

DXGI_COLOR_SPACE_TYPE dxgi_color_space(ColorSpace color_space) {
    const bool full = color_space.range == ColorRange::Full;
    if (color_space.matrix == ColorMatrix::BT601) {
        return full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P601
                    : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P601;
    }
    return full ? DXGI_COLOR_SPACE_YCBCR_FULL_G22_LEFT_P709
                : DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
}

/// The colour space of `color_space` for the processor's older API.
D3D11_VIDEO_PROCESSOR_COLOR_SPACE legacy_color_space(ColorSpace color_space) {
    D3D11_VIDEO_PROCESSOR_COLOR_SPACE legacy{};
    legacy.YCbCr_Matrix = color_space.matrix == ColorMatrix::BT709 ? 1 : 0;
    legacy.Nominal_Range = color_space.range == ColorRange::Full
                               ? D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_0_255
                               : D3D11_VIDEO_PROCESSOR_NOMINAL_RANGE_16_235;
    return legacy;
}

}  // namespace

bool is_drawn(const VideoFrame& picture) noexcept {
    const VideoFrame::Plane& chroma = picture.plane(1);
    const size_t row_bytes = plane_row_bytes(PixelFormat::NV12, 1, picture.width());
    for (size_t y = 0; y < plane_rows(PixelFormat::NV12, 1, picture.height()); ++y) {
        const uint8_t* row = chroma.data + y * chroma.stride;
        if (std::any_of(row, row + row_bytes, [](uint8_t sample) { return sample != 0; }))
            return true;
    }
    return false;
}

struct Nv12Converter::State {
    std::shared_ptr<Device> device;
    ComPtr<ID3D11VideoDevice> video_device;
    ComPtr<ID3D11VideoContext> video_context;
    ColorSpace color_space;
    /// What it reads: BGRA, or NV12 in `color_space` (made smaller only).
    DXGI_FORMAT input_format = DXGI_FORMAT_B8G8R8A8_UNORM;
    bool proven = false;  ///< a picture of its was seen to be drawn

    // For the current sizes, in and out.
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t out_width = 0;
    uint32_t out_height = 0;
    ComPtr<ID3D11VideoProcessorEnumerator> enumerator;
    ComPtr<ID3D11VideoProcessor> processor;
    ComPtr<ID3D11Texture2D> input;  ///< the picture to convert, copied out of the source's
    ComPtr<ID3D11VideoProcessorInputView> input_view;
    std::shared_ptr<Pool> pool = std::make_shared<Pool>();

    /// Ready for `new_width` x `new_height` in, `new_out_width` x
    /// `new_out_height` out. Under the device's lock.
    HRESULT resize(uint32_t new_width, uint32_t new_height, uint32_t new_out_width,
                   uint32_t new_out_height) {
        width = height = out_width = out_height = 0;
        input_view.Reset();
        input.Reset();
        processor.Reset();
        enumerator.Reset();
        {
            std::lock_guard lock(pool->mutex);
            ++pool->generation;
            pool->out = 0;
            pool->free.clear();
        }

        const D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc =
            content(new_width, new_height, new_out_width, new_out_height);
        HRESULT result = video_device->CreateVideoProcessorEnumerator(&desc, &enumerator);
        if (FAILED(result)) return result;
        result = video_device->CreateVideoProcessor(enumerator.Get(), 0, &processor);
        if (FAILED(result)) return result;

        D3D11_TEXTURE2D_DESC texture{};
        texture.Width = new_width;
        texture.Height = new_height;
        texture.MipLevels = 1;
        texture.ArraySize = 1;
        texture.Format = input_format;
        texture.SampleDesc.Count = 1;
        texture.Usage = D3D11_USAGE_DEFAULT;
        texture.BindFlags = input_format == DXGI_FORMAT_NV12
                                ? D3D11_BIND_RENDER_TARGET
                                : D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        result = device->get()->CreateTexture2D(&texture, nullptr, &input);
        if (FAILED(result)) return result;
        D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC view{};
        view.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
        result = video_device->CreateVideoProcessorInputView(input.Get(), enumerator.Get(), &view,
                                                             &input_view);
        if (FAILED(result)) return result;

        // Colours as asked, nothing done to the picture beyond that: NV12
        // in the colour space it goes out in, made smaller only.
        const bool yuv = input_format == DXGI_FORMAT_NV12;
        ComPtr<ID3D11VideoContext1> context1;
        if (SUCCEEDED(video_context.As(&context1))) {
            context1->VideoProcessorSetStreamColorSpace1(
                processor.Get(), 0,
                yuv ? dxgi_color_space(color_space) : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
            context1->VideoProcessorSetOutputColorSpace1(processor.Get(),
                                                         dxgi_color_space(color_space));
        } else {
            D3D11_VIDEO_PROCESSOR_COLOR_SPACE in{};
            if (yuv) {
                in = legacy_color_space(color_space);
            } else {
                in.RGB_Range = 0;  // full
            }
            D3D11_VIDEO_PROCESSOR_COLOR_SPACE out = legacy_color_space(color_space);
            video_context->VideoProcessorSetStreamColorSpace(processor.Get(), 0, &in);
            video_context->VideoProcessorSetOutputColorSpace(processor.Get(), &out);
        }
        video_context->VideoProcessorSetStreamFrameFormat(processor.Get(), 0,
                                                          D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
        video_context->VideoProcessorSetStreamAutoProcessingMode(processor.Get(), 0, FALSE);
        width = new_width;
        height = new_height;
        out_width = new_out_width;
        out_height = new_out_height;
        return S_OK;
    }

    /// A slot to draw into, held by what it returns; none when all are out.
    std::shared_ptr<const Slot> take(HRESULT& result) {
        std::unique_ptr<Slot> slot;
        uint64_t generation = 0;
        {
            std::lock_guard lock(pool->mutex);
            if (pool->free.empty() && pool->out == kPictures) return nullptr;
            ++pool->out;
            generation = pool->generation;
            if (!pool->free.empty()) {
                slot = std::move(pool->free.back());
                pool->free.pop_back();
            }
        }
        if (!slot) {
            slot = std::make_unique<Slot>();
            D3D11_TEXTURE2D_DESC texture{};
            texture.Width = out_width;
            texture.Height = out_height;
            texture.MipLevels = 1;
            texture.ArraySize = 1;
            texture.Format = DXGI_FORMAT_NV12;
            texture.SampleDesc.Count = 1;
            texture.Usage = D3D11_USAGE_DEFAULT;
            texture.BindFlags = D3D11_BIND_RENDER_TARGET;
            result = device->get()->CreateTexture2D(&texture, nullptr, &slot->texture);
            D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC view{};
            view.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
            if (SUCCEEDED(result)) {
                result = video_device->CreateVideoProcessorOutputView(
                    slot->texture.Get(), enumerator.Get(), &view, &slot->view);
            }
            if (FAILED(result)) {
                std::lock_guard lock(pool->mutex);
                if (generation == pool->generation) --pool->out;
                return nullptr;
            }
        }
        return std::shared_ptr<const Slot>(
            slot.release(), [pool = pool, generation](const Slot* given) {
                pool->give_back(const_cast<Slot*>(given), generation);
            });
    }
};

Result<std::unique_ptr<Nv12Converter>> Nv12Converter::create(std::shared_ptr<Device> device,
                                                             ColorSpace color_space,
                                                             PixelFormat input) {
    if (input != PixelFormat::BGRA && input != PixelFormat::NV12)
        return fail(Errc::InvalidArgument);
    const DXGI_FORMAT input_format =
        input == PixelFormat::NV12 ? DXGI_FORMAT_NV12 : DXGI_FORMAT_B8G8R8A8_UNORM;
    if (!device->video()) return fail(Errc::Unavailable);
    auto state = std::make_unique<State>();
    if (FAILED(device->get()->QueryInterface(IID_PPV_ARGS(&state->video_device))) ||
        FAILED(device->context()->QueryInterface(IID_PPV_ARGS(&state->video_context)))) {
        return fail(Errc::Unavailable);
    }
    // Whether this processor takes the input format in and gives NV12 out at all.
    const D3D11_VIDEO_PROCESSOR_CONTENT_DESC desc = content(64, 64, 64, 64);
    ComPtr<ID3D11VideoProcessorEnumerator> enumerator;
    UINT in = 0;
    UINT out = 0;
    if (FAILED(state->video_device->CreateVideoProcessorEnumerator(&desc, &enumerator)) ||
        FAILED(enumerator->CheckVideoProcessorFormat(input_format, &in)) ||
        FAILED(enumerator->CheckVideoProcessorFormat(DXGI_FORMAT_NV12, &out)) ||
        !(in & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_INPUT) ||
        !(out & D3D11_VIDEO_PROCESSOR_FORMAT_SUPPORT_OUTPUT)) {
        LOG_INFO("engine", "the GPU's video processor cannot turn "
                               << (input == PixelFormat::NV12 ? "NV12" : "BGRA") << " into NV12");
        return fail(Errc::Unavailable);
    }
    state->device = std::move(device);
    state->color_space = color_space;
    state->input_format = input_format;
    return std::unique_ptr<Nv12Converter>(new Nv12Converter(std::move(state)));
}

Nv12Converter::Nv12Converter(std::unique_ptr<State> state) noexcept : state_(std::move(state)) {}

Nv12Converter::~Nv12Converter() = default;

Result<VideoFrame> Nv12Converter::convert(ID3D11Texture2D& in, uint32_t width, uint32_t height,
                                          uint32_t out_width, uint32_t out_height,
                                          Timestamp captured, uint32_t slice) {
    State& state = *state_;
    const Lock lock(*state.device);
    if (width != state.width || height != state.height || out_width != state.out_width ||
        out_height != state.out_height) {
        if (const HRESULT result = state.resize(width, height, out_width, out_height);
            FAILED(result)) {
            LOG_WARN("engine", "no video processor for " << width << "x" << height << " to "
                                                         << out_width << "x" << out_height << ": 0x"
                                                         << std::hex << unsigned(result));
            return fail(win::errc_of(result));
        }
    }
    HRESULT result = S_OK;
    std::shared_ptr<const Slot> slot = state.take(result);
    if (FAILED(result)) return fail(win::errc_of(result));
    if (!slot) return VideoFrame{};

    D3D11_TEXTURE2D_DESC desc;
    in.GetDesc(&desc);
    const D3D11_BOX box{0, 0, 0, width, height, 1};
    state.device->context()->CopySubresourceRegion(
        state.input.Get(), 0, 0, 0, 0, &in, D3D11CalcSubresource(0, slice, desc.MipLevels), &box);
    D3D11_VIDEO_PROCESSOR_STREAM stream{};
    stream.Enable = TRUE;
    stream.pInputSurface = state.input_view.Get();
    result = state.video_context->VideoProcessorBlt(state.processor.Get(), slot->view.Get(), 0, 1,
                                                    &stream);
    if (FAILED(result)) return fail(win::errc_of(result));
    state.device->context()->Flush();  // under way while the picture goes to its encoder
    ComPtr<ID3D11Texture2D> texture = slot->texture;
    VideoFrame picture(
        PixelFormat::NV12, out_width, out_height,
        std::make_shared<Picture>(state.device, std::move(texture), 0, std::move(slot)), captured,
        state.color_space);
    if (!state.proven) {
        const Result<VideoFrame> read = download_frame(picture);
        if (!read) return fail(read.error());
        if (!is_drawn(*read)) {
            LOG_WARN("engine", "the GPU's video processor says it draws, and draws nothing");
            return fail(Errc::Unsupported);
        }
        state.proven = true;
    }
    return picture;
}

}  // namespace ratcast::d3d11

#include "windows/shared_pictures.h"

#include <dxgi1_2.h>

#include <mutex>
#include <optional>
#include <utility>
#include <vector>

#include "ratcast/log.h"

namespace ratcast::d3d11 {
namespace {

using win::ComPtr;

/// Textures kept for the next pictures: those a view and a player let go of
/// between two pictures. More, once many were held at once, are let go.
constexpr size_t kSpare = 4;

struct Slot {
    ComPtr<ID3D11Texture2D> texture;
    HANDLE shared = nullptr;  ///< the texture's, gone with it: not closed
    uint32_t width = 0;
    uint32_t height = 0;
};

Result<Slot> make_slot(const Device& device, uint32_t width, uint32_t height) {
    D3D11_TEXTURE2D_DESC desc{};
    desc.Width = width;
    desc.Height = height;
    desc.MipLevels = 1;
    desc.ArraySize = 1;
    desc.Format = DXGI_FORMAT_NV12;
    desc.SampleDesc.Count = 1;
    desc.Usage = D3D11_USAGE_DEFAULT;
    desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    desc.MiscFlags = D3D11_RESOURCE_MISC_SHARED;
    Slot slot{.texture = {}, .shared = nullptr, .width = width, .height = height};
    HRESULT result = device.get()->CreateTexture2D(&desc, nullptr, &slot.texture);
    ComPtr<IDXGIResource> resource;
    if (SUCCEEDED(result)) result = slot.texture.As(&resource);
    if (SUCCEEDED(result)) result = resource->GetSharedHandle(&slot.shared);
    if (FAILED(result)) {
        LOG_WARN("engine", "no shared texture of " << width << "x" << height << ": 0x" << std::hex
                                                   << unsigned(result));
        return fail(win::errc_of(result));
    }
    return slot;
}

}  // namespace

/// The textures no picture is in, all of one size: the last asked for.
struct SharedPictures::Pool {
    std::mutex mutex;
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<Slot> free;

    std::optional<Slot> take(uint32_t wanted_width, uint32_t wanted_height) {
        std::lock_guard lock(mutex);
        if (wanted_width != width || wanted_height != height) {
            free.clear();
            width = wanted_width;
            height = wanted_height;
        }
        if (free.empty()) return std::nullopt;
        Slot slot = std::move(free.back());
        free.pop_back();
        return slot;
    }

    void give_back(Slot slot) {
        std::lock_guard lock(mutex);
        if (slot.width == width && slot.height == height && free.size() < kSpare)
            free.push_back(std::move(slot));
    }
};

SharedPictures::SharedPictures(std::shared_ptr<Device> device)
    : device_(std::move(device)), pool_(std::make_shared<Pool>()) {
    D3D11_FEATURE_DATA_D3D11_OPTIONS4 options{};
    available_ = SUCCEEDED(device_->get()->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS4,
                                                               &options, sizeof options)) &&
                 options.ExtendedNV12SharedTextureSupported;
    if (!available_)
        LOG_INFO("engine", "the GPU shares no NV12 textures: pictures are read into memory");
}

SharedPictures::~SharedPictures() = default;

Result<VideoFrame> SharedPictures::copy(ID3D11Texture2D& from, uint32_t index, uint32_t width,
                                        uint32_t height, Timestamp captured,
                                        ColorSpace color_space) {
    if (!available_) return fail(Errc::Unsupported);
    // 4:2:0 textures are of even sizes, as the decoder's own are.
    const uint32_t even_width = (width + 1) & ~1u;
    const uint32_t even_height = (height + 1) & ~1u;
    std::optional<Slot> taken = pool_->take(even_width, even_height);
    if (!taken) {
        Result<Slot> made = make_slot(*device_, even_width, even_height);
        if (!made) return fail(made.error());
        taken = std::move(*made);
    }
    const std::shared_ptr<const Slot> slot(new Slot(std::move(*taken)),
                                           [pool = pool_](const Slot* given) {
                                               pool->give_back(*given);
                                               delete given;
                                           });
    {
        const Lock lock(*device_);
        D3D11_TEXTURE2D_DESC desc;
        from.GetDesc(&desc);
        const D3D11_BOX box{0, 0, 0, even_width, even_height, 1};
        device_->context()->CopySubresourceRegion(slot->texture.Get(), 0, 0, 0, 0, &from,
                                                  D3D11CalcSubresource(0, index, desc.MipLevels),
                                                  &box);
    }
    if (const Result<void> drawn = device_->finish(); !drawn) return fail(drawn.error());
    return VideoFrame(PixelFormat::NV12, width, height,
                      std::make_shared<Picture>(device_, slot->texture, 0, slot, slot->shared),
                      captured, color_space);
}

}  // namespace ratcast::d3d11

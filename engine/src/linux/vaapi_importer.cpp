// dmabuf::Importer on VA-API: each buffer a compositor shares imported once
// as a surface over its memory, and each picture drawn from it into NV12 by
// the video processor (vaapi.h's Converter).

#include <unordered_map>

#include "linux/dma_buf.h"
#include "linux/vaapi.h"

#include "librats/util/logger.h"

namespace ratcast::dmabuf {
namespace {

class VaapiImporter final : public Importer {
public:
    VaapiImporter(std::shared_ptr<vaapi::Device> device,
                  std::unique_ptr<vaapi::Converter> converter)
        : device_(std::move(device)), converter_(std::move(converter)) {}

    ~VaapiImporter() override {
        for (auto& [buffer, imported] : imported_)
            vaDestroySurfaces(device_->display(), &imported.surface, 1);
    }

    std::vector<uint64_t> modifiers(uint32_t fourcc) const override {
        return device_->modifiers(fourcc);
    }

    Result<VideoFrame> import(const void* buffer, const Picture& picture, Region region,
                              uint32_t width, uint32_t height, ColorSpace color_space,
                              Timestamp time) override {
        auto it = imported_.find(buffer);
        if (it != imported_.end() && !same(it->second.picture, picture)) {
            forget(buffer);
            it = imported_.end();
        }
        if (it == imported_.end()) {
            Result<VASurfaceID> surface = vaapi::import_dma_buf(*device_, picture);
            if (!surface) {
                LOG_WARN("engine", "a DMA-BUF of modifier 0x" << std::hex << picture.modifier
                                                              << std::dec << " would not import");
                return fail(surface.error());
            }
            it = imported_.emplace(buffer, Imported{*surface, picture}).first;
        }
        return converter_->convert(it->second.surface, true, region, width, height, color_space,
                                   time);
    }

    void forget(const void* buffer) override {
        const auto it = imported_.find(buffer);
        if (it == imported_.end()) return;
        vaDestroySurfaces(device_->display(), &it->second.surface, 1);
        imported_.erase(it);
    }

private:
    struct Imported {
        VASurfaceID surface;
        Picture picture;  ///< what it was imported as
    };

    static bool same(const Picture& a, const Picture& b) noexcept {
        if (a.fourcc != b.fourcc || a.modifier != b.modifier || a.width != b.width ||
            a.height != b.height || a.plane_count != b.plane_count) {
            return false;
        }
        for (uint32_t i = 0; i < a.plane_count; ++i) {
            if (a.planes[i].fd != b.planes[i].fd || a.planes[i].offset != b.planes[i].offset ||
                a.planes[i].stride != b.planes[i].stride) {
                return false;
            }
        }
        return true;
    }

    const std::shared_ptr<vaapi::Device> device_;
    const std::unique_ptr<vaapi::Converter> converter_;
    std::unordered_map<const void*, Imported> imported_;
};

}  // namespace

Result<std::shared_ptr<Importer>> open_importer() {
    Result<std::shared_ptr<vaapi::Device>> device = vaapi::Device::shared();
    if (!device) return fail(device.error());
    Result<std::unique_ptr<vaapi::Converter>> converter = vaapi::Converter::create(*device);
    if (!converter) return fail(converter.error());
    return std::shared_ptr<Importer>(
        std::make_shared<VaapiImporter>(std::move(*device), std::move(*converter)));
}

}  // namespace ratcast::dmabuf

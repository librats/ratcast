#include "linux/gbm_buffer.h"

#include <fcntl.h>
#include <gbm.h>
#include <unistd.h>

#include <cstring>
#include <string>
#include <vector>

namespace ratcast::test {

std::unique_ptr<GbmDevice> GbmDevice::open() {
    for (int node = 128; node < 192; ++node) {
        const std::string path = "/dev/dri/renderD" + std::to_string(node);
        const int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;
        gbm_device* device = gbm_create_device(fd);
        if (!device) {
            ::close(fd);
            continue;
        }
        std::unique_ptr<GbmDevice> gbm(new GbmDevice());
        gbm->fd_ = fd;
        gbm->device_ = device;
        return gbm;
    }
    return nullptr;
}

GbmDevice::~GbmDevice() {
    if (device_) gbm_device_destroy(device_);
    if (fd_ >= 0) ::close(fd_);
}

std::unique_ptr<GbmBuffer> GbmDevice::allocate(uint32_t width, uint32_t height, uint32_t fourcc,
                                               std::span<const uint64_t> modifiers) {
    const uint64_t linear = 0;
    if (modifiers.empty()) modifiers = {&linear, 1};
    gbm_bo* bo = gbm_bo_create_with_modifiers2(device_, width, height, fourcc, modifiers.data(),
                                               unsigned(modifiers.size()), GBM_BO_USE_RENDERING);
    if (!bo) return nullptr;
    std::unique_ptr<GbmBuffer> buffer(new GbmBuffer());
    buffer->bo_ = bo;
    dmabuf::Picture& picture = buffer->picture_;
    picture.fourcc = fourcc;
    picture.modifier = gbm_bo_get_modifier(bo);
    picture.width = width;
    picture.height = height;
    picture.plane_count = uint32_t(gbm_bo_get_plane_count(bo));
    for (uint32_t i = 0; i < picture.plane_count && i < picture.planes.size(); ++i) {
        picture.planes[i].fd = gbm_bo_get_fd_for_plane(bo, int(i));
        picture.planes[i].offset = gbm_bo_get_offset(bo, int(i));
        picture.planes[i].stride = gbm_bo_get_stride_for_plane(bo, int(i));
    }
    return buffer;
}

GbmBuffer::~GbmBuffer() {
    for (uint32_t i = 0; i < picture_.plane_count; ++i) {
        if (picture_.planes[i].fd >= 0) ::close(picture_.planes[i].fd);
    }
    if (bo_) gbm_bo_destroy(bo_);
}

bool GbmBuffer::write(const VideoFrame& bgra) {
    if (bgra.width() != picture_.width || bgra.height() != picture_.height) return false;
    uint32_t stride = 0;
    void* map_data = nullptr;
    // The GPU's layout drawn out of and back into, by the driver.
    auto* memory = static_cast<uint8_t*>(gbm_bo_map(bo_, 0, 0, picture_.width, picture_.height,
                                                    GBM_BO_TRANSFER_WRITE, &stride, &map_data));
    if (!memory) return false;
    for (uint32_t y = 0; y < picture_.height; ++y) {
        std::memcpy(memory + size_t(y) * stride, bgra.plane(0).data + y * bgra.plane(0).stride,
                    size_t(picture_.width) * 4);
    }
    gbm_bo_unmap(bo_, map_data);
    return true;
}

}  // namespace ratcast::test

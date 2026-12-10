#include "linux/vaapi.h"

#include "ratcast/engine/dma_buf.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <fcntl.h>
#include <gbm.h>
#include <unistd.h>
#include <va/va_drm.h>
#include <va/va_drmcommon.h>
#include <va/va_vpp.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

#include "librats/util/logger.h"

namespace ratcast::vaapi {
namespace {

/// DRM's render nodes: /dev/dri/renderD128 and on.
constexpr int kFirstRenderNode = 128;
constexpr int kRenderNodes = 64;

void log_error(void*, const char* message) {
    std::string text(message);
    while (!text.empty() && text.back() == '\n') text.pop_back();
    LOG_WARN("engine", "VA-API: " << text);
}

/// Whether `display` has a video processor.
bool processes_video(VADisplay display) {
    std::vector<VAEntrypoint> entrypoints(size_t(std::max(vaMaxNumEntrypoints(display), 1)));
    int count = 0;
    if (vaQueryConfigEntrypoints(display, VAProfileNone, entrypoints.data(), &count) !=
        VA_STATUS_SUCCESS) {
        return false;
    }
    return std::find(entrypoints.begin(), entrypoints.begin() + count, VAEntrypointVideoProc) !=
           entrypoints.begin() + count;
}

/// The modifiers of each of `fourccs` the GPU on `fd` reads, as EGL on GBM
/// says: those it samples as it would any texture, not only through an
/// external one. None where EGL will not say.
std::map<uint32_t, std::vector<uint64_t>> query_modifiers(int fd,
                                                          std::initializer_list<uint32_t> fourccs) {
    std::map<uint32_t, std::vector<uint64_t>> found;
    gbm_device* gbm = gbm_create_device(fd);
    if (!gbm) return found;
    const auto get_display = reinterpret_cast<PFNEGLGETPLATFORMDISPLAYEXTPROC>(
        eglGetProcAddress("eglGetPlatformDisplayEXT"));
    const auto query = reinterpret_cast<PFNEGLQUERYDMABUFMODIFIERSEXTPROC>(
        eglGetProcAddress("eglQueryDmaBufModifiersEXT"));
    EGLDisplay display =
        get_display ? get_display(EGL_PLATFORM_GBM_KHR, gbm, nullptr) : EGL_NO_DISPLAY;
    if (display != EGL_NO_DISPLAY && eglInitialize(display, nullptr, nullptr)) {
        const char* extensions = eglQueryString(display, EGL_EXTENSIONS);
        if (query && extensions &&
            std::strstr(extensions, "EGL_EXT_image_dma_buf_import_modifiers")) {
            for (const uint32_t fourcc : fourccs) {
                EGLint count = 0;
                if (!query(display, EGLint(fourcc), 0, nullptr, nullptr, &count) || count <= 0)
                    continue;
                std::vector<EGLuint64KHR> modifiers(static_cast<size_t>(count));
                std::vector<EGLBoolean> external(static_cast<size_t>(count));
                if (!query(display, EGLint(fourcc), count, modifiers.data(), external.data(),
                           &count)) {
                    continue;
                }
                for (EGLint i = 0; i < count; ++i) {
                    if (!external[size_t(i)]) found[fourcc].push_back(modifiers[size_t(i)]);
                }
            }
        }
        eglTerminate(display);
    }
    gbm_device_destroy(gbm);
    return found;
}

VASurfaceAttrib integer_attribute(VASurfaceAttribType type, int value) {
    VASurfaceAttrib attribute{};
    attribute.type = type;
    attribute.flags = VA_SURFACE_ATTRIB_SETTABLE;
    attribute.value.type = VAGenericValueTypeInteger;
    attribute.value.value.i = value;
    return attribute;
}

/// An NV12 image of `width` x `height`, destroyed with this.
class Image {
public:
    Image(VADisplay display, uint32_t width, uint32_t height) : display_(display) {
        VAImageFormat format{};
        format.fourcc = VA_FOURCC_NV12;
        format.byte_order = VA_LSB_FIRST;
        format.bits_per_pixel = 12;
        image_.image_id = VA_INVALID_ID;
        if (vaCreateImage(display, &format, int(width), int(height), &image_) != VA_STATUS_SUCCESS)
            image_.image_id = VA_INVALID_ID;
    }
    ~Image() {
        if (mapped_) vaUnmapBuffer(display_, image_.buf);
        if (image_.image_id != VA_INVALID_ID) vaDestroyImage(display_, image_.image_id);
    }
    Image(const Image&) = delete;
    Image& operator=(const Image&) = delete;

    bool valid() const noexcept { return image_.image_id != VA_INVALID_ID; }
    const VAImage& get() const noexcept { return image_; }

    /// Its memory, mapped until this goes; null if it would not map.
    uint8_t* map() {
        if (!mapped_ && vaMapBuffer(display_, image_.buf, reinterpret_cast<void**>(&mapped_)) !=
                            VA_STATUS_SUCCESS) {
            mapped_ = nullptr;
        }
        return mapped_;
    }

private:
    VADisplay display_;
    VAImage image_{};
    uint8_t* mapped_ = nullptr;
};

VAProcColorStandardType standard_of(ColorMatrix matrix) {
    return matrix == ColorMatrix::BT601 ? VAProcColorStandardBT601 : VAProcColorStandardBT709;
}

uint8_t range_of(ColorRange range) {
    return range == ColorRange::Full ? VA_SOURCE_RANGE_FULL : VA_SOURCE_RANGE_REDUCED;
}

}  // namespace

// Device -------------------------------------------------------------------

Result<std::shared_ptr<Device>> Device::shared() {
    static std::mutex mutex;
    static std::weak_ptr<Device> kept;
    std::lock_guard lock(mutex);
    if (std::shared_ptr<Device> device = kept.lock()) return device;
    for (int node = kFirstRenderNode; node < kFirstRenderNode + kRenderNodes; ++node) {
        const std::string path = "/dev/dri/renderD" + std::to_string(node);
        const int fd = ::open(path.c_str(), O_RDWR | O_CLOEXEC);
        if (fd < 0) continue;
        if (Result<std::shared_ptr<Device>> device = open(fd)) {
            LOG_INFO("engine",
                     "VA-API device: " << path << ", " << vaQueryVendorString((*device)->display_));
            kept = *device;
            return device;
        }
    }
    return fail(Errc::Unavailable);
}

Result<std::shared_ptr<Device>> Device::open(int fd) {
    std::shared_ptr<Device> device(new Device());
    device->fd_ = fd;  // closed with the device, whatever happens below
    device->display_ = vaGetDisplayDRM(fd);
    if (!device->display_) return fail(Errc::Unavailable);
    vaSetErrorCallback(device->display_, log_error, nullptr);
    vaSetInfoCallback(device->display_, nullptr, nullptr);
    int major = 0;
    int minor = 0;
    if (vaInitialize(device->display_, &major, &minor) != VA_STATUS_SUCCESS)
        return fail(Errc::Unavailable);
    if (!processes_video(device->display_)) return fail(Errc::Unavailable);
    device->modifiers_ = query_modifiers(fd, {dmabuf::kXrgb8888, dmabuf::kArgb8888});
    return device;
}

Device::~Device() {
    if (display_) vaTerminate(display_);
    if (fd_ >= 0) ::close(fd_);
}

std::vector<uint64_t> Device::modifiers(uint32_t fourcc) const {
    const auto it = modifiers_.find(fourcc);
    return it == modifiers_.end() ? std::vector<uint64_t>{} : it->second;
}

// Picture ------------------------------------------------------------------

Picture::Picture(std::shared_ptr<Device> device, VASurfaceID surface,
                 std::shared_ptr<const void> owner) noexcept
    : device_(std::move(device)), surface_(surface), owner_(std::move(owner)) {}

Picture::~Picture() {
    if (!owner_) vaDestroySurfaces(vaapi().display(), &surface_, 1);
}

Result<void> Picture::read(MutableVideoFrame& into) const {
    if (into.format() != PixelFormat::NV12) return fail(Errc::InvalidArgument);
    VADisplay display = vaapi().display();
    if (vaSyncSurface(display, surface_) != VA_STATUS_SUCCESS) return fail(Errc::Internal);
    Image image(display, into.width(), into.height());
    if (!image.valid()) return fail(Errc::Internal);
    if (vaGetImage(display, surface_, 0, 0, into.width(), into.height(), image.get().image_id) !=
        VA_STATUS_SUCCESS) {
        return fail(Errc::Internal);
    }
    const uint8_t* memory = image.map();
    if (!memory) return fail(Errc::Internal);
    for (size_t plane = 0; plane < 2; ++plane) {
        const uint8_t* from = memory + image.get().offsets[plane];
        const size_t row = plane_row_bytes(PixelFormat::NV12, plane, into.width());
        for (size_t y = 0; y < plane_rows(PixelFormat::NV12, plane, into.height()); ++y) {
            std::memcpy(into.plane(plane).data + y * into.plane(plane).stride,
                        from + y * image.get().pitches[plane], row);
        }
    }
    return {};
}

const Picture* picture_of(const VideoFrame& frame) noexcept {
    if (!frame.gpu() || frame.gpu()->device()->api() != GpuApi::Vaapi) return nullptr;
    return static_cast<const Picture*>(frame.gpu().get());
}

Result<VASurfaceID> create_surface(const Device& device, uint32_t fourcc, uint32_t width,
                                   uint32_t height) {
    const unsigned format = fourcc == VA_FOURCC_NV12 ? VA_RT_FORMAT_YUV420 : VA_RT_FORMAT_RGB32;
    VASurfaceAttrib attribute = integer_attribute(VASurfaceAttribPixelFormat, int(fourcc));
    VASurfaceID surface = VA_INVALID_SURFACE;
    if (vaCreateSurfaces(device.display(), format, width, height, &surface, 1, &attribute, 1) !=
        VA_STATUS_SUCCESS) {
        return fail(Errc::Unavailable);
    }
    return surface;
}

Result<VideoFrame> upload(const std::shared_ptr<Device>& device, const VideoFrame& picture) {
    if (picture.format() != PixelFormat::NV12 || picture.gpu()) return fail(Errc::InvalidArgument);
    Result<VASurfaceID> surface =
        create_surface(*device, VA_FOURCC_NV12, picture.width(), picture.height());
    if (!surface) return fail(surface.error());
    auto gpu = std::make_shared<Picture>(device, *surface);  // destroys it, whatever happens

    VADisplay display = device->display();
    Image image(display, picture.width(), picture.height());
    if (!image.valid()) return fail(Errc::Internal);
    uint8_t* memory = image.map();
    if (!memory) return fail(Errc::Internal);
    for (size_t plane = 0; plane < 2; ++plane) {
        uint8_t* to = memory + image.get().offsets[plane];
        const size_t row = plane_row_bytes(PixelFormat::NV12, plane, picture.width());
        for (size_t y = 0; y < plane_rows(PixelFormat::NV12, plane, picture.height()); ++y) {
            std::memcpy(to + y * image.get().pitches[plane],
                        picture.plane(plane).data + y * picture.plane(plane).stride, row);
        }
    }
    vaUnmapBuffer(display, image.get().buf);
    if (vaPutImage(display, *surface, image.get().image_id, 0, 0, picture.width(), picture.height(),
                   0, 0, picture.width(), picture.height()) != VA_STATUS_SUCCESS) {
        return fail(Errc::Internal);
    }
    return VideoFrame(PixelFormat::NV12, picture.width(), picture.height(), std::move(gpu),
                      picture.capture_time(), picture.color_space());
}

Result<VASurfaceID> import_dma_buf(const Device& device, const dmabuf::Picture& picture) {
    if (picture.plane_count == 0 || picture.plane_count > picture.planes.size())
        return fail(Errc::InvalidArgument);
    VADRMPRIMESurfaceDescriptor descriptor{};
    switch (picture.fourcc) {
        case dmabuf::kXrgb8888: descriptor.fourcc = VA_FOURCC_BGRX; break;
        case dmabuf::kArgb8888: descriptor.fourcc = VA_FOURCC_BGRA; break;
        default: return fail(Errc::Unsupported);
    }
    descriptor.width = picture.width;
    descriptor.height = picture.height;
    descriptor.num_layers = 1;
    auto& layer = descriptor.layers[0];
    layer.drm_format = picture.fourcc;
    layer.num_planes = picture.plane_count;
    for (uint32_t i = 0; i < picture.plane_count; ++i) {
        const dmabuf::Picture::Plane& plane = picture.planes[i];
        // One object a buffer: planes in the same fd share it.
        uint32_t object = 0;
        while (object < descriptor.num_objects && descriptor.objects[object].fd != plane.fd)
            ++object;
        if (object == descriptor.num_objects) {
            // Its size from the buffer itself: senders may leave theirs 0.
            const off_t size = ::lseek(plane.fd, 0, SEEK_END);
            descriptor.objects[object].fd = plane.fd;
            descriptor.objects[object].size = size > 0 ? uint32_t(size) : 0;
            descriptor.objects[object].drm_format_modifier = picture.modifier;
            ++descriptor.num_objects;
        }
        // A plane that starts past its buffer's end never reaches the
        // driver: radeonsi's way out of refusing one of a compressed layout
        // (DCC, planes of metadata) corrupts the heap (Mesa 26.2).
        const uint32_t size = descriptor.objects[object].size;
        if (plane.stride == 0 || (size > 0 && plane.offset >= size)) return fail(Errc::Unsupported);
        layer.object_index[i] = object;
        layer.offset[i] = plane.offset;
        layer.pitch[i] = plane.stride;
    }

    VASurfaceAttrib attributes[2] = {
        integer_attribute(VASurfaceAttribMemoryType, VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2),
        {},
    };
    attributes[1].type = VASurfaceAttribExternalBufferDescriptor;
    attributes[1].flags = VA_SURFACE_ATTRIB_SETTABLE;
    attributes[1].value.type = VAGenericValueTypePointer;
    attributes[1].value.value.p = &descriptor;
    VASurfaceID surface = VA_INVALID_SURFACE;
    if (vaCreateSurfaces(device.display(), VA_RT_FORMAT_RGB32, picture.width, picture.height,
                         &surface, 1, attributes, 2) != VA_STATUS_SUCCESS) {
        return fail(Errc::Unsupported);
    }
    return surface;
}

// Converter ----------------------------------------------------------------

/// Surfaces of one size, each lent to a picture at a time; destroyed once
/// the converter and every picture of them have gone.
struct Converter::Pool {
    std::shared_ptr<Device> device;
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<VASurfaceID> surfaces;
    std::mutex mutex;
    std::vector<bool> held;  ///< under the mutex

    ~Pool() {
        if (!surfaces.empty())
            vaDestroySurfaces(device->display(), surfaces.data(), int(surfaces.size()));
    }

    /// A surface free, held until its owner goes; none if every one is held.
    std::optional<std::pair<VASurfaceID, std::shared_ptr<const void>>> take(
        const std::shared_ptr<Pool>& self) {
        std::lock_guard lock(mutex);
        for (size_t i = 0; i < surfaces.size(); ++i) {
            if (held[i]) continue;
            held[i] = true;
            std::shared_ptr<const void> owner(self.get(), [self, i](const void*) {
                std::lock_guard lock(self->mutex);
                self->held[i] = false;
            });
            return std::pair{surfaces[i], std::move(owner)};
        }
        return std::nullopt;
    }
};

Result<std::unique_ptr<Converter>> Converter::create(std::shared_ptr<Device> device) {
    std::unique_ptr<Converter> converter(new Converter());
    converter->device_ = std::move(device);
    VADisplay display = converter->device_->display();
    if (vaCreateConfig(display, VAProfileNone, VAEntrypointVideoProc, nullptr, 0,
                       &converter->config_) != VA_STATUS_SUCCESS) {
        converter->config_ = VA_INVALID_ID;
        return fail(Errc::Unavailable);
    }
    if (vaCreateContext(display, converter->config_, 0, 0, 0, nullptr, 0, &converter->context_) !=
        VA_STATUS_SUCCESS) {
        converter->context_ = VA_INVALID_ID;
        return fail(Errc::Unavailable);
    }
    return converter;
}

Converter::~Converter() {
    VADisplay display = device_->display();
    if (context_ != VA_INVALID_ID) vaDestroyContext(display, context_);
    if (config_ != VA_INVALID_ID) vaDestroyConfig(display, config_);
}

Result<VideoFrame> Converter::convert(VASurfaceID in, bool rgb, dmabuf::Region region,
                                      uint32_t width, uint32_t height, ColorSpace color_space,
                                      Timestamp time) {
    if (width == 0 || height == 0 || width % 2 != 0 || height % 2 != 0 || region.width == 0 ||
        region.height == 0) {
        return fail(Errc::InvalidArgument);
    }
    // radeonsi's video processor turns RGB into BT.601's YUV by a matrix of
    // its own (Mesa 26: pure red's luma 80 at full range, not 76): BT.709's
    // alone, which it has right, and what screens are shared in.
    if (rgb && color_space.matrix != ColorMatrix::BT709) return fail(Errc::Unsupported);
    VADisplay display = device_->display();
    if (!pool_ || pool_->width != width || pool_->height != height) {
        // The pictures of the one before keep it until they go.
        auto pool = std::make_shared<Pool>();
        pool->device = device_;
        pool->width = width;
        pool->height = height;
        for (size_t i = 0; i < kPictures; ++i) {
            Result<VASurfaceID> surface = create_surface(*device_, VA_FOURCC_NV12, width, height);
            if (!surface) return fail(surface.error());
            pool->surfaces.push_back(*surface);
        }
        pool->held.assign(kPictures, false);
        pool_ = std::move(pool);
    }
    auto slot = pool_->take(pool_);
    if (!slot) return VideoFrame();
    auto [out, owner] = std::move(*slot);

    const VARectangle from{int16_t(region.x), int16_t(region.y), uint16_t(region.width),
                           uint16_t(region.height)};
    const VARectangle to{0, 0, uint16_t(width), uint16_t(height)};
    VAProcPipelineParameterBuffer params{};
    params.surface = in;
    params.surface_region = &from;
    params.output_region = &to;
    params.output_background_color = 0xff000000;
    params.filter_flags = VA_FILTER_SCALING_DEFAULT;
    if (rgb) {
        params.surface_color_standard = VAProcColorStandardBT709;
        params.input_color_properties.color_range = VA_SOURCE_RANGE_FULL;
    } else {
        params.surface_color_standard = standard_of(color_space.matrix);
        params.input_color_properties.color_range = range_of(color_space.range);
    }
    params.output_color_standard = standard_of(color_space.matrix);
    params.output_color_properties.color_range = range_of(color_space.range);

    VABufferID buffer = VA_INVALID_ID;
    if (vaCreateBuffer(display, context_, VAProcPipelineParameterBufferType, sizeof params, 1,
                       &params, &buffer) != VA_STATUS_SUCCESS) {
        return fail(Errc::Internal);
    }
    const bool drawn = vaBeginPicture(display, context_, out) == VA_STATUS_SUCCESS &&
                       vaRenderPicture(display, context_, &buffer, 1) == VA_STATUS_SUCCESS &&
                       vaEndPicture(display, context_) == VA_STATUS_SUCCESS;
    vaDestroyBuffer(display, buffer);
    // Done with `in` before it goes back to whoever drew it.
    if (!drawn || vaSyncSurface(display, out) != VA_STATUS_SUCCESS) return fail(Errc::Internal);
    return VideoFrame(PixelFormat::NV12, width, height,
                      std::make_shared<Picture>(device_, out, std::move(owner)), time, color_space);
}

}  // namespace ratcast::vaapi

namespace ratcast {

Result<DmaBufPicture> export_dma_buf(const VideoFrame& frame) {
    const vaapi::Picture* picture = vaapi::picture_of(frame);
    if (!picture || frame.format() != PixelFormat::NV12) return fail(Errc::Unsupported);
    VADisplay display = picture->vaapi().display();
    if (vaSyncSurface(display, picture->surface()) != VA_STATUS_SUCCESS)
        return fail(Errc::Internal);

    VADRMPRIMESurfaceDescriptor desc{};
    if (vaExportSurfaceHandle(display, picture->surface(), VA_SURFACE_ATTRIB_MEM_TYPE_DRM_PRIME_2,
                              VA_EXPORT_SURFACE_READ_ONLY | VA_EXPORT_SURFACE_SEPARATE_LAYERS,
                              &desc) != VA_STATUS_SUCCESS) {
        return fail(Errc::Unsupported);
    }
    // The descriptors are ours from here: closed with the picture let go.
    struct Kept {
        std::array<int, 4> fds{-1, -1, -1, -1};
        VideoFrame picture;
        ~Kept() {
            for (const int fd : fds) {
                if (fd >= 0) close(fd);
            }
        }
    };
    auto kept = std::make_shared<Kept>();
    kept->picture = frame;
    for (uint32_t i = 0; i < std::min<uint32_t>(desc.num_objects, 4); ++i)
        kept->fds[i] = desc.objects[i].fd;

    if (desc.num_layers != 2 || desc.layers[0].num_planes != 1 || desc.layers[1].num_planes != 1) {
        return fail(Errc::Unsupported);
    }
    DmaBufPicture out;
    for (uint32_t i = 0; i < 2; ++i) {
        const auto& layer = desc.layers[i];
        const uint32_t object = layer.object_index[0];
        if (object >= std::min<uint32_t>(desc.num_objects, 4)) return fail(Errc::Unsupported);
        out.planes[i] = {.fd = desc.objects[object].fd,
                         .fourcc = layer.drm_format,
                         .modifier = desc.objects[object].drm_format_modifier,
                         .offset = layer.offset[0],
                         .pitch = layer.pitch[0],
                         .width = i == 0 ? desc.width : (desc.width + 1) / 2,
                         .height = i == 0 ? desc.height : (desc.height + 1) / 2};
    }
    out.keep = std::move(kept);
    return out;
}

}  // namespace ratcast

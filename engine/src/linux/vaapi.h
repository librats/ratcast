#pragma once

/**
 * @file vaapi.h
 * @brief VA-API devices, the pictures in their memory, and their video
 *        processor.
 *
 * A Device is the GpuDevice of VA-API: a display on a DRM render node, one a
 * process (Device::shared()), which capture, encoders (through FFmpeg's VAAPI
 * frames, ffmpeg/hw_frames_vaapi.cpp) and the scaler use from threads of
 * their own — the driver keeps its own lock. It knows the DRM modifiers the
 * GPU reads pictures in (EGL's word for them, on the same node): what a
 * compositor is offered to draw the screen in.
 *
 * A Picture is the GpuPicture of VA-API: an NV12 surface of the device's,
 * read back into memory through an image. A Converter draws a surface —
 * RGB, as a screen's DMA-BUFs are imported, or NV12 — into NV12 pictures of
 * a pool of its own through the video processor (VAEntrypointVideoProc,
 * fixed-function hardware or the GPU's shaders), in the colour space asked
 * for and made smaller when asked.
 */

#include <va/va.h>

#include <cstdint>
#include <map>
#include <memory>
#include <vector>

#include "linux/dma_buf.h"
#include "ratcast/core/result.h"
#include "ratcast/core/time.h"
#include "ratcast/engine/video_frame.h"

namespace ratcast::vaapi {

class Device final : public GpuDevice {
public:
    /// The process's: on the first render node whose driver has a video
    /// processor, opened as first asked for and kept while anyone holds it.
    /// Unavailable where there is none.
    static Result<std::shared_ptr<Device>> shared();
    ~Device() override;
    Device(const Device&) = delete;
    Device& operator=(const Device&) = delete;

    GpuApi api() const noexcept override { return GpuApi::Vaapi; }

    VADisplay display() const noexcept { return display_; }

    /// The modifiers of DRM `fourcc` pictures (dma_buf.h) the GPU reads.
    std::vector<uint64_t> modifiers(uint32_t fourcc) const;

private:
    Device() = default;
    static Result<std::shared_ptr<Device>> open(int fd);

    int fd_ = -1;
    VADisplay display_ = nullptr;
    std::map<uint32_t, std::vector<uint64_t>> modifiers_;
};

class Picture final : public GpuPicture {
public:
    /// `surface`, an NV12 surface of `device`'s; `owner` is kept for as long
    /// as the picture is (a pool's slot, given back then). With no owner the
    /// picture owns the surface and destroys it.
    Picture(std::shared_ptr<Device> device, VASurfaceID surface,
            std::shared_ptr<const void> owner = nullptr) noexcept;
    ~Picture() override;

    const std::shared_ptr<GpuDevice>& device() const noexcept override { return device_; }
    Result<void> read(MutableVideoFrame& into) const override;

    const Device& vaapi() const noexcept { return static_cast<const Device&>(*device_); }
    VASurfaceID surface() const noexcept { return surface_; }

private:
    std::shared_ptr<GpuDevice> device_;
    VASurfaceID surface_;
    std::shared_ptr<const void> owner_;
};

/// The VA-API picture in `frame`, if that is what it carries.
const Picture* picture_of(const VideoFrame& frame) noexcept;

/// `picture`, NV12 in memory, copied into a surface of `device`'s.
Result<VideoFrame> upload(const std::shared_ptr<Device>& device, const VideoFrame& picture);

/// A new surface of `device`'s of `width` x `height` in `fourcc` (VA's:
/// VA_FOURCC_NV12, VA_FOURCC_BGRX); a surface the caller destroys.
Result<VASurfaceID> create_surface(const Device& device, uint32_t fourcc, uint32_t width,
                                   uint32_t height);

/// The picture in DMA-BUFs `picture` (XRGB8888 or ARGB8888) as a surface of
/// `device`'s, over the same memory; a surface the caller destroys.
/// Unsupported where the driver will not take it.
Result<VASurfaceID> import_dma_buf(const Device& device, const dmabuf::Picture& picture);

class Converter {
public:
    /// Pictures alive at once, at most: one with the source, one waiting to
    /// be encoded, one being encoded and the one kept for a keyframe, and a
    /// spare or two.
    static constexpr size_t kPictures = 6;

    /// A converter on `device`'s video processor; Unavailable where it has
    /// none.
    static Result<std::unique_ptr<Converter>> create(std::shared_ptr<Device> device);
    ~Converter();
    Converter(const Converter&) = delete;
    Converter& operator=(const Converter&) = delete;

    /// `region` of `in` — RGB at full range, or (`rgb` false) NV12 in
    /// `color_space` already — as an NV12 picture of `width` x `height`
    /// (even: made smaller where it is less) in `color_space`, captured at
    /// `time`, drawn by the time this returns; an empty frame when every
    /// picture of the pool is still held. RGB into BT.709 only: Unsupported
    /// for BT.601, which the CPU does right. Not thread-safe.
    Result<VideoFrame> convert(VASurfaceID in, bool rgb, dmabuf::Region region, uint32_t width,
                               uint32_t height, ColorSpace color_space, Timestamp time);

private:
    struct Pool;
    Converter() = default;

    std::shared_ptr<Device> device_;
    VAConfigID config_ = VA_INVALID_ID;
    VAContextID context_ = VA_INVALID_ID;
    std::shared_ptr<Pool> pool_;  ///< of the size asked last
};

}  // namespace ratcast::vaapi

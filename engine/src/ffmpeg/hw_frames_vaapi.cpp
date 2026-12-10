// FFmpeg's VAAPI frames on the engine's VA-API devices (linux/vaapi.h). The
// device context wraps the device's own display, which it keeps for as long
// as FFmpeg does; a picture of that device goes to the encoder as the surface
// it is — no copy — kept until the encoder lets it go. Decoders decode on the
// same device (hw_decoding.h), their surfaces handed out as its pictures.

#include <cstdint>
#include <map>
#include <mutex>
#include <vector>

#include "ffmpeg/hw_decoding.h"
#include "ffmpeg/hw_frames.h"

extern "C" {
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_vaapi.h>
}

#include "linux/vaapi.h"

#include "librats/util/logger.h"

namespace ratcast::av {
namespace {

VADisplay display_of(const AVBufferRef& frames) noexcept {
    const auto& context = *reinterpret_cast<const AVHWFramesContext*>(frames.data);
    return static_cast<const AVVAAPIDeviceContext*>(context.device_ctx->hwctx)->display;
}

/// A device context of FFmpeg's on `device`'s display, which it keeps.
Result<BufferRefPtr> device_context(std::shared_ptr<vaapi::Device> device) {
    BufferRefPtr device_ref(av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_VAAPI));
    if (!device_ref) return fail(Errc::Internal);
    auto& device_context = *reinterpret_cast<AVHWDeviceContext*>(device_ref->data);
    static_cast<AVVAAPIDeviceContext*>(device_context.hwctx)->display = device->display();
    device_context.user_opaque = new std::shared_ptr<vaapi::Device>(std::move(device));
    device_context.free = [](AVHWDeviceContext* context) {
        delete static_cast<std::shared_ptr<vaapi::Device>*>(context->user_opaque);
    };
    if (const int error = av_hwdevice_ctx_init(device_ref.get()); error < 0) {
        LOG_INFO("engine", "no VAAPI device for FFmpeg: " << describe(error));
        return fail(errc_of(error));
    }
    return device_ref;
}

/// The engine's device under one of device_context()'s; null under another.
std::shared_ptr<vaapi::Device> engine_device(const AVHWDeviceContext& context) {
    if (context.type != AV_HWDEVICE_TYPE_VAAPI || !context.user_opaque) return nullptr;
    return *static_cast<const std::shared_ptr<vaapi::Device>*>(context.user_opaque);
}

/// The profile a sender's stream of `codec` needs decoded at most.
VAProfile profile_of(Codec codec) noexcept {
    switch (codec) {
        case Codec::H264: return VAProfileH264High;
        case Codec::H265: return VAProfileHEVCMain;
        case Codec::AV1: return VAProfileAV1Profile0;
        default: return VAProfileNone;
    }
}

bool decodes(VADisplay display, VAProfile profile) {
    std::vector<VAEntrypoint> entrypoints(size_t(vaMaxNumEntrypoints(display)));
    int count = 0;
    if (vaQueryConfigEntrypoints(display, profile, entrypoints.data(), &count) !=
        VA_STATUS_SUCCESS) {
        return false;  // a profile the driver has not
    }
    for (int i = 0; i < count; ++i) {
        if (entrypoints[size_t(i)] == VAEntrypointVLD) return true;
    }
    return false;
}

/// FFmpeg's own decoder of `codec`, which decodes through VAAPI if it does.
const AVCodec* accelerated_decoder(Codec codec) noexcept {
    const AVCodec* decoder = avcodec_find_decoder(codec_id(codec));
    if (!decoder) return nullptr;
    for (int i = 0;; ++i) {
        const AVCodecHWConfig* config = avcodec_get_hw_config(decoder, i);
        if (!config) return nullptr;
        if (config->device_type == AV_HWDEVICE_TYPE_VAAPI &&
            (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX)) {
            return decoder;
        }
    }
}

}  // namespace

bool takes_hw_frames(const AVCodec& codec, const GpuDevice& device) noexcept {
    if (device.api() != GpuApi::Vaapi) return false;
    for (int i = 0;; ++i) {
        const AVCodecHWConfig* config = avcodec_get_hw_config(&codec, i);
        if (!config) return false;
        if (config->pix_fmt == AV_PIX_FMT_VAAPI &&
            (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_FRAMES_CTX)) {
            return true;
        }
    }
}

Result<BufferRefPtr> make_hw_frames(const std::shared_ptr<GpuDevice>& device, uint32_t width,
                                    uint32_t height) {
    if (device->api() != GpuApi::Vaapi) return fail(Errc::Unsupported);
    Result<BufferRefPtr> device_ref =
        device_context(std::static_pointer_cast<vaapi::Device>(device));
    if (!device_ref) return fail(device_ref.error());

    BufferRefPtr frames(av_hwframe_ctx_alloc(device_ref->get()));
    if (!frames) return fail(Errc::Internal);
    auto& frames_context = *reinterpret_cast<AVHWFramesContext*>(frames->data);
    frames_context.format = AV_PIX_FMT_VAAPI;
    frames_context.sw_format = AV_PIX_FMT_NV12;
    frames_context.width = int(width);
    frames_context.height = int(height);
    frames_context.initial_pool_size = 0;  // for pictures uploaded: grown as asked of
    if (const int error = av_hwframe_ctx_init(frames.get()); error < 0) {
        LOG_INFO("engine",
                 "no VAAPI frames of " << width << "x" << height << ": " << describe(error));
        return fail(errc_of(error));
    }
    return frames;
}

Result<void> fill_hw_frame(AVBufferRef& frames, const VideoFrame& picture, AVFrame& frame) {
    const vaapi::Picture* gpu = vaapi::picture_of(picture);
    if (!gpu || gpu->vaapi().display() != display_of(frames))
        return upload_hw_frame(frames, picture, frame);

    // The frame holds a copy of the VideoFrame, and through it the surface.
    auto* keep = new VideoFrame(picture);
    frame.buf[0] = av_buffer_create(
        reinterpret_cast<uint8_t*>(keep), sizeof *keep,
        [](void*, uint8_t* data) { delete reinterpret_cast<VideoFrame*>(data); }, nullptr, 0);
    if (!frame.buf[0]) {
        delete keep;
        return fail(Errc::Internal);
    }
    frame.hw_frames_ctx = av_buffer_ref(&frames);
    if (!frame.hw_frames_ctx) return fail(Errc::Internal);
    frame.format = AV_PIX_FMT_VAAPI;
    frame.width = int(picture.width());
    frame.height = int(picture.height());
    frame.data[3] = reinterpret_cast<uint8_t*>(uintptr_t(gpu->surface()));
    return {};
}

bool decodes_on_gpu(Codec codec) {
    static std::mutex mutex;
    static std::map<Codec, bool> known;
    std::lock_guard lock(mutex);
    if (const auto it = known.find(codec); it != known.end()) return it->second;

    bool on_gpu = false;
    const VAProfile profile = profile_of(codec);
    if (profile != VAProfileNone && accelerated_decoder(codec)) {
        if (Result<std::shared_ptr<vaapi::Device>> device = vaapi::Device::shared())
            on_gpu = decodes((*device)->display(), profile);
    }
    known.emplace(codec, on_gpu);
    return on_gpu;
}

Result<BufferRefPtr> hw_decoding_device(Codec codec) {
    if (!decodes_on_gpu(codec)) return fail(Errc::Unavailable);
    Result<std::shared_ptr<vaapi::Device>> device = vaapi::Device::shared();
    if (!device) return fail(device.error());
    return device_context(std::move(*device));
}

std::optional<VideoFrame> take_hw_picture(AVFrame& frame, uint32_t width, uint32_t height,
                                          Timestamp capture_time, bool gpu) {
    if (frame.format != AV_PIX_FMT_VAAPI || !frame.hw_frames_ctx) return std::nullopt;
    const auto& frames = *reinterpret_cast<const AVHWFramesContext*>(frame.hw_frames_ctx->data);

    if (std::shared_ptr<vaapi::Device> device = engine_device(*frames.device_ctx);
        gpu && device && frames.sw_format == AV_PIX_FMT_NV12) {
        const auto surface = static_cast<VASurfaceID>(reinterpret_cast<uintptr_t>(frame.data[3]));
        // Decoded by the time it is handed out, as the converter's pictures
        // are: whoever draws it waits for nothing (a view, on its render
        // thread), and the wait is this thread's, the CPU idle meanwhile.
        if (vaSyncSurface(device->display(), surface) != VA_STATUS_SUCCESS) return std::nullopt;
        const ColorSpace colors = color_space(frame);
        std::shared_ptr<AVFrame> owner(av_frame_alloc(), FrameDeleter{});
        if (!owner) return std::nullopt;
        av_frame_move_ref(owner.get(), &frame);
        return VideoFrame(
            PixelFormat::NV12, width, height,
            std::make_shared<vaapi::Picture>(std::move(device), surface, std::move(owner)),
            capture_time, colors);
    }

    // Read into memory: NV12 as the surface is; another layout as FFmpeg
    // reads it (none the engine takes, but said so by take_picture()).
    FramePtr copy(av_frame_alloc());
    if (!copy) return std::nullopt;
    if (frames.sw_format == AV_PIX_FMT_NV12) copy->format = AV_PIX_FMT_NV12;
    if (const int error = av_hwframe_transfer_data(copy.get(), &frame, 0); error < 0) {
        LOG_WARN("engine", "a decoded picture cannot be read from VAAPI: " << describe(error));
        return std::nullopt;
    }
    av_frame_copy_props(copy.get(), &frame);
    av_frame_unref(&frame);
    return take_picture(*copy, width, height, capture_time);
}

}  // namespace ratcast::av

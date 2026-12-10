// Hardware frames as FFmpeg's own API makes them, whatever the graphics API:
// a device opened by FFmpeg for an encoder that takes nothing but its frames,
// and pictures uploaded into frames.

#include "ffmpeg/hw_frames.h"

extern "C" {
#include <libavutil/hwcontext.h>
}

#include "ratcast/engine/video_convert.h"

#include "librats/util/logger.h"

namespace ratcast::av {

Result<BufferRefPtr> make_own_hw_frames(const AVCodec& codec, uint32_t width, uint32_t height) {
    const AVCodecHWConfig* config = nullptr;
    for (int i = 0; (config = avcodec_get_hw_config(&codec, i)); ++i) {
        if (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_FRAMES_CTX) break;
    }
    if (!config) return fail(Errc::Unsupported);
    const char* kind = av_hwdevice_get_type_name(config->device_type);

    AVBufferRef* device = nullptr;
    if (const int error = av_hwdevice_ctx_create(&device, config->device_type, nullptr, nullptr, 0);
        error < 0) {
        LOG_INFO("engine", "no " << kind << " device: " << describe(error));
        return fail(errc_of(error));
    }
    const BufferRefPtr device_ref(device);

    BufferRefPtr frames(av_hwframe_ctx_alloc(device_ref.get()));
    if (!frames) return fail(Errc::Internal);
    auto& context = *reinterpret_cast<AVHWFramesContext*>(frames->data);
    context.format = config->pix_fmt;
    context.sw_format = AV_PIX_FMT_NV12;
    context.width = int(width);
    context.height = int(height);
    context.initial_pool_size = 0;  // grown as frames are asked of it
    if (const int error = av_hwframe_ctx_init(frames.get()); error < 0) {
        LOG_INFO("engine", "no " << kind << " frames of " << width << "x" << height << ": "
                                 << describe(error));
        return fail(errc_of(error));
    }
    return frames;
}

Result<void> upload_hw_frame(AVBufferRef& frames, const VideoFrame& picture, AVFrame& frame) {
    Result<VideoFrame> nv12 = picture.format() == PixelFormat::NV12 && !picture.gpu()
                                  ? Result<VideoFrame>(picture)
                                  : convert_frame(picture, PixelFormat::NV12);
    if (!nv12) return fail(nv12.error());
    FramePtr source(av_frame_alloc());
    if (!source) return fail(Errc::Internal);
    source->format = AV_PIX_FMT_NV12;
    source->width = int(nv12->width());
    source->height = int(nv12->height());
    for (size_t i = 0; i < nv12->plane_count(); ++i) {
        source->data[i] = const_cast<uint8_t*>(nv12->plane(i).data);
        source->linesize[i] = int(nv12->plane(i).stride);
    }

    if (const int error = av_hwframe_get_buffer(&frames, &frame, 0); error < 0) {
        LOG_WARN("engine", "no GPU frame free: " << describe(error));
        return fail(errc_of(error));
    }
    if (const int error = av_hwframe_transfer_data(&frame, source.get(), 0); error < 0) {
        LOG_WARN("engine", "a picture would not upload: " << describe(error));
        return fail(errc_of(error));
    }
    return {};
}

}  // namespace ratcast::av

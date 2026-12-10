// Video decoding through FFmpeg's libavcodec, set up for live input: slice
// threads only (frame threads hold back a frame per thread), no reordering
// delay, every picture out as soon as its frame went in. On the GPU where it
// decodes the codec (hw_decoding.h): FFmpeg's own decoder parsing, the GPU
// decoding, the CPU's taking over should the GPU refuse the stream.

#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "ffmpeg/av.h"
#include "ffmpeg/hw_decoding.h"
#include "ratcast/engine/video_codec.h"
#include "video/codec_backend.h"

#include "librats/util/logger.h"

namespace ratcast {
namespace {

/// Pictures of a GPU decoder's that may be held outside it at once, beyond
/// those it keeps for reference: the one being drawn, the one waiting to be,
/// and one on its way there. Its surfaces are made as it opens, no more.
constexpr int kHeldOutside = 3;

class FfmpegVideoDecoder final : public VideoDecoder {
public:
    FfmpegVideoDecoder(av::CodecContextPtr context, std::string name, bool gpu)
        : context_(std::move(context)),
          info_{std::move(name)},
          gpu_(gpu),
          packet_(av_packet_alloc()),
          frame_(av_frame_alloc()) {}

    bool valid() const noexcept { return packet_ && frame_; }

    const VideoDecoderInfo& info() const noexcept override { return info_; }

    Result<void> decode(const EncodedFrame& frame, Sink sink) override {
        // Copied into a packet of FFmpeg's own, which brings the zeroed
        // padding its bitstream readers may read into.
        const size_t size = frame.payload.size();
        if (av_new_packet(packet_.get(), static_cast<int>(size)) < 0) return fail(Errc::Internal);
        if (size > 0) std::memcpy(packet_->data, frame.payload.data(), size);
        packet_->pts = frame.info.capture_time.time_since_epoch().count();
        if (frame.info.keyframe) packet_->flags |= AV_PKT_FLAG_KEY;

        const int error = avcodec_send_packet(context_.get(), packet_.get());
        av_packet_unref(packet_.get());
        if (error < 0) {
            LOG_DEBUG("engine", info_.name << " refused frame " << frame.info.number << ": "
                                           << av::describe(error));
            return fail(av::errc_of(error));
        }
        return drain(sink);
    }

private:
    Result<void> drain(Sink sink) {
        for (;;) {
            const int error = avcodec_receive_frame(context_.get(), frame_.get());
            if (error == AVERROR(EAGAIN) || error == AVERROR_EOF) return {};
            if (error < 0) return fail(av::errc_of(error));

            // The picture stays in FFmpeg's buffers; the VideoFrame holds a
            // reference to them.
            const int64_t pts = frame_->best_effort_timestamp != AV_NOPTS_VALUE
                                    ? frame_->best_effort_timestamp
                                    : frame_->pts;
            const auto width = static_cast<uint32_t>(frame_->width);
            const auto height = static_cast<uint32_t>(frame_->height);
            const Timestamp time{Duration{pts}};
            std::optional<VideoFrame> picture;
            if (frame_->hw_frames_ctx) {
                picture = av::take_hw_picture(*frame_, width, height, time, gpu_);
                if (!picture) {
                    av_frame_unref(frame_.get());
                    return fail(Errc::Internal);
                }
            } else {
                if (context_->hw_device_ctx && !told_software_) {
                    LOG_INFO("engine", info_.name << " decodes this stream on the CPU");
                    told_software_ = true;
                }
                picture = av::take_picture(*frame_, width, height, time);
            }
            if (!picture) {
                LOG_WARN("engine", info_.name << " produced pixel format " << frame_->format
                                              << ", which the engine does not handle");
                av_frame_unref(frame_.get());
                return fail(Errc::Unsupported);
            }
            sink(std::move(*picture));
        }
    }

    av::CodecContextPtr context_;
    VideoDecoderInfo info_;
    bool gpu_;                    ///< a GPU's pictures kept where they are
    bool told_software_ = false;  ///< that the GPU took no part
    av::PacketPtr packet_;
    av::FramePtr frame_;
};

/// A decoder of `codec`'s, decoding on `device` (an hw_device_ctx) if given.
Result<std::unique_ptr<VideoDecoder>> open_decoder(const AVCodec& codec,
                                                   const VideoDecoderConfig& config,
                                                   AVBufferRef* device = nullptr) {
    av::CodecContextPtr context(avcodec_alloc_context3(&codec));
    if (!context) return fail(Errc::Internal);
    std::string name = codec.name;
    if (device) {
        // FFmpeg's default get_format picks the device's frames.
        context->hw_device_ctx = av_buffer_ref(device);
        if (!context->hw_device_ctx) return fail(Errc::Internal);
        context->extra_hw_frames = config.gpu ? kHeldOutside : 1;
        name += " (" +
                std::string(av_hwdevice_get_type_name(
                    reinterpret_cast<AVHWDeviceContext*>(device->data)->type)) +
                ")";
    }
    context->pkt_timebase = av::kMicroseconds;
    context->flags |= AV_CODEC_FLAG_LOW_DELAY;
    context->thread_type = FF_THREAD_SLICE;
    context->thread_count = 0;

    if (!config.codec_config.empty()) {
        const size_t size = config.codec_config.size();
        context->extradata = static_cast<uint8_t*>(av_mallocz(size + AV_INPUT_BUFFER_PADDING_SIZE));
        if (!context->extradata) return fail(Errc::Internal);
        std::memcpy(context->extradata, config.codec_config.data(), size);
        context->extradata_size = static_cast<int>(size);
    }

    av::Dictionary options;
    options.set("max_frame_delay", "1");  // libdav1d: no frames held back for its threads
    const int error = avcodec_open2(context.get(), &codec, options.get());
    if (error < 0) {
        LOG_INFO("engine", "decoder " << name << " cannot open: " << av::describe(error));
        return fail(Errc::Unavailable);
    }

    auto decoder =
        std::make_unique<FfmpegVideoDecoder>(std::move(context), std::move(name), config.gpu);
    if (!decoder->valid()) return fail(Errc::Internal);
    return std::unique_ptr<VideoDecoder>(std::move(decoder));
}

}  // namespace

namespace backend {

Result<std::unique_ptr<VideoDecoder>> open_video_decoder(const VideoDecoderConfig& config) {
    if (config.hardware) {
        // FFmpeg's own decoder, which hands the GPU the decoding (AV1's
        // decodes nothing without it).
        const AVCodec* codec = avcodec_find_decoder(av::codec_id(config.codec));
        Result<av::BufferRefPtr> device = av::hw_decoding_device(config.codec);
        if (codec && device) {
            Result<std::unique_ptr<VideoDecoder>> decoder =
                open_decoder(*codec, config, device->get());
            if (decoder) {
                LOG_INFO("engine", "video decoder: " << (*decoder)->info().name);
                return decoder;
            }
        }
    }
    const AVCodec* codec = av::find_decoder(av::codec_id(config.codec));
    if (!codec) return fail(Errc::Unavailable);
    Result<std::unique_ptr<VideoDecoder>> decoder = open_decoder(*codec, config);
    if (decoder) LOG_INFO("engine", "video decoder: " << codec->name);
    return decoder;
}

bool decodes_in_hardware(Codec codec) { return av::decodes_on_gpu(codec); }

std::vector<Codec> video_decoders() {
    std::vector<Codec> codecs;
    for (const Codec codec : {Codec::AV1, Codec::H265, Codec::H264}) {
        if (av::find_decoder(av::codec_id(codec))) codecs.push_back(codec);
    }
    return codecs;
}

}  // namespace backend
}  // namespace ratcast

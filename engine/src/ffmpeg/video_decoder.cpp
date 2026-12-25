// Video decoding through FFmpeg's libavcodec, set up for live input: slice
// threads only (frame threads hold back a frame per thread), no reordering
// delay, every picture out as soon as its frame went in. On the GPU where it
// decodes the codec (hw_decoding.h): FFmpeg's own decoder parsing, the GPU
// decoding, the CPU's taking over at a keyframe the GPU does not decode.

#include <cstring>
#include <memory>
#include <optional>
#include <string>
#include <utility>

#include "ffmpeg/av.h"
#include "ffmpeg/hw_decoding.h"
#include "ratcast/engine/video_codec.h"
#include "ratcast/log.h"
#include "video/codec_backend.h"

namespace ratcast {
namespace {

/// Surfaces of a GPU decoder's that may be held outside it at once, beyond
/// those it keeps for reference, where its pictures are those surfaces: the
/// one being drawn, the one waiting to be, and one on its way there. They are
/// made as it opens, no more.
constexpr int kHeldOutside = 3;

/// A decoder of FFmpeg's, open, and what the engine calls it.
struct OpenDecoder {
    av::CodecContextPtr context;
    std::string name;  ///< "libdav1d", "hevc (d3d11va)"
};

/// `codec`'s decoder, decoding on `gpu`'s device if given.
Result<OpenDecoder> open_decoder(const AVCodec& codec, const VideoDecoderConfig& config,
                                 const av::HwDecoding* gpu = nullptr) {
    av::CodecContextPtr context(avcodec_alloc_context3(&codec));
    if (!context) return fail(Errc::Internal);
    std::string name = codec.name;
    if (gpu) {
        // FFmpeg's default get_format picks the device's frames.
        context->hw_device_ctx = av_buffer_ref(gpu->device.get());
        if (!context->hw_device_ctx) return fail(Errc::Internal);
        context->extra_hw_frames = config.gpu && gpu->hands_out_surfaces ? kHeldOutside : 1;
        name += " (" +
                std::string(av_hwdevice_get_type_name(
                    reinterpret_cast<AVHWDeviceContext*>(gpu->device->data)->type)) +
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
    LOG_INFO("engine", "video decoder: " << name);
    return OpenDecoder{std::move(context), std::move(name)};
}

/// The GPU's decoder of `config.codec`; Unavailable where it has none.
Result<OpenDecoder> open_gpu_decoder(const VideoDecoderConfig& config) {
    const Result<av::HwDecoding> gpu = av::hw_decoding(config.codec);
    if (!gpu) return fail(gpu.error());
    return open_decoder(*gpu->decoder, config, &*gpu);
}

/// The CPU's decoder of `config.codec`; Unavailable if this build has none.
Result<OpenDecoder> open_cpu_decoder(const VideoDecoderConfig& config) {
    const AVCodec* codec = av::find_decoder(av::codec_id(config.codec));
    if (!codec) return fail(Errc::Unavailable);
    return open_decoder(*codec, config);
}

class FfmpegVideoDecoder final : public VideoDecoder {
public:
    FfmpegVideoDecoder(OpenDecoder decoder, VideoDecoderConfig config)
        : decoder_(std::move(decoder.context)),
          info_{std::move(decoder.name)},
          config_(std::move(config)),
          packet_(av_packet_alloc()),
          frame_(av_frame_alloc()) {}

    bool valid() const noexcept { return packet_ && frame_; }

    const VideoDecoderInfo& info() const noexcept override { return info_; }

    Result<void> decode(const EncodedFrame& frame, Sink sink) override {
        const Result<void> decoded = decode(*decoder_, frame, sink);
        // On the GPU no longer, or never for this stream (a size it does not
        // take, a driver that decodes nothing): others start at a keyframe,
        // which a frame that fails is answered with.
        if (decoded || !decoder_->hw_device_ctx || !frame.info.keyframe) return decoded;
        if (av::is_lost(*decoder_->hw_device_ctx) &&
            take_over(open_gpu_decoder(config_), frame, sink))
            return {};
        if (take_over(open_cpu_decoder(config_), frame, sink)) return {};
        return decoded;  // the frame's own fault: the decoder stays
    }

private:
    /// `other` in the decoder's place, if it decodes keyframe `frame`.
    bool take_over(Result<OpenDecoder> other, const EncodedFrame& frame, Sink sink) {
        if (!other || !decode(*other->context, frame, sink)) return false;
        LOG_WARN("engine", info_.name << " does not decode this stream here: " << other->name
                                      << " in its place");
        decoder_ = std::move(other->context);
        info_.name = std::move(other->name);
        return true;
    }

    Result<void> decode(AVCodecContext& decoder, const EncodedFrame& frame, Sink sink) {
        // Copied into a packet of FFmpeg's own, which brings the zeroed
        // padding its bitstream readers may read into.
        const size_t size = frame.payload.size();
        if (av_new_packet(packet_.get(), static_cast<int>(size)) < 0) return fail(Errc::Internal);
        if (size > 0) std::memcpy(packet_->data, frame.payload.data(), size);
        packet_->pts = frame.info.capture_time.time_since_epoch().count();
        if (frame.info.keyframe) packet_->flags |= AV_PKT_FLAG_KEY;

        const int error = avcodec_send_packet(&decoder, packet_.get());
        av_packet_unref(packet_.get());
        if (error < 0) {
            LOG_DEBUG("engine", decoder.codec->name << " refused frame " << frame.info.number
                                                    << ": " << av::describe(error));
            return fail(av::errc_of(error));
        }
        return drain(decoder, sink);
    }

    Result<void> drain(AVCodecContext& decoder, Sink sink) {
        for (;;) {
            const int error = avcodec_receive_frame(&decoder, frame_.get());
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
                picture = av::take_hw_picture(*frame_, width, height, time, config_.gpu);
                if (!picture) {
                    av_frame_unref(frame_.get());
                    return fail(Errc::Internal);
                }
            } else {
                if (decoder.hw_device_ctx && !told_software_) {
                    LOG_INFO("engine", decoder.codec->name << " decodes this stream on the CPU");
                    told_software_ = true;
                }
                picture = av::take_picture(*frame_, width, height, time);
            }
            if (!picture) {
                LOG_WARN("engine", decoder.codec->name << " produced pixel format "
                                                       << frame_->format
                                                       << ", which the engine does not handle");
                av_frame_unref(frame_.get());
                return fail(Errc::Unsupported);
            }
            sink(std::move(*picture));
        }
    }

    av::CodecContextPtr decoder_;
    VideoDecoderInfo info_;
    VideoDecoderConfig config_;
    bool told_software_ = false;  ///< that the GPU took no part
    av::PacketPtr packet_;
    av::FramePtr frame_;
};

}  // namespace

namespace backend {

Result<std::unique_ptr<VideoDecoder>> open_video_decoder(const VideoDecoderConfig& config) {
    Result<OpenDecoder> opened =
        config.hardware ? open_gpu_decoder(config) : Result<OpenDecoder>(fail(Errc::Unavailable));
    if (!opened) opened = open_cpu_decoder(config);
    if (!opened) return fail(opened.error());
    auto decoder = std::make_unique<FfmpegVideoDecoder>(std::move(*opened), config);
    if (!decoder->valid()) return fail(Errc::Internal);
    return std::unique_ptr<VideoDecoder>(std::move(decoder));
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

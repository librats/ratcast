// Encoded frames into Matroska or Ogg through libavformat, as they are. The
// pictures' parameter sets come from their first keyframe (FFmpeg's
// extract_extradata), in Annex B or as OBUs, which is what the Matroska muxer
// turns into avcC / hvcC / av1C, the frames into its own format with them.

#include "ratcast/engine/media_writer.h"

#include <algorithm>
#include <array>
#include <cstring>

#include "ffmpeg/av.h"

extern "C" {
#include <libavcodec/bsf.h>
#include <libavformat/avformat.h>
}

#include "librats/util/logger.h"

namespace ratcast {
namespace {

struct FormatContextDeleter {
    void operator()(AVFormatContext* context) const noexcept {
        if (context->pb) avio_closep(&context->pb);
        avformat_free_context(context);
    }
};
struct BsfDeleter {
    void operator()(AVBSFContext* context) const noexcept { av_bsf_free(&context); }
};
using FormatContextPtr = std::unique_ptr<AVFormatContext, FormatContextDeleter>;
using BsfPtr = std::unique_ptr<AVBSFContext, BsfDeleter>;

constexpr AVRational kOpusRate{1, 48'000};

/// The OpusHead an Ogg or Matroska file's Opus track begins with (RFC 7845):
/// channel mapping family 0, one or two channels.
std::array<uint8_t, 19> opus_head(const MediaWriterAudio& audio) {
    std::array<uint8_t, 19> head{};
    std::memcpy(head.data(), "OpusHead", 8);
    head[8] = 1;  // version
    head[9] = audio.format.channels;
    head[10] = uint8_t(audio.pre_skip & 0xff);
    head[11] = uint8_t(audio.pre_skip >> 8);
    const uint32_t rate = audio.format.sample_rate;
    for (int i = 0; i < 4; ++i) head[12 + i] = uint8_t(rate >> (8 * i));
    // Output gain 0, mapping family 0: what is left is zero.
    return head;
}

/// The parameter sets in `keyframe`, as FFmpeg's extract_extradata finds them.
Result<std::vector<uint8_t>> parameter_sets(AVCodecID codec, std::span<const uint8_t> keyframe) {
    const AVBitStreamFilter* filter = av_bsf_get_by_name("extract_extradata");
    if (!filter) return fail(Errc::Unavailable);
    AVBSFContext* raw = nullptr;
    if (av_bsf_alloc(filter, &raw) < 0) return fail(Errc::Internal);
    BsfPtr bsf(raw);
    bsf->par_in->codec_id = codec;
    bsf->par_in->codec_type = AVMEDIA_TYPE_VIDEO;
    if (av_bsf_init(bsf.get()) < 0) return fail(Errc::Internal);

    av::PacketPtr packet(av_packet_alloc());
    if (!packet || av_new_packet(packet.get(), int(keyframe.size())) < 0) {
        return fail(Errc::Internal);
    }
    std::memcpy(packet->data, keyframe.data(), keyframe.size());
    packet->flags |= AV_PKT_FLAG_KEY;
    if (av_bsf_send_packet(bsf.get(), packet.get()) < 0 ||
        av_bsf_receive_packet(bsf.get(), packet.get()) < 0) {
        return fail(Errc::Malformed);
    }
    size_t size = 0;
    const uint8_t* data = av_packet_get_side_data(packet.get(), AV_PKT_DATA_NEW_EXTRADATA, &size);
    if (!data || size == 0) return fail(Errc::Malformed);
    return std::vector<uint8_t>(data, data + size);
}

/// A copy of `bytes` in FFmpeg's memory, padded as it wants extradata.
uint8_t* extradata_of(std::span<const uint8_t> bytes) {
    auto* data = static_cast<uint8_t*>(av_mallocz(bytes.size() + AV_INPUT_BUFFER_PADDING_SIZE));
    if (data) std::memcpy(data, bytes.data(), bytes.size());
    return data;
}

class FfmpegMediaWriter final : public MediaWriter {
public:
    FfmpegMediaWriter(MediaWriterConfig config, FormatContextPtr format, AVStream* video,
                      AVStream* audio)
        : config_(std::move(config)), format_(std::move(format)), video_(video), audio_(audio) {}

    ~FfmpegMediaWriter() override { (void)finish(); }

    Result<void> open() {
        // Sound alone: nothing to wait for.
        if (!video_) return write_header();
        return {};
    }

    Result<void> write_video(std::span<const uint8_t> frame, Timestamp pts,
                             bool keyframe) override {
        if (!video_ || closed_) return fail(Errc::InvalidArgument);
        if (failed_) return fail(*failed_);
        if (!header_) {
            if (!keyframe) return fail(Errc::InvalidArgument);
            Result<std::vector<uint8_t>> sets = parameter_sets(video_->codecpar->codec_id, frame);
            if (!sets) {
                LOG_WARN("engine", "recording " << config_.path
                                                << ": no parameter sets in the first keyframe");
                return fail(sets.error());
            }
            video_->codecpar->extradata = extradata_of(*sets);
            if (!video_->codecpar->extradata) return fail(Errc::Internal);
            video_->codecpar->extradata_size = int(sets->size());
            origin_ = pts;
            if (Result<void> written = write_header(); !written) return written;
        }
        return write(*video_, last_video_, frame, pts, Duration{}, keyframe);
    }

    Result<void> write_audio(std::span<const uint8_t> frame, Timestamp pts,
                             Duration duration) override {
        if (!audio_ || closed_ || !header_) return fail(Errc::InvalidArgument);
        if (failed_) return fail(*failed_);
        if (!origin_) origin_ = pts;
        if (pts < *origin_) return fail(Errc::InvalidArgument);
        return write(*audio_, last_audio_, frame, pts, duration, true);
    }

    Result<void> finish() override {
        if (closed_) return outcome();
        closed_ = true;
        if (header_ && !failed_) {
            if (const int error = av_write_trailer(format_.get()); error < 0) {
                LOG_WARN("engine", "recording " << config_.path
                                                << ": cannot finish it: " << av::describe(error));
                failed_ = Errc::Internal;
            }
        }
        if (format_->pb) {
            bytes_ = uint64_t(std::max<int64_t>(avio_tell(format_->pb), 0));
            avio_closep(&format_->pb);
        }
        return outcome();
    }

    uint64_t bytes() const noexcept override {
        return closed_ || !format_->pb ? bytes_
                                       : uint64_t(std::max<int64_t>(avio_tell(format_->pb), 0));
    }

private:
    Result<void> outcome() const {
        if (failed_) return fail(*failed_);
        return {};
    }

    Result<void> write_header() {
        if (const int error = avformat_write_header(format_.get(), nullptr); error < 0) {
            LOG_WARN("engine",
                     "recording " << config_.path << ": cannot begin it: " << av::describe(error));
            failed_ = Errc::Internal;
            return fail(Errc::Internal);
        }
        header_ = true;
        return {};
    }

    Result<void> write(AVStream& stream, std::optional<int64_t>& last,
                       std::span<const uint8_t> frame, Timestamp pts, Duration duration,
                       bool keyframe) {
        av::PacketPtr packet(av_packet_alloc());
        if (!packet || av_new_packet(packet.get(), int(frame.size())) < 0) {
            return fail(Errc::Internal);
        }
        std::memcpy(packet->data, frame.data(), frame.size());
        // Microseconds from the file's start, each track's rising: a clock
        // that stood still for a frame moves it on by one.
        int64_t at = (pts - *origin_).count();
        if (last && at <= *last) at = *last + 1;
        last = at;
        packet->pts = packet->dts = at;
        packet->duration = duration.count();
        packet->time_base = av::kMicroseconds;
        if (keyframe) packet->flags |= AV_PKT_FLAG_KEY;
        packet->stream_index = stream.index;
        av_packet_rescale_ts(packet.get(), av::kMicroseconds, stream.time_base);
        if (const int error = av_interleaved_write_frame(format_.get(), packet.get()); error < 0) {
            LOG_WARN("engine",
                     "recording " << config_.path << ": cannot write: " << av::describe(error));
            failed_ = Errc::Internal;
            return fail(Errc::Internal);
        }
        return {};
    }

    const MediaWriterConfig config_;
    FormatContextPtr format_;
    AVStream* const video_;
    AVStream* const audio_;
    bool header_ = false;
    bool closed_ = false;
    std::optional<Errc> failed_;
    std::optional<Timestamp> origin_;  ///< the file's time 0
    std::optional<int64_t> last_video_;
    std::optional<int64_t> last_audio_;
    uint64_t bytes_ = 0;  ///< once closed
};

}  // namespace

Result<std::unique_ptr<MediaWriter>> open_media_writer(const MediaWriterConfig& config) {
    if (!config.video && !config.audio) return fail(Errc::InvalidArgument);
    if (config.video && (config.container != MediaContainer::Matroska ||
                         media_kind_of(config.video->codec) != MediaKind::Video ||
                         config.video->width == 0 || config.video->height == 0)) {
        return fail(Errc::InvalidArgument);
    }
    if (config.audio &&
        (config.audio->codec != Codec::Opus || config.audio->format.channels < 1 ||
         config.audio->format.channels > 2 || config.audio->format.sample_rate == 0)) {
        return fail(Errc::InvalidArgument);
    }

    const char* name = config.container == MediaContainer::Matroska ? "matroska" : "ogg";
    AVFormatContext* raw = nullptr;
    if (avformat_alloc_output_context2(&raw, nullptr, name, config.path.c_str()) < 0 || !raw) {
        return fail(Errc::Unavailable);
    }
    FormatContextPtr format(raw);

    AVStream* video = nullptr;
    if (config.video) {
        video = avformat_new_stream(format.get(), nullptr);
        if (!video) return fail(Errc::Internal);
        video->codecpar->codec_type = AVMEDIA_TYPE_VIDEO;
        video->codecpar->codec_id = av::codec_id(config.video->codec);
        video->codecpar->width = int(config.video->width);
        video->codecpar->height = int(config.video->height);
        video->time_base = av::kMicroseconds;
        if (config.video->frame_rate_num != 0 && config.video->frame_rate_den != 0) {
            video->avg_frame_rate = {int(config.video->frame_rate_num),
                                     int(config.video->frame_rate_den)};
        }
    }
    AVStream* audio = nullptr;
    if (config.audio) {
        audio = avformat_new_stream(format.get(), nullptr);
        if (!audio) return fail(Errc::Internal);
        audio->codecpar->codec_type = AVMEDIA_TYPE_AUDIO;
        audio->codecpar->codec_id = AV_CODEC_ID_OPUS;
        av_channel_layout_default(&audio->codecpar->ch_layout, config.audio->format.channels);
        audio->codecpar->sample_rate = 48'000;  // what Opus decodes at, whatever went in
        audio->codecpar->initial_padding = config.audio->pre_skip;
        const std::array<uint8_t, 19> head = opus_head(*config.audio);
        audio->codecpar->extradata = extradata_of(head);
        if (!audio->codecpar->extradata) return fail(Errc::Internal);
        audio->codecpar->extradata_size = int(head.size());
        audio->time_base = kOpusRate;
    }

    if (const int error = avio_open(&format->pb, config.path.c_str(), AVIO_FLAG_WRITE); error < 0) {
        LOG_WARN("engine", "cannot make " << config.path << ": " << av::describe(error));
        return fail(Errc::Unavailable);
    }
    auto writer = std::make_unique<FfmpegMediaWriter>(config, std::move(format), video, audio);
    if (Result<void> opened = writer->open(); !opened) return fail(opened.error());
    return std::unique_ptr<MediaWriter>(std::move(writer));
}

}  // namespace ratcast

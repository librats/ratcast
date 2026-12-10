// What FFmpeg provides, in a build without it: there is nothing to open.

#include "about/libraries_backend.h"
#include "ratcast/engine/file_source.h"
#include "ratcast/engine/media_writer.h"
#include "ratcast/engine/video_convert.h"
#include "video/codec_backend.h"

namespace ratcast {

Result<std::unique_ptr<FileSource>> open_file_source(const FileSourceOptions&, Clock&) {
    return fail(Errc::Unavailable);
}

Result<std::unique_ptr<MediaWriter>> open_media_writer(const MediaWriterConfig&) {
    return fail(Errc::Unavailable);
}

struct FrameScaler::State {};

FrameScaler::FrameScaler() = default;

FrameScaler::~FrameScaler() = default;

Result<VideoFrame> FrameScaler::scale(const VideoFrame&, uint32_t, uint32_t) {
    return fail(Errc::Unavailable);
}

}  // namespace ratcast

namespace ratcast::backend {

std::vector<std::string> video_encoder_candidates(Codec) { return {}; }

Result<std::unique_ptr<VideoEncoder>> open_video_encoder(const VideoEncoderConfig&) {
    return fail(Errc::Unavailable);
}

Result<std::unique_ptr<VideoDecoder>> open_video_decoder(const VideoDecoderConfig&) {
    return fail(Errc::Unavailable);
}

std::vector<Codec> video_decoders() { return {}; }

bool decodes_in_hardware(Codec) { return false; }

void set_codec_logging(bool) {}

std::string codec_library() { return "no FFmpeg"; }

}  // namespace ratcast::backend

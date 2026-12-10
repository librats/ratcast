// No device FFmpeg decodes on here: every decoder is the CPU's.

#include "ffmpeg/hw_decoding.h"

namespace ratcast::av {

bool decodes_on_gpu(Codec) { return false; }

Result<BufferRefPtr> hw_decoding_device(Codec) { return fail(Errc::Unavailable); }

std::optional<VideoFrame> take_hw_picture(AVFrame&, uint32_t, uint32_t, Timestamp, bool) {
    return std::nullopt;
}

}  // namespace ratcast::av

#pragma once

/**
 * @file av.h
 * @brief What every FFmpeg-facing file needs: ownership, errors, formats.
 */

#include <memory>
#include <optional>
#include <string>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/dict.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
#include <libavutil/pixfmt.h>
}

#include "ratcast/core/result.h"
#include "ratcast/engine/video_frame.h"
#include "ratcast/stream/stream_description.h"

namespace ratcast::av {

struct CodecContextDeleter {
    void operator()(AVCodecContext* context) const noexcept { avcodec_free_context(&context); }
};
struct FrameDeleter {
    void operator()(AVFrame* frame) const noexcept { av_frame_free(&frame); }
};
struct PacketDeleter {
    void operator()(AVPacket* packet) const noexcept { av_packet_free(&packet); }
};

using CodecContextPtr = std::unique_ptr<AVCodecContext, CodecContextDeleter>;
using FramePtr = std::unique_ptr<AVFrame, FrameDeleter>;
using PacketPtr = std::unique_ptr<AVPacket, PacketDeleter>;

/// Options for avcodec_open2(), freed with it.
class Dictionary {
public:
    Dictionary() = default;
    Dictionary(const Dictionary&) = delete;
    Dictionary& operator=(const Dictionary&) = delete;
    ~Dictionary() { av_dict_free(&dict_); }

    void set(const char* key, const char* value) { av_dict_set(&dict_, key, value, 0); }
    void set(const char* key, const std::string& value) { set(key, value.c_str()); }
    AVDictionary** get() noexcept { return &dict_; }

private:
    AVDictionary* dict_ = nullptr;
};

/// FFmpeg's description of `error`, for the log.
std::string describe(int error);

/// The failure an FFmpeg error code amounts to.
Errc errc_of(int error) noexcept;

AVCodecID codec_id(Codec codec) noexcept;

/// The decoder to use for `id`: FFmpeg's own, except for AV1, whose own
/// decodes only through a hardware accelerator — libdav1d instead.
const AVCodec* find_decoder(AVCodecID id) noexcept;

/// FFmpeg's own decoder for `id`, which hands the decoding to a device of
/// `type` given it (hw_device_ctx); null if this build has none. Not always
/// the one FFmpeg names first: for AV1 that is libdav1d, the CPU's.
const AVCodec* find_accelerated_decoder(AVCodecID id, AVHWDeviceType type) noexcept;

AVPixelFormat pixel_format(PixelFormat format) noexcept;
std::optional<PixelFormat> pixel_format(AVPixelFormat format) noexcept;

/// Signal `color_space` in what an encoder writes (BT.709 primaries and
/// transfer, as ColorMatrix promises).
void set_color_space(AVCodecContext& context, ColorSpace color_space) noexcept;

/// The colour space of a decoded picture; what the stream leaves unspecified
/// is taken to be ColorSpace{}'s.
ColorSpace color_space(const AVFrame& frame) noexcept;

/// The top-left `width` x `height` of the picture in `frame`, as a VideoFrame
/// that shares FFmpeg's buffers: the reference moves out of `frame`. Nullopt,
/// with `frame` left as it was, for a pixel format the engine does not handle.
std::optional<VideoFrame> take_picture(AVFrame& frame, uint32_t width, uint32_t height,
                                       Timestamp capture_time);

/// Microseconds, the unit of every timestamp passed to and from FFmpeg.
inline constexpr AVRational kMicroseconds{1, 1'000'000};

}  // namespace ratcast::av

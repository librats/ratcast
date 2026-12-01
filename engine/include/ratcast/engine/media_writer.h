#pragma once

/**
 * @file media_writer.h
 * @brief Encoded frames into a file, as they are: a recording.
 *
 * A MediaWriter puts frames already encoded — H.264, H.265 or AV1 pictures,
 * Opus sound — into a container without coding them again: Matroska (.mkv)
 * for pictures with their sound, Ogg (.opus) for sound alone. The tracks are
 * given as it opens. A file with pictures starts with a keyframe of them,
 * whose parameter sets (SPS and PPS, the AV1 sequence header) become the
 * track's configuration, the engine's encoders carrying them in every
 * keyframe rather than apart; its header is written then. A file of sound
 * alone has it written as it opens.
 *
 * Timestamps are on any clock, each track's rising; the file's time starts
 * at the first frame written, and nothing may come before it. The pictures
 * may change size as they go, their keyframes carrying the new parameter
 * sets, never codec. A Matroska file cut off — the process killed, the disk
 * full — still plays up to where it ends; finish() writes its index and
 * length. Not thread-safe: one thread writes.
 */

#include <cstdint>
#include <memory>
#include <optional>
#include <span>
#include <string>

#include "ratcast/core/result.h"
#include "ratcast/core/time.h"
#include "ratcast/stream/stream_description.h"

namespace ratcast {

enum class MediaContainer : uint8_t {
    Matroska,  ///< .mkv: pictures and sound
    Ogg,       ///< .opus: sound alone
};

struct MediaWriterVideo {
    Codec codec = Codec::H264;
    uint32_t width = 0;  ///< of the first pictures
    uint32_t height = 0;
    /// Their nominal rate, as a fraction; 0/1 for none (a screen that sends
    /// only what changes): the timestamps say.
    uint32_t frame_rate_num = 0;
    uint32_t frame_rate_den = 1;
};

struct MediaWriterAudio {
    Codec codec = Codec::Opus;
    AudioFormat format{48'000, 2};
    /// Samples at 48 kHz the decoder throws away at the start: the encoder's
    /// lookahead (libopus' for music: 312).
    uint16_t pre_skip = 312;
};

struct MediaWriterConfig {
    std::string path;  ///< UTF-8; made, or emptied if it is there
    MediaContainer container = MediaContainer::Matroska;
    std::optional<MediaWriterVideo> video;
    std::optional<MediaWriterAudio> audio;
};

class MediaWriter {
public:
    virtual ~MediaWriter() = default;

    /// A picture captured at `pts`. The first must be a keyframe: InvalidArgument
    /// otherwise, or without a video track; Malformed for a keyframe with no
    /// parameter sets in it. A failure to write is the file's
    /// (Internal: the disk full, gone), after which nothing more is written.
    virtual Result<void> write_video(std::span<const uint8_t> frame, Timestamp pts,
                                     bool keyframe) = 0;

    /// Sound captured at `pts`, lasting `duration`. InvalidArgument without
    /// an audio track, before the first picture of a file with pictures, or
    /// for a time before the file's start.
    virtual Result<void> write_audio(std::span<const uint8_t> frame, Timestamp pts,
                                     Duration duration) = 0;

    /// Write what is held, the index and the length, and close the file. A
    /// writer never finished finishes as it goes; one whose header was never
    /// written leaves an empty file.
    virtual Result<void> finish() = 0;

    /// Bytes in the file so far.
    virtual uint64_t bytes() const noexcept = 0;
};

/// A writer for `config`, its file open. Fails with InvalidArgument for no
/// track, pictures in Ogg, or a track whose codec is not of its kind;
/// Unavailable in a build without FFmpeg, or where the file cannot be made.
Result<std::unique_ptr<MediaWriter>> open_media_writer(const MediaWriterConfig& config);

}  // namespace ratcast

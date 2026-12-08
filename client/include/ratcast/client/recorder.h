#pragma once

/**
 * @file recorder.h
 * @brief A call recorded into files: its pictures as they came, the sound as
 * it was heard.
 *
 * Two kinds of recording: pictures with their sound, into Matroska (.mkv),
 * and the sound alone, into Ogg (.opus). Either way the sound is the call's
 * as this side has it — what it heard (the call's output after mixing: the
 * sound of the pictures watched and the others' voices, each as loud as it
 * played) and what it sent of its own (its voice, the sound of its share),
 * added up on one timeline and coded once more in Opus. The pictures are
 * never coded again: their frames go into the file as they came — those this
 * side shares, or those it watches — so that recording costs next to nothing,
 * and what was lost on the way is left out until the next keyframe, which
 * the recorder asks for (keyframe_needed).
 *
 * Time is the recorder's clock: the sound by when it was heard or captured
 * here, the pictures by when they are shown (`at`, which the recorder
 * follows smoothly, as a sender's clock drifts from this one). Each input's
 * blocks are laid end to end where they say they go within a few
 * milliseconds — a sample made or dropped now and then to keep to their
 * times — and where they are not, they start again where they say.
 * The sound is held `window` for what comes late before it is coded.
 *
 * A file holds one sender's pictures in one codec. Pictures from another (a
 * share started, someone else watched) or in another codec end it and begin
 * the next part, the same name with " (2)", " (3)" before its extension, at
 * their first keyframe; until then only the sound goes on, into the part
 * before. Another layer of the same share (StreamDescription::simulcast) in
 * the same codec goes on in the part from its first keyframe, as a size the
 * sender changed to does. A recording of pictures begins with its first
 * keyframe.
 *
 * Every input is from any thread and never waits for the files: a thread of
 * the recorder's own writes them.
 */

#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include "ratcast/core/buffer.h"
#include "ratcast/core/result.h"
#include "ratcast/core/time.h"
#include "ratcast/session/media_session.h"
#include "ratcast/stream/frame.h"
#include "ratcast/stream/stream_description.h"

namespace ratcast {

enum class RecordingKind : uint8_t {
    Video,  ///< pictures and sound, Matroska
    Sound,  ///< sound alone, Ogg Opus
};

struct RecorderConfig {
    RecordingKind kind = RecordingKind::Video;
    /// The first file, UTF-8, its extension as the caller likes it (".mkv",
    /// ".opus"); the parts after it are named from it.
    std::string path;
    /// The sound's, in Opus: stereo at 48 kHz.
    uint32_t bitrate = 160'000;
    /// How long the sound waits for what comes late before it is coded.
    Duration window = std::chrono::milliseconds(500);
    /// The pictures of `stream` from `peer` need a keyframe to go on from: on
    /// the recorder's thread, at most once a second.
    std::function<void(const PeerId& peer, StreamId stream)> keyframe_needed = {};
};

struct RecorderStats {
    std::string path;  ///< the part written now
    uint32_t parts = 0;
    Duration recorded{};    ///< since it started
    uint64_t bytes = 0;     ///< in every part
    uint64_t pictures = 0;  ///< written
    uint64_t dropped = 0;   ///< pictures left out, waiting for a keyframe
    /// Writing failed (the disk full, the folder gone): nothing more is
    /// written.
    std::optional<Errc> failed;
};

class Recorder {
public:
    /// Begin recording as `config` says: a recording of sound has its file
    /// made at once, one of pictures with the first keyframe. Fails with
    /// InvalidArgument for no path, Unavailable where there is no Opus
    /// encoder, or the file cannot be made. `clock` must outlive it.
    static Result<std::unique_ptr<Recorder>> start(RecorderConfig config,
                                                   Clock& clock = SteadyClock::instance());

    /// Stops, as stop() does.
    ~Recorder();
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;

    /// Write what is held — the sound to its end, not waiting — and close
    /// the files: the failure to write them, if any. Inputs are taken no
    /// more.
    Result<void> stop();

    /// A frame of the pictures `peer` sends as `description` says, shown
    /// here at `at`. Ignored in a recording of sound.
    void picture(const PeerId& peer, const StreamDescription& description, const FrameInfo& info,
                 Buffer payload, Timestamp at);

    /// Sound heard here from `at` on, of `format`'s rate (48 kHz; others are
    /// left out) and channels (one or two).
    void heard(std::span<const float> samples, const AudioFormat& format, Timestamp at);

    /// A frame of this side's own sound, as `description` says (Opus): its
    /// voice, its share's sound. Decoded on the recorder's thread, placed at
    /// its capture time.
    void sound(const StreamDescription& description, const FrameInfo& info, Buffer payload);

    RecorderStats stats() const;

private:
    struct Impl;
    explicit Recorder(std::unique_ptr<Impl> impl);

    std::unique_ptr<Impl> impl_;
};

/// The name of `path`'s part `part` (from 1): `path` itself, then the same
/// with " (2)", " (3)"… before its extension.
std::string recording_part_path(const std::string& path, uint32_t part);

}  // namespace ratcast

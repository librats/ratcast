#pragma once

/**
 * @file video_publisher.h
 * @brief A video source published as a stream: source → encoder → session.
 *
 * The publisher takes pictures from a VideoSource, encodes them on a thread of
 * its own and sends the frames on a MediaSession stream, which it announces
 * with the first picture and announces again when the picture's size changes.
 *
 * It keeps only the newest picture: when the encoder falls behind, older ones
 * are skipped, never queued, so latency does not build up. It also keeps the
 * last picture it encoded, because a screen that does not change sends
 * nothing: a viewer who joins, or asks for a keyframe to recover, still gets
 * one — the last picture again.
 *
 * A change of size or colour space starts a new encoder, with a keyframe;
 * frame numbers carry on, so receivers see one stream throughout. So does a
 * change of codec: the stream is coded in one its viewers all decode as it
 * comes (what their Presence says) — a phone among them, which decodes AV1
 * in software only, has it in H.265 or H.264 — looked at with every keyframe
 * (a viewer joining asks for one) and every second. And so does a switch of
 * its source for another as it goes (switch_source(): another window shared):
 * the stream stays, its viewers with it, and only the pictures change.
 *
 * The stream is rate-controlled unless configured otherwise: the session
 * follows the paths to the viewers and the publisher hands the bitrate it
 * asks for (set_bitrate()) to the encoder before the next picture.
 *
 * The pictures may be sent smaller than they come (set_size()): of no more
 * lines than asked, or as many as the path and the encoder carry
 * (SizeAdapter). The source is asked for them so where it makes them
 * cheaper (VideoSource::limit_size(): a screen drawn smaller by the GPU);
 * what still comes larger is scaled here (FrameScaler: on the GPU where it
 * is in its memory and it can, else on the CPU). And the
 * most the encoder aims at may follow their size (bitrate_by_size).
 */

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "ratcast/client/size_adapter.h"
#include "ratcast/core/result.h"
#include "ratcast/core/time.h"
#include "ratcast/engine/video_codec.h"
#include "ratcast/engine/video_convert.h"
#include "ratcast/engine/video_frame.h"
#include "ratcast/engine/video_source.h"
#include "ratcast/session/media_session.h"
#include "ratcast/stream/stream_description.h"

namespace ratcast {

struct VideoPublisherConfig {
    StreamId stream = 1;
    std::string label = "screen";
    /// How long a frame is worth delivering: the stream's latency profile.
    Duration lifetime = std::chrono::milliseconds(200);
    /// Codec, bitrate, frame rate and encoder choice. Size and colour space
    /// come from the pictures. The bitrate is the most rate control asks for.
    VideoEncoderConfig encoder;
    /// Rate control's start, low so that the first keyframe is small, and its
    /// floor; both capped at encoder.bitrate. Without rate control the
    /// encoder keeps encoder.bitrate.
    bool rate_control = true;
    uint32_t start_bitrate = 2'000'000;
    uint32_t min_bitrate = 250'000;
    /// The codec follows the viewers (codec_for_viewers()), encoder.codec the
    /// one they are held to when they allow it — or the one hold_codec()
    /// holds it to, whatever they say — and one no encoder here opens for is
    /// passed over for the next (a phone's: no AV1). False, or an encoder
    /// named: encoder.codec always.
    bool follow_viewers = true;
    /// The stream a layer of the share of this id (StreamDescription::
    /// simulcast); 0: a stream of its own.
    StreamId simulcast = 0;
    /// The pictures sent at no more than `max_lines` lines (fit_lines(): the
    /// shorter side; 0, as they come), and with `adapt_size` at fewer when
    /// the path or the encoder cannot carry them (SizeAdapter); set_size()
    /// changes both as it goes.
    uint32_t max_lines = 0;
    bool adapt_size = false;
    /// encoder.bitrate the most for 1080 lines at 60 frames a second, a
    /// picture of another size or rate held to bitrate_for_size()'s; rate
    /// control's most what 2160 lines would have, whatever is sent, as the
    /// size may grow.
    bool bitrate_by_size = false;
    /// Each frame as it goes to the session, on the encoder's thread, with
    /// the stream as announced: what a recording of this side's own
    /// pictures takes. Must not block.
    std::function<void(const StreamDescription& description, const FrameInfo& info,
                       std::span<const uint8_t> payload)>
        sent = {};
};

/// The codec to code a stream in for viewers who each decode `viewers[i]` as
/// it comes: `preferred` if they all do, otherwise the first of AV1, H.265
/// and H.264 that they all do, never one `unusable` (no encoder opened for
/// it); when none is decoded by all, as each then decodes as it can, the
/// first of `preferred`, AV1, H.265 and H.264 not unusable — `preferred`
/// when all are. A viewer that said nothing is not among them.
Codec codec_for_viewers(Codec preferred, std::span<const std::vector<Codec>> viewers,
                        std::span<const Codec> unusable = {});

struct VideoPublisherStats {
    uint64_t pictures = 0;  ///< from the source
    uint64_t skipped = 0;   ///< replaced by a newer picture before the encoder took them
    uint64_t repeated = 0;  ///< the last picture encoded again for a keyframe
    uint64_t frames = 0;    ///< encoded and handed to the session
    uint64_t keyframes = 0;
    uint64_t bytes = 0;           ///< of those frames
    uint64_t keyframe_bytes = 0;  ///< of the keyframes among them
    uint64_t encoders = 0;  ///< opened: one, and one more per change of size, colours or codec
    uint64_t errors = 0;    ///< pictures the encoder failed on
    Duration encode_time{};
    Duration max_encode_time{};
    uint32_t width = 0;  ///< of the pictures now
    uint32_t height = 0;
    uint32_t lines = 0;           ///< the most they are sent at now; 0: as they come
    uint64_t scaled = 0;          ///< pictures made smaller here (FrameScaler)
    uint32_t bitrate = 0;         ///< what the encoder aims at now
    std::string encoder;          ///< the encoder in use, e.g. "libsvtav1"
    Codec codec = Codec::AV1;     ///< what it codes in now
    bool gpu_input = false;       ///< it reads the pictures in GPU memory where they are
    bool hardware = false;        ///< the encoder is the GPU's or the device's, not the CPU's
    std::vector<Codec> unusable;  ///< codecs no encoder opened for, passed over
};

class VideoPublisher {
public:
    /// Once, when publishing stops by itself: with success when the source
    /// ran out, the failure otherwise (the encoder could not be opened).
    using EndHandler = std::function<void(Result<void> outcome)>;

    /// `session` and `clock` must outlive the publisher.
    explicit VideoPublisher(MediaSession& session, VideoPublisherConfig config,
                            Clock& clock = SteadyClock::instance());
    ~VideoPublisher();
    VideoPublisher(const VideoPublisher&) = delete;
    VideoPublisher& operator=(const VideoPublisher&) = delete;

    /// Publish what `source` produces until stop(). The source must stay
    /// alive until then; `ended` (may be empty) must not call stop(). Fails if
    /// already started, or with the source's own failure.
    Result<void> start(VideoSource& source, EndHandler ended = {});

    /// Publish what `next` produces from now on, in place of the source
    /// before, which is stopped (and may then go): the stream goes on, its
    /// viewers kept, a new encoder only for pictures of another size, colour
    /// space or GPU. `next` must stay alive until stop() or the next switch;
    /// what `ended` was given hears of it as it did of the one before, never
    /// of that one again. Fails if not started or already ended, or with
    /// `next`'s own failure to start, the source before still published.
    Result<void> switch_source(VideoSource& next);

    /// Stop the source and the encoder, and withdraw the stream.
    void stop();

    /// Make the next frame a keyframe: what MediaSession's keyframe_needed
    /// asks for. Any thread.
    void request_keyframe();

    /// Aim at `bits_per_second` from the next picture on: what MediaSession's
    /// bitrate_changed asks for. Any thread.
    void set_bitrate(uint32_t bits_per_second);

    /// Send the pictures at no more than `max_lines` lines, and with `adapt`
    /// at fewer as the path and the encoder need, from the next picture on
    /// (VideoPublisherConfig::max_lines, adapt_size). Any thread.
    void set_size(uint32_t max_lines, bool adapt);

    /// Code the pictures in `codec` from the next picture on, whatever the
    /// viewers say they decode — as a share's layer is, planned for the
    /// viewers that play it — but where no encoder opens for it; nullopt:
    /// as the config says. Any thread.
    void hold_codec(std::optional<Codec> codec);

    VideoPublisherStats stats() const;

private:
    /// `source` started as the one of `number` (sources_), whose pictures
    /// and end are taken from now on, those of the one before dropped.
    Result<void> start_source(VideoSource& source, uint64_t number);
    void take(uint64_t source, VideoFrame picture);
    /// Publishing over: the source of that number ended, unless switched
    /// from, or (0) the encoder failed.
    void finish(Result<void> outcome, uint64_t source = 0);
    void run();
    Result<void> publish(VideoFrame picture, bool keyframe);
    /// `picture` no larger than lines_, and lines_ followed on from it.
    VideoFrame fit(VideoFrame picture);
    /// What the encoder aims at: rate control's, held to what a picture of
    /// `width` x `height` is worth (bitrate_by_size).
    uint32_t encoder_bitrate(uint32_t width, uint32_t height) const;
    /// The pictures made no larger than `lines` from now on, the source told.
    void limit(uint32_t lines);
    /// Whether the source makes its pictures as few lines as limit() asks
    /// (VideoSource::follows_limit()): those in GPU memory waited for.
    bool source_follows();
    Result<void> open_encoder(const VideoFrame& picture);
    void follow_viewers(bool now);
    /// What the codec is held to (hold_codec()), else the config's.
    Codec preferred_codec();
    std::optional<BitrateLimits> bitrate_limits() const;
    void send(EncodedVideo&& frame);

    MediaSession& session_;
    const VideoPublisherConfig config_;
    Clock& clock_;

    std::mutex lifecycle_;     ///< serialises start(), switch_source() and stop()
    std::mutex source_mutex_;  ///< over source_, for the encoder thread's limit()
    VideoSource* source_ = nullptr;
    uint64_t sources_ = 0;  ///< started, the number of the last
    EndHandler ended_;
    std::thread thread_;

    // The hand-over from the source to the encoder thread.
    std::mutex mutex_;
    std::condition_variable wake_;
    uint64_t current_ = 0;  ///< the source whose pictures are taken
    std::optional<VideoFrame> pending_;
    bool keyframe_requested_ = false;
    bool have_picture_ = false;  ///< the encoder thread has a last picture to repeat
    bool stopping_ = false;
    bool finished_ = false;
    uint32_t asked_lines_ = 0;  ///< set_size()'s, or the config's
    bool asked_adapt_ = false;
    std::optional<Codec> held_codec_;   ///< hold_codec()'s
    bool size_asked_ = true;            ///< for the encoder thread to take
    std::atomic<uint32_t> bitrate_{0};  ///< the latest set_bitrate(), or where start() began

    // The encoder thread's own.
    std::unique_ptr<VideoEncoder> encoder_;
    VideoEncoderConfig encoder_config_;  ///< what encoder_ was opened with
    VideoFrame last_;
    Timestamp last_encoded_at_{};  ///< on clock_, when last_ went to the encoder
    std::optional<StreamDescription> announced_;
    FrameNumber next_number_ = 0;
    FrameNumber number_offset_ = 0;            ///< added to the current encoder's frame numbers
    Codec codec_;                              ///< what the viewers have it coded in
    std::vector<Codec> unusable_;              ///< codecs no encoder opened for
    std::vector<std::vector<Codec>> decodes_;  ///< what the viewers said they decode, last looked
    std::optional<Timestamp> viewers_seen_;    ///< on clock_, when follow_viewers() last looked
    std::optional<SizeAdapter> adapter_;       ///< with adapt_size
    bool watched_ = false;                     ///< the stream has viewers, last looked
    std::optional<Timestamp> watched_seen_;    ///< on clock_, when fit() last looked
    std::atomic<uint32_t> lines_{0};           ///< what the pictures are made no larger than
    Timestamp limited_at_{};                   ///< on clock_, when lines_ last changed
    FrameScaler scaler_;
    bool scaling_failed_ = false;  ///< said once
    uint64_t taken_ = 0;           ///< pictures taken on, for the adapter
    Duration busy_{};              ///< spent on them, made to fit and encoded

    mutable std::mutex stats_mutex_;
    VideoPublisherStats stats_;
};

}  // namespace ratcast

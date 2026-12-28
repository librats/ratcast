#pragma once

/**
 * @file video_player.h
 * @brief A subscribed stream played back: session → decoder → pictures.
 *
 * Frames arrive on a network thread, in decode order (MediaSession's
 * frame_received); the player queues them for a decoder thread of its own and
 * hands the pictures on from there, each when PlayoutSchedule says: a frame
 * that came late — sent again on a lossy path — holds up the ones behind it,
 * and pictures held back as long play on evenly past it. When decoding falls
 * behind or fails, the player drops what it holds, asks the sender for a
 * keyframe and carries on from it: the picture stands still for a moment
 * rather than lagging for good.
 *
 * With a PlayoutClock shared with the sender's sound, pictures are held until
 * the sound captured with them is heard, and the player says how long the
 * pictures need for the sound to wait for them.
 *
 * What waits long waits as frames, not pictures: a decoder may have only so
 * many pictures to give (VideoDecoderInfo::pictures_ahead), and with those
 * kept, the next frame is decoded once the first of them is handed on.
 *
 * A share sent in layers (simulcast.h) is played one layer at a time, and
 * another taken in its place as it goes (switch_to()): subscribed at once,
 * the one before played until the new one's first frame — a keyframe —
 * comes, then let go. The pictures go on unbroken, the capture times of both
 * being the source's.
 */

#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "ratcast/client/playback_meter.h"
#include "ratcast/client/playout_clock.h"
#include "ratcast/client/playout_schedule.h"
#include "ratcast/core/result.h"
#include "ratcast/core/time.h"
#include "ratcast/engine/video_codec.h"
#include "ratcast/engine/video_frame.h"
#include "ratcast/session/media_session.h"
#include "ratcast/stream/frame.h"
#include "ratcast/stream/stream_description.h"

namespace ratcast {

struct VideoPlayerConfig {
    /// Frames waiting for the decoder before the player gives up on them and
    /// starts again from a keyframe. Those that wait for their time, enough
    /// pictures decoded ahead of them, are not counted.
    size_t max_queued_frames = 16;
    /// Pictures decoded ahead of their time at most; 0: any number. nullopt:
    /// as many as the decoder has to give (VideoDecoderInfo::pictures_ahead).
    std::optional<size_t> max_ahead{};
    /// The most a picture is held back to play evenly past late frames.
    /// nullopt: the stream's lifetime, past which no frame comes; zero: every
    /// picture as soon as it is decoded.
    std::optional<Duration> max_delay{};
    /// Shared with the audio player of the same sender, for lip sync; must
    /// outlive the player. Null: pictures keep their own time.
    PlayoutClock* sync = nullptr;
    /// Pictures may stay in GPU memory, for a sink that draws them there
    /// (VideoDecoderConfig::gpu).
    bool gpu = false;
    /// Decoded on the GPU where it decodes the codec; on the CPU if false
    /// (VideoDecoderConfig::hardware).
    bool hardware = true;
};

struct VideoPlayerStats {
    uint64_t frames = 0;    ///< from the session
    uint64_t pictures = 0;  ///< decoded and handed on
    uint64_t dropped = 0;   ///< frames thrown away to start again from a keyframe
    /// Times its frames came faster than they decoded, till they overflowed
    /// (VideoPlayerConfig::max_queued_frames): the decoder fell behind — or a
    /// burst of them came after the network held them up.
    uint64_t fell_behind = 0;
    uint64_t decode_errors = 0;
    uint64_t keyframe_requests = 0;
    Duration decode_time{};
    Duration max_decode_time{};
    /// What one in ten of the last frames but keyframes took to decode, or
    /// longer: what the decoder's speed is judged by (a screen's pictures
    /// that hardly change decode in no time).
    Duration slow_decode_time{};
    StreamId layer = 0;           ///< the stream played: of a share's layers, the one now
    uint64_t layer_switches = 0;  ///< to another layer of the share
    Duration delay{};             ///< pictures are held back for, past the fastest frames
    size_t most_ahead = 0;        ///< the most pictures decoded and not yet due at once
    FramePace pace;               ///< of the pictures handed on
    uint32_t width = 0;           ///< of the last picture
    uint32_t height = 0;
    std::string decoder;  ///< the decoder in use, e.g. "libdav1d"
};

class VideoPlayer {
public:
    /// Called on the player's thread with each picture, in order.
    using Sink = std::function<void(VideoFrame picture)>;

    /// Plays `peer`'s stream `description.id` on `session`, which must outlive
    /// the player.
    VideoPlayer(MediaSession& session, PeerId peer, StreamDescription description, Sink sink,
                VideoPlayerConfig config = {});
    ~VideoPlayer();
    VideoPlayer(const VideoPlayer&) = delete;
    VideoPlayer& operator=(const VideoPlayer&) = delete;

    /// Open a decoder and subscribe. Fails with Unavailable when there is no
    /// decoder for the stream's codec, InvalidArgument if already started or
    /// the session refuses the subscription.
    Result<void> start();

    /// Unsubscribe and stop decoding; the sink is not called once this returns.
    void stop();

    /// A frame of the stream, from MediaSession's frame_received: of the
    /// layer played or the one switched to (takes()), any other dropped.
    /// Never blocks.
    void push(EncodedFrame frame);

    /// The sender announced the stream again: a new size, or another codec.
    /// Of a share's layers, the one played or the one switched to.
    void update(const StreamDescription& description);

    /// Play `layer`, another layer of the share played (StreamDescription::
    /// simulcast), in its place: subscribed now, the one played until the
    /// new one's first frame comes, then let go. The layer played again:
    /// the switch under way, if any, called off.
    void switch_to(const StreamDescription& layer);

    /// Whether frames of `stream` are the player's: the layer it plays, or
    /// the one it is switching to. What push() is given of others is dropped.
    bool takes(StreamId stream) const;
    /// The layer it is switching to, if any.
    std::optional<StreamId> switching_to() const;
    /// The description of `stream`, the layer played or switched to; none
    /// for another.
    std::optional<StreamDescription> layer(StreamId stream) const;
    /// The layer played's, as last announced.
    StreamDescription description() const;
    /// The session's counts of `layer` (MediaSession::incoming_stats()) since
    /// this player last subscribed to it: a layer played again counts from
    /// then, not from the first time. Ask with the stats' layer
    /// (VideoPlayerStats::layer) for counts of the same layer as theirs. None
    /// for a stream not offered.
    std::optional<IncomingStreamStats> stream_stats(StreamId layer) const;

    const PeerId& peer() const noexcept { return peer_; }
    /// The stream played: of a share's layers, the one now.
    StreamId stream() const noexcept { return stream_.load(); }
    VideoPlayerStats stats() const;

private:
    /// What the decoder thread is to know from some frame on.
    struct News {
        std::optional<StreamDescription> description;  ///< the stream's from there on
        /// The frame is a new layer's first: when switch_to() asked for it.
        std::optional<Timestamp> switch_asked_at;
    };
    struct Arrival {
        EncodedFrame frame;
        Timestamp at;
        News news;
    };
    struct Held {
        Timestamp due;
        VideoFrame picture;
    };

    void run();
    void decode(const Arrival& arrival);
    void show_due();
    /// Whether as many pictures are decoded ahead as may be: the next frame
    /// waits for the first of them to be handed on.
    bool enough_ahead() const;
    /// Throw the queued frames away, but not the news that came with them.
    void drop_queue();
    Duration max_delay() const noexcept;
    Result<void> open_decoder(const StreamDescription& description);
    void request_keyframe();

    MediaSession& session_;
    const PeerId peer_;
    std::atomic<StreamId> stream_;  ///< the layer played, changed under mutex_
    const Sink sink_;
    const VideoPlayerConfig config_;

    std::mutex lifecycle_;  ///< serialises start() and stop()
    std::thread thread_;

    // The hand-over from the network thread to the decoder thread.
    mutable std::mutex mutex_;
    std::condition_variable wake_;
    std::deque<Arrival> queue_;
    News news_;             ///< goes with the next frame queued
    bool waiting_ = false;  ///< the decoder thread, for its pictures' time (enough_ahead())
    /// Of the frames queued, those that waited for their time rather than for
    /// the decoder: no sign of its being slow.
    size_t early_ = 0;
    bool awaiting_keyframe_ = false;  ///< drop frames until one
    bool running_ = false;
    StreamDescription layer_;                ///< the layer played's, as last announced
    std::optional<StreamDescription> next_;  ///< the layer switched to, until its first frame
    Timestamp switch_asked_at_{};            ///< when switch_to() asked for it
    /// The layers let go, for the decoder thread to unsubscribe from: more
    /// than one where it switched again before that.
    std::vector<StreamId> let_go_;
    /// Each layer's counts in the session as this player subscribed to it
    /// last: what stream_stats() counts from.
    std::map<StreamId, IncomingStreamStats> counted_from_;

    // The decoder thread's own (and start()'s, before the thread runs).
    StreamDescription description_;
    std::unique_ptr<VideoDecoder> decoder_;
    PlayoutSchedule schedule_;
    std::deque<Held> held_;       ///< decoded, until due
    Duration decode_estimate_{};  ///< how long decoding takes, smoothed
    Timestamp started_at_{};      ///< for the log: how long the first picture took
    bool shown_ = false;          ///< a picture was handed on since starting
    /// What the last frames but keyframes took to decode, round and round:
    /// all of pictures of one size in one codec, those below — another
    /// layer's, or a size the sender changed to, start them over.
    std::array<Duration, 120> recent_{};
    size_t recent_count_ = 0;
    uint32_t timed_width_ = 0;
    uint32_t timed_height_ = 0;
    Codec timed_codec_ = Codec::AV1;

    mutable std::mutex stats_mutex_;
    VideoPlayerStats stats_;
};

}  // namespace ratcast

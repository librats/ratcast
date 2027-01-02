#pragma once

/**
 * @file jitter_buffer.h
 * @brief Frames of sound as they arrive, played as a steady stream.
 *
 * Sound has to be played without a break: a device asks for the next few
 * milliseconds whether or not the frame for them has come. A JitterBuffer
 * stands between the network and the decoder and decides, each time the
 * player needs more, what fills it: the next frame, or a gap the decoder makes
 * up — a loss, DTX's silence, or time bought for frames that come late.
 *
 * It plays the sender's timeline (capture times) behind the local clock by an
 * offset, which is the whole of its policy:
 *
 *   - A frame is in time if it arrives before the offset has passed since it
 *     was captured. How late frames arrive beyond the fastest of them (the
 *     path's base transit, which hides the clocks' difference) is kept as a
 *     histogram that forgets over `memory`; the *target* delay is the lateness
 *     a share `in_time` of frames keeps within, and one frame more — so that
 *     the frame after a lost one is there when the lost one is due, with the
 *     FEC that stands in for it — between min_delay and max_delay.
 *   - Frames are played by capture time, and one that follows on from the last
 *     is played right after it: a sender stamps them by a device's clock drawn
 *     towards its own, so that the steps between them are never quite a
 *     frame. A stamp within half a frame of its place is in its place.
 *   - One not there when its time comes is made up; if it arrives after, it is
 *     dropped as late. A later frame there already means the missing ones are
 *     lost, and its FEC may stand for the last of them (the decoder's affair:
 *     the gap, a whole frame long, comes with that frame).
 *     Sound made up while nothing was there is a loss or DTX's silence, and
 *     counted as neither until the next frame says which.
 *   - A path that holds what it carries now and then (Wi-Fi scanning, a busy
 *     host) makes frames late all at once: a *spike*, frames later than the
 *     target by more than a frame, coming in order (a loss repaired comes a
 *     round trip late behind the frames after it, and is FEC's affair). One
 *     delays too few of them to move the share above, so each would be
 *     heard. Spikes are remembered for
 *     `spike_memory`; while two or more are, the target is held at the
 *     highest of them and a frame. A lone one is the histogram's affair.
 *   - The delay grows where sound is made up anyway — while the next frame is
 *     not there, which while short of target it waits for rather than give it
 *     up, until the delay is all of the target (no less, or the FEC after a
 *     loss may come too late), and in DTX's silence — and shrinks in silence
 *     too, by cutting it short.
 *     Only a delay well over target for a second together, in sound without
 *     silence, costs a frame: it is dropped.
 *   - A delay far past max_delay — the player stopped asking for a while, as
 *     a device does while the system moves it (a headset come back) — is
 *     not worked off: what it holds is past its time, and frames lost to
 *     the room it ran out of would be made up for as long as the delay
 *     lasts, for good. The cursor jumps to the target at once instead.
 *   - A path that got longer for good by more than max_delay (another network,
 *     a queue that filled) has every frame come after its time, and would until
 *     the fastest of them is forgotten. Half a second of nothing but such
 *     frames, in order, is taken for that: lateness is counted from the path
 *     as it is now, and the sound goes on, later by what the path grew.
 *   - A floor under the target (set_min_delay(): lip sync, when the pictures
 *     need longer than the sound), or the height of spikes that recur, is
 *     pursued through sound too: a delay
 *     more than a frame short of it for a second together has a frame's worth
 *     made up every 100 ms until it is not, the drop's mirror image.
 *
 * Codec-agnostic: it reads frame numbers and capture times, and is told how
 * long each frame is (the codec's affair; audio_frame_duration()). A gap in
 * numbers is a loss, a gap in time with none in numbers is silence (what the
 * engine's audio encoder sends; see audio_codec.h).
 *
 * Not thread-safe: the player locks around it.
 */

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

#include "ratcast/core/time.h"
#include "ratcast/export.h"
#include "ratcast/stream/fastest_transit.h"
#include "ratcast/stream/frame.h"

namespace ratcast {

class RATCAST_EXPORT JitterBuffer {
public:
    struct Config {
        /// The least delay kept beyond the base transit, however steady the path.
        Duration min_delay = std::chrono::milliseconds(10);
        /// The most: frames later than this are lost rather than waited for. The
        /// stream's lifetime, past which the network drops them anyway.
        Duration max_delay = std::chrono::milliseconds(150);
        /// The share of frames the target delay is to have in time.
        double in_time = 0.97;
        /// How long lateness is remembered: a spike stops raising the target
        /// about this long after it.
        Duration memory = std::chrono::seconds(10);
        /// How long a spike is remembered: two within it hold the target at
        /// their height, so spikes that come back are not heard again.
        Duration spike_memory = std::chrono::minutes(2);
        /// Frames held at most; past it the oldest are dropped.
        size_t max_frames = 64;
    };

    struct Stats {
        uint64_t received = 0;  ///< frames pushed
        uint64_t played = 0;    ///< frames handed out to decode
        uint64_t late = 0;      ///< arrived after their time, or twice
        uint64_t lost = 0;      ///< frame numbers whose time passed before they came
        uint64_t dropped = 0;   ///< played over to bring the delay down, or for room
        Duration concealed{};   ///< made up for frames found lost
        Duration silence{};     ///< DTX's silence, as long as it was played
        Duration expanded{};    ///< added to raise the delay
        Duration cut{};         ///< taken out of silence to lower it
        /// Jumped over at once, the delay far past max_delay: the player
        /// stopped asking for a while (a device that stalled, or moved).
        Duration skipped{};
        /// Made up since the last frame played, while none was there: silence
        /// or a loss, which the next frame to come will tell (it goes to
        /// `silence` or `concealed` then). One come too late tells it up to
        /// its own time: what was made up in its place is concealed, before
        /// it silence (or the frames missing before it).
        Duration unexplained{};
        /// Bursts of frames later than the target by more than a frame.
        uint64_t spikes = 0;
        /// Times the path got longer and was followed there, every frame having
        /// come after its time for half a second.
        uint64_t moved = 0;
    };

    /// What to play next.
    struct Next {
        enum class Kind : uint8_t {
            Wait,   ///< nothing yet: before the first frame is due
            Frame,  ///< decode `frame`
            Gap,    ///< make up `duration`: no frame for it
        };
        Kind kind = Kind::Wait;
        /// Where it starts on the sender's timeline.
        Timestamp capture_time{};
        /// Of a gap: how much sound to make up, at most one frame's worth.
        Duration duration{};
        /// Of a frame: the frame. Of a gap that ends where frames were lost:
        /// the frame right after them, whose FEC may stand for the last one.
        std::optional<EncodedFrame> frame;
    };

    explicit JitterBuffer(Config config);

    /// Forget everything and start again with the next frame; the floor stays.
    void reset();

    /// Keep the target at `floor` at least (within max_delay); zero for none.
    void set_min_delay(Duration floor) noexcept;

    /// Accept `frame`, holding `duration` of sound, received at `now`. Frames
    /// of a stream are all as long; zero, or less than 2.5 ms, for one that
    /// does not say: taken to be as long as those before it (20 ms at first).
    void push(EncodedFrame frame, Duration duration, Timestamp now);

    /// What to play next, for a player that has run out at `now`. Call again
    /// for more: each answer covers at most one frame's worth of sound.
    Next next(Timestamp now);

    /// The delay aimed at, beyond the base transit.
    Duration target() const noexcept { return target_; }

    /// The delay it would aim at with no floor: what the path asks for.
    Duration wanted() const noexcept { return wanted_; }

    /// What spikes that recur hold the target at; zero while they do not.
    Duration held() const noexcept { return held_; }

    /// The delay being played at, beyond the base transit, as of the last
    /// next(); zero before playing starts.
    Duration delay() const noexcept { return delay_; }

    /// How long the sender's frames are, by the last that said.
    Duration frame_duration() const noexcept { return frame_duration_; }

    const Stats& stats() const noexcept { return stats_; }

private:
    /// Lateness beyond the base transit, by kBucket, with old samples
    /// weighing less and less.
    static constexpr Duration kBucket = std::chrono::milliseconds(2);
    static constexpr size_t kBuckets = 256;  ///< up to half a second

    /// How far from its place on the timeline a frame's stamp may be: nearer
    /// than to any other's.
    Duration tolerance() const noexcept { return frame_duration_ / 2; }

    void learn(const EncodedFrame& frame, Timestamp now);
    void note_spike(Duration lateness, Timestamp now);
    bool forget_spikes(Timestamp now);
    void update_target();
    void settle_late(const FrameInfo& info);
    bool path_moved(const FrameInfo& info, Timestamp now);
    void follow_path(const FrameInfo& info, Timestamp now);
    std::optional<Next> play_front(Timestamp now);
    bool stretch(Timestamp now);
    Next gap(Duration duration, std::optional<EncodedFrame> after, bool advance);

    Config config_;
    Stats stats_;

    std::vector<EncodedFrame> frames_;  ///< sorted by number, all >= next_number_

    FastestTransit fastest_;  ///< the base transit

    std::array<double, kBuckets> lateness_{};
    std::optional<Timestamp> last_arrival_;
    Duration target_;
    Duration wanted_;    ///< the target but for the floor
    Duration jittered_;  ///< the histogram's share alone: what a spike is told by
    Duration floor_{};

    struct Spike {
        Timestamp last;   ///< its last late frame's arrival
        Duration height;  ///< the latest of its frames
    };
    std::vector<Spike> spikes_;  ///< within spike_memory, oldest first
    Duration held_{};

    // While every frame in order comes after its time: since when, and the
    // transits of the last of them.
    std::optional<Timestamp> late_since_;
    std::vector<Duration> late_run_;

    Duration frame_duration_ = std::chrono::milliseconds(20);  ///< until told
    std::optional<FrameNumber> newest_;                        ///< the highest number pushed

    // The cursor, once playing: where the sender's timeline is up to, and
    // the number of the next frame on it.
    bool playing_ = false;
    std::optional<Timestamp> first_arrival_;
    Timestamp cursor_{};
    FrameNumber next_number_ = 0;
    Duration delay_{};
    std::optional<Timestamp> over_since_;   ///< the delay has been well over target since
    std::optional<Timestamp> under_since_;  ///< and well under the floor since
};

}  // namespace ratcast

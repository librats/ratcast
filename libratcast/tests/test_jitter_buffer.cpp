// JitterBuffer in virtual time: a sender of 20 ms frames, a path with a
// transit of the test's choosing, and a player that asks for more each time
// what it was given has played out — what a sound device does.

#include "ratcast/stream/jitter_buffer.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <functional>
#include <map>
#include <set>
#include <vector>

using namespace ratcast;
using namespace std::chrono_literals;
using Kind = JitterBuffer::Next::Kind;

namespace {

constexpr Duration kFrame = 20ms;
const Timestamp kSent{100s};      // the sender's clock
const Timestamp kReceived{500s};  // the receiver's, unrelated

struct Played {
    Kind kind;
    Timestamp capture_time;
    Duration duration;
    std::optional<FrameNumber> frame;  ///< the frame decoded, or the one whose FEC a gap uses
    Duration delay{};
    Duration target{};
};

class Simulation {
public:
    explicit Simulation(JitterBuffer::Config config = {}) : buffer_(config) {}

    /// Frame `number` is sent at kSent + number * frame (+ `silence_before`
    /// for every frame from `silent_from` on) and takes `transit(number)` to
    /// arrive; nullopt for one that is lost.
    std::function<std::optional<Duration>(FrameNumber)> transit = [](FrameNumber) {
        return std::optional<Duration>(30ms);
    };
    Duration frame = kFrame;
    /// How far off its place a frame is stamped: what a device's clock, drawn
    /// towards the sender's, does to it.
    std::function<Duration(FrameNumber)> stamped_off = [](FrameNumber) { return Duration{}; };
    FrameNumber silent_from = ~FrameNumber{0};
    Duration silence = 0ms;
    /// (how long after the start, the floor from then on)
    std::vector<std::pair<Duration, Duration>> floors;
    /// (how long after the start, how long the player then asks for nothing):
    /// a device that stalled, frames arriving all the while.
    std::vector<std::pair<Duration, Duration>> stalls;

    Timestamp capture_of(FrameNumber number) const {
        return kSent + frame * static_cast<int64_t>(number) +
               (number >= silent_from ? silence : 0ms);
    }

    /// Send `frames` frames and play until the last has played, or the
    /// player's clock reaches `until` past the start.
    void run(Duration until, FrameNumber frames) {
        // Arrivals, by the receiver's clock.
        std::multimap<Timestamp, FrameNumber> arrivals;
        for (FrameNumber n = 0; n < frames; ++n) {
            if (const std::optional<Duration> t = transit(n)) {
                // The sender's clock runs kReceived - kSent behind.
                arrivals.emplace(capture_of(n) - kSent + kReceived + *t, n);
            }
        }
        Timestamp now = kReceived;
        auto next_arrival = arrivals.begin();
        auto next_floor = floors.begin();
        auto next_stall = stalls.begin();
        while (now < kReceived + until) {
            if (next_stall != stalls.end() && kReceived + next_stall->first <= now) {
                now += next_stall->second;
                ++next_stall;
                continue;  // what came meanwhile is pushed before the next ask
            }
            for (; next_floor != floors.end() && kReceived + next_floor->first <= now;
                 ++next_floor) {
                buffer_.set_min_delay(next_floor->second);
            }
            for (; next_arrival != arrivals.end() && next_arrival->first <= now; ++next_arrival) {
                EncodedFrame f;
                f.info.number = next_arrival->second;
                f.info.capture_time =
                    capture_of(next_arrival->second) + stamped_off(next_arrival->second);
                f.info.keyframe = true;
                buffer_.push(f, frame, next_arrival->first);
            }
            JitterBuffer::Next next = buffer_.next(now);
            Played p{next.kind,    next.capture_time, next.duration,
                     std::nullopt, buffer_.delay(),   buffer_.target()};
            if (next.frame) p.frame = next.frame->info.number;
            if (next.kind == Kind::Wait) {
                now += 10ms;  // a device quantum of silence
            } else {
                played.push_back(p);
                now += next.duration;
                if (next.kind == Kind::Frame && p.frame == frames - 1) return;
            }
        }
    }

    std::vector<FrameNumber> frames_played() const {
        std::vector<FrameNumber> numbers;
        for (const Played& p : played) {
            if (p.kind == Kind::Frame) numbers.push_back(*p.frame);
        }
        return numbers;
    }

    const JitterBuffer& buffer() const { return buffer_; }
    std::vector<Played> played;

private:
    JitterBuffer buffer_;
};

}  // namespace

TEST(JitterBufferTest, OnASteadyPathPlaysEveryFrameAtTheLeastDelay) {
    Simulation sim;
    sim.run(5s, 250);
    const std::vector<FrameNumber> frames = sim.frames_played();
    ASSERT_GE(frames.size(), 240u);
    for (size_t i = 0; i < frames.size(); ++i) EXPECT_EQ(frames[i], i);
    // No lateness but the 2 ms the histogram counts in, and a frame for FEC.
    EXPECT_EQ(sim.buffer().target(), 2ms + kFrame);
    EXPECT_LE(sim.buffer().delay(), sim.buffer().target() + 10ms);  // the device's quantum
    EXPECT_EQ(sim.buffer().stats().concealed, 0ms);
    EXPECT_EQ(sim.buffer().stats().late, 0u);
    EXPECT_EQ(sim.buffer().stats().lost, 0u);
}

TEST(JitterBufferTest, WaitsForTheFirstFrameAndThenTheTarget) {
    JitterBuffer buffer({});
    EXPECT_EQ(buffer.next(kReceived).kind, Kind::Wait);
    EncodedFrame f;
    f.info.capture_time = kSent;
    buffer.push(f, kFrame, kReceived);
    EXPECT_EQ(buffer.next(kReceived + 5ms).kind, Kind::Wait);
    const JitterBuffer::Next next = buffer.next(kReceived + buffer.target());
    EXPECT_EQ(next.kind, Kind::Frame);
    EXPECT_EQ(next.capture_time, kSent);
}

TEST(JitterBufferTest, TakesFramesToBeAsLongAsTheySay) {
    Simulation sim;
    sim.frame = 10ms;
    sim.run(1s, 100);
    EXPECT_EQ(sim.buffer().frame_duration(), 10ms);
    EXPECT_EQ(sim.buffer().stats().concealed, 0ms);

    // One that does not say is as long as those before it.
    JitterBuffer buffer({});
    buffer.push({}, 0ms, kReceived);
    EXPECT_EQ(buffer.frame_duration(), kFrame);
    buffer.push({}, 40ms, kReceived);
    buffer.push({}, 1ms, kReceived);
    EXPECT_EQ(buffer.frame_duration(), 40ms);
}

TEST(JitterBufferTest, RaisesItsTargetToKeepAJitteryPathInTime) {
    Simulation sim;
    // 30 ms, and up to 40 more: each frame late by its own amount.
    sim.transit = [](FrameNumber n) {
        return std::optional<Duration>(30ms + Duration{(n * 7919 % 41) * 1000});
    };
    sim.run(20s, 1000);
    const JitterBuffer::Stats& stats = sim.buffer().stats();
    EXPECT_GE(sim.buffer().target(), 36ms + kFrame);
    EXPECT_LE(sim.buffer().target(), 44ms + kFrame);
    // A few frames late while the target learns, none after.
    EXPECT_LT(stats.late + stats.lost, 20u);
    EXPECT_GE(stats.played, 970u);
}

TEST(JitterBufferTest, MakesUpALostFrameWithTheFecOfTheNext) {
    Simulation sim;
    sim.transit = [](FrameNumber n) {
        return n == 100 ? std::nullopt : std::optional<Duration>(30ms);
    };
    sim.run(4s, 200);
    // Where frame 100 would have played: a frame's worth made up, with 101.
    const auto at = std::ranges::find_if(
        sim.played, [](const Played& p) { return p.kind == Kind::Gap && p.frame == 101; });
    ASSERT_NE(at, sim.played.end());
    EXPECT_EQ(at->capture_time, sim.capture_of(100));
    EXPECT_EQ(at->duration, kFrame);
    EXPECT_EQ((at + 1)->frame, 101u);
    EXPECT_EQ((at + 1)->kind, Kind::Frame);
    EXPECT_EQ(sim.buffer().stats().lost, 1u);
    EXPECT_EQ(sim.buffer().stats().concealed, kFrame);
}

TEST(JitterBufferTest, ALostFrameIsMadeUpWholeWhateverTheStampsAroundIt) {
    // No two stamps of a live microphone are quite a frame apart.
    Simulation sim;
    sim.stamped_off = [](FrameNumber n) { return Duration{int64_t(n * 7919 % 401) - 200}; };
    const auto lost = [](FrameNumber n) { return n > 25 && (n % 25 == 10 || n % 100 == 11); };
    sim.transit = [&](FrameNumber n) {
        return lost(n) ? std::nullopt : std::optional<Duration>(30ms);
    };
    sim.run(20s, 900);
    uint64_t losses = 0;
    for (FrameNumber n = 0; n < 899; ++n) {
        if (!lost(n)) continue;
        ++losses;
        if (lost(n + 1)) continue;  // FEC stands for the last of a run only
        const auto at = std::ranges::find_if(
            sim.played, [&](const Played& p) { return p.kind == Kind::Gap && p.frame == n + 1; });
        ASSERT_NE(at, sim.played.end()) << n;
        EXPECT_EQ(at->duration, kFrame) << n;
    }
    EXPECT_EQ(sim.buffer().stats().lost, losses);
    EXPECT_EQ(sim.buffer().stats().concealed, kFrame * int64_t(losses));
    EXPECT_EQ(sim.frames_played().size(), 900 - losses);
}

TEST(JitterBufferTest, AHiccupOfTheSendersClockIsNotHeard) {
    // A microphone that stalled and caught up: the stamps run ahead, then come
    // back over a few frames, 14 ms apart at the least.
    Simulation sim;
    sim.stamped_off = [](FrameNumber n) {
        constexpr Duration kOff[] = {3ms, 9ms, 3ms, 0ms, -2ms, -1ms};
        return n >= 100 && n < 106 ? kOff[n - 100] : Duration{};
    };
    sim.run(20s, 900);
    EXPECT_EQ(sim.frames_played().size(), 900u);
    EXPECT_TRUE(
        std::ranges::all_of(sim.played, [](const Played& p) { return p.kind == Kind::Frame; }));
    EXPECT_EQ(sim.buffer().frame_duration(), kFrame);
}

TEST(JitterBufferTest, ClocksThatDriftApartCostAFrameNowAndThenAndNoMore) {
    // Ten minutes of sound with no pause from a device 200 ppm fast: 120 ms
    // more of it than there is time to play.
    Simulation sim;
    sim.stamped_off = [](FrameNumber n) { return Duration{-4 * int64_t(n)}; };
    sim.transit = [](FrameNumber n) {
        return std::optional<Duration>(200ms - Duration{4 * int64_t(n)});
    };
    sim.run(11min, 30'000);
    const JitterBuffer::Stats& stats = sim.buffer().stats();
    EXPECT_EQ(stats.late, 0u);
    EXPECT_EQ(stats.lost, 0u);
    EXPECT_GE(stats.dropped, 4u);
    EXPECT_LE(stats.dropped, 7u);
    // Nothing made up in place of those dropped.
    EXPECT_TRUE(
        std::ranges::all_of(sim.played, [](const Played& p) { return p.kind == Kind::Frame; }));
}

TEST(JitterBufferTest, ALostFrameWaitsForTheNextOnAPathThatLearntToBeLate) {
    // A sender woken by a 15.625 ms timer (Windows' own): each frame goes out
    // on the tick after it is complete, up to a tick late. Playing starts
    // before that is learnt, at a delay short of the target it then has.
    Simulation sim;
    sim.transit = [](FrameNumber n) -> std::optional<Duration> {
        if (n > 25 && n % 25 == 10) return std::nullopt;
        const int64_t complete = int64_t(n + 1) * 20'000 + 11'000;
        const int64_t tick = 15'625;
        const int64_t sent = (complete + tick - 1) / tick * tick;
        return Duration{sent - int64_t(n) * 20'000 + 1'000};
    };
    sim.run(3s, 150);
    const JitterBuffer::Stats& stats = sim.buffer().stats();
    EXPECT_EQ(stats.lost, 5u);
    // Each made up with the FEC of the frame after it.
    for (FrameNumber lost : {35u, 60u, 85u, 110u, 135u}) {
        EXPECT_TRUE(std::ranges::any_of(sim.played, [&](const Played& p) {
            return p.kind == Kind::Gap && p.frame == lost + 1;
        })) << lost;
    }
    // Waited for no longer than the target asks.
    EXPECT_GE(sim.buffer().delay(), sim.buffer().target());
    EXPECT_LT(sim.buffer().delay(), sim.buffer().target() + kFrame / 2);
}

TEST(JitterBufferTest, PlaysReorderedFramesInOrder) {
    Simulation sim;
    // Every odd frame overtakes the even one before it.
    sim.transit = [](FrameNumber n) { return std::optional<Duration>(n % 2 ? 30ms : 45ms); };
    sim.run(4s, 200);
    const std::vector<FrameNumber> frames = sim.frames_played();
    for (size_t i = 0; i < frames.size(); ++i) EXPECT_EQ(frames[i], i);
    EXPECT_EQ(sim.buffer().stats().lost, 0u);
}

TEST(JitterBufferTest, DtxSilenceIsPlayedAsSilenceNotAsLoss) {
    Simulation sim;
    // 50 frames, then 400 ms with nothing sent, then the sound again.
    sim.silent_from = 50;
    sim.silence = 400ms;
    sim.run(3s, 100);
    const JitterBuffer::Stats& stats = sim.buffer().stats();
    EXPECT_EQ(stats.silence, 400ms);
    EXPECT_EQ(stats.concealed, 0ms);
    EXPECT_EQ(stats.unexplained, 0ms);
    EXPECT_EQ(stats.lost, 0u);
    EXPECT_EQ(stats.played, 100u);
}

TEST(JitterBufferTest, SoundMadeUpWhileNothingCameIsNeitherUntilTheNextFrameSays) {
    Simulation sim;
    sim.silent_from = 50;
    sim.silence = 400ms;
    // Into the silence: nothing has come for 200 ms.
    sim.run(1200ms, 100);
    const JitterBuffer::Stats& stats = sim.buffer().stats();
    EXPECT_EQ(stats.concealed, 0ms);
    EXPECT_GE(stats.unexplained, 140ms);
    EXPECT_LE(stats.unexplained, 200ms);

    // The frame after a silence and a loss: all made up.
    Simulation lost;
    lost.silent_from = 50;
    lost.silence = 400ms;
    lost.transit = [](FrameNumber n) {
        return n == 50 ? std::nullopt : std::optional<Duration>(30ms);
    };
    lost.run(3s, 100);
    EXPECT_EQ(lost.buffer().stats().lost, 1u);
    EXPECT_GE(lost.buffer().stats().concealed, 400ms);
    EXPECT_EQ(lost.buffer().stats().unexplained, 0ms);
}

TEST(JitterBufferTest, AFrameAfterSilenceComingLateTellsTheSilenceApart) {
    Simulation sim;
    sim.silent_from = 50;
    sim.silence = 400ms;
    // The words after a pause held up on the way, Wi-Fi's way: their frames
    // come at once, in order, as the path lets them go 200 ms after the
    // first was sent — the first ones after their time.
    sim.transit = [](FrameNumber n) {
        return std::optional<Duration>(
            n < 50 ? 30ms : std::max<Duration>(30ms, 200ms - kFrame * int64_t(n - 50)));
    };
    sim.run(3s, 100);
    const JitterBuffer::Stats& stats = sim.buffer().stats();
    ASSERT_GE(stats.late, 1u);
    EXPECT_EQ(stats.lost, stats.late);
    // Made up in place of the late frames, not for the pause before them.
    EXPECT_LE(stats.concealed, kFrame * int64_t(stats.late));
    EXPECT_GE(stats.silence, 400ms - kFrame);
    EXPECT_EQ(stats.unexplained, 0ms);
}

TEST(JitterBufferTest, ASpikeRaisesTheDelayAndSilenceBringsItBack) {
    Simulation sim({.memory = 1s});
    // Frames 100-109 come 120 ms later than the rest. A pause follows once
    // the spike is forgotten (some two seconds: ten late frames are a sixth of
    // those a second remembers, and fade below 3% by then) and before the
    // excess has cost a frame (a second after that).
    sim.transit = [](FrameNumber n) {
        return std::optional<Duration>(n >= 100 && n < 110 ? 150ms : 30ms);
    };
    sim.silent_from = 225;
    sim.silence = 1s;
    sim.run(10s, 300);
    const JitterBuffer::Stats& stats = sim.buffer().stats();
    EXPECT_GE(stats.expanded, 80ms);  // it waited for the late frames
    EXPECT_GE(stats.cut, 80ms);       // and took that out of the pause
    EXPECT_EQ(stats.dropped, 0u);     // rather than out of the sound
    EXPECT_LE(sim.buffer().delay(), sim.buffer().target() + 10ms);
    EXPECT_EQ(stats.spikes, 1u);          // one, alone:
    EXPECT_EQ(sim.buffer().held(), 0ms);  // nothing held for it
}

namespace {

/// Frames late by `late` in bursts of `length`, the first at `first` and one
/// every `every` frames after it, `count` of them.
std::function<std::optional<Duration>(FrameNumber)> spiking(FrameNumber first, FrameNumber every,
                                                            FrameNumber length, int count,
                                                            Duration late) {
    return [=](FrameNumber n) {
        const bool in =
            n >= first && (n - first) / every < FrameNumber(count) && (n - first) % every < length;
        return std::optional<Duration>(30ms + (in ? late : 0ms));
    };
}

}  // namespace

TEST(JitterBufferTest, SpikesThatRecurHoldTheTargetSoTheyAreNotHeardAgain) {
    // A path that holds what it carries 150 ms every 6 s, in sound that never
    // pauses; the histogram forgets each spike long before the next. The
    // most delay is a sound stream's lifetime, as players are given it.
    Simulation sim({.max_delay = 200ms, .memory = 1s});
    sim.transit = spiking(100, 300, 8, 5, 150ms);
    sim.run(40s, 1500);
    const JitterBuffer::Stats& stats = sim.buffer().stats();
    EXPECT_EQ(stats.spikes, 5u);
    // The first two are heard; from the second on the target is held at their
    // height, and the delay brought up to it before the third.
    EXPECT_GT(stats.late, 0u);
    EXPECT_LE(stats.late, 16u);
    EXPECT_GE(sim.buffer().held(), 170ms);
    EXPECT_GE(sim.buffer().target(), 170ms);
    const std::vector<FrameNumber> played = sim.frames_played();
    const std::set<FrameNumber> heard(played.begin(), played.end());
    // After the second, every frame plays: the later spikes are not heard,
    // and the delay held is not let down between them through the sound —
    // as it is after the first, not yet known to come back.
    for (FrameNumber n = 420; n < 1500; ++n) EXPECT_TRUE(heard.contains(n)) << n;
    EXPECT_GT(stats.dropped, 0u);
}

TEST(JitterBufferTest, LossesRepairedARoundTripLateAreNoSpikes) {
    // One frame in a hundred lost and repaired 60 ms on, behind the next ones:
    // late, but nothing to hold the delay up for.
    Simulation sim({.max_delay = 200ms, .memory = 1s});
    sim.transit = [](FrameNumber n) {
        return std::optional<Duration>(n % 100 == 50 ? 90ms : 30ms);
    };
    sim.run(30s, 1500);
    EXPECT_EQ(sim.buffer().stats().spikes, 0u);
    EXPECT_EQ(sim.buffer().held(), 0ms);
    EXPECT_LT(sim.buffer().target(), 60ms);
}

TEST(JitterBufferTest, SpikesThatStopComingAreLetGo) {
    Simulation sim({.memory = 1s, .spike_memory = 5s});
    sim.transit = spiking(100, 100, 8, 2, 150ms);  // at 2 s and 4 s, then no more
    sim.run(20s, 1000);
    EXPECT_EQ(sim.buffer().stats().spikes, 2u);
    EXPECT_EQ(sim.buffer().held(), 0ms);
    EXPECT_LT(sim.buffer().target(), 60ms);
    EXPECT_LE(sim.buffer().delay(), sim.buffer().target() + kFrame * 5 / 4);
}

TEST(JitterBufferTest, ADelayLongOverTargetCostsFramesWhereThereIsNoSilence) {
    Simulation sim({.memory = 1s});
    // A burst late by 200 ms, then a steady path without a pause.
    sim.transit = [](FrameNumber n) {
        return std::optional<Duration>(n >= 50 && n < 60 ? 230ms : 30ms);
    };
    sim.run(10s, 500);
    const JitterBuffer::Stats& stats = sim.buffer().stats();
    EXPECT_GT(stats.dropped, 0u);
    EXPECT_LE(sim.buffer().delay(), sim.buffer().target() + kFrame * 5 / 4);
}

TEST(JitterBufferTest, APlayerThatStoppedAskingIsCaughtUpAtOnce) {
    // A voice's buffer (200 ms lifetime, room for it in 10 ms frames), whose
    // device stops pulling for 5 s — a headset the system moves the stream
    // back to — while frames come on and run out of room.
    Simulation sim({.max_delay = 200ms, .max_frames = 28});
    sim.stalls = {{2s, 5s}};
    sim.run(12s, 550);
    const JitterBuffer::Stats& stats = sim.buffer().stats();
    EXPECT_GE(stats.skipped, 4900ms);
    EXPECT_LE(stats.skipped, 5100ms);
    // The first frame played after the stall is one of then, not of 5 s
    // before; the last plays too.
    const auto resumed = std::ranges::find_if(sim.played, [](const Played& p) {
        return p.kind == Kind::Frame && p.capture_time > kSent + 2s + 200ms;
    });
    ASSERT_NE(resumed, sim.played.end());
    EXPECT_GE(resumed->capture_time, kSent + 7s - 100ms);
    EXPECT_EQ(sim.frames_played().back(), 549u);
    EXPECT_LE(sim.buffer().delay(), sim.buffer().target() + 10ms);
    // Nothing made up past the stall but its own frame's worth.
    EXPECT_LE(stats.concealed, 100ms);
}

TEST(JitterBufferTest, AStallWithinMaxDelayIsWorkedOffAsBefore) {
    Simulation sim({.max_delay = 200ms, .max_frames = 28});
    sim.stalls = {{2s, 150ms}};
    sim.run(10s, 450);
    EXPECT_EQ(sim.buffer().stats().skipped, 0ms);
    EXPECT_EQ(sim.frames_played().back(), 449u);
}

TEST(JitterBufferTest, APathThatGotLongerIsFollowedInsteadOfDroppingAllItCarries) {
    // From frame 200 on everything takes 300 ms more than before: past the most
    // the buffer waits, whatever it learns. Some jitter, as a path has.
    Simulation sim({.max_delay = 200ms});
    sim.transit = [](FrameNumber n) {
        return std::optional<Duration>((n < 200 ? 50ms : 350ms) + Duration{(n * 7919 % 9) * 1000});
    };
    sim.run(30s, 1000);
    const JitterBuffer::Stats& stats = sim.buffer().stats();
    EXPECT_EQ(stats.moved, 1u);
    // Half a second of them, and what the first took to come.
    EXPECT_LE(stats.late, 30u);
    const std::vector<FrameNumber> played = sim.frames_played();
    const std::set<FrameNumber> heard(played.begin(), played.end());
    for (FrameNumber n = 230; n < 1000; ++n) EXPECT_TRUE(heard.contains(n)) << n;
    // At the delay the path's jitter asks for, not at the most.
    EXPECT_EQ(sim.buffer().held(), 0ms);
    EXPECT_LE(sim.buffer().target(), 10ms + kFrame);
    EXPECT_LE(sim.buffer().delay(), sim.buffer().target() + kFrame * 5 / 4);
    EXPECT_EQ(stats.lost, stats.late);
    EXPECT_EQ(stats.unexplained, 0ms);
}

TEST(JitterBufferTest, APathThatGotShorterAgainIsFollowedBack) {
    Simulation sim({.max_delay = 200ms});
    sim.transit = [](FrameNumber n) {
        return std::optional<Duration>(n >= 200 && n < 400 ? 350ms : 50ms);
    };
    sim.run(30s, 1200);
    EXPECT_EQ(sim.buffer().stats().moved, 1u);
    EXPECT_EQ(sim.frames_played().back(), 1199u);
    EXPECT_LE(sim.buffer().delay(), sim.buffer().target() + kFrame * 5 / 4);
    EXPECT_LE(sim.buffer().target(), 10ms + kFrame);
}

TEST(JitterBufferTest, WhatAPathHeldAndLetGoIsNoLongerPath) {
    // Nothing for 800 ms, then all of it at once: late, every frame, but in no
    // time; and repairs that come half a second behind, one in ten, for as long
    // as they like.
    Simulation sim({.max_delay = 200ms});
    sim.transit = [](FrameNumber n) {
        if (n >= 200 && n < 240) return std::optional<Duration>(50ms + kFrame * int64_t(240 - n));
        return std::optional<Duration>(n > 400 && n % 10 == 0 ? 550ms : 50ms);
    };
    sim.run(30s, 1000);
    EXPECT_EQ(sim.buffer().stats().moved, 0u);
}

TEST(JitterBufferTest, DropsDuplicatesAndFramesPastTheirTime) {
    JitterBuffer buffer({});
    const auto frame = [](FrameNumber n) {
        EncodedFrame f;
        f.info.number = n;
        f.info.capture_time = kSent + kFrame * static_cast<int64_t>(n);
        return f;
    };
    buffer.push(frame(0), kFrame, kReceived);
    buffer.push(frame(0), kFrame, kReceived);
    EXPECT_EQ(buffer.stats().late, 1u);

    const Duration target = buffer.target();
    ASSERT_EQ(buffer.next(kReceived + target).kind, Kind::Frame);       // 0
    ASSERT_EQ(buffer.next(kReceived + target + 20ms).kind, Kind::Gap);  // 1 is not there
    buffer.push(frame(1), kFrame, kReceived + target + 30ms);
    EXPECT_EQ(buffer.stats().late, 2u);
}

TEST(JitterBufferTest, AFloorIsReachedThroughSoundAndLeftWhenItGoes) {
    Simulation sim;
    // Pictures need 80 ms from 2 s to 6 s: the sound, steady without a pause,
    // is to wait as long.
    sim.floors = {{2s, 80ms}, {6s, 0ms}};
    sim.run(4s, 1000);
    EXPECT_EQ(sim.buffer().target(), 80ms);
    EXPECT_LE(sim.buffer().wanted(), kFrame + 4ms) << "what the path asks for";
    EXPECT_GE(sim.buffer().delay(), 80ms - kFrame);
    EXPECT_LE(sim.buffer().delay(), 80ms + 10ms);
    // A second's wait, then a frame made up every 100 ms: from ~25 ms to 60+.
    const Duration expanded = sim.buffer().stats().expanded;
    EXPECT_GE(expanded, 40ms);
    EXPECT_LE(expanded, 80ms);

    Simulation after;
    after.floors = sim.floors;
    after.run(12s, 1000);
    const JitterBuffer::Stats& stats = after.buffer().stats();
    EXPECT_EQ(stats.lost, 0u);
    EXPECT_EQ(stats.concealed, 0ms);
    EXPECT_GT(stats.dropped, 0u);  // the floor gone, the delay comes back
    EXPECT_LE(after.buffer().delay(), after.buffer().target() + kFrame * 5 / 4);
}

TEST(JitterBufferTest, AFloorOutlivesAReset) {
    JitterBuffer buffer({});
    buffer.set_min_delay(70ms);
    EXPECT_EQ(buffer.target(), 70ms);
    EXPECT_EQ(buffer.wanted(), JitterBuffer::Config{}.min_delay);
    buffer.reset();
    EXPECT_EQ(buffer.target(), 70ms);
    buffer.set_min_delay(1s);
    EXPECT_EQ(buffer.target(), JitterBuffer::Config{}.max_delay);
}

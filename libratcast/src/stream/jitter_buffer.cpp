#include "ratcast/stream/jitter_buffer.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <utility>

namespace ratcast {
namespace {

using namespace std::chrono_literals;

/// The least gap worth making up, a decoder's unit (Opus's), and the shortest
/// a frame can be.
constexpr Duration kLeastGap = 2500us;

/// A delay over target by more than a frame and a quarter (so that one frame
/// fewer leaves it still over, by more than the few milliseconds a pull's
/// timing moves it), for kOverFor together, costs a frame every kDropEvery
/// until it is not; one under the floor by more than a frame has a frame made
/// up as often. By a frame and a half, as it was, a delay up to 30 ms over its
/// target stayed there for good in sound that never pauses.
constexpr Duration kOverFor = 1s;
constexpr Duration kDropEvery = 100ms;

/// A delay this far past max_delay is jumped back to the target at once. Only
/// a player that stopped asking gets there: playing on, the delay grows no
/// further than the target, at most max_delay.
constexpr Duration kStalledPast = 100ms;

/// Late frames closer than this to the last of a spike are the same spike:
/// what a path held comes out together, and one held long comes in pieces.
constexpr Duration kSpikeApart = 1s;

/// Every frame after its time for this long is a path that got longer, not one
/// that held its frames a moment: those come out together, and the next are in
/// time again.
constexpr Duration kMovedFor = 500ms;

}  // namespace

JitterBuffer::JitterBuffer(Config config)
    : config_(config),
      fastest_(config.memory),
      target_(config.min_delay),
      wanted_(config.min_delay),
      jittered_(config.min_delay) {
    assert(config.min_delay <= config.max_delay && config.max_frames > 0);
    frames_.reserve(config.max_frames + 1);
}

void JitterBuffer::reset() {
    const Config config = config_;
    const Duration floor = floor_;
    *this = JitterBuffer(config);
    set_min_delay(floor);
}

void JitterBuffer::set_min_delay(Duration floor) noexcept {
    floor = std::min(floor, config_.max_delay);
    if (floor == floor_) return;  // asked for again and again, by every pull
    floor_ = floor;
    if (last_arrival_) {
        update_target();
    } else {
        target_ = std::clamp(floor_, config_.min_delay, config_.max_delay);
    }
}

void JitterBuffer::push(EncodedFrame frame, Duration duration, Timestamp now) {
    ++stats_.received;
    if (duration >= kLeastGap) frame_duration_ = duration;
    learn(frame, now);
    if (!first_arrival_) first_arrival_ = now;

    const FrameNumber number = frame.info.number;
    if (playing_ && (number < next_number_ || frame.info.capture_time + tolerance() < cursor_)) {
        if (!path_moved(frame.info, now)) {
            settle_late(frame.info);
            return;
        }
        follow_path(frame.info, now);
    }
    late_since_.reset();
    late_run_.clear();
    const auto at = std::ranges::lower_bound(frames_, number, {},
                                             [](const EncodedFrame& f) { return f.info.number; });
    if (at != frames_.end() && at->info.number == number) {
        ++stats_.late;  // a duplicate
        return;
    }
    frames_.insert(at, std::move(frame));
    if (frames_.size() > config_.max_frames) {
        frames_.erase(frames_.begin());  // the player is not taking them
        ++stats_.dropped;
    }
}

// A frame dropped for coming after its time. What was made up while nothing
// was there is told by it up to where it ends: before its capture time,
// silence — or a loss, frames missing before it —, in its place, a loss; what
// came after it is still for the next frame to tell. A pause in speech whose
// first frame came late is otherwise all counted lost when the next plays.
void JitterBuffer::settle_late(const FrameInfo& info) {
    ++stats_.late;
    if (info.number < next_number_) return;               // a duplicate, or its place told already
    const Timestamp from = cursor_ - stats_.unexplained;  // where the making up began
    const Duration before =
        std::clamp(info.capture_time - from, Duration::zero(), stats_.unexplained);
    const Duration after = std::clamp(cursor_ - (info.capture_time + frame_duration_),
                                      Duration::zero(), stats_.unexplained - before);
    if (info.number > next_number_) {
        stats_.concealed += before;
    } else {
        stats_.silence += before;
    }
    stats_.concealed += stats_.unexplained - before - after;
    stats_.unexplained = after;
    stats_.lost += info.number + 1 - next_number_;
    next_number_ = info.number + 1;
}

// Whether `info`, come after its time, is one of a run long enough to say that
// the path itself got longer. Frames behind one that came before, duplicates and
// repairs, say nothing of it.
bool JitterBuffer::path_moved(const FrameInfo& info, Timestamp now) {
    if (info.number != newest_ || info.number < next_number_) return false;
    if (!late_since_) late_since_ = now;
    if (late_run_.size() == config_.max_frames) late_run_.erase(late_run_.begin());
    late_run_.push_back(now - info.capture_time);
    return now - *late_since_ >= kMovedFor;
}

// Count lateness from the path as it is now, by the run of late frames that told
// of it, and play on from `info`, the last of them, with the delay that takes.
// The path's past would otherwise have every frame dropped until it is forgotten:
// config_.memory of silence, the frames all there.
void JitterBuffer::follow_path(const FrameInfo& info, Timestamp now) {
    const Duration least = *std::ranges::min_element(late_run_);
    fastest_ = FastestTransit(config_.memory);
    fastest_.add(least, now);
    lateness_.fill(0);
    for (const Duration transit : late_run_) {
        const auto bucket = static_cast<size_t>((transit - least) / kBucket);
        lateness_[std::min(bucket, kBuckets - 1)] += 1.0;
    }
    // Nor was the run a spike, for the target to be held at.
    if (!spikes_.empty() && spikes_.back().last >= *late_since_) spikes_.pop_back();
    forget_spikes(now);
    update_target();
    over_since_.reset();
    under_since_.reset();

    stats_.concealed += stats_.unexplained;
    stats_.unexplained = Duration::zero();
    cursor_ = info.capture_time - target_;
    ++stats_.moved;
}

// What the frame says of the path: its transit, against the fastest lately.
void JitterBuffer::learn(const EncodedFrame& frame, Timestamp now) {
    // Ahead of every frame before it: a frame the path held. One behind is a
    // repair, which comes a round trip late whatever the path does.
    const bool in_order = !newest_ || frame.info.number > *newest_;
    if (in_order) newest_ = frame.info.number;

    const Duration transit = now - frame.info.capture_time;
    fastest_.add(transit, now);

    // Lateness beyond the base, into a histogram whose past fades over memory.
    const double fade = last_arrival_
                            ? std::exp(-std::chrono::duration<double>(now - *last_arrival_) /
                                       std::chrono::duration<double>(config_.memory))
                            : 1.0;
    last_arrival_ = now;
    for (double& weight : lateness_) weight *= fade;
    const Duration lateness = std::max(transit - *fastest_.least(), Duration::zero());
    // Told against the histogram's share, never the height held: spikes that
    // go on coming under it must go on being remembered. Only frames in order
    // tell one: a loss repaired is FEC's affair, not worth holding for.
    if (in_order && lateness > jittered_ + frame_duration_) note_spike(lateness, now);
    forget_spikes(now);
    const auto bucket = static_cast<size_t>(lateness / kBucket);
    lateness_[std::min(bucket, kBuckets - 1)] += 1.0;
    update_target();
}

void JitterBuffer::note_spike(Duration lateness, Timestamp now) {
    if (!spikes_.empty() && now - spikes_.back().last < kSpikeApart) {
        Spike& spike = spikes_.back();
        spike.last = now;
        spike.height = std::max(spike.height, lateness);
        return;
    }
    spikes_.push_back({now, lateness});
    ++stats_.spikes;
}

// Spikes past spike_memory are let go; the height held is what is left, if
// it is two spikes or more. Whether that changed.
bool JitterBuffer::forget_spikes(Timestamp now) {
    std::erase_if(spikes_,
                  [&](const Spike& spike) { return now - spike.last > config_.spike_memory; });
    Duration held{};
    if (spikes_.size() >= 2) {
        for (const Spike& spike : spikes_) held = std::max(held, spike.height);
        held += frame_duration_;
    }
    if (held == held_) return false;
    held_ = held;
    return true;
}

// The lateness that `in_time` of what is remembered keeps within, and a frame
// more: by the time a lost frame is due, the one after it is there, and its
// FEC can stand in. Spikes that recur, and the floor, if higher.
void JitterBuffer::update_target() {
    double total = 0;
    for (double weight : lateness_) total += weight;
    double within = 0;
    size_t bucket = 0;
    for (; bucket < kBuckets - 1; ++bucket) {
        within += lateness_[bucket];
        if (within >= config_.in_time * total) break;
    }
    jittered_ = std::clamp(kBucket * static_cast<int64_t>(bucket + 1) + frame_duration_,
                           config_.min_delay, config_.max_delay);
    wanted_ = std::clamp(std::max(jittered_, held_), config_.min_delay, config_.max_delay);
    target_ = std::clamp(std::max(wanted_, floor_), config_.min_delay, config_.max_delay);
}

JitterBuffer::Next JitterBuffer::next(Timestamp now) {
    // Spikes are let go in silence too, when no frame comes to do it.
    if (forget_spikes(now)) update_target();
    if (!playing_) {
        // The first frame waits the target out before it plays.
        if (frames_.empty() || now - *first_arrival_ < target_) return {};
        playing_ = true;
        cursor_ = frames_.front().info.capture_time;
        next_number_ = frames_.front().info.number;
    }

    for (;;) {
        delay_ = now - cursor_ - *fastest_.least();
        if (delay_ > config_.max_delay + kStalledPast) {
            // What was made up before the stall is told by no frame now.
            stats_.concealed += stats_.unexplained;
            stats_.unexplained = Duration::zero();
            const Duration jump = delay_ - target_;
            cursor_ += jump;
            stats_.skipped += jump;
            delay_ = target_;
        }
        // Frames the cursor went past while they waited (it cut silence, or
        // dropped a frame) are of no use now.
        while (!frames_.empty() && frames_.front().info.capture_time + tolerance() < cursor_) {
            const FrameInfo info = frames_.front().info;
            frames_.erase(frames_.begin());
            settle_late(info);
        }
        const Duration frame = frame_duration_;

        if (frames_.empty()) {
            // Nothing there: lost, late, or silence until the next frame says
            // which. Short of target, the cursor stays, and the delay grows
            // to it: all of it, or the frame after a lost one may not be there
            // with its FEC when the lost one is due.
            if (delay_ < target_) {
                const Duration wait = std::clamp(target_ - delay_, kLeastGap, frame);
                stats_.expanded += wait;
                return gap(wait, std::nullopt, false);
            }
            stats_.unexplained += frame;
            return gap(frame, std::nullopt, true);
        }

        const EncodedFrame& front = frames_.front();
        const Duration ahead = front.info.capture_time - cursor_;
        if (ahead <= tolerance()) {
            if (stretch(now)) {
                stats_.expanded += frame;
                return gap(frame, std::nullopt, false);
            }
            if (std::optional<Next> played = play_front(now)) return std::move(*played);
            continue;  // dropped to bring the delay down
        }

        if (front.info.number > next_number_) {
            // Frames before it are missing. Short of target they may yet come:
            // wait, and the delay grows. Otherwise they are lost: made up, the
            // last of them with the FEC that `front` carries.
            if (delay_ < target_) {
                const Duration wait = std::clamp(target_ - delay_, kLeastGap, frame);
                stats_.expanded += wait;
                return gap(wait, std::nullopt, false);
            }
            stats_.concealed += frame;
            if (ahead >= frame + tolerance()) return gap(frame, std::nullopt, true);
            // The last: a whole frame, as its FEC is, wherever between the
            // stamps around it the cursor was.
            Next last = gap(frame, front, false);
            cursor_ = front.info.capture_time;
            return last;
        }

        // Silence: where the delay is adjusted without a sound.
        if (delay_ > target_ + frame / 2) {
            const Duration cut = std::min(ahead, delay_ - target_);
            cursor_ += cut;
            stats_.cut += cut;
            continue;
        }
        const Duration piece = std::min(ahead, frame);
        if (delay_ < target_ - frame / 2) {
            stats_.expanded += piece;
            return gap(piece, std::nullopt, false);
        }
        stats_.silence += piece;
        return gap(piece, std::nullopt, true);
    }
}

// The front frame, due now; nullopt when it was dropped instead, the delay
// having been well over target for long enough.
std::optional<JitterBuffer::Next> JitterBuffer::play_front(Timestamp now) {
    EncodedFrame frame = std::move(frames_.front());
    frames_.erase(frames_.begin());
    const FrameNumber number = frame.info.number;
    // What was made up before it while nothing was there: for the frames
    // missing before it, or silence.
    if (number > next_number_) {
        stats_.lost += number - next_number_;
        stats_.concealed += stats_.unexplained;
    } else {
        stats_.silence += stats_.unexplained;
    }
    stats_.unexplained = Duration::zero();
    // From its own stamp, not from where the cursor was: the clocks' drift
    // then shows in the delay, which is worked off, and never adds up to a
    // cursor past frames that are in time.
    cursor_ = frame.info.capture_time + frame_duration_;
    next_number_ = number + 1;

    if (delay_ <= target_ + frame_duration_ * 5 / 4) {
        over_since_.reset();
    } else if (!over_since_) {
        over_since_ = now;
    } else if (now - *over_since_ >= kOverFor && !frames_.empty()) {
        over_since_ = now - kOverFor + kDropEvery;
        ++stats_.dropped;
        return std::nullopt;
    }

    ++stats_.played;
    Next next;
    next.kind = Next::Kind::Frame;
    next.capture_time = frame.info.capture_time;
    next.duration = frame_duration_;
    next.frame = std::move(frame);
    return next;
}

// Whether to make up a frame's worth before the front frame, due now, the
// delay having been well short of the floor — or of the spikes' height, held
// — for long enough: reached now, the next spike is not heard.
bool JitterBuffer::stretch(Timestamp now) {
    const Duration least = std::min(std::max(floor_, held_), config_.max_delay);
    if (delay_ + frame_duration_ >= least) {
        under_since_.reset();
        return false;
    }
    if (!under_since_) under_since_ = now;
    if (now - *under_since_ < kOverFor) return false;
    under_since_ = now - kOverFor + kDropEvery;
    return true;
}

JitterBuffer::Next JitterBuffer::gap(Duration duration, std::optional<EncodedFrame> after,
                                     bool advance) {
    Next next;
    next.kind = Next::Kind::Gap;
    next.capture_time = cursor_;
    next.duration = duration;
    next.frame = std::move(after);
    if (advance) cursor_ += duration;
    return next;
}

}  // namespace ratcast

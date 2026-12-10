#pragma once

/**
 * @file heard_sound.h
 * @brief What the sound device tests hear, and how they measure it: a
 * capture's blocks gathered for the test thread to wait on, a tone's
 * amplitude at one pitch, and a level.
 */

#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstddef>
#include <memory>
#include <mutex>
#include <numbers>
#include <optional>
#include <span>
#include <vector>

#include "ratcast/core/result.h"
#include "ratcast/engine/audio_frame.h"
#include "ratcast/engine/audio_source.h"

namespace ratcast::test {

inline constexpr Duration kSoundPatience = std::chrono::seconds(5);

/// What a capture handed out, for the test thread to wait on. The sink runs
/// on the capture's thread — often a real-time one of the sound system's,
/// whose graph misses its deadline while it waits — so it only ever waits for
/// a block to be added: the test thread takes the blocks out under the lock
/// and measures them outside it, a thread of no priority that the machine's
/// load may hold up for tens of milliseconds at a time. The sink and the end
/// handler share what they fill with it, and may outlive it: a capture made
/// before it, and so stopped after it goes, hands blocks to nobody.
class Heard {
public:
    AudioSource::Sink sink() {
        return [state = state_](AudioFrame block) {
            std::lock_guard lock(state->mutex);
            state->blocks.push_back(std::move(block));
            state->changed.notify_all();
        };
    }
    AudioSource::EndHandler ended() {
        return [state = state_](Result<void> outcome) {
            std::lock_guard lock(state->mutex);
            state->outcome = outcome;
            state->changed.notify_all();
        };
    }

    /// Blocks until they hold `duration` of sound with the tone in it, or
    /// nothing after kSoundPatience. Silence before the tone (the link being
    /// made) is left out.
    std::vector<AudioFrame> wait_for_tone(Duration duration) {
        const std::vector<AudioFrame> blocks =
            wait([&](const std::vector<AudioFrame>& all) { return tone_heard(all) >= duration; });
        std::vector<AudioFrame> tone;
        for (const AudioFrame& block : blocks) {
            if (!tone.empty() || loud(block)) tone.push_back(block);
        }
        return tone;
    }

    /// Blocks until `more` sound than so far has come, or kSoundPatience has
    /// passed.
    std::vector<AudioFrame> wait_for_more(Duration more) {
        std::optional<Duration> enough;
        return wait([&](const std::vector<AudioFrame>& all) {
            if (!enough) enough = heard(all) + more;
            return heard(all) >= *enough;
        });
    }

    /// Blocks once `done(blocks)`, or kSoundPatience has passed.
    template <typename Done>
    std::vector<AudioFrame> wait_until(Done done) {
        return wait(done);
    }

    std::optional<Result<void>> wait_for_end() {
        std::unique_lock lock(state_->mutex);
        state_->changed.wait_for(lock, kSoundPatience, [&] { return state_->outcome.has_value(); });
        return state_->outcome;
    }

private:
    /// The blocks so far once `done(blocks)`, or once kSoundPatience has
    /// passed: asked at once, then again as more come, outside the lock.
    template <typename Done>
    std::vector<AudioFrame> wait(Done done) {
        const auto deadline = std::chrono::steady_clock::now() + kSoundPatience;
        std::vector<AudioFrame> blocks;
        bool asked = false;
        for (;;) {
            {
                std::unique_lock lock(state_->mutex);
                const std::vector<AudioFrame>& all = state_->blocks;
                state_->changed.wait_until(lock, deadline,
                                           [&] { return !asked || all.size() > blocks.size(); });
                blocks.insert(blocks.end(), all.begin() + std::ptrdiff_t(blocks.size()), all.end());
            }
            asked = true;
            if (done(blocks) || std::chrono::steady_clock::now() >= deadline) return blocks;
        }
    }

    static Duration heard(const std::vector<AudioFrame>& blocks) {
        Duration heard{};
        for (const AudioFrame& block : blocks) heard += block.duration();
        return heard;
    }

    static bool loud(const AudioFrame& block) {
        for (float s : block.samples()) {
            if (std::abs(s) > 0.1f) return true;
        }
        return false;
    }

    static Duration tone_heard(const std::vector<AudioFrame>& blocks) {
        Duration heard{};
        bool started = false;
        for (const AudioFrame& block : blocks) {
            started = started || loud(block);
            if (started) heard += block.duration();
        }
        return heard;
    }

    struct State {
        std::mutex mutex;
        std::condition_variable changed;
        std::vector<AudioFrame> blocks;
        std::optional<Result<void>> outcome;
    };
    std::shared_ptr<State> state_ = std::make_shared<State>();
};

/// The amplitude of a tone at `frequency` in one channel of the last 200 ms
/// of `blocks`, at 48 kHz (Goertzel's algorithm; a whole number of cycles of
/// a multiple of 5 Hz fits in 200 ms, so a tone at one is measured whole).
inline double amplitude(const std::vector<AudioFrame>& blocks, double frequency,
                        size_t channel = 0) {
    std::vector<float> samples;
    for (const AudioFrame& block : blocks) {
        const size_t channels = block.format().channels;
        for (size_t i = channel; i < block.samples().size(); i += channels)
            samples.push_back(block.samples()[i]);
    }
    const size_t length = 48'000 / 5;
    if (samples.size() < length) return 0;
    const double coefficient = 2 * std::cos(2 * std::numbers::pi * frequency / 48'000);
    double s1 = 0;
    double s2 = 0;
    for (float x : std::span(samples).last(length)) {
        const double s0 = x + coefficient * s1 - s2;
        s2 = s1;
        s1 = s0;
    }
    return 2 * std::sqrt(s1 * s1 + s2 * s2 - coefficient * s1 * s2) / double(length);
}

inline float rms(const std::vector<AudioFrame>& blocks) {
    double sum = 0;
    size_t count = 0;
    for (const AudioFrame& block : blocks) {
        for (float s : block.samples()) sum += double(s) * s;
        count += block.samples().size();
    }
    return count ? float(std::sqrt(sum / count)) : 0.0f;
}

}  // namespace ratcast::test

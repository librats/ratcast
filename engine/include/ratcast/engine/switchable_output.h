#pragma once

/**
 * @file switchable_output.h
 * @brief An output whose device can be changed while it plays, and that
 *        plays on while its device will not.
 *
 * A SwitchableOutput stands for a device to whoever plays into it — a mixer,
 * a player — and hands what they pull to the device it holds now. Switched to
 * another, the one it held is stopped and the new one started with the same
 * pull, so that what plays goes on there, told the new device's play times,
 * and nobody above it has to start again.
 *
 * A device may refuse to start — a Bluetooth headset busy changing between
 * its music and its headset modes says it is in use for seconds at a time —
 * or stop by itself, gone. Neither ends what plays: the sound is pulled in
 * real time by a stand-in, and dropped, while the device is tried again —
 * after `retry`, then less and less often, up to four times that apart —
 * till it starts. Those who play into it see a device that always works and
 * are never told it ended. Thread-safe.
 */

#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>

#include "ratcast/core/result.h"
#include "ratcast/core/time.h"
#include "ratcast/engine/audio_device.h"

namespace ratcast {

struct SwitchableOutputConfig {
    /// How long after a device would not start, or went, it is tried again.
    Duration retry = std::chrono::seconds(1);
    /// What pulls the sound while no device plays it: null for a
    /// VirtualOutput of the device's format, on the steady clock.
    std::unique_ptr<AudioOutput> stand_in = {};
};

class SwitchableOutput final : public AudioOutput {
public:
    /// Precondition: `device` is not null, nor a stand-in in `config` of
    /// another format.
    explicit SwitchableOutput(std::unique_ptr<AudioOutput> device,
                              SwitchableOutputConfig config = {});
    ~SwitchableOutput() override;

    /// The format of the device it was made with, which every one it is
    /// switched to has.
    const AudioFormat& format() const noexcept override { return format_; }

    /// Starts playing on the device, or — the device refusing — on the
    /// stand-in while it is tried again. Fails only if started already, or
    /// if the stand-in will not start either. `ended` is never called.
    Result<void> start(Pull pull, EndHandler ended) override;
    void stop() override;

    /// Play on `device` from now on: started at once if this is playing, or
    /// tried again till it does — what was held before let go of either way.
    /// Fails with InvalidArgument for a device of another format, or none,
    /// and then plays on where it did.
    Result<void> switch_to(std::unique_ptr<AudioOutput> device);

    /// Whether the device plays what is pulled now, rather than the stand-in.
    bool on_device() const;

private:
    using SteadyTime = std::chrono::steady_clock::time_point;

    /// With mutex_: play on the device if it starts, else on the stand-in
    /// with the device tried again later. Nothing playing before. Whether
    /// either plays.
    bool play();
    /// With mutex_: stop whichever plays.
    void stop_playing();
    /// With mutex_, signal_mutex_ not: when the device is tried next.
    void try_again_at(std::optional<SteadyTime> when);
    /// The retrying thread's: tries the device as it is due, and takes the
    /// stand-in up as the device goes.
    void retry_loop();

    const AudioFormat format_;
    const Duration retry_;

    std::mutex lifecycle_;  ///< start(), stop() and switch_to(), one at a time

    /// The devices and what plays: held while either is started or stopped.
    mutable std::mutex mutex_;
    std::unique_ptr<AudioOutput> device_;
    std::unique_ptr<AudioOutput> stand_in_;
    Pull pull_;  ///< while started: what either is started with
    bool started_ = false;
    bool on_device_ = false;      ///< else on the stand-in
    uint64_t device_starts_ = 0;  ///< each start of a device, to tell an old one's end
    int failures_ = 0;            ///< the device's starts that failed in a row
    SteadyTime down_since_{};     ///< when the device stopped playing

    /// The retrying thread's wake-ups. Taken after mutex_, never before:
    /// a device's end handler takes it alone, so that stopping the device
    /// with mutex_ held can wait for that handler.
    std::mutex signal_mutex_;
    std::condition_variable signal_;
    bool quit_ = false;
    std::optional<uint64_t> gone_;        ///< the device start that ended by itself
    Result<void> gone_outcome_{};         ///< how it ended
    std::optional<SteadyTime> next_try_;  ///< when the device is tried again
    std::thread retrying_;
};

}  // namespace ratcast

#include "ratcast/engine/switchable_output.h"

#include <algorithm>
#include <utility>

#include "ratcast/engine/virtual_output.h"

#include "librats/util/logger.h"

namespace ratcast {

namespace {

std::unique_ptr<AudioOutput> stand_in_for(const AudioFormat& format,
                                          std::unique_ptr<AudioOutput> given) {
    if (given) return given;
    return std::make_unique<VirtualOutput>(VirtualOutputConfig{.format = format});
}

}  // namespace

SwitchableOutput::SwitchableOutput(std::unique_ptr<AudioOutput> device,
                                   SwitchableOutputConfig config)
    : format_(device->format()),
      retry_(std::max<Duration>(config.retry, std::chrono::milliseconds(1))),
      device_(std::move(device)),
      stand_in_(stand_in_for(format_, std::move(config.stand_in))) {}

SwitchableOutput::~SwitchableOutput() { stop(); }

Result<void> SwitchableOutput::start(Pull pull, EndHandler /*ended*/) {
    std::lock_guard lifecycle(lifecycle_);
    {
        std::lock_guard lock(mutex_);
        if (started_ || !pull) return fail(Errc::InvalidArgument);
        pull_ = std::move(pull);
        failures_ = 0;
        if (!play()) {  // the stand-in would not start either
            pull_ = {};
            try_again_at(std::nullopt);
            return fail(Errc::Unavailable);
        }
        started_ = true;
    }
    {
        std::lock_guard signal(signal_mutex_);
        quit_ = false;
    }
    retrying_ = std::thread(&SwitchableOutput::retry_loop, this);
    return {};
}

void SwitchableOutput::stop() {
    std::lock_guard lifecycle(lifecycle_);
    {
        std::lock_guard signal(signal_mutex_);
        quit_ = true;
    }
    signal_.notify_all();
    if (retrying_.joinable()) retrying_.join();
    std::lock_guard lock(mutex_);
    if (!started_) return;
    stop_playing();
    pull_ = {};
    started_ = false;
    std::lock_guard signal(signal_mutex_);
    gone_.reset();
    next_try_.reset();
}

Result<void> SwitchableOutput::switch_to(std::unique_ptr<AudioOutput> device) {
    if (!device || device->format() != format_) return fail(Errc::InvalidArgument);
    std::lock_guard lifecycle(lifecycle_);
    std::lock_guard lock(mutex_);
    if (!started_) {
        device_ = std::move(device);
        return {};
    }
    // One device pulls at a time: the pull is no one's to share.
    stop_playing();
    device_ = std::move(device);
    failures_ = 0;
    play();
    return {};
}

bool SwitchableOutput::on_device() const {
    std::lock_guard lock(mutex_);
    return started_ && on_device_;
}

bool SwitchableOutput::play() {
    const uint64_t start = ++device_starts_;
    const Result<void> started = device_->start(pull_, [this, start](Result<void> outcome) {
        // The device's thread, which stop() may be waiting for: no mutex_.
        {
            std::lock_guard signal(signal_mutex_);
            gone_ = start;
            gone_outcome_ = outcome;
        }
        signal_.notify_all();
    });
    if (started) {
        if (failures_ > 0) {
            const auto down = std::chrono::steady_clock::now() - down_since_;
            LOG_INFO("engine",
                     "the sound output plays again, "
                         << failures_ << (failures_ == 1 ? " try" : " tries") << " and "
                         << std::chrono::duration_cast<std::chrono::milliseconds>(down).count()
                         << " ms later");
        }
        on_device_ = true;
        failures_ = 0;
        try_again_at(std::nullopt);
        return true;
    }
    if (failures_ == 0) {
        down_since_ = std::chrono::steady_clock::now();
        LOG_WARN("engine", "the sound output will not start ("
                               << to_string(started.error())
                               << "): nothing is heard while it is tried again");
    }
    on_device_ = false;
    const Result<void> standing = stand_in_->start(pull_, {});
    if (!standing) {
        LOG_WARN("engine",
                 "nothing can take the sound output's place: " << to_string(standing.error()));
    }
    ++failures_;
    // Less often as it goes on refusing: 1, 2, then 4 times `retry` apart.
    const int times = 1 << std::min(failures_ - 1, 2);
    try_again_at(std::chrono::steady_clock::now() +
                 std::chrono::duration_cast<std::chrono::steady_clock::duration>(retry_ * times));
    return static_cast<bool>(standing);
}

void SwitchableOutput::stop_playing() {
    if (on_device_) {
        device_->stop();
        on_device_ = false;
    } else {
        stand_in_->stop();
    }
}

void SwitchableOutput::try_again_at(std::optional<SteadyTime> when) {
    {
        std::lock_guard signal(signal_mutex_);
        next_try_ = when;
    }
    signal_.notify_all();
}

void SwitchableOutput::retry_loop() {
    std::unique_lock signal(signal_mutex_);
    for (;;) {
        if (quit_) return;
        const bool due = gone_ || (next_try_ && std::chrono::steady_clock::now() >= *next_try_);
        if (!due) {
            if (next_try_) {
                signal_.wait_until(signal, *next_try_);
            } else {
                signal_.wait(signal);
            }
            continue;
        }
        const std::optional<uint64_t> gone = std::exchange(gone_, std::nullopt);
        const Result<void> outcome = gone_outcome_;
        signal.unlock();
        {
            std::lock_guard lock(mutex_);
            if (started_) {
                if (gone) {
                    // The end of a device let go of since is no news.
                    if (*gone == device_starts_ && on_device_) {
                        if (outcome) {
                            LOG_WARN("engine", "the sound output's device went: started again");
                        } else {
                            LOG_WARN("engine", "the sound output stopped ("
                                                   << to_string(outcome.error())
                                                   << "): started again");
                        }
                        stop_playing();
                        play();
                    }
                } else if (!on_device_) {
                    stand_in_->stop();
                    play();
                }
            }
        }
        signal.lock();
    }
}

}  // namespace ratcast

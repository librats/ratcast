#include "choice_previews.h"

#include <algorithm>
#include <utility>

#include "ratcast/engine/video_convert.h"

namespace ratcast::app {
namespace {

/// The most lines one is shown at.
constexpr uint32_t kLines = 360;

/// `picture` in memory, no larger than it is shown: a source that could not
/// make its own small (no GPU to do it, a virtual machine's) hands them out
/// as large as the screen.
Result<VideoFrame> made_small(FrameScaler& scaler, const VideoFrame& picture) {
    const PictureSize size = fit_lines(picture.width(), picture.height(), kLines);
    if (size != PictureSize{picture.width(), picture.height()}) {
        const Result<VideoFrame> small = scaler.scale(picture, size.width, size.height);
        if (small && small->empty()) return small;
        if (small) return download_frame(*small);
    }
    // Read out here, not on the window's render thread for every one shown.
    return download_frame(picture);
}

}  // namespace

ChoicePreviews::ChoicePreviews(std::vector<Open> choices) {
    choices_.reserve(choices.size());
    for (Open& open : choices) choices_.push_back({.open = std::move(open)});
    thread_ = std::jthread([this](const std::stop_token& stop) { run(stop); });
}

ChoicePreviews::~ChoicePreviews() { close(); }

void ChoicePreviews::show(size_t index, VideoSource::Sink sink) {
    {
        std::lock_guard lock(mutex_);
        if (index >= choices_.size()) return;
        choices_[index].sink = std::move(sink);
        choices_[index].changed = true;
    }
    changed_.notify_all();
}

void ChoicePreviews::close() {
    thread_.request_stop();
    if (thread_.joinable()) thread_.join();
}

std::optional<size_t> ChoicePreviews::next() const {
    const auto found = std::ranges::find_if(
        choices_, [](const Choice& choice) { return choice.changed || choice.ended; });
    if (found == choices_.end()) return std::nullopt;
    return size_t(found - choices_.begin());
}

void ChoicePreviews::run(const std::stop_token& stop) {
    // This thread's alone: stopped as it ends.
    std::vector<std::unique_ptr<VideoSource>> sources(choices_.size());
    std::unique_lock lock(mutex_);
    while (changed_.wait(lock, stop, [&] { return next().has_value(); }), !stop.stop_requested()) {
        const size_t index = *next();
        Choice& choice = choices_[index];
        const bool open = std::exchange(choice.changed, false) && choice.sink && choice.open;
        const VideoSource::Sink sink = choice.sink;
        // Unlocked: a capture's thread may be telling that it ended, which
        // stopping it waits for.
        lock.unlock();
        sources[index].reset();
        lock.lock();
        choice.ended = false;
        if (!open) continue;
        lock.unlock();
        Result<std::unique_ptr<VideoSource>> source = choice.open();
        if (source) {
            const Result<void> started = (*source)->start(
                [sink, scaler = std::make_shared<FrameScaler>()](const VideoFrame& picture) {
                    Result<VideoFrame> small = made_small(*scaler, picture);
                    if (small && !small->empty()) sink(std::move(*small));
                },
                [this, &choice](Result<void>) {
                    {
                        std::lock_guard ended(mutex_);
                        choice.ended = true;
                    }
                    changed_.notify_all();
                });
            if (started) sources[index] = std::move(*source);
        }
        lock.lock();
    }
    lock.unlock();
    sources.clear();
}

}  // namespace ratcast::app

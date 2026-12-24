#pragma once

/**
 * @file choice_previews.h
 * @brief What the screens and windows offered for a share show, as it moves.
 *
 * Each is a capture of its own (ScreenChoice::preview), open only while it is
 * shown somewhere: a list scrolled past it lets it go. They are opened and
 * stopped one after another on a thread of this one's, since either takes as
 * long as the system does; their pictures go to their sinks, in memory, from
 * the captures' threads.
 */

#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <thread>
#include <vector>

#include "ratcast/core/result.h"
#include "ratcast/engine/video_source.h"

namespace ratcast::app {

class ChoicePreviews {
public:
    /// Opens one's pictures; none where it has none.
    using Open = std::function<Result<std::unique_ptr<VideoSource>>()>;

    explicit ChoicePreviews(std::vector<Open> choices);
    ~ChoicePreviews();
    ChoicePreviews(const ChoicePreviews&) = delete;
    ChoicePreviews& operator=(const ChoicePreviews&) = delete;

    /// The pictures of the one at `index` to `sink` from now on, in place of
    /// where they went; an empty sink: nowhere, its capture let go. Returns at
    /// once; a picture may still come to the sink before.
    void show(size_t index, VideoSource::Sink sink);

    /// Let go of every capture, and wait for them to stop: no picture comes
    /// after, whatever is shown. Not from two threads at once.
    void close();

private:
    struct Choice {
        Open open;
        VideoSource::Sink sink;  ///< empty: not shown
        bool changed = false;    ///< the sink, since the thread last looked
        bool ended = false;      ///< its capture, by itself: to be let go
    };

    void run(const std::stop_token& stop);
    /// The first there is something to do for; none: nothing.
    std::optional<size_t> next() const;

    std::mutex mutex_;
    std::condition_variable_any changed_;
    std::vector<Choice> choices_;
    std::jthread thread_;
};

}  // namespace ratcast::app

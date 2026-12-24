#pragma once

/**
 * @file preview.h
 * @brief What a source shows, seen by its sender as it goes.
 *
 * with_preview() hands each picture of a source to a preview as well as to its
 * publisher. A camera's small pictures may go to a view as they are. A
 * screen's would cost a view the upload of every one at full size — at 1440p
 * and 60 a second, 330 MB a second — to show them in a corner: a Preview makes
 * them small first, to fit within the pixels they are shown on (set_size()),
 * where they are — one in GPU memory by the GPU (FrameScaler), read out only
 * once small — on a thread of its own so that the source never waits for it.
 * Every picture, or no more than so many a second (set_frame_rate()); one the
 * same as the last is not shown again: a screen shared with its own preview on
 * it would otherwise never be still, each picture shown making the next. While
 * nothing looks (no sink), it does nothing at all.
 */

#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <thread>

#include "ratcast/core/time.h"
#include "ratcast/engine/video_convert.h"
#include "ratcast/engine/video_frame.h"
#include "ratcast/engine/video_source.h"

namespace ratcast {

/// `source`, each of its pictures handed to `preview` as well (on the
/// source's thread, before the publisher has it). Pictures are shared, not
/// copied.
std::unique_ptr<VideoSource> with_preview(std::unique_ptr<VideoSource> source,
                                          VideoSource::Sink preview);

struct PreviewConfig {
    /// The largest a picture is shown: a corner of a window, on a screen of
    /// twice the pixels.
    uint32_t max_width = 640;
    uint32_t max_height = 360;
    /// Pictures a second at most; 0: every one of the source's.
    uint32_t frame_rate = 0;
};

class Preview {
public:
    explicit Preview(PreviewConfig config = {});
    ~Preview();
    Preview(const Preview&) = delete;
    Preview& operator=(const Preview&) = delete;

    /// Where the pictures go from now on, on the preview's thread; empty:
    /// nowhere, and none is taken. Once this returns the sink before is not
    /// called again.
    void set_sink(VideoSource::Sink sink);

    /// The largest a picture is shown from the next on (PreviewConfig::
    /// max_width, max_height), its proportions kept, never made larger.
    void set_size(uint32_t max_width, uint32_t max_height);
    /// Pictures a second at most from now on (PreviewConfig::frame_rate).
    void set_frame_rate(uint32_t frame_rate);

    /// A picture of the source, from its thread: kept when one is due — the
    /// newest only, until the preview's thread takes it — and passed over
    /// otherwise. Never waits for a picture to be made small.
    void take(const VideoFrame& picture);

private:
    void run(std::stop_token stop);
    /// `picture`, let go of as soon as may be, in memory and no larger than
    /// `most`.
    Result<VideoFrame> made_small(VideoFrame picture, PictureSize most);

    FrameScaler scaler_;  ///< the thread's alone

    std::mutex mutex_;
    PictureSize most_;
    Duration interval_;  ///< between two pictures at least; zero: every one
    std::condition_variable_any wake_;
    bool shown_ = false;  ///< there is a sink
    std::optional<VideoFrame> pending_;
    std::optional<Timestamp> due_;  ///< the capture time the next picture is kept from

    std::mutex sink_mutex_;  ///< held while the sink is called
    VideoSource::Sink sink_;
    VideoFrame last_;  ///< what it was given last

    std::jthread thread_;  ///< last: it stops before the rest goes
};

}  // namespace ratcast

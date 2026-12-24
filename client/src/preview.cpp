#include "ratcast/client/preview.h"

#include <algorithm>
#include <cstring>
#include <utility>

namespace ratcast {
namespace {

class Previewed final : public VideoSource {
public:
    Previewed(std::unique_ptr<VideoSource> source, Sink preview)
        : source_(std::move(source)), preview_(std::move(preview)) {}
    ~Previewed() override { stop(); }

    Result<void> start(Sink sink, EndHandler ended) override {
        return source_->start(
            [this, sink = std::move(sink)](VideoFrame picture) {
                if (preview_) preview_(picture);
                sink(std::move(picture));
            },
            std::move(ended));
    }
    void stop() override { source_->stop(); }
    void limit_size(uint32_t lines) override { source_->limit_size(lines); }
    bool follows_limit() const override { return source_->follows_limit(); }

private:
    std::unique_ptr<VideoSource> source_;
    const Sink preview_;
};

Duration interval_of(uint32_t frame_rate) {
    return frame_rate == 0 ? Duration::zero()
                           : Duration(std::chrono::seconds(1)) / Duration::rep(frame_rate);
}

/// The size of a `width` x `height` picture within `most`, its proportions
/// kept: even, and no larger than it is.
PictureSize fit_within(uint32_t width, uint32_t height, PictureSize most) {
    const auto even = [](uint64_t size) { return uint32_t(std::max<uint64_t>(size & ~1ull, 2)); };
    if (width <= most.width && height <= most.height) return {even(width), even(height)};
    // The side that reaches the edge first takes all of it, the other is
    // rounded to the nearest even.
    const auto across = [&](uint32_t side, uint32_t to, uint32_t from) {
        return even((uint64_t(side) * to + from / 2) / from + 1);
    };
    if (uint64_t(width) * most.height >= uint64_t(height) * most.width)
        return {even(most.width), std::min(across(height, most.width, width), even(most.height))};
    return {std::min(across(width, most.height, height), even(most.width)), even(most.height)};
}

/// Whether two pictures in memory look the same.
bool same(const VideoFrame& a, const VideoFrame& b) {
    if (a.empty() || b.empty() || a.format() != b.format() || a.width() != b.width() ||
        a.height() != b.height() || a.color_space() != b.color_space()) {
        return false;
    }
    for (size_t i = 0; i < a.plane_count(); ++i) {
        const VideoFrame::Plane& p = a.plane(i);
        const VideoFrame::Plane& q = b.plane(i);
        const size_t bytes = plane_row_bytes(a.format(), i, a.width());
        for (size_t y = 0; y < plane_rows(a.format(), i, a.height()); ++y) {
            if (std::memcmp(p.data + y * p.stride, q.data + y * q.stride, bytes) != 0) return false;
        }
    }
    return true;
}

}  // namespace

std::unique_ptr<VideoSource> with_preview(std::unique_ptr<VideoSource> source,
                                          VideoSource::Sink preview) {
    return std::make_unique<Previewed>(std::move(source), std::move(preview));
}

Preview::Preview(PreviewConfig config)
    : most_{config.max_width, config.max_height},
      interval_(interval_of(config.frame_rate)),
      thread_([this](std::stop_token stop) { run(stop); }) {}

// The thread, stopped first, wakes: wake_ waits on its stop token.
Preview::~Preview() = default;

void Preview::set_sink(VideoSource::Sink sink) {
    {
        std::lock_guard lock(mutex_);
        shown_ = static_cast<bool>(sink);
        if (!shown_) pending_.reset();
    }
    std::lock_guard lock(sink_mutex_);
    sink_ = std::move(sink);
    last_ = {};  // another's: shown to this one whatever it is
}

void Preview::set_size(uint32_t max_width, uint32_t max_height) {
    std::lock_guard lock(mutex_);
    most_ = {max_width, max_height};
}

void Preview::set_frame_rate(uint32_t frame_rate) {
    std::lock_guard lock(mutex_);
    interval_ = interval_of(frame_rate);
    due_.reset();
}

void Preview::take(const VideoFrame& picture) {
    {
        std::lock_guard lock(mutex_);
        if (!shown_) return;
        // Due by the capture times, so that the rate holds whatever the
        // source's; one from long before the last (another source, on
        // another clock) starts them again.
        if (interval_ > Duration::zero()) {
            const Timestamp time = picture.capture_time();
            if (due_ && time + interval_ < *due_) due_.reset();
            if (due_ && time < *due_) return;
            due_ = due_ ? *due_ + interval_ : time;
            if (*due_ <= time) due_ = time + interval_;  // after a gap: from now
        }
        pending_ = picture;
    }
    wake_.notify_one();
}

Result<VideoFrame> Preview::made_small(VideoFrame picture, PictureSize most) {
    const PictureSize size = fit_within(picture.width(), picture.height(), most);
    if (size != PictureSize{picture.width(), picture.height()}) {
        Result<VideoFrame> small = scaler_.scale(picture, size.width, size.height);
        if (!small && small.error() == Errc::Unavailable) {  // no FFmpeg: by a whole factor
            small = shrink_frame(
                picture, shrink_factor(picture.width(), picture.height(), most.width, most.height));
        }
        if (!small) return small;
        picture = std::move(*small);  // the source's buffer back to it before the read
    }
    // Read out here, not on the window's render thread, and nothing of a
    // source's few GPU pictures kept by who shows it.
    return download_frame(picture);
}

void Preview::run(std::stop_token stop) {
    for (;;) {
        VideoFrame picture;
        PictureSize most;
        {
            std::unique_lock lock(mutex_);
            if (!wake_.wait(lock, stop, [&] { return pending_.has_value(); })) return;
            picture = std::move(*pending_);
            pending_.reset();
            most = most_;
        }
        Result<VideoFrame> small = made_small(std::move(picture), most);
        // A format of no 4:2:0, or every picture the GPU made still held.
        if (!small || small->empty()) continue;
        std::lock_guard lock(sink_mutex_);
        if (!sink_ || same(*small, last_)) continue;
        last_ = *small;
        sink_(std::move(*small));
    }
}

}  // namespace ratcast

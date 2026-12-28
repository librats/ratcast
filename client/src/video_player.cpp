#include "ratcast/client/video_player.h"

#include <algorithm>
#include <chrono>
#include <utility>
#include <vector>

#include "ratcast/engine/real_time.h"
#include "ratcast/log.h"

namespace ratcast {
namespace {

/// `now`'s counts since `then`; a count below what it was there counts afresh
/// (the stream withdrawn and offered again since).
IncomingStreamStats counted_since(const IncomingStreamStats& now, const IncomingStreamStats& then) {
    const auto since = [](uint64_t a, uint64_t b) { return a >= b ? a - b : a; };
    IncomingStreamStats counted = now;
    counted.bytes = since(now.bytes, then.bytes);
    counted.frames.received = since(now.frames.received, then.frames.received);
    counted.frames.delivered = since(now.frames.delivered, then.frames.delivered);
    counted.frames.late = since(now.frames.late, then.frames.late);
    counted.frames.superseded = since(now.frames.superseded, then.frames.superseded);
    counted.frames.undecodable = since(now.frames.undecodable, then.frames.undecodable);
    counted.frames.lost = since(now.frames.lost, then.frames.lost);
    counted.frames.keyframe_requests =
        since(now.frames.keyframe_requests, then.frames.keyframe_requests);
    counted.relayed_messages = since(now.relayed_messages, then.relayed_messages);
    counted.relayed_bytes = since(now.relayed_bytes, then.relayed_bytes);
    counted.relay_held_back = since(now.relay_held_back, then.relay_held_back);
    counted.opened = since(now.opened, then.opened);
    counted.unopened = since(now.unopened, then.unopened);
    return counted;
}

}  // namespace

VideoPlayer::VideoPlayer(MediaSession& session, PeerId peer, StreamDescription description,
                         Sink sink, VideoPlayerConfig config)
    : session_(session),
      peer_(std::move(peer)),
      stream_(description.id),
      sink_(std::move(sink)),
      config_(config),
      layer_(description),
      description_(std::move(description)),
      schedule_(max_delay()) {
    stats_.layer = stream_;
}

VideoPlayer::~VideoPlayer() { stop(); }

Result<void> VideoPlayer::start() {
    std::lock_guard lifecycle(lifecycle_);
    if (thread_.joinable()) return fail(Errc::InvalidArgument);
    if (Result<void> opened = open_decoder(description_); !opened) return opened;
    // Counted from here: what the stream had before is another player's.
    const std::optional<IncomingStreamStats> counted = session_.incoming_stats(peer_, stream());
    {
        std::lock_guard lock(mutex_);
        running_ = true;
        awaiting_keyframe_ = false;
        drop_queue();
        waiting_ = false;
        counted_from_[stream()] = counted.value_or(IncomingStreamStats{});
    }
    schedule_.reset();
    held_.clear();
    decode_estimate_ = Duration::zero();
    started_at_ = SteadyClock::instance().now();
    shown_ = false;
    {
        std::lock_guard lock(stats_mutex_);
        stats_.pace.restart();
    }
    thread_ = std::thread(&VideoPlayer::run, this);
    if (Result<void> subscribed = session_.subscribe(peer_, stream()); !subscribed) {
        {
            std::lock_guard lock(mutex_);
            running_ = false;
        }
        wake_.notify_one();
        thread_.join();
        return subscribed;
    }
    return {};
}

void VideoPlayer::stop() {
    std::lock_guard lifecycle(lifecycle_);
    if (!thread_.joinable()) return;
    std::optional<StreamId> next;
    std::vector<StreamId> let_go;
    {
        std::lock_guard lock(mutex_);
        running_ = false;
        drop_queue();
        if (next_) next = next_->id;
        next_.reset();
        let_go.swap(let_go_);
    }
    session_.unsubscribe(peer_, stream());
    if (next) session_.unsubscribe(peer_, *next);
    for (const StreamId layer : let_go) session_.unsubscribe(peer_, layer);
    wake_.notify_one();
    thread_.join();
    decoder_.reset();
    held_.clear();
}

void VideoPlayer::push(EncodedFrame frame) {
    const Timestamp now = SteadyClock::instance().now();
    bool overflow = false;
    bool switched = false;
    size_t dropped = 0;
    const StreamId id = frame.info.stream;
    {
        std::lock_guard lock(mutex_);
        if (!running_) return;
        if (next_ && id == next_->id) {
            // A layer still subscribed to as it was switched to again sends
            // on: from its keyframe.
            if (!frame.info.keyframe) return;
            // The new layer's first frame, a keyframe: its frames from now on.
            // The one before plays on up to it, in the pictures decoded
            // already and the frames that wait for their time; frames the
            // decoder is behind with are dropped.
            if (awaiting_keyframe_ || early_ == 0) drop_queue();
            let_go_.push_back(stream_.exchange(id));
            layer_ = *next_;
            // What was announced of the one before is no more.
            news_ = {std::move(*next_), switch_asked_at_};
            next_.reset();
            awaiting_keyframe_ = false;
            switched = true;
        } else if (id != stream_) {
            return;  // the layer let go, its last frames on their way
        }
        if (!waiting_ && queue_.size() >= config_.max_queued_frames + early_) {
            // The decoder cannot keep up: start again from a keyframe rather
            // than lag further behind.
            dropped = queue_.size() + 1;
            drop_queue();
            awaiting_keyframe_ = true;
            overflow = true;
        } else {
            queue_.push_back({std::move(frame), now, std::exchange(news_, {})});
            if (waiting_) early_ = queue_.size();
        }
    }
    {
        std::lock_guard lock(stats_mutex_);
        ++stats_.frames;
        stats_.dropped += dropped;
        if (overflow) ++stats_.fell_behind;
        if (switched) {
            ++stats_.layer_switches;
            stats_.layer = id;
        }
    }
    if (overflow) {
        request_keyframe();
    } else {
        wake_.notify_one();
    }
}

void VideoPlayer::update(const StreamDescription& description) {
    std::lock_guard lock(mutex_);
    if (description.id == stream_) {
        layer_ = description;
        news_.description = description;
    } else if (next_ && description.id == next_->id) {
        next_ = description;
    }
}

void VideoPlayer::switch_to(const StreamDescription& layer) {
    std::optional<StreamId> called_off;
    bool subscribe = false;
    bool still = false;  ///< let go a moment ago, not yet unsubscribed
    // Counted from here, played before or not: what it had is of then.
    const std::optional<IncomingStreamStats> counted = session_.incoming_stats(peer_, layer.id);
    {
        std::lock_guard lock(mutex_);
        if (!running_ || (next_ && next_->id == layer.id)) return;
        if (next_) called_off = next_->id;
        if (layer.id == stream_) {
            next_.reset();
        } else {
            next_ = layer;
            switch_asked_at_ = SteadyClock::instance().now();
            subscribe = true;
            still = std::erase(let_go_, layer.id) > 0;
            counted_from_[layer.id] = counted.value_or(IncomingStreamStats{});
        }
    }
    if (called_off) session_.unsubscribe(peer_, *called_off);
    // From its next keyframe, which the sender is asked for as it subscribes
    // — or, subscribed still, asked for here.
    if (subscribe) (void)session_.subscribe(peer_, layer.id);
    if (still) session_.request_keyframe(peer_, layer.id);
}

bool VideoPlayer::takes(StreamId stream) const {
    std::lock_guard lock(mutex_);
    return stream == stream_ || (next_ && next_->id == stream);
}

std::optional<StreamId> VideoPlayer::switching_to() const {
    std::lock_guard lock(mutex_);
    return next_ ? std::optional(next_->id) : std::nullopt;
}

std::optional<StreamDescription> VideoPlayer::layer(StreamId stream) const {
    std::lock_guard lock(mutex_);
    if (stream == stream_) return layer_;
    if (next_ && next_->id == stream) return next_;
    return std::nullopt;
}

StreamDescription VideoPlayer::description() const {
    std::lock_guard lock(mutex_);
    return layer_;
}

std::optional<IncomingStreamStats> VideoPlayer::stream_stats(StreamId layer) const {
    std::optional<IncomingStreamStats> from;
    {
        std::lock_guard lock(mutex_);
        if (const auto it = counted_from_.find(layer); it != counted_from_.end()) from = it->second;
    }
    std::optional<IncomingStreamStats> now = session_.incoming_stats(peer_, layer);
    if (now && from) *now = counted_since(*now, *from);
    return now;
}

VideoPlayerStats VideoPlayer::stats() const {
    std::lock_guard lock(stats_mutex_);
    return stats_;
}

bool VideoPlayer::enough_ahead() const {
    if (!decoder_) return false;
    const size_t most = config_.max_ahead.value_or(decoder_->info().pictures_ahead);
    return most != 0 && held_.size() >= most;
}

void VideoPlayer::drop_queue() {
    // The last of each, unless there is newer.
    News last;
    for (Arrival& arrival : queue_) {
        if (arrival.news.description) last.description = std::move(arrival.news.description);
        if (arrival.news.switch_asked_at) last.switch_asked_at = arrival.news.switch_asked_at;
    }
    if (!news_.description) news_.description = std::move(last.description);
    if (!news_.switch_asked_at) news_.switch_asked_at = last.switch_asked_at;
    queue_.clear();
    early_ = 0;
}

void VideoPlayer::run() {
    // Each picture is shown when it is due: the waits for it must end then.
    keep_time_on_this_thread();
    for (;;) {
        std::optional<Arrival> arrival;
        std::vector<StreamId> let_go;
        bool dropped = false;
        const bool enough = enough_ahead();
        {
            std::unique_lock lock(mutex_);
            waiting_ = enough;
            if (enough) early_ = queue_.size();
            // Wake for a frame to decode, unless enough are, or when the next
            // picture is due.
            const auto woken = [&] {
                return !running_ || !let_go_.empty() || (!enough && !queue_.empty());
            };
            if (held_.empty()) {
                wake_.wait(lock, woken);
            } else {
                wake_.wait_until(lock, held_.front().due, woken);
            }
            if (!running_) return;
            waiting_ = false;
            let_go.swap(let_go_);
            if (!enough && !queue_.empty()) {
                arrival = std::move(queue_.front());
                queue_.pop_front();
                early_ = std::min(early_, queue_.size());
                dropped = awaiting_keyframe_ && !arrival->frame.info.keyframe;
                if (!dropped) awaiting_keyframe_ = false;
            }
        }
        for (const StreamId layer : let_go) session_.unsubscribe(peer_, layer);

        std::optional<StreamDescription> description;
        if (arrival) description = std::move(arrival->news.description);
        // Another layer from here on.
        if (description && arrival->news.switch_asked_at) {
            const VideoFormat* from = description_.video();
            const VideoFormat* to = description->video();
            LOG_INFO(
                "client",
                "stream " << description_.id << " of " << peer_.short_hex() << ": layer "
                          << description->id << " in its place, " << to_string(description->codec)
                          << " " << (to ? to->width : 0) << "x" << (to ? to->height : 0) << " for "
                          << (from ? from->width : 0) << "x" << (from ? from->height : 0) << ", "
                          << std::chrono::duration_cast<std::chrono::milliseconds>(
                                 SteadyClock::instance().now() - *arrival->news.switch_asked_at)
                                 .count()
                          << " ms after asking");
        }

        // Another codec needs another decoder; a new size is the decoder's to
        // follow, from the keyframe that brings it.
        if (description) {
            const bool other_codec = description->codec != description_.codec;
            description_ = std::move(*description);
            if (other_codec && !open_decoder(description_)) decoder_.reset();
            schedule_.set_max_delay(max_delay());
        }
        if (arrival && (dropped || !decoder_)) {  // !decoder_: a codec this build cannot decode
            std::lock_guard stats(stats_mutex_);
            ++stats_.dropped;
        } else if (arrival) {
            decode(*arrival);
        }
        show_due();
    }
}

void VideoPlayer::decode(const Arrival& arrival) {
    const EncodedFrame& frame = arrival.frame;
    schedule_.on_frame(frame.info.capture_time, arrival.at, frame.info.keyframe);
    uint32_t width = 0;  ///< of the pictures this frame gave, if any
    uint32_t height = 0;
    const auto start = std::chrono::steady_clock::now();
    const Result<void> decoded = decoder_->decode(frame, [&](VideoFrame&& picture) {
        width = picture.width();
        height = picture.height();
        Timestamp due = schedule_.due(picture.capture_time());
        if (config_.sync) due = config_.sync->due(picture.capture_time(), due, max_delay());
        held_.push_back({due, std::move(picture)});
    });
    const auto took =
        std::chrono::duration_cast<Duration>(std::chrono::steady_clock::now() - start);
    decode_estimate_ += (took - decode_estimate_) / 8;
    if (config_.sync) config_.sync->pictures_need(schedule_.offset() + decode_estimate_);
    // The slow ones, judged every so often: a keyframe takes longer, and
    // comes seldom. Of one size in one codec: what another layer's took
    // says nothing of these, and is let go — none judged until there are
    // enough of these.
    std::optional<Duration> slow;
    if (width != 0 &&
        (width != timed_width_ || height != timed_height_ || description_.codec != timed_codec_)) {
        timed_width_ = width;
        timed_height_ = height;
        timed_codec_ = description_.codec;
        if (recent_count_ != 0) {
            recent_count_ = 0;
            slow = Duration::zero();
        }
    }
    if (!frame.info.keyframe && decoded) {
        recent_[recent_count_++ % recent_.size()] = took;
        if (recent_count_ % 30 == 0 && recent_count_ >= recent_.size() / 2) {
            std::vector<Duration> times(recent_.begin(),
                                        recent_.begin() + std::min(recent_count_, recent_.size()));
            const auto tenth = times.begin() + ptrdiff_t(times.size() * 9 / 10);
            std::nth_element(times.begin(), tenth, times.end());
            slow = *tenth;
        }
    }
    {
        std::lock_guard lock(stats_mutex_);
        stats_.decode_time += took;
        stats_.max_decode_time = std::max(stats_.max_decode_time, took);
        if (slow) stats_.slow_decode_time = *slow;
        if (!decoded) ++stats_.decode_errors;
        stats_.most_ahead = std::max(stats_.most_ahead, held_.size());
        // The CPU's may take over from the GPU's (VideoDecoderConfig::hardware).
        if (stats_.decoder != decoder_->info().name) stats_.decoder = decoder_->info().name;
    }
    if (!decoded) {
        LOG_WARN("client", "stream " << stream() << ": frame " << frame.info.number
                                     << " failed to decode: " << to_string(decoded.error()));
        {
            std::lock_guard lock(mutex_);
            awaiting_keyframe_ = true;
        }
        request_keyframe();
    }
}

// Hand on the pictures whose time has come, in order.
void VideoPlayer::show_due() {
    const Timestamp now = SteadyClock::instance().now();
    while (!held_.empty() && held_.front().due <= now) {
        VideoFrame picture = std::move(held_.front().picture);
        held_.pop_front();
        const Timestamp capture = picture.capture_time();
        if (!std::exchange(shown_, true)) {
            LOG_INFO("client", "stream " << stream() << " of " << peer_.short_hex()
                                         << ": first picture "
                                         << std::chrono::duration_cast<std::chrono::milliseconds>(
                                                now - started_at_)
                                                .count()
                                         << " ms after subscribing");
        }
        {
            std::lock_guard lock(stats_mutex_);
            ++stats_.pictures;
            stats_.pace.picture(now);
            stats_.delay = schedule_.delay();
            stats_.width = picture.width();
            stats_.height = picture.height();
        }
        sink_(std::move(picture));
        if (config_.sync) config_.sync->picture_shown(capture);
    }
}

Duration VideoPlayer::max_delay() const noexcept {
    return config_.max_delay.value_or(description_.lifetime);
}

Result<void> VideoPlayer::open_decoder(const StreamDescription& description) {
    if (media_kind_of(description.codec) != MediaKind::Video) return fail(Errc::InvalidArgument);
    Result<std::unique_ptr<VideoDecoder>> decoder = open_video_decoder(
        {description.codec, description.codec_config, config_.gpu, config_.hardware});
    if (!decoder) {
        LOG_WARN("client",
                 "stream " << description.id << ": no decoder: " << to_string(decoder.error()));
        return fail(decoder.error());
    }
    decoder_ = std::move(*decoder);
    std::lock_guard lock(stats_mutex_);
    stats_.decoder = decoder_->info().name;
    return {};
}

void VideoPlayer::request_keyframe() {
    session_.request_keyframe(peer_, stream());
    std::lock_guard lock(stats_mutex_);
    ++stats_.keyframe_requests;
}

}  // namespace ratcast

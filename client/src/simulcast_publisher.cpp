#include "ratcast/client/simulcast_publisher.h"

#include <algorithm>
#include <chrono>
#include <limits>
#include <set>
#include <sstream>
#include <string>
#include <utility>

#include "ratcast/client/size_adapter.h"
#include "ratcast/log.h"

namespace ratcast {
namespace {

using namespace std::chrono_literals;

/// A layer nobody is to play goes once nobody plays it — after this, for
/// viewers moving off it to have its last frames — or after the longer
/// while all the same: one that does not move has been told, and plays
/// another of the share as the layer is withdrawn.
constexpr Duration kUnplannedFor = 2s;
constexpr Duration kUnplannedMost = 20s;
/// A viewer told which layer to play and still playing another this long
/// after is told again: what was said may have gone on a link that lost a
/// race.
constexpr Duration kTellAgainAfter = 3s;
/// A picture that comes this soon after the source was told another limit,
/// or before, was drawn for the one before: it says nothing of how large the
/// source's pictures are (VideoPublisher waits as long for it to follow).
constexpr Duration kSourceFollows = 500ms;

uint32_t frame_rate_of(const VideoEncoderConfig& config) {
    return std::max(config.frame_rate_num / std::max(config.frame_rate_den, 1u), 1u);
}

/// "2160 lines", "as it comes".
std::string lines_text(uint32_t lines) {
    return lines == 0 ? std::string("as it comes") : std::to_string(lines) + " lines";
}

/// What a viewer's reach comes of, for the log.
std::string why(const Presence* presence, const ViewerReach& reach, uint32_t held) {
    std::ostringstream text;
    if (!presence || presence->decodes.empty()) {
        text << "it says nothing of what it decodes";
    } else {
        text << "its screen ";
        if (presence->screen_lines != 0) {
            text << presence->screen_lines << " lines";
        } else {
            text << "not said";
        }
        if (const VideoDecoding* decoding = presence->decoding(reach.codec)) {
            text << ", " << to_string(reach.codec) << " decoded in "
                 << (decoding->hardware ? "hardware" : "software");
            if (decoding->mpixels != 0) text << " at " << decoding->mpixels << " Mpx/s";
        }
    }
    if (held != 0) text << ", its path held to " << held << " lines";
    return text.str();
}

}  // namespace

// ── The source, its pictures to every layer ─────────────────────────────────

struct SimulcastPublisher::Hub {
    explicit Hub(Clock& clock) : clock(clock) {}

    Clock& clock;
    /// Over `source` and the limits told it; taken before `mutex`, never by
    /// what the source's thread calls.
    std::mutex source_mutex;
    VideoSource* source = nullptr;
    std::optional<uint32_t> told;  ///< the limit the source was told last
    /// When `told` last changed, on `clock`; none while it is the one the
    /// source started with.
    std::optional<Timestamp> told_at;

    std::mutex mutex;      ///< over everything below
    uint64_t current = 0;  ///< the number of the source whose pictures are taken
    uint64_t sources = 0;
    std::vector<Branch*> branches;
    std::optional<VideoFrame> last;
    Timestamp last_at{};  ///< on `clock`, as it came
    bool ended = false;   ///< the source ran out or failed
    bool follows = true;  ///< the source's follows_limit()

    /// The most lines any branch asks for (0: as they come); none while none
    /// asked. Under `mutex`.
    std::optional<uint32_t> limit() const;
    /// The source told the limit the branches ask for, if it changed. Under
    /// source_mutex.
    void tell_limit() {
        std::optional<uint32_t> lines;
        {
            std::lock_guard lock(mutex);
            lines = limit();
        }
        if (!source || !lines || lines == told) return;
        told = lines;
        told_at = clock.now();
        source->limit_size(*lines);
    }

    Result<void> start(VideoSource& next) {
        std::lock_guard source_lock(source_mutex);
        uint64_t number = 0;
        uint64_t before = 0;
        std::optional<uint32_t> lines;
        const bool next_follows = next.follows_limit();
        bool before_follows = true;
        {
            std::lock_guard lock(mutex);
            before = current;
            number = current = ++sources;
            lines = limit();
            before_follows = std::exchange(follows, next_follows);
        }
        if (lines) next.limit_size(*lines);
        Result<void> started =
            next.start([this, number](VideoFrame picture) { take(number, std::move(picture)); },
                       [this, number](Result<void> outcome) { end(number, outcome); });
        if (!started) {
            std::lock_guard lock(mutex);
            current = before;
            follows = before_follows;
            return started;
        }
        if (source) source->stop();  // what it showed last stays: it went before
        source = &next;
        told = lines;
        return {};
    }

    void stop() {
        std::lock_guard source_lock(source_mutex);
        if (source) source->stop();  // no picture comes after this
        source = nullptr;
        std::lock_guard lock(mutex);
        last.reset();
    }

    void take(uint64_t number, VideoFrame picture);
    void end(uint64_t number, Result<void> outcome);
};

/// What a layer's publisher takes for its source: the hub's pictures.
struct SimulcastPublisher::Branch final : VideoSource {
    explicit Branch(Hub& hub) : hub(hub) {}
    ~Branch() override { stop(); }

    Result<void> start(Sink next_sink, EndHandler next_ended) override {
        std::lock_guard source_lock(hub.source_mutex);
        {
            std::lock_guard lock(hub.mutex);
            sink = std::move(next_sink);
            ended = std::move(next_ended);
            if (std::ranges::find(hub.branches, this) == hub.branches.end())
                hub.branches.push_back(this);
            // A still screen sends nothing new: its last picture, as of now
            // on the clock it came on.
            if (hub.last) {
                VideoFrame picture = *hub.last;
                picture.set_capture_time(picture.capture_time() + (hub.clock.now() - hub.last_at));
                sink(std::move(picture));
            }
        }
        // What it asked before it started (VideoPublisher::start() asks
        // first) counts from now: a layer of more lines than the others has
        // the source draw them.
        hub.tell_limit();
        return {};
    }

    void stop() override {
        std::lock_guard source_lock(hub.source_mutex);
        {
            std::lock_guard lock(hub.mutex);
            std::erase(hub.branches, this);
            sink = nullptr;
            ended = nullptr;
            lines.reset();
        }
        hub.tell_limit();
    }

    void limit_size(uint32_t limit) override {
        std::lock_guard source_lock(hub.source_mutex);
        {
            std::lock_guard lock(hub.mutex);
            lines = limit;
        }
        hub.tell_limit();
    }

    /// The source is told the most any layer asks: what this one asks only
    /// where it asks the most, and fewer lines than that it makes itself.
    bool follows_limit() const override {
        std::lock_guard lock(hub.mutex);
        if (!lines) return true;  // asks nothing
        const std::optional<uint32_t> most = hub.limit();
        return hub.follows && most && as_limit(*lines) >= as_limit(*most);
    }

    /// Under the hub's mutex.
    void give(const VideoFrame& picture) {
        if (sink) sink(picture);
    }

    Hub& hub;
    Sink sink;
    EndHandler ended;
    std::optional<uint32_t> lines;  ///< what its publisher asked for
};

std::optional<uint32_t> SimulcastPublisher::Hub::limit() const {
    std::optional<uint32_t> most;
    for (const Branch* branch : branches) {
        if (!branch->lines) continue;
        most = std::max(as_limit(most.value_or(1)), as_limit(*branch->lines));
    }
    if (most == UINT32_MAX) most = 0;
    return most;
}

void SimulcastPublisher::Hub::take(uint64_t number, VideoFrame picture) {
    std::lock_guard lock(mutex);
    if (number != current) return;  // switched from
    last = picture;
    last_at = clock.now();
    for (Branch* branch : branches) branch->give(picture);
}

void SimulcastPublisher::Hub::end(uint64_t number, Result<void> outcome) {
    std::vector<VideoSource::EndHandler> handlers;
    {
        std::lock_guard lock(mutex);
        if (number != current || ended) return;
        ended = true;
        for (Branch* branch : branches) {
            if (branch->ended) handlers.push_back(branch->ended);
        }
    }
    for (const VideoSource::EndHandler& handler : handlers) handler(outcome);
}

// ── A layer ─────────────────────────────────────────────────────────────────

struct SimulcastPublisher::Layer {
    Layer(MediaSession& session, Hub& hub, VideoPublisherConfig config, Clock& clock)
        : stream(config.stream), branch(hub), publisher(session, std::move(config), clock) {}

    const StreamId stream;
    LayerPlan plan;
    bool adapt = false;  ///< as set_size() was told last
    Branch branch;
    VideoPublisher publisher;  ///< after its branch: stopped before it goes
    std::optional<Timestamp> unplanned_since;
    std::atomic<bool> failed{false};
};

// ── The share ───────────────────────────────────────────────────────────────

SimulcastPublisher::SimulcastPublisher(MediaSession& session, SimulcastConfig config, Clock& clock)
    : session_(session),
      config_(std::move(config)),
      clock_(clock),
      slots_(kMostLayers),
      asked_lines_(config_.video.max_lines),
      asked_adapt_(config_.video.adapt_size),
      most_layers_(std::max<size_t>(config_.most_layers, 1)),
      fit_one_layer_(config_.fit_one_layer) {}

SimulcastPublisher::~SimulcastPublisher() { stop(); }

Result<void> SimulcastPublisher::start(VideoSource& source, EndHandler ended) {
    std::lock_guard lifecycle(lifecycle_);
    if (hub_) return fail(Errc::InvalidArgument);
    hub_ = std::make_unique<Hub>(clock_);
    ended_ = std::move(ended);
    told_end_ = false;
    failed_layers_ = 0;
    source_lines_ = 0;
    hardware_.clear();
    recorded_ = stream_of(0);
    // The first layer as asked, until there are viewers to plan for: it
    // asks the source for its size before the source starts.
    if (Result<void> started =
            start_layer(0, {config_.video.encoder.codec, config_.video.max_lines});
        !started) {
        hub_.reset();
        return started;
    }
    if (Result<void> started = hub_->start(source); !started) {
        std::vector<std::unique_ptr<Layer>> layers;
        {
            std::lock_guard lock(mutex_);
            layers.swap(slots_);
            slots_.resize(kMostLayers);
        }
        for (auto& layer : layers) {
            if (layer) layer->publisher.stop();
        }
        layers.clear();  // their branches leave the hub: before it goes
        hub_.reset();
        return started;
    }
    {
        std::lock_guard lock(wake_mutex_);
        stopping_ = false;
        nudged_ = false;
    }
    planner_ = std::thread(&SimulcastPublisher::run, this);
    return {};
}

Result<void> SimulcastPublisher::switch_source(VideoSource& next) {
    std::lock_guard lifecycle(lifecycle_);
    if (!hub_) return fail(Errc::InvalidArgument);
    {
        std::lock_guard lock(hub_->mutex);
        if (hub_->ended) return fail(Errc::InvalidArgument);  // over, to be stopped
    }
    return hub_->start(next);
}

void SimulcastPublisher::stop() {
    {
        std::lock_guard lock(wake_mutex_);
        stopping_ = true;
    }
    wake_.notify_one();
    if (planner_.joinable()) planner_.join();

    std::lock_guard lifecycle(lifecycle_);
    if (!hub_) return;
    hub_->stop();
    std::vector<std::unique_ptr<Layer>> layers;
    {
        std::lock_guard lock(mutex_);
        layers.swap(slots_);
        slots_.resize(kMostLayers);
        told_.clear();
        told_at_.clear();
        reach_.clear();
        why_.clear();
        last_plan_.clear();
    }
    for (auto& layer : layers) {
        if (layer) layer->publisher.stop();  // withdrawn
    }
    layers.clear();
    hub_.reset();
}

void SimulcastPublisher::request_keyframe(StreamId stream) {
    {
        std::lock_guard lock(mutex_);
        for (const auto& layer : slots_) {
            if (layer && (stream == 0 || layer->stream == stream))
                layer->publisher.request_keyframe();
        }
    }
    // A viewer that subscribes asks for one: planned for at once.
    if (stream != 0) viewers_changed();
}

void SimulcastPublisher::set_bitrate(StreamId stream, uint32_t bits_per_second) {
    std::lock_guard lock(mutex_);
    for (const auto& layer : slots_) {
        if (layer && layer->stream == stream) layer->publisher.set_bitrate(bits_per_second);
    }
}

void SimulcastPublisher::set_size(uint32_t max_lines, bool adapt) {
    {
        std::lock_guard lock(mutex_);
        asked_lines_ = max_lines;
        asked_adapt_ = adapt;
    }
    viewers_changed();
}

void SimulcastPublisher::set_most_layers(size_t layers, bool fit) {
    {
        std::lock_guard lock(mutex_);
        most_layers_ = std::clamp<size_t>(layers, 1, kMostLayers);
        fit_one_layer_ = fit;
    }
    viewers_changed();
}

void SimulcastPublisher::viewers_changed() {
    {
        std::lock_guard lock(wake_mutex_);
        nudged_ = true;
    }
    wake_.notify_one();
}

bool SimulcastPublisher::owns(StreamId stream) const noexcept {
    for (size_t slot = 0; slot < kMostLayers; ++slot) {
        if (stream_of(slot) == stream) return true;
    }
    return false;
}

std::vector<LayerStats> SimulcastPublisher::stats() const {
    std::vector<LayerStats> stats;
    std::lock_guard lock(mutex_);
    for (const auto& layer : slots_) {
        if (!layer) continue;
        const size_t viewers = static_cast<size_t>(std::ranges::count_if(
            told_, [&](const auto& told) { return told.second == layer->stream; }));
        std::vector<LayerViewer> told;
        for (const auto& [viewer, stream] : told_) {
            // Those it was planned for: none in one for everyone.
            const auto why = why_.find(viewer);
            if (stream != layer->stream || why == why_.end()) continue;
            const auto reach = reach_.find(viewer);
            told.push_back(
                {viewer, reach != reach_.end() ? reach->second : ViewerReach{}, why->second});
        }
        stats.push_back(
            {layer->stream, layer->plan, viewers, std::move(told), layer->publisher.stats()});
    }
    return stats;
}

Result<void> SimulcastPublisher::start_layer(size_t slot, const LayerPlan& plan) {
    VideoPublisherConfig config = config_.video;
    config.stream = stream_of(slot);
    config.simulcast = config_.video.stream;
    config.encoder.codec = plan.codec;
    bool adapt = false;
    {
        std::lock_guard lock(mutex_);
        config.max_lines = plan.lines;
        adapt = config.adapt_size = asked_adapt_;
    }
    // What is recorded of this side's pictures: its largest layer, the one
    // planned first.
    if (config.sent) {
        config.sent = [this, stream = config.stream, sent = std::move(config.sent)](
                          const StreamDescription& description, const FrameInfo& info,
                          std::span<const uint8_t> payload) {
            if (recorded_.load(std::memory_order_relaxed) == stream)
                sent(description, info, payload);
        };
    }
    auto layer = std::make_unique<Layer>(session_, *hub_, std::move(config), clock_);
    layer->plan = plan;
    layer->adapt = adapt;
    if (config_.video.follow_viewers) layer->publisher.hold_codec(plan.codec);
    Layer* raw = layer.get();
    {
        std::lock_guard lock(mutex_);
        slots_[slot] = std::move(layer);
    }
    const Result<void> started = raw->publisher.start(
        raw->branch, [this, slot](Result<void> outcome) { layer_ended(slot, outcome); });
    if (!started) {
        std::unique_ptr<Layer> gone;
        std::lock_guard lock(mutex_);
        gone = std::move(slots_[slot]);
        return started;
    }
    LOG_INFO("client", "share " << share() << ": layer " << raw->stream << " started, "
                                << to_string(plan.codec) << " at " << lines_text(plan.lines));
    return {};
}

void SimulcastPublisher::layer_ended(size_t slot, Result<void> outcome) {
    bool source_ended = false;
    {
        std::lock_guard lock(hub_->mutex);
        source_ended = hub_->ended;
    }
    bool last = source_ended;
    if (!source_ended) {
        // The layer's encoder failed: it goes, and so many layers fewer.
        std::lock_guard lock(mutex_);
        if (slots_[slot]) slots_[slot]->failed = true;
        last = std::ranges::all_of(
            slots_, [](const auto& layer) { return !layer || layer->failed.load(); });
        LOG_WARN("client", "share " << share() << ": layer " << stream_of(slot)
                                    << " failed: " << to_string(outcome.error()));
    }
    if (last && !told_end_.exchange(true) && ended_) ended_(outcome);
    viewers_changed();
}

void SimulcastPublisher::run() {
    for (;;) {
        {
            std::unique_lock lock(wake_mutex_);
            wake_.wait_for(lock, config_.plan_every, [&] { return stopping_ || nudged_; });
            if (stopping_) return;
            nudged_ = false;
        }
        plan();
    }
}

void SimulcastPublisher::plan() {
    std::lock_guard lifecycle(lifecycle_);
    if (!hub_ || told_end_) return;  // over: to be stopped
    const Timestamp now = clock_.now();
    const uint32_t frame_rate = frame_rate_of(config_.video.encoder);
    const uint32_t at_1080p60 = config_.video.encoder.bitrate;

    // Layers whose encoder failed go first.
    std::vector<std::unique_ptr<Layer>> gone;
    {
        std::lock_guard lock(mutex_);
        for (auto& layer : slots_) {
            if (layer && layer->failed) {
                gone.push_back(std::move(layer));
                ++failed_layers_;
            }
        }
    }
    for (auto& layer : gone) layer->publisher.stop();
    gone.clear();

    // What the pictures are like, and what each layer is.
    double aspect = 16.0 / 9;
    uint32_t source_lines = 0;  ///< as the source has them, not as it was told to send
    uint32_t sent_lines = 0;    ///< as it sends them now
    {
        std::lock_guard source_lock(hub_->source_mutex);
        std::lock_guard lock(hub_->mutex);
        if (hub_->last && hub_->last->width() > 0 && hub_->last->height() > 0) {
            const uint32_t w = hub_->last->width();
            const uint32_t h = hub_->last->height();
            aspect = double(std::max(w, h)) / std::min(w, h);
            // As the source has them unless it was told fewer and sends
            // that many: made smaller for the layers, not known how large.
            // Nor of one drawn for the limit before, which comes until the
            // source follows: 1080 lines still as it is told 720 are not the
            // screen's own.
            sent_lines = std::min(w, h);
            const bool followed =
                !hub_->told_at || hub_->last_at - *hub_->told_at >= kSourceFollows;
            if (followed && (hub_->told.value_or(0) == 0 || sent_lines != *hub_->told))
                source_lines = sent_lines;
        }
    }
    // Kept while the source draws fewer: a layer planned for more lines than
    // the pictures have is another of the same pictures.
    if (source_lines != 0) source_lines_ = source_lines;
    struct Current {
        size_t slot;
        StreamId stream;
        LayerPlan plan;
        VideoPublisherStats stats;
        std::vector<ViewerPath> paths;
    };
    std::vector<Current> current;
    std::vector<Codec> unusable;
    uint32_t asked_lines = 0;
    bool asked_adapt = false;
    size_t allowed = 1;
    bool fit_one = false;
    {
        std::lock_guard lock(mutex_);
        asked_lines = asked_lines_;
        asked_adapt = asked_adapt_;
        allowed = most_layers_;
        fit_one = fit_one_layer_;
        for (size_t slot = 0; slot < slots_.size(); ++slot) {
            if (!slots_[slot]) continue;
            current.push_back({slot,
                               slots_[slot]->stream,
                               slots_[slot]->plan,
                               slots_[slot]->publisher.stats(),
                               {}});
        }
    }
    for (Current& layer : current) {
        layer.paths = session_.viewer_paths(layer.stream);
        for (const Codec codec : layer.stats.unusable) {
            if (std::ranges::find(unusable, codec) == unusable.end()) unusable.push_back(codec);
        }
    }

    // The codecs it may code in, best first.
    std::vector<Codec> codecs;
    for (const Codec codec : {config_.video.encoder.codec, Codec::AV1, Codec::H265, Codec::H264}) {
        if (std::ranges::find(codecs, codec) == codecs.end() &&
            std::ranges::find(unusable, codec) == unusable.end())
            codecs.push_back(codec);
    }
    if (codecs.empty()) codecs.push_back(config_.video.encoder.codec);
    const bool following = config_.video.follow_viewers && config_.video.encoder.encoder.empty();

    // What each codec is coded by here, as its layers' encoders opened: a
    // layer more in one the CPU codes costs as much again.
    {
        std::map<Codec, bool> seen;
        for (const Current& layer : current) {
            if (layer.stats.encoder.empty()) continue;
            const auto [it, first] = seen.try_emplace(layer.stats.codec, layer.stats.hardware);
            if (!first) it->second = it->second && layer.stats.hardware;
        }
        for (const auto& [codec, hardware] : seen) {
            const auto [it, first] = hardware_.try_emplace(codec, hardware);
            if (!first && it->second == hardware) continue;
            it->second = hardware;
            LOG_INFO("client", "share " << share() << ": " << to_string(codec) << " coded in "
                                        << (hardware ? "hardware" : "software") << " here");
        }
    }
    EncoderLimits encoders{.most_software = std::max<size_t>(config_.most_software_layers, 1)};
    for (const Codec codec : codecs) {
        const auto known = hardware_.find(codec);
        if (known == hardware_.end()) {
            encoders.untried.push_back(codec);
        } else if (!known->second) {
            encoders.software.push_back(codec);
        }
    }
    size_t most_layers =
        following && allowed > failed_layers_ ? std::max<size_t>(allowed - failed_layers_, 1) : 1;
    // Every codec in software: no more layers than are coded so.
    if (encoders.software.size() == codecs.size())
        most_layers = std::min(most_layers, encoders.most_software);
    // One layer asked (set_most_layers()): one stream for everyone, as asked
    // — what each can take holds it to nothing — in a codec they all decode,
    // as one VideoPublisher codes it. One layer asked fitted, or come of the
    // encoders or of those that failed, is still planned for the viewers:
    // the one all of them take, each taken to have the largest screen of them
    // (screen_for_all()) and held to nothing for its path — a small screen
    // or a narrow path would hold everyone down; a slow decoder still does.
    const bool per_viewer = following && (allowed > 1 || fit_one);
    const bool one_for_all = per_viewer && most_layers == 1;

    // The viewers, each where it plays now: the layer it was told, if it
    // plays it among others (moving), else the first.
    std::vector<PeerId> viewers;
    std::map<PeerId, size_t> on;  ///< index into `current`
    for (size_t i = 0; i < current.size(); ++i) {
        for (const ViewerPath& path : current[i].paths) {
            const auto told = told_.find(path.viewer);
            const auto was = on.find(path.viewer);
            if (was == on.end()) {
                viewers.push_back(path.viewer);
                on[path.viewer] = i;
            } else if (told != told_.end() && told->second == current[i].stream) {
                was->second = i;
            }
        }
    }

    // A viewer whose path is far narrower than another's on its layer is
    // held to fewer lines: a layer of its own, which its path steers alone.
    // Not in one layer, where it would hold everyone to its path.
    if (per_viewer && most_layers > 1) {
        // Judged at the lines each layer is planned at: those it is sent at
        // now are what the narrow path brought it down to.
        const uint32_t full_lines = source_lines_ != 0 ? source_lines_ : sent_lines;
        for (const Current& layer : current) {
            if (layer.paths.size() < 2) continue;
            const uint32_t lines = fewer_lines(layer.plan.lines, full_lines);
            for (const ViewerPath& path : layer.paths) {
                if (!path.capacity || ceilings_.lines(path.viewer, now) != 0) continue;
                std::vector<std::optional<uint64_t>> others;
                for (const ViewerPath& other : layer.paths) {
                    if (other.viewer != path.viewer) others.push_back(other.capacity);
                }
                const uint32_t held = PathCeilings::ceiling(*path.capacity, others, lines,
                                                            frame_rate, aspect, at_1080p60);
                if (held == 0) continue;
                ceilings_.hold(path.viewer, held, now);
                LOG_INFO("client", "share " << share() << ": " << path.viewer.short_hex()
                                            << " held to " << held << " lines for "
                                            << std::chrono::duration_cast<std::chrono::seconds>(
                                                   *ceilings_.until(path.viewer) - now)
                                                   .count()
                                            << " s: its path carries " << *path.capacity / 1000
                                            << " kbit/s, stream " << layer.stream << " planned at "
                                            << lines << " lines, sent at " << layer.stats.width
                                            << "x" << layer.stats.height);
            }
        }
    }

    // What each can take, of a share sent at no more than is asked and the
    // pictures have.
    const uint32_t most_lines = fewer_lines(asked_lines, source_lines_);
    // The codecs not coded in software here: what a viewer takes otherwise.
    std::vector<Codec> others;
    for (const Codec codec : codecs) {
        if (std::ranges::find(encoders.software, codec) == encoders.software.end())
            others.push_back(codec);
    }
    std::vector<SimulcastViewer> wants;
    std::vector<std::optional<Presence>> presences;
    std::vector<uint32_t> helds;
    if (per_viewer) {
        for (const PeerId& viewer : viewers) presences.push_back(session_.presence(viewer));
        const uint32_t screen = one_for_all ? screen_for_all(presences) : 0;
        for (size_t v = 0; v < viewers.size(); ++v) {
            const PeerId& viewer = viewers[v];
            std::optional<Presence> presence = presences[v];
            if (presence && one_for_all) presence->screen_lines = screen;
            SimulcastViewer& want = wants.emplace_back();
            want.reach = presence ? reach_of(*presence, codecs, frame_rate, aspect, most_lines)
                                  : ViewerReach{codecs.front(), 0};
            const uint32_t held =
                helds.emplace_back(one_for_all ? 0 : ceilings_.lines(viewer, now));
            want.reach.lines = fewer_lines(want.reach.lines, held);
            if (presence) {
                for (const VideoDecoding& decoding : presence->decodes)
                    want.decodes.push_back(decoding.codec);
            }
            if (encoders.software.empty() || others.empty()) continue;
            if (!presence) {
                want.otherwise = ViewerReach{others.front(), held};
            } else if (presence->decodes.empty() || std::ranges::any_of(others, [&](Codec codec) {
                           return presence->decoding(codec) != nullptr;
                       })) {
                want.otherwise = reach_of(*presence, others, frame_rate, aspect, most_lines);
                want.otherwise->lines = fewer_lines(want.otherwise->lines, held);
            }
        }
    }
    SimulcastPlan plan =
        plan_layers(wants, most_layers, asked_lines, source_lines_,
                    following ? codecs.front() : config_.video.encoder.codec, encoders);
    if (per_viewer) {
        for (size_t v = 0; v < viewers.size(); ++v) {
            const SimulcastViewer& want = wants[v];
            const bool moved = plan.moved[v];
            const ViewerReach takes = moved && want.otherwise ? *want.otherwise : want.reach;
            std::string because = why(presences[v] ? &*presences[v] : nullptr, takes, helds[v]);
            if (one_for_all) because += ", one layer for all: the largest screen of them";
            if (moved) {
                const Codec own = want.reach.codec;
                const bool software =
                    std::ranges::find(encoders.software, own) != encoders.software.end();
                because += std::string(", ") + to_string(own) +
                           (software ? " coded in software here, in no more layers"
                                     : " not tried here yet, in one layer");
            }
            const PeerId& viewer = viewers[v];
            std::lock_guard lock(mutex_);
            const auto was = reach_.find(viewer);
            if (was == reach_.end() || was->second != takes) {
                reach_[viewer] = takes;
                LOG_INFO("client", "share " << share() << ": " << viewer.short_hex() << " takes "
                                            << to_string(takes.codec) << " at "
                                            << lines_text(takes.lines) << ": " << because);
            }
            why_[viewer] = std::move(because);
        }
    }
    if (!per_viewer) {
        // Everyone on the one, nobody planned for.
        plan.layer_of.assign(viewers.size(), 0);
        if (following) {
            std::vector<std::vector<Codec>> decodes;
            for (const PeerId& viewer : viewers) {
                const std::optional<Presence> presence = session_.presence(viewer);
                if (!presence || presence->decodes.empty()) continue;
                std::vector<Codec>& codecs_of = decodes.emplace_back();
                for (const VideoDecoding& decoding : presence->decodes)
                    codecs_of.push_back(decoding.codec);
            }
            plan.layers.front().codec =
                codec_for_viewers(config_.video.encoder.codec, decodes, unusable);
        }
        std::lock_guard lock(mutex_);
        reach_.clear();
        why_.clear();
    }

    // Each planned layer in a slot: where it is already, else where most of
    // its viewers play now (it changes under them), else a new one. Not a
    // slot whose codec it changes while a viewer that goes elsewhere plays
    // it and decodes no such thing: that one plays it on until its own
    // layer is offered and it is told, and would be sent what it cannot
    // decode meanwhile.
    const auto strands = [&](size_t i, size_t p) {
        const Codec codec = plan.layers[p].codec;
        if (current[i].plan.codec == codec) return false;
        for (size_t v = 0; v < viewers.size() && v < presences.size(); ++v) {
            if (on[viewers[v]] != i || plan.layer_of[v] == p) continue;
            const std::optional<Presence>& presence = presences[v];
            if (presence && !presence->decodes.empty() && !presence->decoding(codec)) return true;
        }
        return false;
    };
    std::vector<std::optional<size_t>> slot_of(plan.layers.size());
    std::set<size_t> taken;
    for (size_t p = 0; p < plan.layers.size(); ++p) {
        for (const Current& layer : current) {
            if (!taken.contains(layer.slot) && layer.plan == plan.layers[p]) {
                slot_of[p] = layer.slot;
                taken.insert(layer.slot);
                break;
            }
        }
    }
    for (size_t p = 0; p < plan.layers.size(); ++p) {
        if (slot_of[p]) continue;
        std::optional<size_t> best;
        size_t best_count = 0;
        for (size_t i = 0; i < current.size(); ++i) {
            if (taken.contains(current[i].slot) || strands(i, p)) continue;
            size_t count = 0;
            for (size_t v = 0; v < viewers.size(); ++v) {
                if (plan.layer_of.size() > v && plan.layer_of[v] == p && on[viewers[v]] == i)
                    ++count;
            }
            // Only its own viewers play it: nobody, or one that took it of
            // itself before it was told (counted where it was before).
            const bool theirs = std::ranges::all_of(current[i].paths, [&](const ViewerPath& path) {
                const size_t v = size_t(std::ranges::find(viewers, path.viewer) - viewers.begin());
                return v < plan.layer_of.size() && plan.layer_of[v] == p;
            });
            // Where its viewers are, or one only they play.
            if ((count > best_count) || (!best && theirs)) {
                best = current[i].slot;
                best_count = count;
            }
        }
        if (best) {
            slot_of[p] = *best;
            taken.insert(*best);
        }
    }
    for (size_t p = 0; p < plan.layers.size(); ++p) {
        if (slot_of[p]) continue;
        for (size_t slot = 0; slot < kMostLayers; ++slot) {
            const bool used =
                taken.contains(slot) ||
                std::ranges::any_of(current, [&](const Current& c) { return c.slot == slot; });
            if (!used) {
                slot_of[p] = slot;
                taken.insert(slot);
                break;
            }
        }
    }

    // Each made so: started, or set to its plan.
    for (size_t p = 0; p < plan.layers.size(); ++p) {
        if (!slot_of[p]) continue;  // no slot left: its viewers stay where they are
        const size_t slot = *slot_of[p];
        const LayerPlan& wanted = plan.layers[p];
        Layer* layer = nullptr;
        {
            std::lock_guard lock(mutex_);
            layer = slots_[slot].get();
            if (layer) layer->unplanned_since.reset();
        }
        if (!layer) {
            (void)start_layer(slot, wanted);
            continue;
        }
        if (layer->plan != wanted || layer->adapt != asked_adapt) {
            if (layer->plan != wanted) {
                LOG_INFO("client", "share " << share() << ": layer " << layer->stream << " from "
                                            << to_string(layer->plan.codec) << " at "
                                            << lines_text(layer->plan.lines) << " to "
                                            << to_string(wanted.codec) << " at "
                                            << lines_text(wanted.lines));
            }
            if (following) layer->publisher.hold_codec(wanted.codec);
            layer->publisher.set_size(wanted.lines, asked_adapt);
            std::lock_guard lock(mutex_);
            layer->plan = wanted;
            layer->adapt = asked_adapt;
        }
    }

    // Each viewer told which to play.
    if (following) {
        for (size_t v = 0; v < viewers.size(); ++v) {
            const PeerId& viewer = viewers[v];
            const std::optional<size_t> slot = slot_of[plan.layer_of[v]];
            if (!slot) continue;
            const StreamId stream = stream_of(*slot);
            const auto told = told_.find(viewer);
            const bool plays = current[on[viewer]].stream == stream;
            const bool again = told != told_.end() && told->second == stream && !plays &&
                               now - told_at_[viewer] >= kTellAgainAfter;
            if ((told != told_.end() && told->second == stream && !again) ||
                (told == told_.end() && plays)) {
                if (told == told_.end()) {
                    std::lock_guard lock(mutex_);
                    told_[viewer] = stream;  // where it is already: nothing to tell
                    told_at_[viewer] = now;
                }
                continue;
            }
            // Not offered yet (a layer starts with its first picture): next time.
            if (!session_.suggest_layer(viewer, stream)) continue;
            std::lock_guard lock(mutex_);
            told_[viewer] = stream;
            told_at_[viewer] = now;
            LOG_INFO("client", "share " << share() << ": " << viewer.short_hex()
                                        << " told to play layer " << stream);
        }
    }
    // Who is no longer here is forgotten.
    {
        std::lock_guard lock(mutex_);
        for (auto it = told_.begin(); it != told_.end();) {
            if (on.contains(it->first)) {
                ++it;
                continue;
            }
            told_at_.erase(it->first);
            reach_.erase(it->first);
            why_.erase(it->first);
            if (!session_.presence(it->first)) ceilings_.forget(it->first);
            it = told_.erase(it);
        }
        for (auto it = reach_.begin(); it != reach_.end();) {
            it = on.contains(it->first) ? std::next(it) : reach_.erase(it);
        }
        for (auto it = why_.begin(); it != why_.end();) {
            it = on.contains(it->first) ? std::next(it) : why_.erase(it);
        }
    }

    // Layers planned for nobody go, once nobody plays them.
    for (const Current& layer : current) {
        if (taken.contains(layer.slot)) continue;
        std::unique_ptr<Layer> retired;
        {
            std::lock_guard lock(mutex_);
            Layer* l = slots_[layer.slot].get();
            if (!l) continue;
            if (!l->unplanned_since) l->unplanned_since = now;
            const Duration unplanned = now - *l->unplanned_since;
            const bool watched = !session_.viewers(layer.stream).empty();
            if ((watched || unplanned < kUnplannedFor) && unplanned < kUnplannedMost) continue;
            retired = std::move(slots_[layer.slot]);
        }
        LOG_INFO("client", "share " << share() << ": layer " << layer.stream << " let go");
        retired->publisher.stop();  // withdrawn
    }

    // The largest is recorded (a recording asks for the keyframe it starts
    // a part at); and the plan, as it changes, logged.
    if (!plan.layers.empty() && slot_of[0]) recorded_ = stream_of(*slot_of[0]);
    if (plan.layers != last_plan_) {
        last_plan_ = plan.layers;
        std::ostringstream text;
        text << "share " << share() << " in " << plan.layers.size() << " layer(s) for "
             << viewers.size() << " viewer(s):";
        for (size_t p = 0; p < plan.layers.size(); ++p) {
            const size_t count = static_cast<size_t>(std::ranges::count(plan.layer_of, p));
            text << (p == 0 ? " " : ", ") << to_string(plan.layers[p].codec) << " at "
                 << lines_text(plan.layers[p].lines);
            if (slot_of[p]) text << " as stream " << stream_of(*slot_of[p]);
            text << " for " << count;
        }
        LOG_INFO("client", text.str());
    }
}

}  // namespace ratcast

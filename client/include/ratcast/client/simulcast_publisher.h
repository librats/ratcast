#pragma once

/**
 * @file simulcast_publisher.h
 * @brief A share published in layers, each viewer playing the one it can
 * take (simulcast.h).
 *
 * One source, its pictures handed to up to a few VideoPublishers — layers,
 * each a stream announced as a layer of the share (StreamDescription::
 * simulcast) and coded at the lines and in the codec planned for it, with its
 * own encoder thread, rate control and SizeAdapter. The share's id is its
 * first layer's; the others' are the share's and kLayerIdStep apart.
 *
 * A planner thread looks at the viewers a few times a second, and at once as
 * one comes or says something new of itself (viewers_changed()): what each
 * can take (reach_of(): its screen, what it decodes and how fast) and
 * whether its path is far narrower than the others' on its layer
 * (PathCeilings) — and what its encoders are: a codec found coded by the CPU
 * here goes in one layer (SimulcastConfig::most_software_layers), the
 * viewers of the rest in one the GPU codes; with every codec coded so, or
 * layers' encoders failed till one is left, it is one layer still planned for
 * the viewers: the one all of them take, no more than asked. From that it
 * plans the layers (plan_layers()), keeping
 * each where it was if it can (a change of lines or codec starts its encoder
 * over), and tells each viewer which to play (MediaSession::suggest_layer()).
 * A layer nobody is to play is let go once nobody plays it, or after a while
 * all the same; with nobody watching, one layer is sent as asked. With one
 * layer asked (set_most_layers(): the share held to it) it is one stream for
 * everyone, as one VideoPublisher sends it: at the lines asked, in a codec
 * they all decode, whatever their screens, computers and paths — the same
 * pictures for all; with `follow_viewers` off, in the config's codec as well.
 * Or, asked so (SimulcastConfig::fit_one_layer), that one stream planned for
 * the viewers as where the encoders allow no more: one encoder, no more
 * lines than the largest screen of them shows.
 *
 * The pictures each layer is sent at are made smaller where the source
 * makes them for the largest (VideoSource::limit_size(): a screen drawn
 * smaller by the GPU), the others by FrameScaler — on the GPU where they
 * are in its memory and it can (Direct3D 11's), left there for an encoder of
 * that GPU's, else on the CPU. The last picture is kept for a layer that
 * starts while the screen is still.
 *
 * The log ("client") hears of each plan as it changes, and why: what each
 * viewer can take and where it plays, a path held to fewer lines.
 */

#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

#include "ratcast/client/simulcast.h"
#include "ratcast/client/video_publisher.h"
#include "ratcast/core/result.h"
#include "ratcast/core/time.h"
#include "ratcast/engine/video_source.h"
#include "ratcast/session/media_session.h"

namespace ratcast {

struct SimulcastConfig {
    /// The share's: its id (its first layer's, and the share's), label,
    /// codec preferred and encoder, lifetime, the most lines asked and
    /// whether fewer as the path and the encoder need, and the rest — each
    /// layer's as it is, but for its id, lines and codec.
    VideoPublisherConfig video;
    /// The most layers sent at once (set_most_layers() changes it): 1, one
    /// stream for everyone, as asked whatever they can take — held so — or
    /// with `fit_one_layer` planned for them. More, what the viewers take, in
    /// one layer too where the encoders allow no more.
    size_t most_layers = 3;
    /// With one layer: that one planned for the viewers all the same, as
    /// where the encoders allow no more — at the largest screen of them, no
    /// more than asked, in a codec they all decode; held down by a decoder
    /// too slow for it, never by one path. Off: as asked, whatever they take.
    bool fit_one_layer = false;
    /// Of those, the most in codecs the CPU codes here (an encoder in
    /// software, as found when a layer's opens): each costs as much again.
    /// The viewers of the rest in a codec the GPU codes, where they decode
    /// one; with none, so many layers at most.
    size_t most_software_layers = 1;
    /// How often the viewers are looked at, between their news.
    Duration plan_every = std::chrono::milliseconds(500);
};

/// A viewer told to play a layer, and why there.
struct LayerViewer {
    PeerId viewer;
    ViewerReach takes;  ///< what it can take, as planned
    /// What that comes of, as the log says it: "its screen 2160 lines, AV1
    /// decoded in software at 240 Mpx/s, its path held to 720 lines".
    std::string why;
};

/// A layer of a share: its stream and its publisher's view.
struct LayerStats {
    StreamId stream = 0;
    LayerPlan plan;                 ///< what it is to be sent at
    size_t viewers = 0;             ///< told to play it
    std::vector<LayerViewer> told;  ///< those viewers
    VideoPublisherStats publisher;
};

class SimulcastPublisher {
public:
    /// Ids of a share's layers after its first: the share's, plus this, twice
    /// this…
    static constexpr StreamId kLayerIdStep = 256;
    /// The most layers there are ids for.
    static constexpr size_t kMostLayers = 4;

    using EndHandler = VideoPublisher::EndHandler;

    /// `session` and `clock` must outlive the publisher.
    SimulcastPublisher(MediaSession& session, SimulcastConfig config,
                       Clock& clock = SteadyClock::instance());
    ~SimulcastPublisher();
    SimulcastPublisher(const SimulcastPublisher&) = delete;
    SimulcastPublisher& operator=(const SimulcastPublisher&) = delete;

    /// Publish what `source` produces until stop(), in as many layers as the
    /// viewers need. The source must stay alive until then; `ended` (may be
    /// empty) hears once that the source ran out or failed, or that no layer
    /// could be encoded, and must not call stop(). Fails if already started,
    /// or with the source's own failure.
    Result<void> start(VideoSource& source, EndHandler ended = {});
    /// Publish what `next` produces from now on, in place of the source
    /// before, which is stopped (VideoPublisher::switch_source()). Fails if
    /// not started, or with `next`'s own failure to start.
    Result<void> switch_source(VideoSource& next);
    /// Stop the source and every layer, each withdrawn.
    void stop();

    /// A keyframe on the layer `stream`, or on every layer for the share's
    /// own id given as 0. Any thread.
    void request_keyframe(StreamId stream = 0);
    /// What rate control asks of the layer `stream`. Any thread.
    void set_bitrate(StreamId stream, uint32_t bits_per_second);
    /// Every layer at no more than `max_lines` lines, and with `adapt` at
    /// fewer as their paths and encoders need (VideoPublisher::set_size()).
    void set_size(uint32_t max_lines, bool adapt);
    /// At most `layers` sent from now on (SimulcastConfig::most_layers; 1 or
    /// more), one planned for the viewers with `fit` (SimulcastConfig::
    /// fit_one_layer): the viewers of those let go moved to the others, or to
    /// the one for everyone.
    void set_most_layers(size_t layers, bool fit = false);
    /// The viewers changed — one came or said something new of itself: the
    /// layers planned again at once rather than at the next look.
    void viewers_changed();

    /// Whether `stream` is one of the share's layers' ids, sent or not.
    bool owns(StreamId stream) const noexcept;
    StreamId share() const noexcept { return config_.video.stream; }

    /// Each layer sent, the share's own id first.
    std::vector<LayerStats> stats() const;

private:
    struct Hub;
    struct Branch;
    struct Layer;

    void run();
    void plan();
    /// Start a layer in slot `slot` to `plan`; under lifecycle_.
    Result<void> start_layer(size_t slot, const LayerPlan& plan);
    void layer_ended(size_t slot, Result<void> outcome);
    StreamId stream_of(size_t slot) const noexcept {
        return config_.video.stream + StreamId(slot) * kLayerIdStep;
    }

    MediaSession& session_;
    const SimulcastConfig config_;
    Clock& clock_;

    std::mutex lifecycle_;  ///< serialises start(), switch_source(), stop() and the planner
    std::unique_ptr<Hub> hub_;
    EndHandler ended_;
    std::atomic<bool> told_end_{false};
    std::thread planner_;

    std::mutex wake_mutex_;
    std::condition_variable wake_;
    bool stopping_ = false;
    bool nudged_ = false;

    /// Guards the slots and what the planner keeps; never held while a layer
    /// stops.
    mutable std::mutex mutex_;
    std::vector<std::unique_ptr<Layer>> slots_;  ///< by slot, kMostLayers of them
    uint32_t asked_lines_ = 0;
    bool asked_adapt_ = false;
    /// set_most_layers()'s, or the config's.
    size_t most_layers_ = 1;
    bool fit_one_layer_ = false;
    /// The planner's own.
    PathCeilings ceilings_;
    /// Whether each codec is coded by the GPU here, as its layers' encoders
    /// opened; one not here, not tried yet. The planner's own.
    std::map<Codec, bool> hardware_;
    /// The lines the source's pictures have as they come, last known: what
    /// a layer planned at no limit is judged at while the source sends fewer.
    uint32_t source_lines_ = 0;
    std::map<PeerId, StreamId> told_;  ///< the layer each viewer was told to play
    std::map<PeerId, Timestamp> told_at_;
    std::map<PeerId, ViewerReach> reach_;  ///< what each could take, last planned, for the log
    std::map<PeerId, std::string> why_;    ///< and what that came of (LayerViewer::why)
    std::vector<LayerPlan> last_plan_;
    size_t failed_layers_ = 0;  ///< layers whose encoder failed: so many fewer sent
    /// The layer whose frames the config's `sent` hears: the largest.
    std::atomic<StreamId> recorded_{0};
};

}  // namespace ratcast

// A share in layers between sessions joined by a loopback: a publisher of
// layers and viewers that say what they show, each playing the layer it is
// told to, switching as it goes.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include "loopback.h"
#include "ratcast/client/simulcast_publisher.h"
#include "ratcast/client/video_player.h"
#include "ratcast/engine/pattern_source.h"
#include "ratcast/engine/video_convert.h"

using namespace ratcast;
using namespace std::chrono_literals;

namespace {

PeerId make_peer(uint8_t seed) {
    std::array<uint8_t, 32> key{};
    key.fill(seed);
    return PeerId::from_public_key(key.data(), key.size());
}

template <typename Predicate>
bool eventually(Predicate predicate, std::chrono::milliseconds timeout = 15s) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!predicate()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(5ms);
    }
    return true;
}

/// A screen the test shows pictures on by hand.
class ManualSource final : public VideoSource {
public:
    Result<void> start(Sink sink, EndHandler) override {
        std::lock_guard lock(mutex_);
        sink_ = std::move(sink);
        return {};
    }
    void stop() override {
        std::lock_guard lock(mutex_);
        sink_ = nullptr;
    }
    void limit_size(uint32_t lines) override { limit = lines; }
    void show(uint64_t i) {
        // Of more lines than the least step: room for a layer below. Drawn
        // smaller where told, as a screen is, if it follows.
        const uint32_t lines = limit.load();
        const PictureSize size = follows && lines != 0 && lines < 800 ? fit_lines(960, 800, lines)
                                                                      : PictureSize{960, 800};
        VideoFrame picture = draw_pattern({PixelFormat::NV12, size.width, size.height}, i,
                                          Timestamp{10s + std::chrono::milliseconds(i * 33)});
        std::lock_guard lock(mutex_);
        if (sink_) sink_(std::move(picture));
    }

    std::atomic<uint32_t> limit{0};
    /// Its pictures drawn at no more lines than the limit, as a screen's.
    std::atomic<bool> follows{false};

private:
    std::mutex mutex_;
    Sink sink_;
};

/// A screen that cannot be shown: its leave taken back, as it may be before
/// the share starts.
class FailingSource final : public VideoSource {
public:
    Result<void> start(Sink, EndHandler) override { return fail(Errc::Unavailable); }
    void stop() override {}
};

/// A viewer: what it is offered, and a player that goes where it is told.
struct Viewer {
    PeerId id;
    PeerId sender;
    MediaSession* session = nullptr;
    std::mutex mutex;
    std::map<StreamId, StreamDescription> layers;
    std::unique_ptr<VideoPlayer> player;
    std::atomic<VideoPlayer*> playing{nullptr};
    uint32_t height = 0;  ///< of the last picture
    uint64_t pictures = 0;
    /// What it says it decodes (its presence's); empty: anything.
    std::vector<Codec> decodes;
    /// The layer it played was announced in a codec it does not decode.
    std::atomic<bool> sent_undecodable{false};

    SessionHandlers handlers() {
        return SessionHandlers{
            .stream_announced =
                [this](const PeerId&, const StreamDescription& d) {
                    {
                        std::lock_guard lock(mutex);
                        layers[d.id] = d;
                    }
                    if (VideoPlayer* p = playing.load()) {
                        if (p->stream() == d.id && !decodes.empty() &&
                            std::ranges::find(decodes, d.codec) == decodes.end())
                            sent_undecodable = true;
                        p->update(d);
                    }
                },
            .stream_withdrawn =
                [this](const PeerId&, StreamId s) {
                    std::lock_guard lock(mutex);
                    layers.erase(s);
                },
            .frame_received =
                [this](const PeerId&, EncodedFrame frame) {
                    if (VideoPlayer* p = playing.load()) p->push(std::move(frame));
                },
            .layer_suggested =
                [this](const PeerId&, StreamId layer) {
                    std::optional<StreamDescription> told;
                    {
                        std::lock_guard lock(mutex);
                        if (const auto it = layers.find(layer); it != layers.end())
                            told = it->second;
                    }
                    if (VideoPlayer* p = playing.load(); p && told) p->switch_to(*told);
                },
        };
    }

    /// Plays the share's first layer as it is offered.
    bool play() {
        if (!eventually([&] {
                std::lock_guard lock(mutex);
                return layers.contains(1);
            })) {
            return false;
        }
        StreamDescription first;
        {
            std::lock_guard lock(mutex);
            first = layers.at(1);
        }
        player = std::make_unique<VideoPlayer>(*session, sender, first, [this](VideoFrame p) {
            std::lock_guard lock(mutex);
            height = p.height();
            ++pictures;
        });
        playing = player.get();
        return bool(player->start());
    }

    void stop() {
        playing = nullptr;
        if (player) player->stop();
    }

    uint32_t last_height() {
        std::lock_guard lock(mutex);
        return height;
    }

    uint64_t shown() {
        std::lock_guard lock(mutex);
        return pictures;
    }
};

class SimulcastPipelineTest : public ::testing::Test {
protected:
    void SetUp() override {
        VideoEncoderConfig probe;
        probe.width = 320;
        probe.height = 240;
        if (!open_video_encoder(probe)) GTEST_SKIP() << "no AV1 encoder here";
        if (!FrameScaler{}.scale(draw_pattern({PixelFormat::NV12, 64, 64}, 0, {}), 32, 32))
            GTEST_SKIP() << "no FFmpeg here";

        sender_ =
            &loopback_.add(sender_id_, SessionHandlers{
                                           .keyframe_needed =
                                               [this](StreamId stream) {
                                                   if (SimulcastPublisher* p = publisher_.load())
                                                       p->request_keyframe(stream);
                                               },
                                           .bitrate_changed =
                                               [this](StreamId stream, uint32_t bits) {
                                                   if (SimulcastPublisher* p = publisher_.load())
                                                       p->set_bitrate(stream, bits);
                                               },
                                           .presence_changed =
                                               [this](const PeerId&, const Presence&) {
                                                   if (SimulcastPublisher* p = publisher_.load())
                                                       p->viewers_changed();
                                               },
                                       });
        for (Viewer* viewer : {&small_, &large_}) {
            viewer->sender = sender_id_;
            viewer->session = &loopback_.add(viewer->id, viewer->handlers());
            loopback_.connect(sender_id_, viewer->id);
        }

        make_publisher(SimulcastPublisher::kMostLayers);
    }

    /// The publisher, with so many layers in software at most (as many as
    /// any but where a test says: whatever this computer codes AV1 with),
    /// and the GPU's encoders or the CPU's alone.
    void make_publisher(size_t most_software_layers, bool hardware = true) {
        publisher_ = nullptr;
        owned_.reset();
        SimulcastConfig config;
        config.video.encoder.bitrate = 1'000'000;
        config.most_layers = 3;
        config.most_software_layers = most_software_layers;
        config.video.encoder.allow_hardware = hardware;
        config.plan_every = 100ms;
        owned_ = std::make_unique<SimulcastPublisher>(*sender_, config);
        publisher_ = owned_.get();
    }

    void TearDown() override {
        small_.stop();
        large_.stop();
        publisher_ = nullptr;
        if (owned_) owned_->stop();
        loopback_.stop();
    }

    /// Pictures shown until `done`, a picture at a time.
    bool showing_until(const std::function<bool()>& done) {
        return eventually([&] {
            source_.show(shown_++);
            std::this_thread::sleep_for(20ms);
            return done();
        });
    }

    const PeerId sender_id_ = make_peer(1);
    test::Loopback loopback_;
    MediaSession* sender_ = nullptr;
    /// One shows 720 lines; the other says nothing of its screen.
    Viewer small_{.id = make_peer(2)};
    Viewer large_{.id = make_peer(3)};
    ManualSource source_;
    uint64_t shown_ = 0;
    std::unique_ptr<SimulcastPublisher> owned_;
    std::atomic<SimulcastPublisher*> publisher_{nullptr};
};

const Presence kSmallScreen{.decodes = {{Codec::AV1}}, .screen_lines = 720};
const Presence kAnyScreen{.decodes = {{Codec::AV1}}};

}  // namespace

TEST_F(SimulcastPipelineTest, AViewerAloneGetsOneLayerOfWhatItTakes) {
    ASSERT_TRUE(small_.session->set_presence(kSmallScreen));
    ASSERT_TRUE(publisher_.load()->start(source_));
    source_.show(shown_++);
    ASSERT_TRUE(small_.play());
    ASSERT_TRUE(showing_until([&] { return small_.last_height() == 720; }));
    const std::vector<LayerStats> layers = publisher_.load()->stats();
    ASSERT_EQ(layers.size(), 1u) << "its own layer, made smaller";
    EXPECT_EQ(layers[0].stream, 1u);
    EXPECT_EQ(layers[0].plan, (LayerPlan{Codec::AV1, 720}));
    EXPECT_EQ(small_.player->stream(), 1u);
}

TEST_F(SimulcastPipelineTest, ASourceThatDoesNotStartFailsTheShareWhichMayStartAgain) {
    FailingSource failing;
    const Result<void> started = publisher_.load()->start(failing);
    ASSERT_FALSE(started);
    EXPECT_EQ(started.error(), Errc::Unavailable);
    EXPECT_TRUE(publisher_.load()->stats().empty()) << "a layer left of it";

    // Nothing left of the share that failed: another starts in its place.
    ASSERT_TRUE(small_.session->set_presence(kSmallScreen));
    ASSERT_TRUE(publisher_.load()->start(source_));
    source_.show(shown_++);
    ASSERT_TRUE(small_.play());
    EXPECT_TRUE(showing_until([&] { return small_.shown() > 0; }));
}

TEST_F(SimulcastPipelineTest, EachViewerPlaysTheLayerItTakes) {
    ASSERT_TRUE(small_.session->set_presence(kSmallScreen));
    ASSERT_TRUE(large_.session->set_presence(kAnyScreen));
    ASSERT_TRUE(publisher_.load()->start(source_));
    source_.show(shown_++);
    ASSERT_TRUE(large_.play());
    ASSERT_TRUE(small_.play());
    ASSERT_TRUE(showing_until([&] {
        return small_.last_height() == 720 && large_.last_height() == 800;
    })) << "small "
        << small_.last_height() << ", large " << large_.last_height();
    // Two layers: the pictures as they come, and 720 lines.
    const std::vector<LayerStats> layers = publisher_.load()->stats();
    ASSERT_EQ(layers.size(), 2u);
    EXPECT_EQ(layers[0].plan, (LayerPlan{Codec::AV1, 0}));
    EXPECT_EQ(layers[1].plan, (LayerPlan{Codec::AV1, 720}));
    EXPECT_EQ(small_.player->stream(), layers[1].stream);
    EXPECT_EQ(large_.player->stream(), layers[0].stream);
    EXPECT_GE(small_.player->stats().layer_switches, 1u);
    EXPECT_EQ(source_.limit, 0u) << "the source sends the largest layer's";

    // Pictures go on on both.
    const uint64_t small_before = small_.shown();
    const uint64_t large_before = large_.shown();
    ASSERT_TRUE(showing_until([&] {
        std::scoped_lock lock(small_.mutex, large_.mutex);
        return small_.pictures > small_before + 5 && large_.pictures > large_before + 5;
    }));

    // The small one goes: its layer with it, once nobody plays it.
    small_.stop();
    ASSERT_TRUE(showing_until([&] { return publisher_.load()->stats().size() == 1; }));
    EXPECT_EQ(large_.player->stream(), publisher_.load()->stats()[0].stream);
    const uint64_t before = large_.shown();
    ASSERT_TRUE(showing_until([&] {
        std::lock_guard lock(large_.mutex);
        return large_.pictures > before + 5;
    }));
}

TEST_F(SimulcastPipelineTest, OneForEveryoneIsTheSameWhateverTheyTakeAndCanGoBackToLayers) {
    ASSERT_TRUE(small_.session->set_presence(kSmallScreen));
    ASSERT_TRUE(large_.session->set_presence(kAnyScreen));
    publisher_.load()->set_most_layers(1);
    ASSERT_TRUE(publisher_.load()->start(source_));
    source_.show(shown_++);
    ASSERT_TRUE(large_.play());
    ASSERT_TRUE(small_.play());
    // Both the pictures as they come: the small screen holds nobody to less.
    ASSERT_TRUE(showing_until([&] {
        const std::vector<LayerStats> layers = publisher_.load()->stats();
        return small_.last_height() == 800 && large_.last_height() == 800 && layers.size() == 1 &&
               layers[0].viewers == 2;
    })) << "small "
        << small_.last_height() << ", large " << large_.last_height();
    std::vector<LayerStats> layers = publisher_.load()->stats();
    EXPECT_EQ(layers[0].plan, (LayerPlan{Codec::AV1, 0}));
    EXPECT_EQ(layers[0].viewers, 2u);
    EXPECT_TRUE(layers[0].told.empty()) << "planned for nobody";

    // In layers as it goes: the small one its own.
    publisher_.load()->set_most_layers(3);
    ASSERT_TRUE(showing_until([&] {
        return small_.last_height() == 720 && large_.last_height() == 800;
    })) << "small "
        << small_.last_height() << ", large " << large_.last_height();
    ASSERT_EQ(publisher_.load()->stats().size(), 2u);

    // And back to one, on the layer most play: the other let go.
    publisher_.load()->set_most_layers(1);
    ASSERT_TRUE(showing_until([&] {
        return small_.last_height() == 800 && publisher_.load()->stats().size() == 1;
    })) << "small "
        << small_.last_height();
    EXPECT_EQ(small_.player->stream(), large_.player->stream());
}

TEST_F(SimulcastPipelineTest, OneFittedIsSentAtTheLargestScreenOfThem) {
    ASSERT_TRUE(small_.session->set_presence(kSmallScreen));
    ASSERT_TRUE(large_.session->set_presence(kSmallScreen));
    publisher_.load()->set_most_layers(1, true);
    ASSERT_TRUE(publisher_.load()->start(source_));
    source_.show(shown_++);
    ASSERT_TRUE(large_.play());
    ASSERT_TRUE(small_.play());
    // Both show 720 lines: one layer at that, planned for them.
    ASSERT_TRUE(showing_until([&] {
        const std::vector<LayerStats> layers = publisher_.load()->stats();
        return small_.last_height() == 720 && large_.last_height() == 720 && layers.size() == 1 &&
               layers[0].told.size() == 2;
    })) << "small "
        << small_.last_height() << ", large " << large_.last_height();
    std::vector<LayerStats> layers = publisher_.load()->stats();
    EXPECT_EQ(layers[0].plan, (LayerPlan{Codec::AV1, 720}));
    EXPECT_NE(layers[0].told[0].why.find("one layer for all"), std::string::npos)
        << layers[0].told[0].why;

    // One shows more: the one layer up to it, the small screen sent it too.
    ASSERT_TRUE(large_.session->set_presence(kAnyScreen));
    ASSERT_TRUE(showing_until([&] {
        return small_.last_height() == 800 && large_.last_height() == 800 &&
               publisher_.load()->stats().size() == 1;
    })) << "small "
        << small_.last_height() << ", large " << large_.last_height();
    EXPECT_EQ(small_.player->stream(), large_.player->stream());

    // Held as asked again: the same, planned for nobody.
    publisher_.load()->set_most_layers(1);
    ASSERT_TRUE(showing_until([&] {
        const std::vector<LayerStats> held = publisher_.load()->stats();
        return held.size() == 1 && held[0].told.empty();
    }));
    EXPECT_EQ(publisher_.load()->stats()[0].plan, (LayerPlan{Codec::AV1, 0}));
}

TEST_F(SimulcastPipelineTest, AV1CodedInSoftwareGoesInOneLayerForViewersOfNothingElse) {
    make_publisher(1, false);
    ASSERT_TRUE(small_.session->set_presence(kSmallScreen));
    ASSERT_TRUE(large_.session->set_presence(kAnyScreen));
    ASSERT_TRUE(publisher_.load()->start(source_));
    source_.show(shown_++);
    ASSERT_TRUE(showing_until([&] {
        const std::vector<LayerStats> layers = publisher_.load()->stats();
        return !layers.empty() && !layers[0].publisher.encoder.empty();
    }));
    if (publisher_.load()->stats()[0].publisher.codec != Codec::AV1)
        GTEST_SKIP() << "no AV1 encoder in software here";
    ASSERT_FALSE(publisher_.load()->stats()[0].publisher.hardware);
    ASSERT_TRUE(large_.play());
    ASSERT_TRUE(small_.play());
    // Both decode AV1 alone: one layer, as it comes, not a second encoder in
    // software for the small screen.
    ASSERT_TRUE(showing_until([&] {
        return small_.last_height() == 800 && large_.last_height() == 800 &&
               publisher_.load()->stats().size() == 1;
    })) << "small "
        << small_.last_height() << ", large " << large_.last_height();
    for (int i = 0; i < 50; ++i) {  // a second, planned ten times over
        source_.show(shown_++);
        std::this_thread::sleep_for(20ms);
        ASSERT_EQ(publisher_.load()->stats().size(), 1u) << "no second layer";
    }
    const std::vector<LayerStats> layers = publisher_.load()->stats();
    EXPECT_EQ(layers[0].plan, (LayerPlan{Codec::AV1, 0}));
    const auto small = std::ranges::find(layers[0].told, small_.id, &LayerViewer::viewer);
    ASSERT_NE(small, layers[0].told.end());
    EXPECT_NE(small->why.find("AV1 coded in software here"), std::string::npos) << small->why;
}

TEST_F(SimulcastPipelineTest, ALayerKeepsItsCodecWhileAViewerOfNoOtherPlaysIt) {
    VideoEncoderConfig h264;
    h264.codec = Codec::H264;
    h264.width = 320;
    h264.height = 240;
    if (!open_video_encoder(h264)) GTEST_SKIP() << "no H.264 encoder here";
    // A phone that decodes H.264 alone, on a small screen; a computer that
    // decodes AV1 too, on any.
    const Presence phone{.decodes = {{Codec::H264}}, .screen_lines = 720};
    const Presence computer{.decodes = {{Codec::AV1}, {Codec::H264}}};
    small_.decodes = {Codec::H264};
    large_.decodes = {Codec::AV1, Codec::H264};
    ASSERT_TRUE(small_.session->set_presence(phone));
    ASSERT_TRUE(large_.session->set_presence(computer));

    // One for everyone first: H.264, which both decode.
    publisher_.load()->set_most_layers(1);
    ASSERT_TRUE(publisher_.load()->start(source_));
    source_.show(shown_++);
    ASSERT_TRUE(large_.play());
    ASSERT_TRUE(small_.play());
    ASSERT_TRUE(showing_until([&] {
        const std::vector<LayerStats> layers = publisher_.load()->stats();
        return layers.size() == 1 && layers[0].publisher.codec == Codec::H264 &&
               small_.player->description().codec == Codec::H264 &&
               large_.player->description().codec == Codec::H264 && small_.last_height() == 800 &&
               large_.last_height() == 800;
    }));
    small_.sent_undecodable = false;  // the first layer as asked, before it had viewers

    // In layers: the computer's AV1 on a layer of its own, never on the one
    // the phone plays while it plays it.
    publisher_.load()->set_most_layers(3);
    ASSERT_TRUE(showing_until([&] {
        return small_.last_height() == 720 && large_.last_height() == 800 &&
               large_.player->description().codec == Codec::AV1;
    })) << "small "
        << small_.last_height() << ", large " << large_.last_height();
    EXPECT_FALSE(small_.sent_undecodable) << "the phone's layer went AV1 under it";
    EXPECT_EQ(small_.player->stream(), 1u) << "its layer made smaller under it";
    EXPECT_EQ(small_.player->description().codec, Codec::H264);
}

TEST_F(SimulcastPipelineTest, AViewerSwitchedAndStraightBackPlaysOnWhereItWas) {
    ASSERT_TRUE(small_.session->set_presence(kSmallScreen));
    ASSERT_TRUE(large_.session->set_presence(kAnyScreen));
    ASSERT_TRUE(publisher_.load()->start(source_));
    source_.show(shown_++);
    ASSERT_TRUE(large_.play());
    ASSERT_TRUE(small_.play());
    ASSERT_TRUE(
        showing_until([&] { return small_.last_height() == 720 && large_.last_height() == 800; }));
    const StreamId own = large_.player->stream();
    const StreamId other = small_.player->stream();
    StreamDescription other_layer;
    StreamDescription own_layer;
    {
        std::lock_guard lock(large_.mutex);
        other_layer = large_.layers.at(other);
        own_layer = large_.layers.at(own);
    }

    // To the other layer and, once there, straight back: the one let go a
    // moment ago, maybe subscribed still.
    large_.player->switch_to(other_layer);
    ASSERT_TRUE(showing_until([&] { return large_.player->stream() == other; }));
    const IncomingStreamStats at_back = *large_.session->incoming_stats(sender_id_, own);
    ASSERT_GT(at_back.bytes, 0u) << "played before";
    large_.player->switch_to(own_layer);
    ASSERT_TRUE(showing_until([&] { return large_.player->stream() == own; }));
    const uint64_t before = large_.shown();
    ASSERT_TRUE(showing_until([&] {
        std::lock_guard lock(large_.mutex);
        return large_.pictures > before + 5 && large_.height == 800;
    }));
    // Its stream counted from the switch back, not from the first time.
    const std::optional<IncomingStreamStats> counted = large_.player->stream_stats(own);
    const IncomingStreamStats total = *large_.session->incoming_stats(sender_id_, own);
    ASSERT_TRUE(counted);
    EXPECT_GT(counted->bytes, 0u);
    EXPECT_LE(counted->bytes, total.bytes - at_back.bytes);
    EXPECT_LE(counted->frames.received, total.frames.received - at_back.frames.received);
    // And the other let go of in the end.
    ASSERT_TRUE(showing_until([&] {
        const std::vector<PeerId> viewers = sender_->viewers(other);
        return std::ranges::find(viewers, large_.id) == viewers.end();
    }));
    EXPECT_EQ(large_.player->stats().decode_errors, 0u);
}

TEST_F(SimulcastPipelineTest,
       MoreLinesThanThePicturesHaveArePlannedAsTheyComeWhileTheSourceDrawsFewer) {
    // A screen that draws its pictures smaller as it is told, and a viewer
    // alone on 720 lines: the source told 720, and drawing them.
    source_.follows = true;
    const Presence screen_1080{.decodes = {{Codec::AV1}}, .screen_lines = 1080};
    ASSERT_TRUE(small_.session->set_presence(kSmallScreen));
    ASSERT_TRUE(large_.session->set_presence(screen_1080));
    ASSERT_TRUE(publisher_.load()->start(source_));
    source_.show(shown_++);
    ASSERT_TRUE(small_.play());
    ASSERT_TRUE(showing_until([&] { return small_.last_height() == 720 && source_.limit == 720; }));

    // One whose screen shows more than the pictures have: the pictures as
    // they come, never a layer of 1080 lines — the 800 known from before the
    // source drew fewer — which would be another for the same pictures.
    ASSERT_TRUE(large_.play());
    std::vector<LayerPlan> planned;
    ASSERT_TRUE(showing_until([&] {
        const std::vector<LayerStats> layers = publisher_.load()->stats();
        for (const LayerStats& layer : layers) {
            if (std::ranges::find(planned, layer.plan) == planned.end())
                planned.push_back(layer.plan);
        }
        return layers.size() == 2 && large_.last_height() == 800 && small_.last_height() == 720;
    })) << "small "
        << small_.last_height() << ", large " << large_.last_height();
    EXPECT_EQ(std::ranges::find(planned, LayerPlan{Codec::AV1, 1080}), planned.end())
        << "a layer planned at 1080 lines of pictures of 800";
    // The small one's layer kept (the first), the large one's of its own.
    const std::vector<LayerStats> layers = publisher_.load()->stats();
    ASSERT_EQ(layers.size(), 2u);
    EXPECT_EQ(layers[0].plan, (LayerPlan{Codec::AV1, 720}));
    EXPECT_EQ(layers[1].plan, (LayerPlan{Codec::AV1, 0}));
    EXPECT_EQ(small_.player->stream(), layers[0].stream);
    EXPECT_EQ(large_.player->stream(), layers[1].stream);
}

TEST_F(SimulcastPipelineTest, APictureDrawnForTheLimitBeforeIsNotTheSourcesSize) {
    // A screen of 800 lines that draws its pictures smaller as it is told,
    // and a viewer alone on 720: the source told 720, and drawing them.
    source_.follows = true;
    ASSERT_TRUE(small_.session->set_presence(kSmallScreen));
    ASSERT_TRUE(publisher_.load()->start(source_));
    source_.show(shown_++);
    ASSERT_TRUE(small_.play());
    ASSERT_TRUE(showing_until([&] { return small_.last_height() == 720 && source_.limit == 720; }));

    // Fewer asked: the source told 600 as a picture of 720 goes by, the last
    // it drew, and nothing after it (a still screen) while the layers are
    // planned again and again.
    publisher_.load()->set_size(600, false);
    ASSERT_TRUE(eventually([&] {
        const std::vector<LayerStats> layers = publisher_.load()->stats();
        return layers.size() == 1 && layers[0].plan.lines == 600;
    }));
    source_.show(shown_++);
    ASSERT_TRUE(eventually([&] { return source_.limit == 600; }));
    std::this_thread::sleep_for(500ms);

    // As many as the viewer shows again: 720 of the source's 800 — never the
    // pictures as they come, as if the source had 720, its last picture's.
    publisher_.load()->set_size(0, false);
    ASSERT_TRUE(eventually([&] {
        const std::vector<LayerStats> layers = publisher_.load()->stats();
        return layers.size() == 1 && layers[0].plan.lines != 600;
    }));
    for (int i = 0; i < 10; ++i) {  // a second, planned ten times over
        const std::vector<LayerStats> layers = publisher_.load()->stats();
        ASSERT_EQ(layers.size(), 1u);
        ASSERT_EQ(layers[0].plan, (LayerPlan{Codec::AV1, 720}))
            << "planned at " << layers[0].plan.lines << " lines";
        std::this_thread::sleep_for(100ms);
    }
}

// A publisher and a player on two sessions joined by a loopback: pictures go
// in on one side and come out decoded on the other. The pattern's stamps say
// which picture came out; the publisher's and player's stats say how.

#include <gtest/gtest.h>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <utility>
#include <vector>

#include "loopback.h"
#include "ratcast/client/video_player.h"
#include "ratcast/client/video_publisher.h"
#include "ratcast/engine/pattern_source.h"
#include "sleeper.h"

using namespace ratcast;
using namespace std::chrono_literals;

namespace {

PeerId make_peer(uint8_t seed) {
    std::array<uint8_t, 32> key{};
    key.fill(seed);
    return PeerId::from_public_key(key.data(), key.size());
}

/// A source the test drives by hand, one picture at a time, and ends; or
/// one that fails to start.
class ManualSource final : public VideoSource {
public:
    explicit ManualSource(Result<void> starts = {}) : starts_(starts) {}
    Result<void> start(Sink sink, EndHandler ended) override {
        if (!starts_) return starts_;
        std::lock_guard lock(mutex_);
        sink_ = std::move(sink);
        ended_ = std::move(ended);
        return {};
    }
    void stop() override {
        std::lock_guard lock(mutex_);
        sink_ = nullptr;
        ended_ = nullptr;
    }
    void show(VideoFrame picture) {
        std::lock_guard lock(mutex_);
        if (sink_) sink_(std::move(picture));
    }
    void end() {
        std::lock_guard lock(mutex_);
        if (ended_) std::exchange(ended_, nullptr)({});
    }
    void limit_size(uint32_t lines) override { limit = lines; }

    /// What limit_size() said last; none: never said.
    std::atomic<uint32_t> limit{std::numeric_limits<uint32_t>::max()};

private:
    const Result<void> starts_;
    std::mutex mutex_;
    Sink sink_;
    EndHandler ended_;
};

/// The stamp on picture `i` of a test.
Timestamp stamp(uint64_t i) { return Timestamp{10s + std::chrono::milliseconds(i)}; }

VideoFrame picture(uint64_t i, uint32_t width = 320, uint32_t height = 240) {
    return draw_pattern({PixelFormat::NV12, width, height}, i, stamp(i));
}

template <typename Predicate>
bool eventually(Predicate predicate, std::chrono::milliseconds timeout = 5s) {
    const auto deadline = std::chrono::steady_clock::now() + timeout;
    while (!predicate()) {
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(2ms);
    }
    return true;
}

class VideoPipelineTest : public ::testing::Test {
protected:
    void SetUp() override {
        VideoEncoderConfig probe;
        probe.width = 320;
        probe.height = 240;
        if (!open_video_encoder(probe)) GTEST_SKIP() << "no AV1 encoder here";

        sender_ = &loopback_.add(sender_id_, SessionHandlers{
                                                 .keyframe_needed =
                                                     [this](StreamId) {
                                                         if (VideoPublisher* p = publisher_.get())
                                                             p->request_keyframe();
                                                     },
                                             });
        receiver_ = &loopback_.add(
            receiver_id_,
            SessionHandlers{
                .stream_announced =
                    [this](const PeerId&, const StreamDescription& description) {
                        {
                            std::lock_guard lock(mutex_);
                            announced_.push_back(description);
                        }
                        if (VideoPlayer* p = player_ptr_.load()) p->update(description);
                    },
                .stream_withdrawn = [this](const PeerId&, StreamId) { withdrawn_ = true; },
                .frame_received =
                    [this](const PeerId&, EncodedFrame frame) {
                        if (VideoPlayer* p = player_ptr_.load()) p->push(std::move(frame));
                    },
            });
        loopback_.connect(sender_id_, receiver_id_);

        VideoPublisherConfig config;
        config.encoder.bitrate = 1'000'000;
        publisher_ = std::make_unique<VideoPublisher>(*sender_, config);
    }

    void TearDown() override {
        player_ptr_ = nullptr;
        if (player_) player_->stop();
        if (publisher_) publisher_->stop();
        loopback_.stop();  // its handlers use what the test is about to destroy
    }

    /// Once the stream is announced: a player for it, started.
    void play() {
        ASSERT_TRUE(eventually([&] {
            std::lock_guard lock(mutex_);
            return !announced_.empty();
        }));
        StreamDescription description;
        {
            std::lock_guard lock(mutex_);
            description = announced_.back();
        }
        player_ = std::make_unique<VideoPlayer>(*receiver_, sender_id_, description,
                                                [this](VideoFrame picture) {
                                                    std::lock_guard lock(mutex_);
                                                    pictures_.push_back(std::move(picture));
                                                });
        player_ptr_ = player_.get();
        ASSERT_TRUE(player_->start());
    }

    /// The stream's description, once it is announced.
    StreamDescription announced() {
        EXPECT_TRUE(eventually([&] {
            std::lock_guard lock(mutex_);
            return !announced_.empty();
        }));
        std::lock_guard lock(mutex_);
        return announced_.empty() ? StreamDescription{} : announced_.back();
    }

    size_t picture_count() {
        std::lock_guard lock(mutex_);
        return pictures_.size();
    }
    std::vector<VideoFrame> pictures() {
        std::lock_guard lock(mutex_);
        return pictures_;
    }
    /// Until a picture `match` accepts has come out.
    bool wait_for_picture(const std::function<bool(const VideoFrame&)>& match) {
        return eventually([&] {
            std::lock_guard lock(mutex_);
            for (const VideoFrame& p : pictures_) {
                if (match(p)) return true;
            }
            return false;
        });
    }

    /// `count` frames of `stream` at 60 a second, `first` the number of the
    /// first, a keyframe: to feed a player by hand.
    static std::vector<EncodedFrame> encoded(StreamId stream, uint64_t first, size_t count) {
        std::vector<EncodedFrame> frames;
        VideoEncoderConfig config;
        config.width = 320;
        config.height = 240;
        Result<std::unique_ptr<VideoEncoder>> encoder = open_video_encoder(config);
        if (!encoder) return frames;
        for (uint64_t i = first; i < first + count; ++i) {
            const VideoFrame frame = draw_pattern({(*encoder)->info().input_format, 320, 240}, i,
                                                  Timestamp{10s} + int64_t(i) * kFrame60);
            (void)(*encoder)->encode(frame, i == first, [&](EncodedVideo&& v) {
                frames.push_back({v.info, Buffer::copy_of(v.payload.bytes())});
                frames.back().info.stream = stream;
            });
        }
        return frames;
    }

    /// Feed `frames` as a path would that delays none, the sound captured
    /// with each heard `sound_after` it came.
    static void feed(VideoPlayer& player, PlayoutClock& sync, std::vector<EncodedFrame> frames,
                     Duration sound_after, const std::function<void(size_t)>& before = {}) {
        Sleeper sleeper;
        const Timestamp start = SteadyClock::instance().now();
        const auto steady_start = std::chrono::steady_clock::now();
        for (size_t i = 0; i < frames.size(); ++i) {
            sleeper.until(steady_start + int64_t(i) * kFrame60);
            const Timestamp capture = frames[i].info.capture_time;
            sync.sound_played(capture, start + int64_t(i) * kFrame60 + sound_after, 0us, 0us);
            if (before) before(i);
            player.push(std::move(frames[i]));
        }
    }

    static constexpr Duration kFrame60 = 16'667us;

    const PeerId sender_id_ = make_peer(1);
    const PeerId receiver_id_ = make_peer(2);
    test::Loopback loopback_;
    MediaSession* sender_ = nullptr;
    MediaSession* receiver_ = nullptr;

    std::mutex mutex_;
    std::vector<StreamDescription> announced_;
    std::vector<VideoFrame> pictures_;
    std::atomic<bool> withdrawn_{false};

    // After the loopback, so that they go first; the sources before what uses them.
    ManualSource source_;
    ManualSource other_;  ///< switched to
    PatternSource pattern_{{PixelFormat::NV12, 320, 240, 60, 1}};
    std::unique_ptr<VideoPublisher> publisher_;
    std::unique_ptr<VideoPlayer> player_;
    std::atomic<VideoPlayer*> player_ptr_{nullptr};
};

}  // namespace

TEST_F(VideoPipelineTest, PicturesTravelFromSourceToSink) {
    ASSERT_TRUE(publisher_->start(pattern_));
    play();
    ASSERT_TRUE(eventually([&] { return picture_count() >= 20; }));
    publisher_->stop();

    std::optional<Timestamp> previous;
    for (const VideoFrame& p : pictures()) {
        EXPECT_EQ(p.width(), 320u);
        EXPECT_EQ(p.height(), 240u);
        const std::optional<Timestamp> t = read_timestamp(p);
        ASSERT_TRUE(t);
        if (previous) {
            EXPECT_GT(*t, *previous);  // in order, none twice: a live source is never repeated
        }
        previous = t;
    }
    const VideoPublisherStats sent = publisher_->stats();
    EXPECT_GE(sent.frames, 20u);
    EXPECT_EQ(sent.encoders, 1u);
    EXPECT_FALSE(sent.encoder.empty());
    const VideoPlayerStats played = player_->stats();
    EXPECT_GE(played.pictures, 20u);
    EXPECT_EQ(played.decode_errors, 0u);
    EXPECT_FALSE(played.decoder.empty());
}

TEST_F(VideoPipelineTest, AStillScreenStillReachesANewViewer) {
    ASSERT_TRUE(publisher_->start(source_));
    for (uint64_t i = 0; i < 3; ++i) source_.show(picture(i));
    ASSERT_TRUE(eventually([&] {
        const VideoPublisherStats s = publisher_->stats();
        return s.frames + s.skipped == 3;  // the last picture, 2, among those encoded
    }));

    // Nothing new on screen; the viewer still sees what is there.
    play();
    ASSERT_TRUE(
        wait_for_picture([](const VideoFrame& p) { return read_timestamp(p) == stamp(2); }));
    EXPECT_GE(publisher_->stats().repeated, 1u);
}

TEST_F(VideoPipelineTest, FollowsTheSourceToANewSize) {
    ASSERT_TRUE(publisher_->start(source_));
    source_.show(picture(0));
    play();
    uint64_t i = 1;
    ASSERT_TRUE(eventually([&] {
        source_.show(picture(i++));
        return picture_count() > 0;
    }));

    ASSERT_TRUE(eventually([&] {
        source_.show(picture(i++, 640, 360));
        std::this_thread::sleep_for(10ms);
        return wait_for_picture([](const VideoFrame& p) { return p.width() == 640; });
    }));
    EXPECT_EQ(publisher_->stats().encoders, 2u);
    std::lock_guard lock(mutex_);
    ASSERT_GE(announced_.size(), 2u);
    EXPECT_EQ(announced_.back().video()->width, 640u);
    EXPECT_EQ(announced_.back().video()->height, 360u);
}

TEST_F(VideoPipelineTest, SwitchesItsSourceAndTheStreamGoesOn) {
    ASSERT_TRUE(publisher_->start(source_));
    source_.show(picture(0));
    play();
    uint64_t i = 1;
    ASSERT_TRUE(eventually([&] {
        source_.show(picture(i++));
        return picture_count() > 0;
    }));

    // Another window, of another size: the same stream, a new encoder, and
    // nothing more from the one before.
    ASSERT_TRUE(publisher_->switch_source(other_));
    source_.show(picture(1000));
    ASSERT_TRUE(eventually([&] {
        other_.show(picture(i++, 640, 360));
        std::this_thread::sleep_for(10ms);
        return wait_for_picture([](const VideoFrame& p) { return p.width() == 640; });
    }));
    EXPECT_FALSE(withdrawn_) << "its viewers kept";
    EXPECT_EQ(publisher_->stats().encoders, 2u);
    EXPECT_EQ(player_->stats().decode_errors, 0u) << "numbers carried on";
    {
        std::lock_guard lock(mutex_);
        EXPECT_EQ(announced_.back().video()->width, 640u);
    }

    // Of the same size, back: the encoder goes on.
    ASSERT_TRUE(publisher_->switch_source(source_));
    const size_t before = picture_count();
    ASSERT_TRUE(eventually([&] {
        source_.show(picture(i++, 640, 360));
        std::this_thread::sleep_for(10ms);
        return picture_count() > before + 2;
    }));
    EXPECT_EQ(publisher_->stats().encoders, 2u);
    EXPECT_FALSE(withdrawn_);
}

TEST_F(VideoPipelineTest, ASourceThatCannotStartLeavesTheOneBefore) {
    std::atomic<int> ended{0};
    ASSERT_TRUE(publisher_->start(source_, [&](Result<void>) { ++ended; }));
    ManualSource refusing(fail(Errc::Unavailable));
    EXPECT_EQ(publisher_->switch_source(refusing).error(), Errc::Unavailable);

    source_.show(picture(0));
    play();
    uint64_t i = 1;
    EXPECT_TRUE(eventually([&] {
        source_.show(picture(i++));
        return picture_count() > 0;
    })) << "the one before still published";

    // The end heard is the one switched to's, never the one's before.
    ASSERT_TRUE(publisher_->switch_source(other_));
    source_.end();
    std::this_thread::sleep_for(20ms);
    EXPECT_EQ(ended, 0);
    other_.end();
    EXPECT_TRUE(eventually([&] { return ended == 1; }));
    EXPECT_EQ(publisher_->switch_source(source_).error(), Errc::InvalidArgument)
        << "over: to be stopped";
}

TEST_F(VideoPipelineTest, CodesInWhatItsViewerDecodesAsItComes) {
    VideoEncoderConfig probe;
    probe.codec = Codec::H264;
    probe.width = 320;
    probe.height = 240;
    if (!open_video_encoder(probe)) GTEST_SKIP() << "no H.264 encoder here";
    // A phone: AV1 in software only.
    ASSERT_TRUE(receiver_->set_presence({.decodes = {{Codec::H265, true}, {Codec::H264, true}}}));

    ASSERT_TRUE(publisher_->start(pattern_));
    play();
    ASSERT_TRUE(eventually([&] {
        std::lock_guard lock(mutex_);
        return announced_.back().codec != Codec::AV1;
    }));
    const Codec codec = [&] {
        std::lock_guard lock(mutex_);
        return announced_.back().codec;
    }();
    // H.265 where there is an encoder for it, H.264 otherwise.
    EXPECT_TRUE(codec == Codec::H265 || codec == Codec::H264) << to_string(codec);
    const uint64_t before = player_->stats().pictures;
    ASSERT_TRUE(eventually([&] { return player_->stats().pictures >= before + 10; }));
    EXPECT_EQ(publisher_->stats().encoders, 2u) << "AV1 before the viewer, then its codec";
}

TEST(CodecForViewers, KeepsThePreferredWhereAllDecodeIt) {
    const std::vector<std::vector<Codec>> desktops = {{Codec::AV1, Codec::H265, Codec::H264},
                                                      {Codec::AV1, Codec::H264}};
    EXPECT_EQ(codec_for_viewers(Codec::AV1, desktops), Codec::AV1);
    EXPECT_EQ(codec_for_viewers(Codec::H264, desktops), Codec::H264);
}

TEST(CodecForViewers, TakesTheBestAllDecode) {
    const std::vector<std::vector<Codec>> with_a_phone = {{Codec::AV1, Codec::H265, Codec::H264},
                                                          {Codec::H265, Codec::H264}};
    EXPECT_EQ(codec_for_viewers(Codec::AV1, with_a_phone), Codec::H265);
    const std::vector<std::vector<Codec>> with_an_old_phone = {{Codec::H265, Codec::H264},
                                                               {Codec::H264}};
    EXPECT_EQ(codec_for_viewers(Codec::AV1, with_an_old_phone), Codec::H264);
}

TEST(CodecForViewers, PassesOverACodecNoEncoderOpenedFor) {
    const std::vector<std::vector<Codec>> phone = {{Codec::H265, Codec::H264}};
    EXPECT_EQ(codec_for_viewers(Codec::AV1, phone, std::vector{Codec::H265}), Codec::H264);
}

TEST(CodecForViewers, KeepsThePreferredWhereNoneIsDecodedByAll) {
    const std::vector<std::vector<Codec>> apart = {{Codec::H265}, {Codec::H264}};
    EXPECT_EQ(codec_for_viewers(Codec::AV1, apart), Codec::AV1);
    EXPECT_EQ(codec_for_viewers(Codec::AV1, {}), Codec::AV1) << "nobody to follow";
}

TEST(CodecForViewers, WithNoneDecodedByAllTakesTheFirstWithAnEncoder) {
    // A phone with no AV1 or H.265 encoder, nobody watching yet.
    EXPECT_EQ(codec_for_viewers(Codec::AV1, {}, std::vector{Codec::AV1}), Codec::H265);
    EXPECT_EQ(codec_for_viewers(Codec::AV1, {}, std::vector{Codec::AV1, Codec::H265}), Codec::H264);
    const std::vector<std::vector<Codec>> apart = {{Codec::H265}, {Codec::AV1}};
    EXPECT_EQ(codec_for_viewers(Codec::AV1, apart, std::vector{Codec::AV1}), Codec::H265);
    EXPECT_EQ(codec_for_viewers(Codec::AV1, {}, std::vector{Codec::AV1, Codec::H265, Codec::H264}),
              Codec::AV1)
        << "none at all: the preferred, which fails as it is";
}

TEST_F(VideoPipelineTest, KeepsOnlyTheNewestPictureWhenTheEncoderIsBusy) {
    std::vector<VideoFrame> burst;
    for (uint64_t i = 0; i < 40; ++i) burst.push_back(picture(i));
    ASSERT_TRUE(publisher_->start(source_));
    for (VideoFrame& p : burst) source_.show(std::move(p));

    ASSERT_TRUE(eventually([&] {
        const VideoPublisherStats s = publisher_->stats();
        return s.frames + s.skipped == 40;
    }));
    const VideoPublisherStats s = publisher_->stats();
    EXPECT_EQ(s.pictures, 40u);
    EXPECT_GT(s.skipped, 0u);
}

TEST_F(VideoPipelineTest, StoppingWithdrawsTheStream) {
    ASSERT_TRUE(publisher_->start(source_));
    source_.show(picture(0));
    play();
    publisher_->stop();
    EXPECT_TRUE(eventually([&] { return withdrawn_.load(); }));
}

TEST_F(VideoPipelineTest, ADamagedFrameAsksForAKeyframe) {
    ASSERT_TRUE(publisher_->start(pattern_));
    play();
    ASSERT_TRUE(eventually([&] { return picture_count() >= 3; }));

    EncodedFrame garbage;
    garbage.info.stream = player_->stream();
    garbage.info.keyframe = true;
    garbage.payload = Buffer::copy_of(std::vector<uint8_t>(64, 0xFF));
    player_->push(garbage);
    ASSERT_TRUE(eventually([&] { return player_->stats().decode_errors >= 1; }));
    // Asked for once the error is counted, a moment after.
    EXPECT_TRUE(eventually([&] { return player_->stats().keyframe_requests >= 1; }));

    const size_t before = picture_count();
    EXPECT_TRUE(eventually([&] { return picture_count() > before + 5; }));  // and it goes on
}

TEST_F(VideoPipelineTest, PlaysEvenlyPastFramesThatCameLate) {
    // A stream to subscribe to; its own frames go nowhere, the player is fed
    // by hand below.
    ASSERT_TRUE(publisher_->start(pattern_));
    ASSERT_TRUE(eventually([&] {
        std::lock_guard lock(mutex_);
        return !announced_.empty();
    }));
    StreamDescription description;
    {
        std::lock_guard lock(mutex_);
        description = announced_.back();
    }
    std::vector<Timestamp> shown;
    VideoPlayer player(*receiver_, sender_id_, description, [&](VideoFrame) {
        std::lock_guard lock(mutex_);
        shown.push_back(SteadyClock::instance().now());
    });
    ASSERT_TRUE(player.start());

    // 60 frames at 60 fps, as a lossy path delivers them: frames 15, 30 and
    // 45 are sent again and come 80, 70 and 60 ms late, and the frames behind
    // each come with it.
    VideoEncoderConfig config;
    config.width = 320;
    config.height = 240;
    Result<std::unique_ptr<VideoEncoder>> encoder = open_video_encoder(config);
    ASSERT_TRUE(encoder);
    // Encoded beforehand, so that only the path's lateness is in their timing.
    constexpr Duration kFrame = 16'667us;
    std::vector<std::vector<EncodedFrame>> encoded(60);
    for (uint64_t i = 0; i < encoded.size(); ++i) {
        const VideoFrame frame = draw_pattern({(*encoder)->info().input_format, 320, 240}, i,
                                              Timestamp{10s} + int64_t(i) * kFrame);
        ASSERT_TRUE((*encoder)->encode(frame, i == 0, [&](EncodedVideo&& v) {
            encoded[i].push_back({v.info, Buffer::copy_of(v.payload.bytes())});
            encoded[i].back().info.stream = description.id;  // as the session hands them on
        }));
    }
    // Fed in time, as the path would: these waits must end when due too. A
    // plain sleep on Windows ends on the system timer's tick, up to 15.6 ms
    // late: frames meant to be on time would come late, and run the late runs
    // into one another.
    Sleeper sleeper;
    const Timestamp start = SteadyClock::instance().now();
    const auto steady_start = std::chrono::steady_clock::now();
    Timestamp held_until{};
    for (uint64_t i = 0; i < encoded.size(); ++i) {
        const Timestamp due = start + int64_t(i) * kFrame;
        if (i == 15) held_until = due + 80ms;
        if (i == 30) held_until = due + 70ms;
        if (i == 45) held_until = due + 60ms;
        sleeper.until(steady_start + (std::max(due, held_until) - start));
        for (EncodedFrame& f : encoded[i]) player.push(std::move(f));
    }
    ASSERT_TRUE(eventually([&] { return player.stats().pictures == 60; }));
    player.stop();

    // The first late run is a stall, and so is the second, which says the
    // path does it: the delay then covers the third.
    std::vector<Timestamp> times;
    {
        std::lock_guard lock(mutex_);
        times = shown;
    }
    const auto longest_gap = [&](size_t from, size_t to) {
        Duration longest{};
        for (size_t i = from + 1; i < to; ++i) longest = std::max(longest, times[i] - times[i - 1]);
        return longest;
    };
    EXPECT_GE(longest_gap(10, 25), 70ms);
    EXPECT_LT(longest_gap(40, 60), 45ms);  // shown as they came, one would be 76 ms
    EXPECT_GE(player.stats().delay, 65ms);
}

// A decoder with only so many pictures to give (Android's), and a sound heard
// long after the pictures come: what waits for it waits as frames — more of
// them than a decoder that is behind is given.
TEST_F(VideoPipelineTest, WaitsForTheSoundWithFewPicturesDecoded) {
    ASSERT_TRUE(publisher_->start(pattern_));
    const StreamDescription description = announced();
    PlayoutClock sync;
    std::vector<Timestamp> shown;
    VideoPlayer player(*receiver_, sender_id_, description,
                       [&](VideoFrame) {
                           std::lock_guard lock(mutex_);
                           shown.push_back(SteadyClock::instance().now());
                       },
                       {.max_ahead = 5, .max_delay = 450ms, .sync = &sync});
    ASSERT_TRUE(player.start());
    std::vector<EncodedFrame> frames = encoded(description.id, 0, 90);
    ASSERT_EQ(frames.size(), 90u);

    const Timestamp start = SteadyClock::instance().now();
    feed(player, sync, std::move(frames), 400ms);
    ASSERT_TRUE(eventually([&] { return player.stats().pictures == 90; }));
    player.stop();

    const VideoPlayerStats stats = player.stats();
    EXPECT_EQ(stats.most_ahead, 5u);
    EXPECT_EQ(stats.dropped, 0u);
    EXPECT_EQ(stats.fell_behind, 0u);
    EXPECT_EQ(stats.keyframe_requests, 0u);
    // Each as its sound is heard, evenly.
    std::lock_guard lock(mutex_);
    EXPECT_GE(shown.front() - start, 390ms);
    Duration longest{};
    for (size_t i = 1; i < shown.size(); ++i)
        longest = std::max<Duration>(longest, shown[i] - shown[i - 1]);
    EXPECT_LT(longest, 60ms);
}

TEST_F(VideoPipelineTest, ALayersWaitingFramesPlayOnUpToTheNextLayer) {
    ASSERT_TRUE(publisher_->start(pattern_));
    const StreamDescription description = announced();
    StreamDescription other = description;
    other.id = description.id + 1;
    PlayoutClock sync;
    std::vector<Timestamp> captured;
    VideoPlayer player(*receiver_, sender_id_, description,
                       [&](VideoFrame picture) {
                           std::lock_guard lock(mutex_);
                           captured.push_back(picture.capture_time());
                       },
                       {.max_ahead = 5, .max_delay = 450ms, .sync = &sync});
    ASSERT_TRUE(player.start());
    std::vector<EncodedFrame> frames = encoded(description.id, 0, 40);
    for (EncodedFrame& frame : encoded(other.id, 40, 40)) frames.push_back(std::move(frame));
    ASSERT_EQ(frames.size(), 80u);

    feed(player, sync, std::move(frames), 300ms, [&](size_t i) {
        if (i == 35) player.switch_to(other);
    });
    EXPECT_TRUE(eventually([&] { return player.stats().pictures == 80; }));
    player.stop();

    const VideoPlayerStats stats = player.stats();
    EXPECT_EQ(stats.layer_switches, 1u);
    EXPECT_EQ(stats.layer, other.id);
    EXPECT_EQ(stats.dropped, 0u);
    EXPECT_EQ(stats.decode_errors, 0u);
    // Every one of both layers, in order.
    std::lock_guard lock(mutex_);
    ASSERT_EQ(captured.size(), 80u);
    for (size_t i = 0; i < captured.size(); ++i)
        EXPECT_EQ(captured[i], Timestamp{10s} + int64_t(i) * kFrame60) << "picture " << i;
}

TEST_F(VideoPipelineTest, AnotherCodecStartsAtItsOwnFrameNotAtThoseWaiting) {
    ASSERT_TRUE(publisher_->start(pattern_));
    const StreamDescription description = announced();
    StreamDescription other = description;
    other.codec = Codec::H264;
    PlayoutClock sync;
    VideoPlayer player(*receiver_, sender_id_, description, [](VideoFrame) {},
                       {.max_ahead = 5, .max_delay = 450ms, .sync = &sync, .hardware = false});
    ASSERT_TRUE(player.start());
    std::vector<EncodedFrame> frames = encoded(description.id, 0, 41);
    ASSERT_EQ(frames.size(), 41u);

    // The last is announced as H.264, which it is not: it alone is lost.
    feed(player, sync, std::move(frames), 300ms, [&](size_t i) {
        if (i == 40) player.update(other);
    });
    EXPECT_TRUE(eventually([&] {
        const VideoPlayerStats stats = player.stats();
        return stats.pictures == 40 && stats.decode_errors + stats.dropped == 1;
    })) << player.stats().pictures
        << " pictures";
    player.stop();
}

// Frames that waited for their time are no excuse for a player that is slow
// afterwards.
TEST_F(VideoPipelineTest, FallsBehindAfterItWaited) {
    ASSERT_TRUE(publisher_->start(pattern_));
    const StreamDescription description = announced();
    PlayoutClock sync;
    std::atomic<int> shown{0};
    VideoPlayer player(*receiver_, sender_id_, description,
                       [&](VideoFrame) {
                           if (++shown > 10) std::this_thread::sleep_for(60ms);
                       },
                       {.max_ahead = 5, .max_delay = 450ms, .sync = &sync});
    ASSERT_TRUE(player.start());
    std::vector<EncodedFrame> frames = encoded(description.id, 0, 120);
    ASSERT_EQ(frames.size(), 120u);

    feed(player, sync, std::move(frames), 300ms);
    EXPECT_TRUE(eventually([&] { return player.stats().fell_behind >= 1; }));
    EXPECT_GE(player.stats().keyframe_requests, 1u);
    player.stop();
}

TEST_F(VideoPipelineTest, JudgesTheDecodersSpeedByPicturesOfOneSize) {
    ASSERT_TRUE(publisher_->start(pattern_));
    ASSERT_TRUE(eventually([&] {
        std::lock_guard lock(mutex_);
        return !announced_.empty();
    }));
    StreamDescription description;
    {
        std::lock_guard lock(mutex_);
        description = announced_.back();
    }
    VideoPlayer player(*receiver_, sender_id_, description, [](VideoFrame) {});
    ASSERT_TRUE(player.start());

    // Frames of `width` x `height`, numbered on from `first`, the first a
    // keyframe: as another layer of the share, or the size the sender went to.
    constexpr Duration kFrame = 16'667us;
    const auto encode = [&](uint32_t width, uint32_t height, uint64_t first, size_t count) {
        VideoEncoderConfig config;
        config.width = width;
        config.height = height;
        std::vector<EncodedFrame> frames;
        Result<std::unique_ptr<VideoEncoder>> encoder = open_video_encoder(config);
        if (!encoder) return frames;
        for (uint64_t i = 0; i < count; ++i) {
            const Timestamp at = Timestamp{10s} + int64_t(first + i) * kFrame;
            const VideoFrame frame =
                draw_pattern({(*encoder)->info().input_format, width, height}, first + i, at);
            (void)(*encoder)->encode(frame, i == 0, [&](EncodedVideo&& v) {
                frames.push_back({v.info, Buffer::copy_of(v.payload.bytes())});
                frames.back().info.stream = description.id;
                frames.back().info.number = first + i;
            });
        }
        return frames;
    };
    std::vector<EncodedFrame> large = encode(320, 240, 0, 70);
    std::vector<EncodedFrame> small = encode(160, 120, 70, 1);
    ASSERT_GE(large.size(), 61u);
    ASSERT_FALSE(small.empty());

    // Enough of one size to judge by, fed in time.
    Sleeper sleeper;
    const auto steady_start = std::chrono::steady_clock::now();
    for (size_t i = 0; i < large.size(); ++i) {
        sleeper.until(steady_start + int64_t(i) * kFrame);
        player.push(std::move(large[i]));
    }
    ASSERT_TRUE(eventually([&] { return player.stats().slow_decode_time > Duration::zero(); }));

    // Another size: what the one before took says nothing of it.
    for (EncodedFrame& frame : small) player.push(std::move(frame));
    EXPECT_TRUE(eventually([&] { return player.stats().slow_decode_time == Duration::zero(); }));
    player.stop();
}

TEST_F(VideoPipelineTest, AimsWhereRateControlAsks) {
    ASSERT_TRUE(publisher_->start(pattern_));
    play();
    ASSERT_TRUE(eventually([&] { return picture_count() >= 3; }));
    // Rate control starts at its start, capped at the encoder's bitrate.
    EXPECT_EQ(publisher_->stats().bitrate, 1'000'000u);
    EXPECT_EQ(sender_->outgoing_stats(1)->bitrate, 1'000'000u);

    publisher_->set_bitrate(400'000);
    ASSERT_TRUE(eventually([&] { return publisher_->stats().bitrate == 400'000u; }));
    const size_t before = picture_count();
    EXPECT_TRUE(eventually([&] { return picture_count() > before + 10; }));
    EXPECT_EQ(player_->stats().decode_errors, 0u);
}

TEST_F(VideoPipelineTest, SendsNoMoreLinesThanAsked) {
    if (Result<VideoFrame> probe = FrameScaler{}.scale(picture(0, 64, 64), 32, 32);
        !probe && probe.error() == Errc::Unavailable) {
        GTEST_SKIP() << "no FFmpeg here";
    }
    publisher_.reset();
    VideoPublisherConfig config;
    config.encoder.bitrate = 1'000'000;
    config.max_lines = 180;
    publisher_ = std::make_unique<VideoPublisher>(*sender_, config);
    ASSERT_TRUE(publisher_->start(source_));
    EXPECT_EQ(source_.limit, 180u) << "asked of the source before it starts";

    // A source that gives them larger all the same: made smaller here.
    source_.show(picture(0, 640, 360));
    play();
    uint64_t i = 1;
    ASSERT_TRUE(eventually([&] {
        source_.show(picture(i++, 640, 360));
        std::this_thread::sleep_for(10ms);
        return wait_for_picture([](const VideoFrame& p) { return p.width() == 320; });
    }));
    for (const VideoFrame& p : pictures()) {
        EXPECT_EQ(p.width(), 320u);
        EXPECT_EQ(p.height(), 180u);
    }
    VideoPublisherStats sent = publisher_->stats();
    EXPECT_EQ(sent.lines, 180u);
    EXPECT_GE(sent.scaled, 1u);
    EXPECT_EQ(sent.width, 320u);
    {
        std::lock_guard lock(mutex_);
        ASSERT_FALSE(announced_.empty());
        EXPECT_EQ(announced_.back().video()->height, 180u);
    }

    // As they come from now on: the source told, the size the source's.
    publisher_->set_size(0, false);
    ASSERT_TRUE(eventually([&] {
        source_.show(picture(i++, 640, 360));
        std::this_thread::sleep_for(10ms);
        return wait_for_picture([](const VideoFrame& p) { return p.width() == 640; });
    }));
    EXPECT_EQ(source_.limit, 0u);
    EXPECT_EQ(publisher_->stats().lines, 0u);
}

TEST_F(VideoPipelineTest, ASourceThatComesSmallerIsSentAsItIs) {
    publisher_.reset();
    VideoPublisherConfig config;
    config.encoder.bitrate = 1'000'000;
    config.max_lines = 180;
    publisher_ = std::make_unique<VideoPublisher>(*sender_, config);
    ASSERT_TRUE(publisher_->start(source_));
    source_.show(picture(0, 320, 180));
    play();
    uint64_t i = 1;
    ASSERT_TRUE(eventually([&] {
        source_.show(picture(i++, 320, 180));
        return picture_count() >= 3;
    }));
    EXPECT_EQ(publisher_->stats().scaled, 0u);
    EXPECT_EQ(publisher_->stats().width, 320u);
}

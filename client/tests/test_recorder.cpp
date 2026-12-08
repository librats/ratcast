// Recorder on a clock the test moves, its files read back by FFmpeg and the
// sound decoded: what was heard and what was sent added up where each says
// it goes, the pictures written as they came, a part for each sender and
// codec, and what came after a loss left out until a keyframe, which is
// asked for.

#include "ratcast/client/recorder.h"

#include <gtest/gtest.h>

#include <atomic>
#include <cmath>
#include <filesystem>
#include <numbers>
#include <string>
#include <vector>

#include "ratcast/engine/audio_codec.h"
#include "ratcast/engine/pattern_source.h"
#include "ratcast/engine/video_codec.h"

extern "C" {
#include <libavformat/avformat.h>
}

using namespace ratcast;
using namespace std::chrono_literals;

namespace {

const PeerId kAnn = PeerId::from_hex(std::string(64, 'a')).value();
const PeerId kBob = PeerId::from_hex(std::string(64, 'b')).value();
const Timestamp kStart{100s};

struct InputDeleter {
    void operator()(AVFormatContext* context) const noexcept { avformat_close_input(&context); }
};

/// A file as FFmpeg reads it: each track's codec and packets.
struct Track {
    AVCodecID codec = AV_CODEC_ID_NONE;
    AVRational time_base{1, 1};
    std::vector<std::vector<uint8_t>> packets;
    std::vector<int64_t> pts;  ///< microseconds
    int keyframes = 0;
};

std::vector<Track> read_back(const std::string& path) {
    std::vector<Track> tracks;
    AVFormatContext* raw = nullptr;
    if (avformat_open_input(&raw, path.c_str(), nullptr, nullptr) < 0) {
        ADD_FAILURE() << "FFmpeg cannot open " << path;
        return tracks;
    }
    std::unique_ptr<AVFormatContext, InputDeleter> format(raw);
    avformat_find_stream_info(format.get(), nullptr);
    for (unsigned i = 0; i < format->nb_streams; ++i) {
        tracks.push_back({format->streams[i]->codecpar->codec_id, format->streams[i]->time_base});
    }
    AVPacket* packet = av_packet_alloc();
    while (av_read_frame(format.get(), packet) >= 0) {
        Track& track = tracks[size_t(packet->stream_index)];
        track.packets.emplace_back(packet->data, packet->data + packet->size);
        track.pts.push_back(av_rescale_q(packet->pts, track.time_base, {1, 1'000'000}));
        if (packet->flags & AV_PKT_FLAG_KEY) ++track.keyframes;
        av_packet_unref(packet);
    }
    av_packet_free(&packet);
    return tracks;
}

/// The track's Opus decoded, stereo at 48 kHz, from the file's start.
std::vector<float> decode(const Track& track) {
    std::vector<float> samples;
    Result<std::unique_ptr<AudioDecoder>> decoder = open_audio_decoder({.format = {48'000, 2}});
    if (!decoder) return samples;
    FrameNumber number = 0;
    for (const std::vector<uint8_t>& packet : track.packets) {
        FrameInfo info;
        info.number = number++;
        info.keyframe = true;
        Result<AudioFrame> frame = (*decoder)->decode({info, Buffer::copy_of(packet)});
        if (!frame) continue;
        samples.insert(samples.end(), frame->samples().begin(), frame->samples().end());
    }
    return samples;
}

/// How loud, between `from` and `to` of `samples`' time.
double rms(const std::vector<float>& samples, Duration from, Duration to) {
    const size_t first = size_t(from.count() * 48 / 1000) * 2;
    const size_t last = std::min(samples.size(), size_t(to.count() * 48 / 1000) * 2);
    if (last <= first) return 0;
    double sum = 0;
    for (size_t i = first; i < last; ++i) sum += double(samples[i]) * samples[i];
    return std::sqrt(sum / double(last - first));
}

std::vector<float> sine(size_t length, uint8_t channels, double hz, size_t from) {
    std::vector<float> samples(length * channels);
    for (size_t i = 0; i < length; ++i) {
        const float value =
            0.2f * float(std::sin(2 * std::numbers::pi * hz * double(from + i) / 48'000));
        for (uint8_t c = 0; c < channels; ++c) samples[i * channels + c] = value;
    }
    return samples;
}

class RecorderTest : public ::testing::Test {
protected:
    void SetUp() override {
        base_ = (std::filesystem::temp_directory_path() /
                 ("ratcast-recorder-" +
                  std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + "-" +
                  ::testing::UnitTest::GetInstance()->current_test_info()->name()))
                    .string();
    }
    void TearDown() override {
        for (uint32_t part = 1; part <= 4; ++part) {
            for (const char* extension : {".opus", ".mkv"}) {
                std::error_code ignored;
                std::filesystem::remove(recording_part_path(base_ + extension, part), ignored);
            }
        }
    }

    std::unique_ptr<Recorder> start(RecordingKind kind) {
        RecorderConfig config;
        config.kind = kind;
        config.path = base_ + (kind == RecordingKind::Sound ? ".opus" : ".mkv");
        config.keyframe_needed = [this](const PeerId&, StreamId) { ++keyframes_asked_; };
        Result<std::unique_ptr<Recorder>> recorder = Recorder::start(config, clock_);
        if (!recorder) return nullptr;
        return std::move(*recorder);
    }

    ManualClock clock_{kStart};
    std::string base_;
    std::atomic<int> keyframes_asked_{0};
};

TEST(RecordingPartPath, NumbersThePartsAfterTheFirst) {
    EXPECT_EQ(recording_part_path("C:\\a.b\\call.mkv", 1), "C:\\a.b\\call.mkv");
    EXPECT_EQ(recording_part_path("C:\\a.b\\call.mkv", 2), "C:\\a.b\\call (2).mkv");
    EXPECT_EQ(recording_part_path("/home/x/call", 3), "/home/x/call (3)");
    EXPECT_EQ(recording_part_path("/home/x.y/call", 2), "/home/x.y/call (2)");
    EXPECT_EQ(recording_part_path("/home/x/.hidden", 2), "/home/x/.hidden (2)");
}

TEST_F(RecorderTest, TheSoundHeardAndSentAddUpWhereEachSaysItGoes) {
    std::unique_ptr<Recorder> recorder = start(RecordingKind::Sound);
    if (!recorder) GTEST_SKIP() << "no Opus encoder in this build";

    // Heard: a second at 300 Hz, in 10 ms blocks, each a few µs off its time.
    for (size_t block = 0; block < 100; ++block) {
        const Duration jitter{block % 3 == 0 ? 150 : -90};
        recorder->heard(sine(480, 2, 300, block * 480), {48'000, 2},
                        kStart + Duration(int64_t(block) * 10'000) + jitter);
    }
    // Sent: this side's voice at 1 kHz over the second half, encoded as a
    // publisher sends it.
    Result<std::unique_ptr<AudioEncoder>> encoder = open_audio_encoder(
        {.format = {48'000, 1}, .content = AudioContent::Music, .bitrate = 96'000});
    ASSERT_TRUE(encoder);
    StreamDescription voice;
    voice.id = 7;
    voice.codec = Codec::Opus;
    voice.format = AudioFormat{48'000, 1};
    voice.label = "voice";
    MutableAudioFrame block = MutableAudioFrame::allocate({48'000, 1}, 24'000);
    const std::vector<float> tone = sine(24'000, 1, 1000, 0);
    std::ranges::copy(tone, block.samples().begin());
    ASSERT_TRUE(
        (*encoder)->encode(std::move(block).freeze(kStart + 500ms), [&](EncodedAudio&& frame) {
            recorder->sound(voice, frame.info, Buffer::copy_of(frame.payload.bytes()));
        }));

    ASSERT_TRUE(recorder->stop());
    const RecorderStats stats = recorder->stats();
    EXPECT_EQ(stats.parts, 1u);
    EXPECT_FALSE(stats.failed);
    EXPECT_GT(stats.bytes, 0u);

    const std::vector<Track> tracks = read_back(base_ + ".opus");
    ASSERT_EQ(tracks.size(), 1u);
    EXPECT_EQ(tracks[0].codec, AV_CODEC_ID_OPUS);
    const std::vector<float> sound = decode(tracks[0]);
    ASSERT_GT(sound.size(), 48'000u * 2);
    // One sine at 0.2 is 0.141 loud; two of them, 0.2.
    EXPECT_NEAR(rms(sound, 100ms, 450ms), 0.141, 0.02) << "what was heard";
    EXPECT_NEAR(rms(sound, 600ms, 950ms), 0.2, 0.025) << "what was heard, and said";
}

/// Pictures to record: a pattern encoded as a sender would, `count` of them
/// from `first`, the first a keyframe.
std::vector<EncodedVideo> pictures(VideoEncoder& encoder, uint64_t first, int count) {
    std::vector<EncodedVideo> out;
    for (int i = 0; i < count; ++i) {
        const uint64_t index = first + uint64_t(i);
        const Timestamp at = kStart + Duration(int64_t(index) * 33'333);
        const VideoFrame picture = draw_pattern(
            {.format = PixelFormat::NV12, .width = 320, .height = 240, .frame_rate_num = 30}, index,
            at);
        EXPECT_TRUE(encoder.encode(picture, i == 0,
                                   [&](EncodedVideo&& frame) { out.push_back(std::move(frame)); }));
    }
    EXPECT_TRUE(encoder.flush([&](EncodedVideo&& frame) { out.push_back(std::move(frame)); }));
    return out;
}

struct Sender {
    std::unique_ptr<VideoEncoder> encoder;
    StreamDescription description;
};

std::optional<Sender> sender(Codec codec, StreamId stream) {
    Result<std::unique_ptr<VideoEncoder>> encoder = open_video_encoder(
        {.codec = codec, .width = 320, .height = 240, .frame_rate_num = 30, .bitrate = 1'000'000});
    if (!encoder) return std::nullopt;
    Sender made{std::move(*encoder), {}};
    made.description.id = stream;
    made.description.codec = codec;
    made.description.format = VideoFormat{320, 240, 30, 1};
    made.description.label = "screen";
    return made;
}

std::optional<Codec> any_codec() {
    for (Codec codec : {Codec::H264, Codec::H265, Codec::AV1}) {
        if (sender(codec, 1)) return codec;
    }
    return std::nullopt;
}

TEST_F(RecorderTest, PicturesGoInAsTheyCameEachSendersIntoAPartOfItsOwn) {
    const std::optional<Codec> codec = any_codec();
    if (!codec) GTEST_SKIP() << "no video encoder opens here";
    std::unique_ptr<Recorder> recorder = start(RecordingKind::Video);
    if (!recorder) GTEST_SKIP() << "no Opus encoder in this build";

    // Ann's pictures, shown 80 ms after capture by her clock, a second ahead
    // of this one; the sound heard throughout.
    std::optional<Sender> ann = sender(*codec, 1);
    std::optional<Sender> bob = sender(*codec, 1);
    ASSERT_TRUE(ann && bob);
    const Duration ahead = -1s;
    for (size_t block = 0; block < 200; ++block) {
        recorder->heard(sine(480, 2, 300, block * 480), {48'000, 2},
                        kStart + Duration(int64_t(block) * 10'000));
    }
    std::vector<EncodedVideo> first = pictures(*ann->encoder, 0, 30);
    for (EncodedVideo& frame : first) {
        FrameInfo info = frame.info;
        info.capture_time = frame.info.capture_time + ahead;
        recorder->picture(kAnn, ann->description, info, Buffer::copy_of(frame.payload.bytes()),
                          frame.info.capture_time + 80ms);
    }
    // Then Bob's, from a second on: the next part.
    std::vector<EncodedVideo> second = pictures(*bob->encoder, 30, 15);
    for (EncodedVideo& frame : second) {
        recorder->picture(kBob, bob->description, frame.info,
                          Buffer::copy_of(frame.payload.bytes()), frame.info.capture_time);
    }
    ASSERT_TRUE(recorder->stop());
    const RecorderStats stats = recorder->stats();
    EXPECT_EQ(stats.parts, 2u);
    EXPECT_EQ(stats.pictures, first.size() + second.size());
    EXPECT_EQ(stats.dropped, 0u);
    EXPECT_EQ(stats.path, recording_part_path(base_ + ".mkv", 2));

    const std::vector<Track> one = read_back(base_ + ".mkv");
    ASSERT_EQ(one.size(), 2u);
    EXPECT_EQ(one[0].packets.size(), first.size());
    EXPECT_EQ(one[1].codec, AV_CODEC_ID_OPUS);
    // Its sound up to where Bob's pictures begin, a second in.
    ASSERT_FALSE(one[1].pts.empty());
    EXPECT_NEAR(double(one[1].pts.back()), 1e6 - 80e3, 60e3);
    const std::vector<Track> two = read_back(recording_part_path(base_ + ".mkv", 2));
    ASSERT_EQ(two.size(), 2u);
    EXPECT_EQ(two[0].packets.size(), second.size());
    EXPECT_FALSE(two[1].packets.empty()) << "the sound goes on into it";
}

TEST_F(RecorderTest, AnotherLayerOfAShareGoesOnInThePartFromItsKeyframe) {
    const std::optional<Codec> codec = any_codec();
    if (!codec) GTEST_SKIP() << "no video encoder opens here";
    std::unique_ptr<Recorder> recorder = start(RecordingKind::Video);
    if (!recorder) GTEST_SKIP() << "no Opus encoder in this build";
    // Two layers of Ann's share 1, each its own encoder.
    std::optional<Sender> first = sender(*codec, 1);
    std::optional<Sender> second = sender(*codec, 257);
    ASSERT_TRUE(first && second);
    first->description.simulcast = 1;
    second->description.simulcast = 1;

    const std::vector<EncodedVideo> before = pictures(*first->encoder, 0, 20);
    for (const EncodedVideo& frame : before) {
        recorder->picture(kAnn, first->description, frame.info,
                          Buffer::copy_of(frame.payload.bytes()), frame.info.capture_time);
    }
    // The other layer's frames, numbered on from where the first's ended as
    // they might be: the first of them no keyframe, which would seem to
    // follow on from what was written of the other layer.
    const FrameNumber apart = before.back().info.number;
    const auto renumbered = [&](FrameInfo info) {
        info.number += apart;
        FrameReferences references;
        for (const FrameNumber reference : info.references) references.push_back(reference + apart);
        info.references = references;
        return info;
    };
    const std::vector<EncodedVideo> unkeyed = pictures(*second->encoder, 20, 10);
    for (size_t i = 1; i < unkeyed.size(); ++i) {  // its keyframe lost on the way
        recorder->picture(kAnn, second->description, renumbered(unkeyed[i].info),
                          Buffer::copy_of(unkeyed[i].payload.bytes()),
                          unkeyed[i].info.capture_time);
    }
    const std::vector<EncodedVideo> after = pictures(*second->encoder, 30, 10);  // from a keyframe
    for (const EncodedVideo& frame : after) {
        recorder->picture(kAnn, second->description, renumbered(frame.info),
                          Buffer::copy_of(frame.payload.bytes()), frame.info.capture_time);
    }

    ASSERT_TRUE(recorder->stop());
    const RecorderStats stats = recorder->stats();
    EXPECT_EQ(stats.parts, 1u) << "one share, whichever of its layers";
    EXPECT_EQ(stats.pictures, before.size() + after.size());
    EXPECT_EQ(stats.dropped, unkeyed.size() - 1) << "the other layer's before its keyframe";
    EXPECT_GE(keyframes_asked_.load(), 1);

    const std::vector<Track> tracks = read_back(base_ + ".mkv");
    ASSERT_FALSE(tracks.empty());
    EXPECT_EQ(tracks[0].packets.size(), stats.pictures);
    EXPECT_EQ(tracks[0].keyframes, 2);
    EXPECT_FALSE(std::filesystem::exists(recording_part_path(base_ + ".mkv", 2)));
}

TEST_F(RecorderTest, WhatComesAfterALossWaitsForAKeyframe) {
    const std::optional<Codec> codec = any_codec();
    if (!codec) GTEST_SKIP() << "no video encoder opens here";
    std::unique_ptr<Recorder> recorder = start(RecordingKind::Video);
    if (!recorder) GTEST_SKIP() << "no Opus encoder in this build";
    std::optional<Sender> ann = sender(*codec, 1);
    ASSERT_TRUE(ann);

    std::vector<EncodedVideo> frames = pictures(*ann->encoder, 0, 20);
    std::vector<EncodedVideo> after = pictures(*ann->encoder, 20, 10);  // from a keyframe
    ASSERT_GE(frames.size(), 20u);
    // The first is no keyframe: nothing begins until one comes.
    recorder->picture(kAnn, ann->description, frames[1].info,
                      Buffer::copy_of(frames[1].payload.bytes()), frames[1].info.capture_time);
    for (size_t i = 0; i < frames.size(); ++i) {
        if (i == 1 || i == 10) continue;  // 10 lost on the way
        recorder->picture(kAnn, ann->description, frames[i].info,
                          Buffer::copy_of(frames[i].payload.bytes()), frames[i].info.capture_time);
    }
    for (EncodedVideo& frame : after) {
        recorder->picture(kAnn, ann->description, frame.info,
                          Buffer::copy_of(frame.payload.bytes()), frame.info.capture_time);
    }
    ASSERT_TRUE(recorder->stop());
    const RecorderStats stats = recorder->stats();
    EXPECT_EQ(stats.parts, 1u);
    EXPECT_GE(stats.dropped, 2u) << "the first, and what followed the loss";
    EXPECT_GE(keyframes_asked_.load(), 1);

    // What is in the file decodes, every picture of it.
    const std::vector<Track> tracks = read_back(base_ + ".mkv");
    ASSERT_FALSE(tracks.empty());
    EXPECT_EQ(tracks[0].packets.size(), stats.pictures);
    EXPECT_EQ(tracks[0].keyframes, 2);
    EXPECT_EQ(stats.pictures + stats.dropped, frames.size() - 1 + after.size());
}

}  // namespace

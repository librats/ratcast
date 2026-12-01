// Recordings written as they come and read back by FFmpeg: the tracks there,
// every frame, the pictures decodable across a change of size, the sound's
// length; and what the writer refuses.

#include "ratcast/engine/media_writer.h"

#include <gtest/gtest.h>

#include <cmath>
#include <filesystem>
#include <numbers>
#include <string>
#include <vector>

#include "ffmpeg/av.h"
#include "ratcast/engine/audio_codec.h"
#include "ratcast/engine/pattern_source.h"
#include "ratcast/engine/video_codec.h"

extern "C" {
#include <libavformat/avformat.h>
}

using namespace ratcast;
using namespace std::chrono_literals;

namespace {

struct InputDeleter {
    void operator()(AVFormatContext* context) const noexcept { avformat_close_input(&context); }
};

/// What FFmpeg reads back from a file.
struct ReadBack {
    struct Track {
        AVCodecID codec = AV_CODEC_ID_NONE;
        int extradata = 0;
        int packets = 0;
        int keyframes = 0;
        int decoded = 0;  ///< pictures out of the packets
        int64_t end_us = 0;
    };
    std::vector<Track> tracks;
};

ReadBack read_back(const std::filesystem::path& path) {
    ReadBack back;
    AVFormatContext* raw = nullptr;
    if (avformat_open_input(&raw, path.string().c_str(), nullptr, nullptr) < 0) {
        ADD_FAILURE() << "FFmpeg cannot open " << path;
        return back;
    }
    std::unique_ptr<AVFormatContext, InputDeleter> format(raw);
    EXPECT_GE(avformat_find_stream_info(format.get(), nullptr), 0);

    std::vector<av::CodecContextPtr> decoders;
    for (unsigned i = 0; i < format->nb_streams; ++i) {
        const AVCodecParameters& par = *format->streams[i]->codecpar;
        back.tracks.push_back({par.codec_id, par.extradata_size});
        decoders.emplace_back();
        if (par.codec_type != AVMEDIA_TYPE_VIDEO) continue;
        const AVCodec* codec = av::find_decoder(par.codec_id);
        if (!codec) continue;
        av::CodecContextPtr context(avcodec_alloc_context3(codec));
        avcodec_parameters_to_context(context.get(), &par);
        if (avcodec_open2(context.get(), codec, nullptr) == 0) decoders.back() = std::move(context);
    }

    av::PacketPtr packet(av_packet_alloc());
    av::FramePtr frame(av_frame_alloc());
    auto drain = [&](AVCodecContext& decoder, ReadBack::Track& track) {
        while (avcodec_receive_frame(&decoder, frame.get()) == 0) {
            ++track.decoded;
            av_frame_unref(frame.get());
        }
    };
    while (av_read_frame(format.get(), packet.get()) >= 0) {
        ReadBack::Track& track = back.tracks[size_t(packet->stream_index)];
        const AVStream& stream = *format->streams[packet->stream_index];
        ++track.packets;
        if (packet->flags & AV_PKT_FLAG_KEY) ++track.keyframes;
        track.end_us = std::max(track.end_us, av_rescale_q(packet->pts + packet->duration,
                                                           stream.time_base, av::kMicroseconds));
        if (AVCodecContext* decoder = decoders[size_t(packet->stream_index)].get()) {
            EXPECT_EQ(avcodec_send_packet(decoder, packet.get()), 0);
            drain(*decoder, track);
        }
        av_packet_unref(packet.get());
    }
    for (size_t i = 0; i < decoders.size(); ++i) {
        if (!decoders[i]) continue;
        avcodec_send_packet(decoders[i].get(), nullptr);
        drain(*decoders[i], back.tracks[i]);
    }
    return back;
}

/// One second of a tone as Opus frames, 20 ms each, from `start`.
std::vector<EncodedAudio> tone(Timestamp start) {
    std::vector<EncodedAudio> frames;
    Result<std::unique_ptr<AudioEncoder>> encoder = open_audio_encoder(
        {.format = {48'000, 2}, .content = AudioContent::Music, .bitrate = 128'000});
    if (!encoder) return frames;
    MutableAudioFrame block = MutableAudioFrame::allocate({48'000, 2}, 48'000);
    std::span<float> samples = block.samples();
    for (size_t i = 0; i < 48'000; ++i) {
        samples[2 * i] = samples[2 * i + 1] =
            0.3f * float(std::sin(2 * std::numbers::pi * 440 * double(i) / 48'000));
    }
    const AudioFrame sound = std::move(block).freeze(start);
    EXPECT_TRUE((*encoder)->encode(
        sound, [&](EncodedAudio&& frame) { frames.push_back(std::move(frame)); }));
    return frames;
}

class MediaWriterTest : public ::testing::Test {
protected:
    void SetUp() override {
        path_ = std::filesystem::temp_directory_path() /
                ("ratcast-recording-" +
                 std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + "-" +
                 ::testing::UnitTest::GetInstance()->current_test_info()->name());
    }
    void TearDown() override {
        std::error_code ignored;
        std::filesystem::remove(path_, ignored);
    }

    std::filesystem::path path_;
};

TEST_F(MediaWriterTest, SoundAloneIntoOgg) {
    const Timestamp start{5s};
    const std::vector<EncodedAudio> frames = tone(start);
    if (frames.empty()) GTEST_SKIP() << "no Opus in this build";

    Result<std::unique_ptr<MediaWriter>> writer = open_media_writer(
        {.path = path_.string(), .container = MediaContainer::Ogg, .audio = MediaWriterAudio{}});
    ASSERT_TRUE(writer) << to_string(writer.error());
    for (const EncodedAudio& frame : frames) {
        ASSERT_TRUE((*writer)->write_audio(frame.payload.bytes(), frame.info.capture_time, 20ms));
    }
    ASSERT_TRUE((*writer)->finish());
    EXPECT_GT((*writer)->bytes(), 0u);
    EXPECT_EQ((*writer)->bytes(), std::filesystem::file_size(path_));

    const ReadBack back = read_back(path_);
    ASSERT_EQ(back.tracks.size(), 1u);
    EXPECT_EQ(back.tracks[0].codec, AV_CODEC_ID_OPUS);
    EXPECT_EQ(back.tracks[0].packets, int(frames.size()));
    EXPECT_NEAR(double(back.tracks[0].end_us), 1e6, 30e3);
}

TEST_F(MediaWriterTest, PicturesAndSoundIntoMatroska) {
    bool any = false;
    for (Codec codec : {Codec::AV1, Codec::H265, Codec::H264}) {
        SCOPED_TRACE(to_string(codec));
        // Two sizes, the second from a keyframe of its own encoder, as a
        // publisher sends them when the size changes.
        struct Size {
            uint32_t width, height;
        };
        std::vector<EncodedVideo> pictures;
        bool opened = true;
        uint64_t index = 0;
        for (const Size size : {Size{320, 240}, Size{480, 270}}) {
            Result<std::unique_ptr<VideoEncoder>> encoder =
                open_video_encoder({.codec = codec,
                                    .width = size.width,
                                    .height = size.height,
                                    .frame_rate_num = 30,
                                    .bitrate = 1'000'000});
            if (!encoder) {
                opened = false;
                break;
            }
            for (int i = 0; i < 15; ++i, ++index) {
                const Timestamp at{1s + Duration(int64_t(index) * 33'333)};
                const VideoFrame picture = draw_pattern({.format = PixelFormat::NV12,
                                                         .width = size.width,
                                                         .height = size.height,
                                                         .frame_rate_num = 30},
                                                        index, at);
                ASSERT_TRUE((*encoder)->encode(picture, i == 0, [&](EncodedVideo&& frame) {
                    pictures.push_back(std::move(frame));
                }));
            }
            ASSERT_TRUE((*encoder)->flush(
                [&](EncodedVideo&& frame) { pictures.push_back(std::move(frame)); }));
        }
        if (!opened) continue;
        any = true;
        ASSERT_FALSE(pictures.empty());
        ASSERT_TRUE(pictures.front().info.keyframe);
        const std::vector<EncodedAudio> sound = tone(Timestamp{1s});

        Result<std::unique_ptr<MediaWriter>> writer = open_media_writer(
            {.path = path_.string(),
             .video = MediaWriterVideo{codec, 320, 240},
             .audio = sound.empty() ? std::nullopt : std::optional(MediaWriterAudio{})});
        ASSERT_TRUE(writer) << to_string(writer.error());
        // Interleaved by time, as a recorder hands them on: the sound from
        // the first picture on.
        size_t a = 0;
        for (const EncodedVideo& picture : pictures) {
            ASSERT_TRUE((*writer)->write_video(picture.payload.bytes(), picture.info.capture_time,
                                               picture.info.keyframe));
            for (; a < sound.size() && sound[a].info.capture_time <= picture.info.capture_time;
                 ++a) {
                ASSERT_TRUE((*writer)->write_audio(sound[a].payload.bytes(),
                                                   sound[a].info.capture_time, 20ms));
            }
        }
        ASSERT_TRUE((*writer)->finish());

        const ReadBack back = read_back(path_);
        ASSERT_EQ(back.tracks.size(), sound.empty() ? 1u : 2u);
        EXPECT_EQ(back.tracks[0].codec, av::codec_id(codec));
        EXPECT_GT(back.tracks[0].extradata, 0);
        EXPECT_EQ(back.tracks[0].packets, int(pictures.size()));
        EXPECT_EQ(back.tracks[0].keyframes, 2);
        EXPECT_EQ(back.tracks[0].decoded, int(pictures.size()));
        if (!sound.empty()) {
            EXPECT_EQ(back.tracks[1].codec, AV_CODEC_ID_OPUS);
            EXPECT_GT(back.tracks[1].packets, 40);
        }
    }
    if (!any) GTEST_SKIP() << "no video encoder opens here";
}

TEST_F(MediaWriterTest, RefusesWhatItCannotWrite) {
    EXPECT_EQ(open_media_writer({.path = path_.string()}).error(), Errc::InvalidArgument);
    EXPECT_EQ(open_media_writer({.path = path_.string(),
                                 .container = MediaContainer::Ogg,
                                 .video = MediaWriterVideo{Codec::H264, 320, 240}})
                  .error(),
              Errc::InvalidArgument);
    EXPECT_EQ(open_media_writer(
                  {.path = path_.string(), .video = MediaWriterVideo{Codec::Opus, 320, 240}})
                  .error(),
              Errc::InvalidArgument);
    EXPECT_EQ(open_media_writer({.path = (path_ / "no" / "such" / "folder.mkv").string(),
                                 .audio = MediaWriterAudio{}})
                  .error(),
              Errc::Unavailable);

    Result<std::unique_ptr<MediaWriter>> writer =
        open_media_writer({.path = path_.string(),
                           .video = MediaWriterVideo{Codec::H264, 320, 240},
                           .audio = MediaWriterAudio{}});
    ASSERT_TRUE(writer) << to_string(writer.error());
    const uint8_t bytes[] = {0, 0, 0, 1, 0x41, 0x9a};
    // Sound before the first picture, and a first picture that is no keyframe.
    EXPECT_EQ((*writer)->write_audio(bytes, Timestamp{1s}, 20ms).error(), Errc::InvalidArgument);
    EXPECT_EQ((*writer)->write_video(bytes, Timestamp{1s}, false).error(), Errc::InvalidArgument);
    // A keyframe with no parameter sets in it.
    EXPECT_EQ((*writer)->write_video(bytes, Timestamp{1s}, true).error(), Errc::Malformed);
    EXPECT_TRUE((*writer)->finish());
}

}  // namespace

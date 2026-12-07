// Pictures in AHardwareBuffers made smaller where they are, through OpenGL ES:
// the screen's RGBA, as a share's smaller layers take it — each sample the
// mean of what it covers, the rows the right way up, the result a buffer
// again that MediaCodec's encoders draw and the CPU reads.

#include "video/gpu_scaler.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <vector>

#include "android/hardware_picture.h"
#include "ratcast/engine/video_codec.h"
#include "ratcast/engine/video_convert.h"

using namespace ratcast;
using namespace std::chrono_literals;

namespace {

/// The colour of block `block` of blocks().
std::array<uint8_t, 3> block_colour(uint32_t block) {
    return {uint8_t(block * 53), uint8_t(block * 97 + 40), uint8_t(255 - block * 31)};
}

/// An RGBA picture of `side` x `side` blocks, each one colour, none alike
/// in a row or a column: what is turned over or shifted shows.
VideoFrame blocks(uint32_t width, uint32_t height, uint32_t side) {
    MutableVideoFrame frame = MutableVideoFrame::allocate(PixelFormat::RGBA, width, height);
    for (uint32_t y = 0; y < height; ++y) {
        uint8_t* row = frame.plane(0).data + y * frame.plane(0).stride;
        for (uint32_t x = 0; x < width; ++x) {
            const std::array<uint8_t, 3> colour = block_colour((y / side) * 7 + x / side);
            std::copy(colour.begin(), colour.end(), row + x * 4);
            row[x * 4 + 3] = 255;
        }
    }
    return std::move(frame).freeze(Timestamp{2s}, ColorSpace{ColorMatrix::BT601, ColorRange::Full});
}

VideoFrame on_gpu(const VideoFrame& rgba) {
    Result<VideoFrame> uploaded = android::upload(rgba);
    EXPECT_TRUE(uploaded) << (uploaded ? "" : to_string(uploaded.error()));
    return uploaded ? std::move(*uploaded) : VideoFrame{};
}

/// Whether `scaled`, of blocks() made `factor` times smaller, has each
/// block's middle in its colour, whatever a filter does at the edges.
::testing::AssertionResult same_blocks(const VideoFrame& scaled, uint32_t side, uint32_t factor) {
    Result<VideoFrame> read = download_frame(scaled);
    if (!read || read->format() != PixelFormat::RGBA)
        return ::testing::AssertionFailure() << "not read as RGBA";
    const uint32_t step = side / factor;
    for (uint32_t y = step / 2; y < read->height(); y += step) {
        for (uint32_t x = step / 2; x < read->width(); x += step) {
            const uint8_t* got = read->plane(0).data + y * read->plane(0).stride + x * 4;
            const std::array<uint8_t, 3> want = block_colour((y / step) * 7 + x / step);
            for (int c = 0; c < 3; ++c) {
                if (std::abs(int(got[c]) - int(want[c])) > 3) {
                    return ::testing::AssertionFailure()
                           << "at " << x << "," << y << ", component " << c << ": " << int(got[c])
                           << " against " << int(want[c]);
                }
            }
        }
    }
    return ::testing::AssertionSuccess();
}

}  // namespace

TEST(GpuScalerTest, AnRgbaPictureIsMadeSmallerWhereItIs) {
    const VideoFrame picture = on_gpu(blocks(320, 240, 16));
    ASSERT_FALSE(picture.empty());
    FrameScaler scaler;
    Result<VideoFrame> scaled = scaler.scale(picture, 160, 120);
    if (!scaled && scaled.error() == Errc::Unavailable) GTEST_SKIP() << "no FFmpeg here";
    ASSERT_TRUE(scaled) << to_string(scaled.error());
    EXPECT_NE(android::hardware_buffer_of(*scaled), nullptr) << "never read into memory";
    EXPECT_EQ(scaled->format(), PixelFormat::RGBA);
    EXPECT_EQ(scaled->width(), 160u);
    EXPECT_EQ(scaled->height(), 120u);
    EXPECT_EQ(scaled->capture_time(), Timestamp{2s});
    EXPECT_EQ(scaled->color_space(), picture.color_space());
    EXPECT_TRUE(same_blocks(*scaled, 16, 2));
}

TEST(GpuScalerTest, EachSampleIsTheMeanOfWhatItCovers) {
    // Stripes two pixels wide made three times smaller: each sample covers
    // two of one and one of the other, never one alone as a single read
    // between two pixels would give.
    MutableVideoFrame stripes = MutableVideoFrame::allocate(PixelFormat::RGBA, 480, 360);
    for (uint32_t y = 0; y < 360; ++y) {
        uint8_t* row = stripes.plane(0).data + y * stripes.plane(0).stride;
        for (uint32_t x = 0; x < 480; ++x) {
            const uint8_t value = (x / 2) % 2 == 0 ? 255 : 0;
            std::fill_n(row + x * 4, 3, value);
            row[x * 4 + 3] = 255;
        }
    }
    const VideoFrame picture = on_gpu(std::move(stripes).freeze(Timestamp{}));
    GpuScaler scaler;
    Result<VideoFrame> scaled = scaler.scale(picture, 160, 120);
    ASSERT_TRUE(scaled) << to_string(scaled.error());
    Result<VideoFrame> read = download_frame(*scaled);
    ASSERT_TRUE(read);
    for (uint32_t y = 0; y < 120; ++y) {
        for (uint32_t x = 0; x < 160; ++x) {
            const int value = read->plane(0).data[y * read->plane(0).stride + x * 4];
            ASSERT_GE(value, 60) << "at " << x << "," << y;
            ASSERT_LE(value, 200) << "at " << x << "," << y;
        }
    }
}

TEST(GpuScalerTest, NoPictureWhileEveryOneIsHeld) {
    const VideoFrame picture = on_gpu(blocks(320, 240, 16));
    GpuScaler scaler;
    std::vector<VideoFrame> held;
    for (int i = 0;; ++i) {
        Result<VideoFrame> scaled = scaler.scale(picture, 160, 120);
        ASSERT_TRUE(scaled) << to_string(scaled.error());
        if (scaled->empty()) break;
        held.push_back(std::move(*scaled));
        ASSERT_LT(i, 64) << "a pool that never runs dry";
    }
    EXPECT_GE(held.size(), 3u);
    held.pop_back();  // its buffer goes back to the pool
    Result<VideoFrame> again = scaler.scale(picture, 160, 120);
    ASSERT_TRUE(again);
    EXPECT_FALSE(again->empty());

    // Another size: a new pool, whatever the old one's pictures do.
    Result<VideoFrame> smaller = scaler.scale(picture, 80, 60);
    ASSERT_TRUE(smaller);
    EXPECT_FALSE(smaller->empty());
    EXPECT_TRUE(same_blocks(*smaller, 16, 4));
    held.clear();
}

TEST(GpuScalerTest, LeavesWhatItCannotDoToTheCpu) {
    GpuScaler scaler;
    const VideoFrame in_memory = blocks(64, 64, 16);
    EXPECT_EQ(scaler.scale(in_memory, 32, 32).error(), Errc::Unsupported) << "not in GPU memory";
    EXPECT_EQ(scaler.scale(on_gpu(in_memory), 31, 32).error(), Errc::InvalidArgument) << "odd";
}

TEST(GpuScalerTest, AnEncoderDrawsAPictureMadeSmaller) {
    const VideoFrame picture = on_gpu(blocks(640, 480, 32));
    FrameScaler scaler;
    size_t encoders = 0;
    for (const Codec codec : {Codec::H264, Codec::H265}) {
        VideoEncoderConfig config;
        config.codec = codec;
        config.width = 320;
        config.height = 240;
        config.bitrate = 2'000'000;
        config.color_space = picture.color_space();
        config.device = android::hardware_buffer_device();
        Result<std::unique_ptr<VideoEncoder>> encoder = open_video_encoder(config);
        Result<std::unique_ptr<VideoDecoder>> decoder = open_video_decoder({codec, {}});
        if (!encoder || !decoder) continue;
        ++encoders;
        EXPECT_EQ((*encoder)->info().gpu_input, (*encoder)->info().name.ends_with("_mediacodec"));
        size_t decoded = 0;
        for (int i = 0; i < 10; ++i) {
            Result<VideoFrame> scaled = scaler.scale(picture, 320, 240);
            ASSERT_TRUE(scaled && !scaled->empty());
            std::vector<EncodedVideo> frames;
            ASSERT_TRUE((*encoder)->encode(
                *scaled, i == 0, [&](EncodedVideo&& v) { frames.push_back(std::move(v)); }));
            for (const EncodedVideo& frame : frames) {
                const EncodedFrame encoded{frame.info, Buffer::copy_of(frame.payload.bytes())};
                ASSERT_TRUE((*decoder)->decode(encoded, [&](VideoFrame&& p) {
                    EXPECT_EQ(p.width(), 320u);
                    EXPECT_EQ(p.height(), 240u);
                    ++decoded;
                }));
            }
        }
        EXPECT_GE(decoded, 5u) << to_string(codec) << " via " << (*encoder)->info().name;
    }
    if (encoders == 0) GTEST_SKIP() << "no H.264 or HEVC encoder here";
}

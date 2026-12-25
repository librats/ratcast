// Decoding on the GPU through FFmpeg (VAAPI on Linux, D3D11VA on Windows):
// for every codec the GPU here decodes, a stream as an encoder of this machine
// codes it comes out of the GPU's decoder as it does out of the CPU's, at
// once, in memory or — asked for — in the device's memory, where an encoder of
// the device takes it. It finds its way again after a loss, follows the stream
// to another size, and gives way to the CPU's where the GPU does not decode a
// stream. Skipped for a codec the GPU does not decode.

#include <gtest/gtest.h>

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <ostream>
#include <string>
#include <utility>
#include <vector>

#include "ratcast/engine/pattern_source.h"
#include "ratcast/engine/video_codec.h"

#ifdef _WIN32
#include "windows/d3d11.h"
#include "windows/shared_pictures.h"
#endif

using namespace ratcast;
using namespace std::chrono_literals;

namespace {

#ifdef _WIN32
constexpr const char* kGpuDecoder = "(d3d11va)";
constexpr GpuApi kGpuApi = GpuApi::D3D11;
#else
constexpr const char* kGpuDecoder = "(vaapi)";
constexpr GpuApi kGpuApi = GpuApi::Vaapi;
#endif

/// Whether decoders here keep pictures in GPU memory when asked: on Windows
/// where the GPU shares NV12 textures between devices.
bool keeps_pictures_on_gpu() {
#ifdef _WIN32
    const Result<std::shared_ptr<d3d11::Device>> device = d3d11::Device::create();
    return device && d3d11::SharedPictures(*device).available();
#else
    return true;
#endif
}

/// One plane's sample at (x, y) of a 4:2:0 picture, NV12 or I420: plane 0 is
/// luma, 1 and 2 the chroma planes (U, V) at half the size.
uint8_t sample(const VideoFrame& picture, size_t plane, uint32_t x, uint32_t y) {
    if (plane == 0) return picture.plane(0).data[y * picture.plane(0).stride + x];
    if (picture.format() == PixelFormat::NV12)
        return picture.plane(1).data[y * picture.plane(1).stride + 2 * x + (plane - 1)];
    return picture.plane(plane).data[y * picture.plane(plane).stride + x];
}

/// Whether `a` and `b`, both in memory, are the same picture: decoders of
/// these codecs agree to the bit.
::testing::AssertionResult same_picture(const VideoFrame& a, const VideoFrame& b) {
    if (a.gpu() || b.gpu() || a.width() != b.width() || a.height() != b.height())
        return ::testing::AssertionFailure() << "not two pictures in memory of one size";
    for (size_t plane = 0; plane < 3; ++plane) {
        const uint32_t width = plane == 0 ? a.width() : a.width() / 2;
        const uint32_t height = plane == 0 ? a.height() : a.height() / 2;
        for (uint32_t y = 0; y < height; ++y) {
            for (uint32_t x = 0; x < width; ++x) {
                const int diff =
                    std::abs(int(sample(a, plane, x, y)) - int(sample(b, plane, x, y)));
                if (diff > 0) {
                    return ::testing::AssertionFailure() << "plane " << plane << " differs by "
                                                         << diff << " at " << x << "," << y;
                }
            }
        }
    }
    return ::testing::AssertionSuccess();
}

/// A codec, named in test output and ctest by itself.
struct CodecCase {
    Codec codec;
};

void PrintTo(const CodecCase& c, std::ostream* out) { *out << to_string(c.codec); }

std::string case_name(const ::testing::TestParamInfo<CodecCase>& info) {
    std::string name;
    for (const char* c = to_string(info.param.codec); *c; ++c) {
        if (std::isalnum(static_cast<unsigned char>(*c))) name += *c;
    }
    return name;  // "H265"
}

class GpuDecodingTest : public ::testing::TestWithParam<CodecCase> {
protected:
    void SetUp() override {
        if (!decodes_in_hardware(GetParam().codec))
            GTEST_SKIP() << "the GPU here does not decode " << to_string(GetParam().codec);
        open_encoder(320, 240);
        if (IsSkipped()) return;
        decoder_ = open_decoder(false, true);
        ASSERT_TRUE(decoder_);
    }

    void open_encoder(uint32_t width, uint32_t height, ColorSpace color_space = {}) {
        VideoEncoderConfig config;
        config.codec = GetParam().codec;
        config.width = width;
        config.height = height;
        config.frame_rate_num = 60;
        config.bitrate = 2'000'000;
        config.color_space = color_space;
        Result<std::unique_ptr<VideoEncoder>> encoder = open_video_encoder(config);
        if (!encoder) GTEST_SKIP() << "no encoder of " << to_string(GetParam().codec) << " here";
        encoder_ = std::move(*encoder);
        width_ = width;
        height_ = height;
        color_space_ = color_space;
    }

    std::unique_ptr<VideoDecoder> open_decoder(bool gpu, bool hardware) {
        VideoDecoderConfig config;
        config.codec = GetParam().codec;
        config.gpu = gpu;
        config.hardware = hardware;
        Result<std::unique_ptr<VideoDecoder>> decoder = open_video_decoder(config);
        EXPECT_TRUE(decoder) << to_string(decoder.error());
        return decoder ? std::move(*decoder) : nullptr;
    }

    static Timestamp time_of(uint64_t index) {
        return Timestamp{1s + std::chrono::microseconds(index * 16'667)};
    }

    /// Picture `index` of the pattern, coded: the frame a receiver gets.
    EncodedFrame encode(uint64_t index, bool keyframe = false) {
        VideoFrame picture = draw_pattern({encoder_->info().input_format, width_, height_, 60, 1},
                                          index, time_of(index));
        picture.set_color_space(color_space_);
        std::vector<EncodedVideo> out;
        EXPECT_TRUE(encoder_->encode(picture, keyframe,
                                     [&](EncodedVideo&& v) { out.push_back(std::move(v)); }));
        if (out.size() != 1) {
            ADD_FAILURE() << out.size() << " frames for one picture";
            return {};
        }
        return {out[0].info, Buffer::copy_of(out[0].payload.bytes())};
    }

    /// What `decoder` makes of `frame`: the one picture it should hand out.
    static std::vector<VideoFrame> decode(VideoDecoder& decoder, const EncodedFrame& frame) {
        std::vector<VideoFrame> out;
        const Result<void> decoded =
            decoder.decode(frame, [&](VideoFrame&& p) { out.push_back(std::move(p)); });
        EXPECT_TRUE(decoded) << to_string(decoded.error());
        return out;
    }

    std::unique_ptr<VideoEncoder> encoder_;
    std::unique_ptr<VideoDecoder> decoder_;
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    ColorSpace color_space_;
};

TEST_P(GpuDecodingTest, DecodesOnTheGpu) {
    EXPECT_TRUE(decoder_->info().name.ends_with(kGpuDecoder)) << decoder_->info().name;
    const std::vector<Codec> codecs = live_video_decoders();
    EXPECT_NE(std::ranges::find(codecs, GetParam().codec), codecs.end());
}

TEST_P(GpuDecodingTest, PicturesComeOutAsTheCpusDecoderMakesThem) {
    std::unique_ptr<VideoDecoder> cpu = open_decoder(false, false);
    ASSERT_TRUE(cpu);
    EXPECT_FALSE(cpu->info().name.ends_with(kGpuDecoder)) << cpu->info().name;
    for (uint64_t i = 0; i < 30; ++i) {
        const EncodedFrame frame = encode(i);
        const std::vector<VideoFrame> gpu = decode(*decoder_, frame);
        const std::vector<VideoFrame> soft = decode(*cpu, frame);
        ASSERT_EQ(gpu.size(), 1u) << "picture " << i << " not out at once";
        ASSERT_EQ(soft.size(), 1u);
        EXPECT_EQ(gpu[0].capture_time(), time_of(i));
        EXPECT_EQ(read_timestamp(gpu[0]), time_of(i));
        EXPECT_TRUE(same_picture(gpu[0], soft[0])) << "picture " << i;
    }
}

TEST_P(GpuDecodingTest, KeepsPicturesOnTheGpuWhenAsked) {
    if (!keeps_pictures_on_gpu()) GTEST_SKIP() << "the GPU shares no pictures here";
    decoder_ = open_decoder(true, true);
    ASSERT_TRUE(decoder_);
    std::unique_ptr<VideoDecoder> cpu = open_decoder(false, false);
    ASSERT_TRUE(cpu);

    // A view holds a few at once, which the decoder must not need back.
    std::vector<VideoFrame> held;
    for (uint64_t i = 0; i < 40; ++i) {
        const EncodedFrame frame = encode(i);
        std::vector<VideoFrame> gpu = decode(*decoder_, frame);
        const std::vector<VideoFrame> soft = decode(*cpu, frame);
        ASSERT_EQ(gpu.size(), 1u) << "picture " << i;
        ASSERT_TRUE(gpu[0].gpu()) << "picture " << i << " in memory";
        EXPECT_EQ(gpu[0].gpu()->device()->api(), kGpuApi);
        EXPECT_EQ(gpu[0].width(), width_);
        EXPECT_EQ(gpu[0].height(), height_);
        Result<VideoFrame> read = download_frame(gpu[0]);
        ASSERT_TRUE(read);
        EXPECT_TRUE(same_picture(*read, soft[0])) << "picture " << i;
        held.push_back(std::move(gpu[0]));
        if (held.size() > 3) held.erase(held.begin());
    }
}

TEST_P(GpuDecodingTest, AnEncoderOfTheDeviceTakesItsPicturesAsTheyAre) {
    if (!keeps_pictures_on_gpu()) GTEST_SKIP() << "the GPU shares no pictures here";
    decoder_ = open_decoder(true, true);
    ASSERT_TRUE(decoder_);
    const std::vector<VideoFrame> first = decode(*decoder_, encode(0));
    ASSERT_EQ(first.size(), 1u);
    ASSERT_TRUE(first[0].gpu());

    VideoEncoderConfig config;
    config.codec = Codec::H264;
    config.width = width_;
    config.height = height_;
    config.bitrate = 2'000'000;
    config.device = first[0].gpu()->device();
    Result<std::unique_ptr<VideoEncoder>> encoder = open_video_encoder(config);
    if (!encoder || !(*encoder)->info().gpu_input)
        GTEST_SKIP() << "the device has no encoder of H.264";
    Result<std::unique_ptr<VideoDecoder>> back = open_video_decoder(
        {.codec = Codec::H264, .codec_config = {}, .gpu = false, .hardware = false});
    ASSERT_TRUE(back);

    for (uint64_t i = 1; i < 10; ++i) {
        std::vector<VideoFrame> decoded = decode(*decoder_, encode(i));
        ASSERT_EQ(decoded.size(), 1u);
        ASSERT_TRUE(decoded[0].gpu());
        std::vector<EncodedVideo> again;
        ASSERT_TRUE((*encoder)->encode(decoded[0], false,
                                       [&](EncodedVideo&& v) { again.push_back(std::move(v)); }));
        ASSERT_EQ(again.size(), 1u);
        decoded.clear();  // its memory goes back while the encoder may hold it
        const std::vector<VideoFrame> out =
            decode(**back, {again[0].info, Buffer::copy_of(again[0].payload.bytes())});
        ASSERT_EQ(out.size(), 1u);
        EXPECT_EQ(read_timestamp(out[0]), time_of(i));
    }
}

TEST_P(GpuDecodingTest, DecodersShareADevice) {
    if (!keeps_pictures_on_gpu()) GTEST_SKIP() << "the GPU shares no pictures here";
    decoder_ = open_decoder(true, true);
    std::unique_ptr<VideoDecoder> other = open_decoder(true, true);
    ASSERT_TRUE(decoder_ && other);
    const EncodedFrame frame = encode(0);
    const std::vector<VideoFrame> one = decode(*decoder_, frame);
    const std::vector<VideoFrame> two = decode(*other, frame);
    ASSERT_TRUE(one.size() == 1 && two.size() == 1 && one[0].gpu() && two[0].gpu());
    EXPECT_EQ(one[0].gpu()->device(), two[0].gpu()->device());
}

TEST_P(GpuDecodingTest, FindsItsWayAgainAtTheKeyframeAfterALoss) {
    for (uint64_t i = 0; i < 5; ++i) ASSERT_EQ(decode(*decoder_, encode(i)).size(), 1u);
    (void)encode(5);  // lost
    for (uint64_t i = 6; i < 9; ++i) {
        // Whatever it makes of frames whose reference is gone, it goes on.
        std::vector<VideoFrame> out;
        (void)decoder_->decode(encode(i), [&](VideoFrame&& p) { out.push_back(std::move(p)); });
    }
    const std::vector<VideoFrame> out = decode(*decoder_, encode(9, true));
    ASSERT_EQ(out.size(), 1u);
    EXPECT_EQ(read_timestamp(out[0]), time_of(9));
    const std::vector<VideoFrame> next = decode(*decoder_, encode(10));
    ASSERT_EQ(next.size(), 1u);
    EXPECT_EQ(read_timestamp(next[0]), time_of(10));
}

TEST_P(GpuDecodingTest, FollowsTheStreamToAnotherSize) {
    std::unique_ptr<VideoDecoder> cpu = open_decoder(false, false);
    ASSERT_TRUE(cpu);
    uint64_t i = 0;
    // As a share's layers are switched between: larger and smaller, one whose
    // lines the codec codes in more (1080 in 1088: cropped).
    for (const auto& [width, height] :
         {std::pair{320u, 240u}, {1920u, 1080u}, {1280u, 720u}, {320u, 240u}}) {
        open_encoder(width, height);
        if (IsSkipped()) return;
        for (const uint64_t end = i + 3; i < end; ++i) {
            const EncodedFrame frame = encode(i);
            const std::vector<VideoFrame> out = decode(*decoder_, frame);
            const std::vector<VideoFrame> soft = decode(*cpu, frame);
            ASSERT_EQ(out.size(), 1u);
            ASSERT_EQ(soft.size(), 1u);
            EXPECT_EQ(out[0].width(), width);
            EXPECT_EQ(out[0].height(), height);
            EXPECT_TRUE(same_picture(out[0], soft[0])) << width << "x" << height << ", " << i;
        }
        EXPECT_TRUE(decoder_->info().name.ends_with(kGpuDecoder))
            << "left to the CPU at " << width << "x" << height;
    }
}

TEST_P(GpuDecodingTest, ReadsTheColorSpace) {
    const ColorSpace color_space{ColorMatrix::BT601, ColorRange::Full};
    open_encoder(width_, height_, color_space);
    std::unique_ptr<VideoDecoder> gpu = open_decoder(true, true);
    ASSERT_TRUE(gpu);
    const EncodedFrame frame = encode(0);
    const std::vector<VideoFrame> read = decode(*decoder_, frame);
    const std::vector<VideoFrame> kept = decode(*gpu, frame);
    ASSERT_EQ(read.size(), 1u);
    ASSERT_EQ(kept.size(), 1u);
    EXPECT_EQ(read[0].color_space(), color_space);
    EXPECT_EQ(kept[0].color_space(), color_space);
}

// Pictures too small for a GPU's decoder (NVIDIA's takes AV1 from 128 x 128,
// HEVC from 144 x 144): decoded all the same, by the CPU where the GPU will not.
TEST_P(GpuDecodingTest, WhatTheGpuDoesNotDecodeTheCpuDoes) {
    open_encoder(64, 64);
    if (IsSkipped()) return;
    for (const bool gpu : {false, true}) {
        std::unique_ptr<VideoDecoder> decoder = open_decoder(gpu, true);
        ASSERT_TRUE(decoder);
        for (uint64_t i = 0; i < 5; ++i) {
            const EncodedFrame frame = encode(i, i == 0);
            const std::vector<VideoFrame> out = decode(*decoder, frame);
            ASSERT_EQ(out.size(), 1u) << "picture " << i;
            EXPECT_EQ(out[0].width(), 64u);
            EXPECT_EQ(out[0].capture_time(), frame.info.capture_time);
        }
    }
}

// A keyframe that is no such thing is the frame's fault, not the GPU's.
TEST_P(GpuDecodingTest, ABrokenKeyframeLeavesTheGpuDecoding) {
    ASSERT_EQ(decode(*decoder_, encode(0)).size(), 1u);
    EncodedFrame broken = encode(1, true);
    const std::vector<uint8_t> noise(200, 0xA5);
    broken.payload = Buffer::copy_of(noise);
    (void)decoder_->decode(broken, [](VideoFrame&&) {});
    const std::vector<VideoFrame> out = decode(*decoder_, encode(2, true));
    ASSERT_EQ(out.size(), 1u);
    EXPECT_EQ(read_timestamp(out[0]), time_of(2));
    EXPECT_TRUE(decoder_->info().name.ends_with(kGpuDecoder)) << decoder_->info().name;
}

INSTANTIATE_TEST_SUITE_P(Codecs, GpuDecodingTest,
                         ::testing::Values(CodecCase{Codec::AV1}, CodecCase{Codec::H265},
                                           CodecCase{Codec::H264}),
                         case_name);

}  // namespace

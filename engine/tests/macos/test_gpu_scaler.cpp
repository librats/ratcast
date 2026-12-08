// Pictures on IOSurfaces made smaller where they are, by VideoToolbox's pixel
// transfer: a capture's NV12, as a share's smaller layers take it — each
// sample the mean of what it covers, the colours as they were, the result an
// IOSurface again that VideoToolbox's encoders take as it is.

#include "video/gpu_scaler.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <cstring>
#include <memory>
#include <type_traits>
#include <vector>

#include "macos/pixel_buffer.h"
#include "ratcast/engine/video_codec.h"
#include "ratcast/engine/video_convert.h"

using namespace ratcast;
using namespace std::chrono_literals;

namespace {

struct Release {
    void operator()(CVPixelBufferRef pixels) const noexcept { CVPixelBufferRelease(pixels); }
};
using PixelsPtr = std::unique_ptr<std::remove_pointer_t<CVPixelBufferRef>, Release>;

/// `nv12` copied onto a new IOSurface, as a GPU picture of the capture's.
VideoFrame on_surface(const VideoFrame& nv12) {
    const OSType type = nv12.color_space().range == ColorRange::Full
                            ? kCVPixelFormatType_420YpCbCr8BiPlanarFullRange
                            : kCVPixelFormatType_420YpCbCr8BiPlanarVideoRange;
    CFMutableDictionaryRef attributes = CFDictionaryCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    CFDictionaryRef none =
        CFDictionaryCreate(kCFAllocatorDefault, nullptr, nullptr, 0, &kCFTypeDictionaryKeyCallBacks,
                           &kCFTypeDictionaryValueCallBacks);
    CFDictionarySetValue(attributes, kCVPixelBufferIOSurfacePropertiesKey, none);
    CFRelease(none);
    CVPixelBufferRef created = nullptr;
    CVPixelBufferCreate(kCFAllocatorDefault, nv12.width(), nv12.height(), type, attributes,
                        &created);
    CFRelease(attributes);
    const PixelsPtr pixels(created);
    if (!pixels || CVPixelBufferLockBaseAddress(pixels.get(), 0) != kCVReturnSuccess) return {};
    for (size_t i = 0; i < nv12.plane_count(); ++i) {
        auto* to = static_cast<uint8_t*>(CVPixelBufferGetBaseAddressOfPlane(pixels.get(), i));
        const size_t to_stride = CVPixelBufferGetBytesPerRowOfPlane(pixels.get(), i);
        const size_t bytes = plane_row_bytes(PixelFormat::NV12, i, nv12.width());
        for (size_t y = 0; y < plane_rows(PixelFormat::NV12, i, nv12.height()); ++y)
            std::memcpy(to + y * to_stride, nv12.plane(i).data + y * nv12.plane(i).stride, bytes);
    }
    CVPixelBufferUnlockBaseAddress(pixels.get(), 0);
    return macos::gpu_frame_of(pixels.get(), nv12.capture_time(), nv12.color_space());
}

/// NV12 of `side` x `side` blocks, each one colour, none alike in a row or a
/// column: what is turned over or shifted shows. In `color_space`.
VideoFrame blocks(uint32_t width, uint32_t height, uint32_t side, ColorSpace color_space) {
    MutableVideoFrame frame = MutableVideoFrame::allocate(PixelFormat::BGRA, width, height);
    for (uint32_t y = 0; y < height; ++y) {
        uint8_t* row = frame.plane(0).data + y * frame.plane(0).stride;
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t block = (y / side) * 7 + x / side;
            row[x * 4 + 0] = uint8_t(block * 53);
            row[x * 4 + 1] = uint8_t(block * 97 + 40);
            row[x * 4 + 2] = uint8_t(255 - block * 31);
            row[x * 4 + 3] = 255;
        }
    }
    Result<VideoFrame> nv12 =
        convert_frame(std::move(frame).freeze(Timestamp{2s}), PixelFormat::NV12, color_space);
    EXPECT_TRUE(nv12);
    return nv12 ? std::move(*nv12) : VideoFrame{};
}

/// Whether `got`, of blocks() made smaller, has each block's middle as
/// `wanted` has it — luma, and chroma — whatever a filter does at the edges;
/// a block is `step` samples of luma each way in both.
::testing::AssertionResult same_blocks(const VideoFrame& got, const VideoFrame& wanted,
                                       uint32_t step) {
    if (got.width() != wanted.width() || got.height() != wanted.height())
        return ::testing::AssertionFailure() << "of another size";
    struct Look {
        size_t plane;
        uint32_t x;
        uint32_t y;
    };
    std::vector<Look> looks;
    for (uint32_t y = step / 2; y < got.height(); y += step) {
        for (uint32_t x = step / 2; x < got.width(); x += step) looks.push_back({0, x, y});
    }
    // Chroma: half as many rows, and U and V side by side.
    for (uint32_t y = step / 4; y < got.height() / 2; y += step / 2) {
        for (uint32_t x = (step / 2) & ~1u; x < got.width(); x += step) {
            looks.push_back({1, x, y});
            looks.push_back({1, x + 1, y});
        }
    }
    for (const Look& look : looks) {
        const int a = got.plane(look.plane).data[look.y * got.plane(look.plane).stride + look.x];
        const int b =
            wanted.plane(look.plane).data[look.y * wanted.plane(look.plane).stride + look.x];
        if (std::abs(a - b) > 4) {
            return ::testing::AssertionFailure() << "plane " << look.plane << " at " << look.x
                                                 << "," << look.y << ": " << a << " against " << b;
        }
    }
    return ::testing::AssertionSuccess();
}

}  // namespace

TEST(MacGpuScalerTest, APictureIsMadeSmallerWhereItIsInItsColours) {
    for (const ColorSpace color_space : {ColorSpace{ColorMatrix::BT709, ColorRange::Limited},
                                         ColorSpace{ColorMatrix::BT601, ColorRange::Full}}) {
        const VideoFrame nv12 = blocks(320, 240, 16, color_space);
        const VideoFrame picture = on_surface(nv12);
        ASSERT_FALSE(picture.empty());
        FrameScaler scaler;
        Result<VideoFrame> scaled = scaler.scale(picture, 160, 120);
        if (!scaled && scaled.error() == Errc::Unavailable) GTEST_SKIP() << "no FFmpeg here";
        ASSERT_TRUE(scaled) << to_string(scaled.error());
        CVPixelBufferRef pixels = macos::pixel_buffer_of(*scaled);
        ASSERT_NE(pixels, nullptr) << "never read into memory";
        EXPECT_NE(CVPixelBufferGetIOSurface(pixels), nullptr);
        EXPECT_EQ(CVPixelBufferGetPixelFormatType(pixels),
                  CVPixelBufferGetPixelFormatType(macos::pixel_buffer_of(picture)))
            << "the range as it was";
        EXPECT_EQ(scaled->format(), PixelFormat::NV12);
        EXPECT_EQ(scaled->width(), 160u);
        EXPECT_EQ(scaled->height(), 120u);
        EXPECT_EQ(scaled->capture_time(), Timestamp{2s});
        EXPECT_EQ(scaled->color_space(), color_space);
        Result<VideoFrame> read = download_frame(*scaled);
        ASSERT_TRUE(read);
        Result<VideoFrame> wanted = shrink_frame(nv12, 2);
        ASSERT_TRUE(wanted);
        EXPECT_TRUE(same_blocks(*read, *wanted, 8))
            << "matrix " << int(color_space.matrix) << ", range " << int(color_space.range);
    }
}

TEST(MacGpuScalerTest, EachSampleIsTheMeanOfWhatItCovers) {
    // Stripes two pixels wide made three times smaller: each sample covers
    // two of one and one of the other, never one alone as a single read
    // would give.
    MutableVideoFrame stripes = MutableVideoFrame::allocate(PixelFormat::NV12, 480, 360);
    for (uint32_t y = 0; y < 360; ++y) {
        uint8_t* row = stripes.plane(0).data + y * stripes.plane(0).stride;
        for (uint32_t x = 0; x < 480; ++x) row[x] = (x / 2) % 2 == 0 ? 255 : 0;
    }
    for (uint32_t y = 0; y < 180; ++y)
        std::memset(stripes.plane(1).data + y * stripes.plane(1).stride, 128, 480);
    const VideoFrame picture =
        on_surface(std::move(stripes).freeze(Timestamp{}, {ColorMatrix::BT601, ColorRange::Full}));
    GpuScaler scaler;
    Result<VideoFrame> scaled = scaler.scale(picture, 160, 120);
    ASSERT_TRUE(scaled) << to_string(scaled.error());
    Result<VideoFrame> read = download_frame(*scaled);
    ASSERT_TRUE(read);
    for (uint32_t y = 0; y < 120; ++y) {
        for (uint32_t x = 1; x + 1 < 160; ++x) {  // the edges as the filter likes
            const int value = read->plane(0).data[y * read->plane(0).stride + x];
            ASSERT_GE(value, 60) << "at " << x << "," << y;
            ASSERT_LE(value, 200) << "at " << x << "," << y;
        }
    }
}

TEST(MacGpuScalerTest, NoPictureWhileEveryOneIsHeld) {
    const VideoFrame nv12 = blocks(640, 480, 32, {});
    const VideoFrame picture = on_surface(nv12);
    GpuScaler scaler;
    std::vector<VideoFrame> held;
    for (int i = 0;; ++i) {
        Result<VideoFrame> scaled = scaler.scale(picture, 320, 240);
        ASSERT_TRUE(scaled) << to_string(scaled.error());
        if (scaled->empty()) break;
        held.push_back(std::move(*scaled));
        ASSERT_LT(i, 64) << "a pool that never runs dry";
    }
    EXPECT_GE(held.size(), 3u);
    held.pop_back();  // its surface goes back to the pool
    Result<VideoFrame> again = scaler.scale(picture, 320, 240);
    ASSERT_TRUE(again);
    EXPECT_FALSE(again->empty());

    // Another size: a new pool, whatever the old one's pictures do. A
    // quarter each way, its blocks still of 4 x 4 chroma samples: their
    // middles apart from what a filter does at their edges.
    Result<VideoFrame> smaller = scaler.scale(picture, 160, 120);
    ASSERT_TRUE(smaller);
    ASSERT_FALSE(smaller->empty());
    Result<VideoFrame> read = download_frame(*smaller);
    ASSERT_TRUE(read);
    Result<VideoFrame> wanted = shrink_frame(nv12, 4);
    ASSERT_TRUE(wanted);
    EXPECT_TRUE(same_blocks(*read, *wanted, 8));
    held.clear();
}

TEST(MacGpuScalerTest, LeavesWhatItCannotDoToTheCpu) {
    GpuScaler scaler;
    const VideoFrame in_memory = blocks(64, 64, 16, {});
    EXPECT_EQ(scaler.scale(in_memory, 32, 32).error(), Errc::Unsupported) << "not on a surface";
    EXPECT_EQ(scaler.scale(on_surface(in_memory), 31, 32).error(), Errc::InvalidArgument) << "odd";
}

TEST(MacGpuScalerTest, VideoToolboxTakesAPictureMadeSmallerAsItIs) {
    const VideoFrame picture = on_surface(blocks(640, 480, 32, {}));
    GpuScaler scaler;
    size_t encoders = 0;
    for (const Codec codec : {Codec::H264, Codec::H265}) {
        VideoEncoderConfig config;
        config.codec = codec;
        config.encoder = codec == Codec::H264 ? "h264_videotoolbox" : "hevc_videotoolbox";
        config.width = 320;
        config.height = 240;
        config.bitrate = 2'000'000;
        config.color_space = picture.color_space();
        config.device = macos::core_video_device();
        Result<std::unique_ptr<VideoEncoder>> encoder = open_video_encoder(config);
        Result<std::unique_ptr<VideoDecoder>> decoder = open_video_decoder({codec, {}});
        if (!encoder || !decoder) continue;
        ++encoders;
        EXPECT_TRUE((*encoder)->info().gpu_input);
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
        EXPECT_GE(decoded, 5u) << to_string(codec);
    }
    if (encoders == 0) GTEST_SKIP() << "no VideoToolbox encoder here";
}

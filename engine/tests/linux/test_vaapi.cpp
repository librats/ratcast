// Pictures in VA-API's memory: uploaded and read back as they were; a
// screen's DMA-BUFs — in each layout the GPU reads, as a compositor draws
// them — imported and made NV12 by the video processor in the colours the
// CPU's conversion gives, only the part asked for, smaller where asked, from
// a pool that runs dry while its pictures are held; an NV12 picture made
// smaller where it is. Skipped where there is no VA-API device with a video
// processor.

#include "linux/vaapi.h"

#include <gtest/gtest.h>

#include <cstdlib>
#include <memory>
#include <vector>

#include "linux/dma_buf.h"
#include "linux/gbm_buffer.h"
#include "ratcast/engine/pattern_source.h"
#include "ratcast/engine/video_convert.h"
#include "video/gpu_scaler.h"

using namespace ratcast;
using namespace std::chrono_literals;

namespace {

/// Whether two pictures in memory hold the same samples, each within `tolerance`.
::testing::AssertionResult same_samples(const VideoFrame& a, const VideoFrame& b,
                                        int tolerance = 0) {
    if (a.format() != b.format() || a.width() != b.width() || a.height() != b.height())
        return ::testing::AssertionFailure() << "of another format or size";
    for (size_t i = 0; i < a.plane_count(); ++i) {
        for (size_t y = 0; y < plane_rows(a.format(), i, a.height()); ++y) {
            const uint8_t* row_a = a.plane(i).data + y * a.plane(i).stride;
            const uint8_t* row_b = b.plane(i).data + y * b.plane(i).stride;
            for (size_t x = 0; x < plane_row_bytes(a.format(), i, a.width()); ++x) {
                if (std::abs(int(row_a[x]) - int(row_b[x])) > tolerance) {
                    return ::testing::AssertionFailure()
                           << "plane " << i << " at " << x << "," << y << ": " << int(row_a[x])
                           << " against " << int(row_b[x]);
                }
            }
        }
    }
    return ::testing::AssertionSuccess();
}

/// Whether `gpu`, made from a picture of 16 x 16 blocks (blocks()), has its
/// samples as `cpu` has them, each within a level or two of rounding: luma
/// everywhere, chroma inside each block. The video processor's filter takes
/// chroma from a pixel beyond the 2 x 2 it stands for (radeonsi's), which at
/// a block's edge is another colour.
::testing::AssertionResult same_in_blocks(const VideoFrame& gpu, const VideoFrame& cpu) {
    if (gpu.format() != PixelFormat::NV12 || cpu.format() != PixelFormat::NV12 ||
        gpu.width() != cpu.width() || gpu.height() != cpu.height()) {
        return ::testing::AssertionFailure() << "of another format or size";
    }
    for (size_t i = 0; i < 2; ++i) {
        for (size_t y = 0; y < plane_rows(PixelFormat::NV12, i, gpu.height()); ++y) {
            if (i == 1 && (y % 8 == 0 || y % 8 == 7)) continue;
            const uint8_t* a = gpu.plane(i).data + y * gpu.plane(i).stride;
            const uint8_t* b = cpu.plane(i).data + y * cpu.plane(i).stride;
            for (size_t x = 0; x < gpu.width(); ++x) {
                if (i == 1 && (x / 2 % 8 == 0 || x / 2 % 8 == 7)) continue;
                if (std::abs(int(a[x]) - int(b[x])) > 3) {
                    return ::testing::AssertionFailure()
                           << "plane " << i << " at " << x << "," << y << ": " << int(a[x])
                           << " against " << int(b[x]);
                }
            }
        }
    }
    return ::testing::AssertionSuccess();
}

/// A BGRA picture of 16 x 16 blocks, each one colour: chroma, an average of
/// 2 x 2 pixels, is the same however it is sited.
VideoFrame blocks(uint32_t width, uint32_t height) {
    MutableVideoFrame frame = MutableVideoFrame::allocate(PixelFormat::BGRA, width, height);
    for (uint32_t y = 0; y < height; ++y) {
        uint8_t* row = frame.plane(0).data + y * frame.plane(0).stride;
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t block = (y / 16) * 7 + x / 16;
            row[x * 4 + 0] = uint8_t(block * 53);
            row[x * 4 + 1] = uint8_t(block * 97 + 40);
            row[x * 4 + 2] = uint8_t(255 - block * 31);
            row[x * 4 + 3] = 255;
        }
    }
    return std::move(frame).freeze(Timestamp{1s});
}

/// Whether `got`, made from a picture of 16 x 16 blocks half as large, has
/// each block's middle as `wanted` has it — luma, and chroma — whatever a
/// filter does at the blocks' edges.
::testing::AssertionResult same_blocks(const VideoFrame& got, const VideoFrame& wanted) {
    if (got.width() != wanted.width() || got.height() != wanted.height())
        return ::testing::AssertionFailure() << "of another size";
    struct Look {
        size_t plane;
        uint32_t x;
        uint32_t y;
    };
    std::vector<Look> looks;
    for (uint32_t y = 4; y < got.height(); y += 8) {
        for (uint32_t x = 4; x < got.width(); x += 8) looks.push_back({0, x, y});
    }
    for (uint32_t y = 2; y < got.height() / 2; y += 4) {
        for (uint32_t x = 4; x < got.width(); x += 8) {
            looks.push_back({1, x, y});
            looks.push_back({1, x + 1, y});
        }
    }
    for (const Look& look : looks) {
        const int a = got.plane(look.plane).data[look.y * got.plane(look.plane).stride + look.x];
        const int b =
            wanted.plane(look.plane).data[look.y * wanted.plane(look.plane).stride + look.x];
        if (std::abs(a - b) > 3) {
            return ::testing::AssertionFailure() << "plane " << look.plane << " at " << look.x
                                                 << "," << look.y << ": " << a << " against " << b;
        }
    }
    return ::testing::AssertionSuccess();
}

class VaapiTest : public ::testing::Test {
protected:
    void SetUp() override {
        Result<std::shared_ptr<vaapi::Device>> device = vaapi::Device::shared();
        if (!device) GTEST_SKIP() << "no VA-API device with a video processor here";
        device_ = std::move(*device);
        gbm_ = test::GbmDevice::open();
        ASSERT_TRUE(gbm_) << "a render node VA-API opens but GBM does not";
    }

    std::unique_ptr<vaapi::Converter> converter() {
        Result<std::unique_ptr<vaapi::Converter>> converter = vaapi::Converter::create(device_);
        EXPECT_TRUE(converter);
        return converter ? std::move(*converter) : nullptr;
    }

    /// `bgra` drawn into a DMA-BUF of `modifier`'s layout and imported, as
    /// a screen's are: a surface destroyed with the test.
    VASurfaceID imported(const VideoFrame& bgra, uint64_t modifier = 0) {
        auto buffer =
            gbm_->allocate(bgra.width(), bgra.height(), dmabuf::kXrgb8888, std::span(&modifier, 1));
        EXPECT_TRUE(buffer) << "GBM allocates no buffer of modifier 0x" << std::hex << modifier;
        if (!buffer) return VA_INVALID_SURFACE;
        EXPECT_TRUE(buffer->write(bgra));
        Result<VASurfaceID> surface = vaapi::import_dma_buf(*device_, buffer->picture());
        EXPECT_TRUE(surface) << "modifier 0x" << std::hex << modifier;
        if (!surface) return VA_INVALID_SURFACE;
        buffers_.push_back(std::move(buffer));  // the surface is over its memory
        surfaces_.push_back(*surface);
        return *surface;
    }

    void TearDown() override {
        for (VASurfaceID surface : surfaces_) vaDestroySurfaces(device_->display(), &surface, 1);
    }

    std::shared_ptr<vaapi::Device> device_;
    std::unique_ptr<test::GbmDevice> gbm_;
    std::vector<std::unique_ptr<test::GbmBuffer>> buffers_;
    std::vector<VASurfaceID> surfaces_;
};

}  // namespace

TEST_F(VaapiTest, OneDeviceAProcessAndTheLayoutsItReads) {
    Result<std::shared_ptr<vaapi::Device>> again = vaapi::Device::shared();
    ASSERT_TRUE(again);
    EXPECT_EQ(*again, device_);
    EXPECT_EQ(device_->api(), GpuApi::Vaapi);
    EXPECT_FALSE(device_->modifiers(dmabuf::kXrgb8888).empty());
    EXPECT_FALSE(device_->modifiers(dmabuf::kArgb8888).empty());
    EXPECT_TRUE(device_->modifiers(dmabuf::fourcc('Y', 'U', 'Y', 'V')).empty())
        << "asked for a screen's formats only";
}

TEST_F(VaapiTest, APictureReadsBackAsItWasUploaded) {
    const VideoFrame picture = draw_pattern({PixelFormat::NV12, 320, 240}, 7, Timestamp{3s});
    Result<VideoFrame> uploaded = vaapi::upload(device_, picture);
    ASSERT_TRUE(uploaded);
    ASSERT_TRUE(uploaded->gpu());
    EXPECT_EQ(uploaded->plane(0).data, nullptr) << "no planes the CPU reads";
    EXPECT_EQ(uploaded->gpu()->device(), device_);
    EXPECT_EQ(uploaded->capture_time(), Timestamp{3s});

    Result<VideoFrame> downloaded = download_frame(*uploaded);
    ASSERT_TRUE(downloaded);
    EXPECT_FALSE(downloaded->gpu());
    EXPECT_EQ(downloaded->capture_time(), Timestamp{3s});
    EXPECT_TRUE(same_samples(*downloaded, picture));
}

TEST_F(VaapiTest, ConvertingAGpuPictureReadsItFirst) {
    const VideoFrame picture = draw_pattern({PixelFormat::NV12, 320, 240}, 2, Timestamp{1s});
    Result<VideoFrame> uploaded = vaapi::upload(device_, picture);
    ASSERT_TRUE(uploaded);
    Result<VideoFrame> i420 = convert_frame(*uploaded, PixelFormat::I420);
    ASSERT_TRUE(i420);
    Result<VideoFrame> expected = convert_frame(picture, PixelFormat::I420);
    ASSERT_TRUE(expected);
    EXPECT_TRUE(same_samples(*i420, *expected));
    EXPECT_EQ(read_timestamp(*i420), Timestamp{1s});
}

TEST_F(VaapiTest, TheGpuConvertsAScreenInEachLayoutInTheCpusColours) {
    const VideoFrame bgra = blocks(112, 64);
    std::vector<uint64_t> modifiers = device_->modifiers(dmabuf::kXrgb8888);
    ASSERT_FALSE(modifiers.empty());
    const std::unique_ptr<vaapi::Converter> converter = this->converter();
    ASSERT_TRUE(converter);
    for (const uint64_t modifier : modifiers) {
        const VASurfaceID surface = imported(bgra, modifier);
        if (surface == VA_INVALID_SURFACE) continue;
        // BT.709 at either range: what screens are shared in.
        for (const ColorSpace color_space : {ColorSpace{ColorMatrix::BT709, ColorRange::Limited},
                                             ColorSpace{ColorMatrix::BT709, ColorRange::Full}}) {
            Result<VideoFrame> converted = converter->convert(surface, true, {0, 0, 112, 64}, 112,
                                                              64, color_space, Timestamp{1s});
            ASSERT_TRUE(converted);
            ASSERT_TRUE(converted->gpu());
            EXPECT_EQ(converted->color_space(), color_space);
            EXPECT_EQ(converted->capture_time(), Timestamp{1s});
            Result<VideoFrame> gpu = download_frame(*converted);
            ASSERT_TRUE(gpu);
            Result<VideoFrame> cpu = convert_frame(bgra, PixelFormat::NV12, color_space);
            ASSERT_TRUE(cpu);
            EXPECT_TRUE(same_in_blocks(*gpu, *cpu))
                << "modifier 0x" << std::hex << modifier << std::dec << ", matrix "
                << int(color_space.matrix) << ", range " << int(color_space.range);
        }
    }
}

TEST_F(VaapiTest, BT601IsLeftToTheCpu) {
    const VASurfaceID surface = imported(blocks(64, 64));
    const std::unique_ptr<vaapi::Converter> converter = this->converter();
    ASSERT_TRUE(converter);
    Result<VideoFrame> converted = converter->convert(
        surface, true, {0, 0, 64, 64}, 64, 64, {ColorMatrix::BT601, ColorRange::Limited}, {});
    ASSERT_FALSE(converted);
    EXPECT_EQ(converted.error(), Errc::Unsupported);
}

TEST_F(VaapiTest, TheGpuConvertsOnlyThePartAsked) {
    const VideoFrame bgra = blocks(112, 64);
    const VASurfaceID surface = imported(bgra);
    const std::unique_ptr<vaapi::Converter> converter = this->converter();
    ASSERT_TRUE(converter);
    Result<VideoFrame> converted =
        converter->convert(surface, true, {16, 32, 64, 32}, 64, 32, {}, Timestamp{});
    ASSERT_TRUE(converted);
    EXPECT_EQ(converted->width(), 64u);
    EXPECT_EQ(converted->height(), 32u);
    Result<VideoFrame> gpu = download_frame(*converted);
    ASSERT_TRUE(gpu);
    // That part, not the whole picture made smaller.
    const VideoFrame::Plane part{bgra.plane(0).data + 32 * bgra.plane(0).stride + 16 * 4,
                                 bgra.plane(0).stride};
    Result<VideoFrame> cpu = convert_frame(
        VideoFrame(PixelFormat::BGRA, 64, 32, {&part, 1}, nullptr, Timestamp{}), PixelFormat::NV12);
    ASSERT_TRUE(cpu);
    EXPECT_TRUE(same_in_blocks(*gpu, *cpu));
}

TEST_F(VaapiTest, TheGpuMakesAScreenSmallerAsAsked) {
    const VideoFrame bgra = blocks(224, 128);
    const VASurfaceID surface = imported(bgra);
    const std::unique_ptr<vaapi::Converter> converter = this->converter();
    ASSERT_TRUE(converter);
    Result<VideoFrame> converted =
        converter->convert(surface, true, {0, 0, 224, 128}, 112, 64, {}, Timestamp{2s});
    ASSERT_TRUE(converted);
    EXPECT_EQ(converted->width(), 112u);
    EXPECT_EQ(converted->height(), 64u);
    EXPECT_EQ(converted->capture_time(), Timestamp{2s});
    Result<VideoFrame> gpu = download_frame(*converted);
    ASSERT_TRUE(gpu);
    Result<VideoFrame> full = convert_frame(bgra, PixelFormat::NV12);
    ASSERT_TRUE(full);
    Result<VideoFrame> cpu = shrink_frame(*full, 2);
    ASSERT_TRUE(cpu);
    EXPECT_TRUE(same_blocks(*gpu, *cpu));
}

TEST_F(VaapiTest, NoPictureWhileEveryOneIsHeld) {
    const VASurfaceID surface = imported(blocks(64, 64));
    const std::unique_ptr<vaapi::Converter> converter = this->converter();
    ASSERT_TRUE(converter);
    const auto convert = [&](uint32_t side) {
        return converter->convert(surface, true, {0, 0, side, side}, side, side, {}, Timestamp{});
    };
    std::vector<VideoFrame> held;
    for (size_t i = 0; i < vaapi::Converter::kPictures; ++i) {
        Result<VideoFrame> picture = convert(64);
        ASSERT_TRUE(picture);
        ASSERT_FALSE(picture->empty()) << "picture " << i;
        held.push_back(std::move(*picture));
    }
    Result<VideoFrame> none = convert(64);
    ASSERT_TRUE(none);
    EXPECT_TRUE(none->empty());

    held.pop_back();  // its surface goes back to the pool
    Result<VideoFrame> again = convert(64);
    ASSERT_TRUE(again);
    EXPECT_FALSE(again->empty());

    // A new size starts a new pool, whatever the old one's pictures do.
    Result<VideoFrame> smaller = convert(32);
    ASSERT_TRUE(smaller);
    EXPECT_FALSE(smaller->empty());
    held.clear();  // given back to a pool given up: let go
}

TEST_F(VaapiTest, TheGpuMakesAnNv12PictureSmallerWhereItIs) {
    for (const ColorSpace color_space : {ColorSpace{ColorMatrix::BT709, ColorRange::Limited},
                                         ColorSpace{ColorMatrix::BT601, ColorRange::Full}}) {
        Result<VideoFrame> nv12 = convert_frame(blocks(224, 128), PixelFormat::NV12, color_space);
        ASSERT_TRUE(nv12);
        Result<VideoFrame> uploaded = vaapi::upload(device_, *nv12);
        ASSERT_TRUE(uploaded);
        GpuScaler scaler;
        Result<VideoFrame> scaled = scaler.scale(*uploaded, 112, 64);
        ASSERT_TRUE(scaled);
        ASSERT_TRUE(scaled->gpu()) << "left where it was";
        EXPECT_EQ(scaled->gpu()->device(), uploaded->gpu()->device());
        EXPECT_EQ(scaled->format(), PixelFormat::NV12);
        EXPECT_EQ(scaled->width(), 112u);
        EXPECT_EQ(scaled->height(), 64u);
        EXPECT_EQ(scaled->capture_time(), Timestamp{1s});
        EXPECT_EQ(scaled->color_space(), color_space);
        Result<VideoFrame> gpu = download_frame(*scaled);
        ASSERT_TRUE(gpu);
        Result<VideoFrame> cpu = shrink_frame(*nv12, 2);
        ASSERT_TRUE(cpu);
        // Its colours as they were: the values only made fewer.
        EXPECT_TRUE(same_blocks(*gpu, *cpu))
            << "matrix " << int(color_space.matrix) << ", range " << int(color_space.range);
    }
}

TEST_F(VaapiTest, TheImporterImportsABufferOnceUntilItIsForgotten) {
    Result<std::shared_ptr<dmabuf::Importer>> importer = dmabuf::open_importer();
    ASSERT_TRUE(importer);
    EXPECT_EQ((*importer)->modifiers(dmabuf::kXrgb8888), device_->modifiers(dmabuf::kXrgb8888));
    const VideoFrame bgra = blocks(112, 64);
    auto buffer = gbm_->allocate(112, 64, dmabuf::kXrgb8888, {});
    ASSERT_TRUE(buffer);
    ASSERT_TRUE(buffer->write(bgra));
    const int key = 0;  // what names the buffer, as a capture's spa_buffer does
    Result<VideoFrame> cpu = convert_frame(bgra, PixelFormat::NV12);
    ASSERT_TRUE(cpu);
    for (int i = 0; i < 3; ++i) {
        Result<VideoFrame> picture = (*importer)->import(&key, buffer->picture(), {0, 0, 112, 64},
                                                         112, 64, {}, Timestamp{1s});
        ASSERT_TRUE(picture);
        ASSERT_FALSE(picture->empty());
        Result<VideoFrame> gpu = download_frame(*picture);
        ASSERT_TRUE(gpu);
        EXPECT_TRUE(same_in_blocks(*gpu, *cpu));
        if (i == 1) (*importer)->forget(&key);
    }
    // A layout the GPU does not read is refused, not drawn as garbage.
    dmabuf::Picture odd = buffer->picture();
    odd.fourcc = dmabuf::fourcc('Y', 'U', 'Y', 'V');
    const int other = 0;
    EXPECT_FALSE((*importer)->import(&other, odd, {0, 0, 112, 64}, 112, 64, {}, Timestamp{}));
}

// radeonsi's way out of refusing a picture of a compressed layout (DCC: planes
// of metadata) corrupts the heap; one that starts past its buffer's end is
// refused before it gets there, and the device goes on unharmed.
TEST_F(VaapiTest, APictureOutsideItsBufferIsRefusedUnharmed) {
    const std::vector<uint64_t> modifiers = device_->modifiers(dmabuf::kXrgb8888);
    std::unique_ptr<test::GbmBuffer> compressed;
    for (const uint64_t modifier : modifiers) {
        compressed = gbm_->allocate(112, 64, dmabuf::kXrgb8888, std::span(&modifier, 1));
        if (compressed && compressed->picture().plane_count > 1) break;
        compressed.reset();
    }
    if (!compressed) GTEST_SKIP() << "no layout of more than one plane here";
    dmabuf::Picture outside = compressed->picture();
    outside.planes[0].offset = 1u << 30;
    for (int i = 0; i < 3; ++i) {
        Result<VASurfaceID> refused = vaapi::import_dma_buf(*device_, outside);
        ASSERT_FALSE(refused);
        EXPECT_EQ(refused.error(), Errc::Unsupported);
    }
    const VASurfaceID good = imported(blocks(112, 64));
    const std::unique_ptr<vaapi::Converter> converter = this->converter();
    ASSERT_TRUE(converter);
    for (int i = 0; i < 20; ++i) {
        Result<VideoFrame> picture =
            converter->convert(good, true, {0, 0, 112, 64}, 112, 64, {}, Timestamp{});
        ASSERT_TRUE(picture);
    }
}

// Pictures in Direct3D 11's memory: uploaded and read back as they were, made
// from BGRA by the GPU's video processor in the colours the CPU's conversion
// gives, from a pool that runs dry while its pictures are held, and made
// smaller where they are; and copied into textures another device opens, as a
// view's does. Skipped where there is no device, or no video
// processor (WARP).

#include "windows/d3d11.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <memory>
#include <optional>
#include <vector>

#include "ratcast/engine/pattern_source.h"
#include "ratcast/engine/shared_texture.h"
#include "ratcast/engine/video_convert.h"
#include "video/gpu_scaler.h"
#include "windows/nv12_converter.h"
#include "windows/shared_pictures.h"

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

class D3D11Test : public ::testing::Test {
protected:
    void SetUp() override {
        Result<std::shared_ptr<d3d11::Device>> device = d3d11::Device::create();
        if (!device) GTEST_SKIP() << "no Direct3D 11 device";
        device_ = std::move(*device);
    }

    /// `picture`, BGRA in memory, in a texture of the device's.
    win::ComPtr<ID3D11Texture2D> texture_of(const VideoFrame& picture) {
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = picture.width();
        desc.Height = picture.height();
        desc.MipLevels = 1;
        desc.ArraySize = 1;
        desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        const D3D11_SUBRESOURCE_DATA data{picture.plane(0).data, UINT(picture.plane(0).stride), 0};
        win::ComPtr<ID3D11Texture2D> texture;
        EXPECT_HRESULT_SUCCEEDED(device_->get()->CreateTexture2D(&desc, &data, &texture));
        return texture;
    }

    /// `pictures`, NV12 in memory, each of the same size, as the slices of
    /// one texture array of the device's: a decoder's own where it has one,
    /// else (WARP) a plain one, which D3D11 makes of two slices at most.
    win::ComPtr<ID3D11Texture2D> slices_of(const std::vector<VideoFrame>& pictures) {
        const uint32_t width = pictures.front().width();
        const uint32_t height = pictures.front().height();
        // Each slice's contents as D3D11 takes NV12's: the luma rows, then
        // the chroma rows, one pitch apart.
        const size_t pitch = width;
        std::vector<std::vector<uint8_t>> contents;
        std::vector<D3D11_SUBRESOURCE_DATA> data;
        for (const VideoFrame& picture : pictures) {
            std::vector<uint8_t>& bytes = contents.emplace_back(pitch * height * 3 / 2);
            for (uint32_t y = 0; y < height; ++y) {
                std::copy_n(picture.plane(0).data + y * picture.plane(0).stride, width,
                            bytes.data() + y * pitch);
            }
            for (uint32_t y = 0; y < height / 2; ++y) {
                std::copy_n(picture.plane(1).data + y * picture.plane(1).stride, width,
                            bytes.data() + (height + y) * pitch);
            }
        }
        for (const std::vector<uint8_t>& bytes : contents)
            data.push_back({bytes.data(), UINT(pitch), 0});
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width = width;
        desc.Height = height;
        desc.MipLevels = 1;
        desc.ArraySize = UINT(pictures.size());
        desc.Format = DXGI_FORMAT_NV12;
        desc.SampleDesc.Count = 1;
        desc.Usage = D3D11_USAGE_DEFAULT;
        UINT support = 0;
        EXPECT_HRESULT_SUCCEEDED(device_->get()->CheckFormatSupport(DXGI_FORMAT_NV12, &support));
        desc.BindFlags = (support & D3D11_FORMAT_SUPPORT_DECODER_OUTPUT)
                             ? D3D11_BIND_DECODER
                             : D3D11_BIND_SHADER_RESOURCE;
        win::ComPtr<ID3D11Texture2D> texture;
        EXPECT_HRESULT_SUCCEEDED(device_->get()->CreateTexture2D(&desc, data.data(), &texture));
        return texture;
    }

    std::unique_ptr<d3d11::Nv12Converter> converter(ColorSpace color_space = {}) {
        Result<std::unique_ptr<d3d11::Nv12Converter>> converter =
            d3d11::Nv12Converter::create(device_, color_space);
        return converter ? std::move(*converter) : nullptr;
    }

    std::shared_ptr<d3d11::Device> device_;
};

}  // namespace

TEST_F(D3D11Test, APictureReadsBackAsItWasUploaded) {
    const VideoFrame picture = draw_pattern({PixelFormat::NV12, 320, 240}, 7, Timestamp{3s});
    Result<VideoFrame> uploaded = d3d11::upload(device_, picture);
    ASSERT_TRUE(uploaded);
    ASSERT_TRUE(uploaded->gpu());
    EXPECT_EQ(uploaded->plane(0).data, nullptr) << "no planes the CPU reads";
    EXPECT_EQ(uploaded->gpu()->device()->api(), GpuApi::D3D11);
    EXPECT_EQ(uploaded->capture_time(), Timestamp{3s});

    Result<VideoFrame> downloaded = download_frame(*uploaded);
    ASSERT_TRUE(downloaded);
    EXPECT_FALSE(downloaded->gpu());
    EXPECT_EQ(downloaded->capture_time(), Timestamp{3s});
    EXPECT_TRUE(same_samples(*downloaded, picture));
}

TEST_F(D3D11Test, ConvertingAGpuPictureReadsItFirst) {
    const VideoFrame picture = draw_pattern({PixelFormat::NV12, 320, 240}, 2, Timestamp{1s});
    Result<VideoFrame> uploaded = d3d11::upload(device_, picture);
    ASSERT_TRUE(uploaded);
    Result<VideoFrame> i420 = convert_frame(*uploaded, PixelFormat::I420);
    ASSERT_TRUE(i420);
    Result<VideoFrame> expected = convert_frame(picture, PixelFormat::I420);
    ASSERT_TRUE(expected);
    EXPECT_TRUE(same_samples(*i420, *expected));
    EXPECT_EQ(read_timestamp(*i420), Timestamp{1s});
}

TEST_F(D3D11Test, TheGpuConvertsInTheCpusColours) {
    const VideoFrame bgra = blocks(112, 64);
    const win::ComPtr<ID3D11Texture2D> texture = texture_of(bgra);
    for (const ColorSpace color_space : {ColorSpace{ColorMatrix::BT709, ColorRange::Limited},
                                         ColorSpace{ColorMatrix::BT601, ColorRange::Full}}) {
        const std::unique_ptr<d3d11::Nv12Converter> converter = this->converter(color_space);
        if (!converter) GTEST_SKIP() << "no video processor here";
        Result<VideoFrame> converted =
            converter->convert(*texture.Get(), 112, 64, 112, 64, Timestamp{1s});
        ASSERT_TRUE(converted);
        ASSERT_TRUE(converted->gpu());
        EXPECT_EQ(converted->color_space(), color_space);
        EXPECT_EQ(converted->capture_time(), Timestamp{1s});
        Result<VideoFrame> gpu = download_frame(*converted);
        ASSERT_TRUE(gpu);
        Result<VideoFrame> cpu = convert_frame(bgra, PixelFormat::NV12, color_space);
        ASSERT_TRUE(cpu);
        // Rounding, and a filter at the blocks' edges: a level or two.
        EXPECT_TRUE(same_samples(*gpu, *cpu, 3))
            << "matrix " << int(color_space.matrix) << ", range " << int(color_space.range);
    }
}

TEST(Nv12ConverterTest, APictureNeverDrawnIsToldFromABlackOne) {
    MutableVideoFrame never = MutableVideoFrame::allocate(PixelFormat::NV12, 64, 32);
    for (size_t i = 0; i < 2; ++i) {
        for (size_t y = 0; y < plane_rows(PixelFormat::NV12, i, 32); ++y)
            std::fill_n(never.plane(i).data + y * never.plane(i).stride, 64, uint8_t{0});
    }
    EXPECT_FALSE(d3d11::is_drawn(std::move(never).freeze(Timestamp{})));

    // The darkest and the least of each chroma there are, at either range.
    for (const std::array<uint8_t, 3> bgr :
         {std::array<uint8_t, 3>{0, 0, 0}, {0, 255, 0}, {0, 255, 255}, {255, 255, 0}}) {
        MutableVideoFrame colour = MutableVideoFrame::allocate(PixelFormat::BGRA, 64, 32);
        for (size_t y = 0; y < 32; ++y) {
            uint8_t* row = colour.plane(0).data + y * colour.plane(0).stride;
            for (size_t x = 0; x < 64; ++x) {
                std::copy(bgr.begin(), bgr.end(), row + x * 4);
                row[x * 4 + 3] = 255;
            }
        }
        const VideoFrame bgra = std::move(colour).freeze(Timestamp{});
        for (const ColorRange range : {ColorRange::Limited, ColorRange::Full}) {
            const Result<VideoFrame> nv12 =
                convert_frame(bgra, PixelFormat::NV12, {ColorMatrix::BT709, range});
            ASSERT_TRUE(nv12);
            EXPECT_TRUE(d3d11::is_drawn(*nv12))
                << int(bgr[0]) << "," << int(bgr[1]) << "," << int(bgr[2]);
        }
    }
}

TEST_F(D3D11Test, TheGpuConvertsOnlyTheSizeAsked) {
    const VideoFrame bgra = blocks(112, 64);
    const win::ComPtr<ID3D11Texture2D> texture = texture_of(bgra);
    const std::unique_ptr<d3d11::Nv12Converter> converter = this->converter();
    if (!converter) GTEST_SKIP() << "no video processor here";
    Result<VideoFrame> converted = converter->convert(*texture.Get(), 64, 32, 64, 32, Timestamp{});
    ASSERT_TRUE(converted);
    EXPECT_EQ(converted->width(), 64u);
    EXPECT_EQ(converted->height(), 32u);
    Result<VideoFrame> gpu = download_frame(*converted);
    ASSERT_TRUE(gpu);
    // The top-left corner, not the whole picture made smaller.
    const VideoFrame::Plane corner{bgra.plane(0).data, bgra.plane(0).stride};
    Result<VideoFrame> cpu =
        convert_frame(VideoFrame(PixelFormat::BGRA, 64, 32, {&corner, 1}, nullptr, Timestamp{}),
                      PixelFormat::NV12);
    ASSERT_TRUE(cpu);
    EXPECT_TRUE(same_samples(*gpu, *cpu, 3));
}

TEST_F(D3D11Test, TheGpuMakesAPictureSmallerAsAsked) {
    const VideoFrame bgra = blocks(224, 128);
    const win::ComPtr<ID3D11Texture2D> texture = texture_of(bgra);
    const std::unique_ptr<d3d11::Nv12Converter> converter = this->converter();
    if (!converter) GTEST_SKIP() << "no video processor here";
    Result<VideoFrame> converted =
        converter->convert(*texture.Get(), 224, 128, 112, 64, Timestamp{2s});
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
    // The whole picture, each block's 8 x 8 now: its middle as the CPU has
    // it, whatever the GPU's filter does at the edges.
    for (uint32_t y = 4; y < 64; y += 8) {
        for (uint32_t x = 4; x < 112; x += 8) {
            const int got = gpu->plane(0).data[y * gpu->plane(0).stride + x];
            const int wanted = cpu->plane(0).data[y * cpu->plane(0).stride + x];
            EXPECT_NEAR(got, wanted, 3) << "at " << x << ", " << y;
        }
    }
}

TEST_F(D3D11Test, NoPictureWhileEveryOneIsHeld) {
    const win::ComPtr<ID3D11Texture2D> texture = texture_of(blocks(64, 64));
    const std::unique_ptr<d3d11::Nv12Converter> converter = this->converter();
    if (!converter) GTEST_SKIP() << "no video processor here";
    std::vector<VideoFrame> held;
    for (size_t i = 0; i < d3d11::Nv12Converter::kPictures; ++i) {
        Result<VideoFrame> picture =
            converter->convert(*texture.Get(), 64, 64, 64, 64, Timestamp{});
        ASSERT_TRUE(picture);
        ASSERT_FALSE(picture->empty()) << "picture " << i;
        held.push_back(std::move(*picture));
    }
    Result<VideoFrame> none = converter->convert(*texture.Get(), 64, 64, 64, 64, Timestamp{});
    ASSERT_TRUE(none);
    EXPECT_TRUE(none->empty());

    held.pop_back();  // its texture goes back to the pool
    Result<VideoFrame> again = converter->convert(*texture.Get(), 64, 64, 64, 64, Timestamp{});
    ASSERT_TRUE(again);
    EXPECT_FALSE(again->empty());

    // A new size starts a new pool, whatever the old one's pictures do.
    Result<VideoFrame> smaller = converter->convert(*texture.Get(), 32, 32, 32, 32, Timestamp{});
    ASSERT_TRUE(smaller);
    EXPECT_FALSE(smaller->empty());
    held.clear();  // given back to a pool given up: let go
}

namespace {

/// Whether `got`, made from a picture of 16 x 16 blocks half as large, has
/// each block's middle as `wanted` has it — luma, and chroma — whatever a
/// filter does at the blocks' edges.
::testing::AssertionResult same_blocks(const VideoFrame& got, const VideoFrame& wanted) {
    if (got.width() != wanted.width() || got.height() != wanted.height())
        return ::testing::AssertionFailure() << "of another size";
    // A block is 8 x 8 luma samples now, and 4 x 4 chroma pairs (U and V side
    // by side, 8 bytes): the middle of each.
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

}  // namespace

TEST_F(D3D11Test, TheGpuMakesAnNv12PictureSmallerWhereItIs) {
    for (const ColorSpace color_space : {ColorSpace{ColorMatrix::BT709, ColorRange::Limited},
                                         ColorSpace{ColorMatrix::BT601, ColorRange::Full}}) {
        Result<VideoFrame> nv12 = convert_frame(blocks(224, 128), PixelFormat::NV12, color_space);
        ASSERT_TRUE(nv12);
        Result<VideoFrame> uploaded = d3d11::upload(device_, *nv12);
        ASSERT_TRUE(uploaded);
        GpuScaler scaler;
        Result<VideoFrame> scaled = scaler.scale(*uploaded, 112, 64);
        if (!scaled && scaled.error() == Errc::Unsupported)
            GTEST_SKIP() << "no video processor here";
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

TEST_F(D3D11Test, TheGpuMakesSmallerTheSliceAPictureIs) {
    Result<VideoFrame> first = convert_frame(blocks(224, 128), PixelFormat::NV12);
    ASSERT_TRUE(first);
    // Another picture in the second slice: the first's blocks, other colours.
    MutableVideoFrame other = MutableVideoFrame::allocate(PixelFormat::NV12, 224, 128);
    for (size_t plane = 0; plane < 2; ++plane) {
        for (uint32_t y = 0; y < (plane == 0 ? 128u : 64u); ++y) {
            for (uint32_t x = 0; x < 224; ++x) {
                other.plane(plane).data[y * other.plane(plane).stride + x] =
                    uint8_t(255 - first->plane(plane).data[y * first->plane(plane).stride + x]);
            }
        }
    }
    const VideoFrame second = std::move(other).freeze(Timestamp{2s});
    const win::ComPtr<ID3D11Texture2D> texture = slices_of({*first, second});
    const VideoFrame picture(PixelFormat::NV12, 224, 128,
                             std::make_shared<d3d11::Picture>(device_, texture, 1), Timestamp{2s},
                             second.color_space());
    GpuScaler scaler;
    Result<VideoFrame> scaled = scaler.scale(picture, 112, 64);
    if (!scaled && scaled.error() == Errc::Unsupported) GTEST_SKIP() << "no video processor here";
    ASSERT_TRUE(scaled);
    Result<VideoFrame> gpu = download_frame(*scaled);
    ASSERT_TRUE(gpu);
    Result<VideoFrame> cpu = shrink_frame(second, 2);
    ASSERT_TRUE(cpu);
    EXPECT_TRUE(same_blocks(*gpu, *cpu));
}

TEST_F(D3D11Test, TheGpuScalerLeavesWhatItCannotDoToTheCpu) {
    GpuScaler scaler;
    const VideoFrame in_memory = draw_pattern({PixelFormat::NV12, 64, 64}, 0, Timestamp{});
    EXPECT_EQ(scaler.scale(in_memory, 32, 32).error(), Errc::Unsupported) << "not in GPU memory";
    Result<VideoFrame> uploaded = d3d11::upload(device_, in_memory);
    ASSERT_TRUE(uploaded);
    EXPECT_EQ(scaler.scale(*uploaded, 31, 32).error(), Errc::InvalidArgument) << "odd";
}

TEST_F(D3D11Test, TheFrameScalerMakesAGpuPictureSmallerWhereItIs) {
    Result<VideoFrame> nv12 = convert_frame(blocks(224, 128), PixelFormat::NV12);
    ASSERT_TRUE(nv12);
    Result<VideoFrame> uploaded = d3d11::upload(device_, *nv12);
    ASSERT_TRUE(uploaded);
    FrameScaler scaler;
    Result<VideoFrame> scaled = scaler.scale(*uploaded, 112, 64);
    if (!scaled && scaled.error() == Errc::Unavailable) GTEST_SKIP() << "no FFmpeg here";
    ASSERT_TRUE(scaled);
    EXPECT_EQ(scaled->width(), 112u);
    EXPECT_EQ(scaled->height(), 64u);
    if (!converter()) {
        EXPECT_FALSE(scaled->gpu()) << "read into memory, with no video processor";
        return;
    }
    EXPECT_TRUE(scaled->gpu()) << "never read into memory";
    Result<VideoFrame> gpu = download_frame(*scaled);
    ASSERT_TRUE(gpu);
    Result<VideoFrame> cpu = shrink_frame(*nv12, 2);
    ASSERT_TRUE(cpu);
    EXPECT_TRUE(same_blocks(*gpu, *cpu));
}

TEST_F(D3D11Test, AnotherDeviceReadsASharedPictureWhereItIs) {
    d3d11::SharedPictures pictures(device_);
    if (!pictures.available()) GTEST_SKIP() << "the GPU shares no NV12 textures";
    Result<std::shared_ptr<d3d11::Device>> other = d3d11::Device::create();
    ASSERT_TRUE(other);

    // Out of arrays of larger textures, as a decoder's are: 1080 lines in 1088.
    // Two slices to each: more take a decoder.
    std::vector<VideoFrame> drawn;
    std::vector<VideoFrame> wanted;
    for (uint64_t i = 0; i < 4; ++i) {
        drawn.push_back(draw_pattern({PixelFormat::NV12, 1920, 1088}, i * 7, Timestamp{}));
        const VideoFrame::Plane planes[] = {drawn[i].plane(0), drawn[i].plane(1)};
        wanted.emplace_back(PixelFormat::NV12, 1920u, 1080u, planes, nullptr, Timestamp{});
    }
    const win::ComPtr<ID3D11Texture2D> arrays[] = {slices_of({drawn[0], drawn[1]}),
                                                   slices_of({drawn[2], drawn[3]})};
    ASSERT_TRUE(arrays[0]);
    ASSERT_TRUE(arrays[1]);

    const auto read_there = [&](const VideoFrame& picture) -> Result<VideoFrame> {
        const std::optional<SharedTexture> shared = shared_texture_of(picture);
        if (!shared) return fail(Errc::Unsupported);
        EXPECT_EQ(shared->width, 1920u);
        EXPECT_EQ(shared->height, 1080u);
        win::ComPtr<ID3D11Texture2D> opened;
        if (FAILED((*other)->get()->OpenSharedResource(shared->handle, IID_PPV_ARGS(&opened))))
            return fail(Errc::Unavailable);
        MutableVideoFrame memory = MutableVideoFrame::allocate(PixelFormat::NV12, 1920, 1080);
        if (Result<void> read = (*other)->read(*opened.Get(), 0, memory); !read)
            return fail(read.error());
        return std::move(memory).freeze(picture.capture_time());
    };

    // More held at once than are kept for the next, twice over: each its own
    // whatever is copied after it, and the textures given back used again.
    for (int round = 0; round < 2; ++round) {
        std::vector<VideoFrame> held;
        for (uint32_t i = 0; i < 12; ++i) {
            Result<VideoFrame> picture = pictures.copy(*arrays[i % 4 / 2].Get(), i % 2, 1920, 1080,
                                                       Timestamp{std::chrono::seconds(i)}, {});
            ASSERT_TRUE(picture);
            ASSERT_TRUE(picture->gpu());
            EXPECT_EQ(picture->capture_time(), Timestamp{std::chrono::seconds(i)});
            held.push_back(std::move(*picture));
        }
        for (uint32_t i = 0; i < 12; ++i) {
            const Result<VideoFrame> there = read_there(held[i]);
            ASSERT_TRUE(there);
            EXPECT_TRUE(same_samples(*there, wanted[i % 4])) << "picture " << i;
        }
    }
}

TEST_F(D3D11Test, OnlyASharedPictureHasATextureToOpen) {
    const VideoFrame in_memory = draw_pattern({PixelFormat::NV12, 64, 64}, 0, Timestamp{});
    EXPECT_FALSE(shared_texture_of(in_memory));
    Result<VideoFrame> uploaded = d3d11::upload(device_, in_memory);
    ASSERT_TRUE(uploaded);
    EXPECT_FALSE(shared_texture_of(*uploaded));
}

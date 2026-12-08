// Android's share paths, timed on the device: the screen's RGBA picture in an
// AHardwareBuffer made smaller on the GPU for a smaller layer (GpuScaler, through
// FrameScaler) and what the same costs on the CPU where the GPU cannot; MediaCodec
// encoding from the GPU's memory and from memory, and decoding what it made into
// either; what a phone decodes by the size it is sent; and a share in two layers
// at once, each layer's encoder on a thread of its own as each layer's publisher
// encodes, against one alone.
//
// Encoding and decoding are timed a picture at a time, as the engine hands them:
// each call waits for its own frame or picture to come out, so what is timed is
// MediaCodec's latency, not what the hardware could do with several in flight.
//
// From a release build, on the device adb sees:
//
//   cmake --preset android -DCMAKE_BUILD_TYPE=Release -DRATCAST_BUILD_BENCH=ON
//   cmake --build build/android --target bench_android
//   adb push build/android/bin/bench_android /data/local/tmp/ratcast/
//   adb shell 'cd /data/local/tmp/ratcast && LD_LIBRARY_PATH=. ./bench_android'
//
// (the shared libraries beside it are those ctest pushes there for the tests).

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include "android/hardware_picture.h"
#include "ratcast/engine/video_codec.h"
#include "ratcast/engine/video_convert.h"
#include "ratcast/engine/video_frame.h"

using namespace ratcast;
using namespace std::chrono_literals;

namespace {

using Steady = std::chrono::steady_clock;

constexpr int kWarmup = 20;
constexpr int kMeasured = 120;
/// Pictures cycled through, each a little different, as a screen's few
/// buffers are.
constexpr int kPictures = 4;

/// The phone's screen on its side, as shared, and a layer of 720 lines of it.
constexpr uint32_t kScreenWidth = 2400;
constexpr uint32_t kScreenHeight = 1080;
constexpr uint32_t kLayerWidth = 1600;
constexpr uint32_t kLayerHeight = 720;

/// The screen's colours, and what a picture in memory is converted into.
constexpr ColorSpace kScreenColors{ColorMatrix::BT601, ColorRange::Full};
constexpr ColorSpace kMemoryColors{ColorMatrix::BT601, ColorRange::Limited};

double ms_since(Steady::time_point start) {
    return std::chrono::duration<double, std::milli>(Steady::now() - start).count();
}

/// Times taken, their mean and the time nine in ten took no more than.
class Times {
public:
    void add(double ms) { times_.push_back(ms); }
    double mean() const {
        double sum = 0;
        for (const double t : times_) sum += t;
        return times_.empty() ? 0 : sum / double(times_.size());
    }
    double p90() const {
        if (times_.empty()) return 0;
        std::vector<double> sorted = times_;
        const auto at = sorted.begin() + ptrdiff_t(sorted.size() * 9 / 10);
        std::nth_element(sorted.begin(), at, sorted.end());
        return *at;
    }

private:
    std::vector<double> times_;
};

/// An RGBA picture as a screen's might be: bands, and stripes like text,
/// shifted by `n` so that no two are alike.
VideoFrame screen_picture(uint32_t width, uint32_t height, int n) {
    MutableVideoFrame frame = MutableVideoFrame::allocate(PixelFormat::RGBA, width, height);
    for (uint32_t y = 0; y < height; ++y) {
        uint8_t* row = frame.plane(0).data + y * frame.plane(0).stride;
        for (uint32_t x = 0; x < width; ++x) {
            const uint32_t shifted = x + uint32_t(n) * 7;
            row[x * 4 + 0] = uint8_t((shifted / 3) ^ (y / 5));
            row[x * 4 + 1] = uint8_t(y * 255 / height);
            row[x * 4 + 2] = (shifted / 8) % 2 ? 230 : 30;
            row[x * 4 + 3] = 255;
        }
    }
    return std::move(frame).freeze(Timestamp{std::chrono::milliseconds(16 * n)}, kScreenColors);
}

/// kPictures screen pictures in AHardwareBuffers, as the screen's come.
std::vector<VideoFrame> on_gpu(uint32_t width, uint32_t height) {
    std::vector<VideoFrame> pictures;
    for (int i = 0; i < kPictures; ++i) {
        Result<VideoFrame> uploaded = android::upload(screen_picture(width, height, i));
        if (!uploaded) {
            std::printf("  no picture in GPU memory: %s\n", to_string(uploaded.error()));
            return {};
        }
        pictures.push_back(std::move(*uploaded));
    }
    return pictures;
}

/// kPictures NV12 pictures in memory, as a camera's or a file's come.
std::vector<VideoFrame> in_memory(uint32_t width, uint32_t height) {
    std::vector<VideoFrame> pictures;
    for (int i = 0; i < kPictures; ++i) {
        Result<VideoFrame> nv12 =
            convert_frame(screen_picture(width, height, i), PixelFormat::NV12, kMemoryColors);
        if (nv12) pictures.push_back(std::move(*nv12));
    }
    return pictures;
}

// ── Making a picture smaller ────────────────────────────────────────────────

void shrink_on_gpu(uint32_t width, uint32_t height) {
    const std::vector<VideoFrame> pictures = on_gpu(kScreenWidth, kScreenHeight);
    if (pictures.empty()) return;
    FrameScaler scaler;
    Times times;
    bool on_the_gpu = false;
    for (int i = 0; i < kWarmup + kMeasured; ++i) {
        const auto start = Steady::now();
        Result<VideoFrame> smaller = scaler.scale(pictures[i % kPictures], width, height);
        const double took = ms_since(start);
        if (smaller && !smaller->empty()) on_the_gpu = smaller->gpu() != nullptr;
        if (i >= kWarmup) times.add(took);
    }
    std::printf("  GPU, the screen %ux%u into %ux%u      %6.2f ms (p90 %6.2f)%s\n", kScreenWidth,
                kScreenHeight, width, height, times.mean(), times.p90(),
                on_the_gpu ? "" : "  (came back in memory)");
}

/// What FrameScaler does where the GPU cannot: the picture read out, made NV12,
/// then made smaller by libswscale.
void shrink_on_cpu_from_gpu(uint32_t width, uint32_t height) {
    const std::vector<VideoFrame> pictures = on_gpu(kScreenWidth, kScreenHeight);
    if (pictures.empty()) return;
    FrameScaler scaler;
    Times all, read, converted, shrunk;
    for (int i = 0; i < kWarmup + kMeasured; ++i) {
        const auto start = Steady::now();
        Result<VideoFrame> out = download_frame(pictures[i % kPictures]);
        const auto read_at = Steady::now();
        if (out) out = convert_frame(*out, PixelFormat::NV12, out->color_space());
        const auto converted_at = Steady::now();
        if (out) out = scaler.scale(*out, width, height);
        if (!out) {
            std::printf("  CPU, from the GPU's memory: failed, %s\n", to_string(out.error()));
            return;
        }
        if (i < kWarmup) continue;
        const auto ms = [](auto from, auto to) {
            return std::chrono::duration<double, std::milli>(to - from).count();
        };
        all.add(ms_since(start));
        read.add(ms(start, read_at));
        converted.add(ms(read_at, converted_at));
        shrunk.add(ms_since(converted_at));
    }
    std::printf(
        "  CPU, the same where the GPU cannot   %6.2f ms (p90 %6.2f): read out %.2f, "
        "RGBA -> NV12 %.2f, made smaller %.2f\n",
        all.mean(), all.p90(), read.mean(), converted.mean(), shrunk.mean());
}

void shrink_in_memory(uint32_t from_width, uint32_t from_height, uint32_t width, uint32_t height) {
    const std::vector<VideoFrame> pictures = in_memory(from_width, from_height);
    if (pictures.empty()) return;
    FrameScaler scaler;
    Times times;
    for (int i = 0; i < kWarmup + kMeasured; ++i) {
        const auto start = Steady::now();
        (void)scaler.scale(pictures[i % kPictures], width, height);
        if (i >= kWarmup) times.add(ms_since(start));
    }
    std::printf("  CPU, NV12 in memory %ux%u into %ux%u  %6.2f ms (p90 %6.2f)\n", from_width,
                from_height, width, height, times.mean(), times.p90());
}

// ── Encoding and decoding ───────────────────────────────────────────────────

/// MediaCodec's encoder for `codec` alone (no software one in its place), for
/// pictures in the GPU's memory if `gpu`.
std::unique_ptr<VideoEncoder> hardware_encoder(Codec codec, uint32_t width, uint32_t height,
                                               uint32_t bitrate, bool gpu) {
    VideoEncoderConfig config;
    config.codec = codec;
    config.width = width;
    config.height = height;
    config.bitrate = bitrate;
    config.color_space = gpu ? kScreenColors : kMemoryColors;
    config.allow_software = false;
    if (gpu) config.device = android::hardware_buffer_device();
    Result<std::unique_ptr<VideoEncoder>> encoder = open_video_encoder(config);
    return encoder ? std::move(*encoder) : nullptr;
}

/// `pictures` encoded one after another, then what came of them decoded, into
/// memory and into the GPU's memory (where the app's view draws them).
void encode_and_decode(const std::string& label, Codec codec,
                       const std::vector<VideoFrame>& pictures, uint32_t bitrate, bool gpu) {
    if (pictures.empty()) return;
    std::unique_ptr<VideoEncoder> encoder =
        hardware_encoder(codec, pictures[0].width(), pictures[0].height(), bitrate, gpu);
    if (!encoder) {
        std::printf("  %-38s no hardware encoder\n", label.c_str());
        return;
    }
    std::vector<EncodedFrame> frames;
    const auto keep = [&](EncodedVideo&& made) {
        frames.push_back({made.info, std::move(made.payload).freeze()});
    };
    Times encoding;
    for (int i = 0; i < kWarmup + kMeasured; ++i) {
        const auto start = Steady::now();
        (void)encoder->encode(pictures[i % kPictures], i == 0, keep);
        if (i >= kWarmup) encoding.add(ms_since(start));
    }
    (void)encoder->flush(keep);
    std::printf("  %-38s encode %6.2f ms (p90 %6.2f)", label.c_str(), encoding.mean(),
                encoding.p90());

    for (const bool into_gpu : {false, true}) {
        Result<std::unique_ptr<VideoDecoder>> decoder =
            open_video_decoder({.codec = codec, .codec_config = {}, .gpu = into_gpu});
        if (!decoder) continue;
        Times decoding;
        size_t pictures_out = 0;
        for (size_t i = 0; i < frames.size(); ++i) {
            const auto start = Steady::now();
            (void)(*decoder)->decode(frames[i], [&](VideoFrame&&) { ++pictures_out; });
            if (i >= size_t(kWarmup)) decoding.add(ms_since(start));
        }
        std::printf("   decode into %s %6.2f ms (p90 %6.2f)%s", into_gpu ? "GPU memory" : "memory",
                    decoding.mean(), decoding.p90(),
                    pictures_out + 2 < frames.size() ? " (pictures missing)" : "");
    }
    std::printf("\n");
}

// ── A share in layers ───────────────────────────────────────────────────────

void one_layer(Codec codec) {
    const std::vector<VideoFrame> pictures = on_gpu(kScreenWidth, kScreenHeight);
    std::unique_ptr<VideoEncoder> encoder =
        hardware_encoder(codec, kScreenWidth, kScreenHeight, 8'000'000, true);
    if (pictures.empty() || !encoder) return;
    Times times;
    for (int i = 0; i < kMeasured; ++i) {
        const auto start = Steady::now();
        (void)encoder->encode(pictures[i % kPictures], i == 0, [](EncodedVideo&&) {});
        times.add(ms_since(start));
    }
    (void)encoder->flush([](EncodedVideo&&) {});
    std::printf("  %-6s one layer  %ux%u               %6.2f ms a picture (p90 %6.2f)\n",
                to_string(codec), kScreenWidth, kScreenHeight, times.mean(), times.p90());
}

void two_layers(Codec codec) {
    const std::vector<VideoFrame> pictures = on_gpu(kScreenWidth, kScreenHeight);
    std::unique_ptr<VideoEncoder> big =
        hardware_encoder(codec, kScreenWidth, kScreenHeight, 8'000'000, true);
    std::unique_ptr<VideoEncoder> small =
        hardware_encoder(codec, kLayerWidth, kLayerHeight, 4'000'000, true);
    if (pictures.empty() || !big || !small) {
        std::printf("  %-6s two layers: no two hardware encoders at once\n", to_string(codec));
        return;
    }
    Times big_times, small_times, shrinking, small_encoding;
    std::thread big_layer([&] {
        for (int i = 0; i < kMeasured; ++i) {
            const auto start = Steady::now();
            (void)big->encode(pictures[i % kPictures], i == 0, [](EncodedVideo&&) {});
            big_times.add(ms_since(start));
        }
        (void)big->flush([](EncodedVideo&&) {});
    });
    std::thread small_layer([&] {
        FrameScaler scaler;
        for (int i = 0; i < kMeasured; ++i) {
            const auto start = Steady::now();
            Result<VideoFrame> smaller =
                scaler.scale(pictures[i % kPictures], kLayerWidth, kLayerHeight);
            const auto shrunk_at = Steady::now();
            if (smaller && !smaller->empty())
                (void)small->encode(*smaller, i == 0, [](EncodedVideo&&) {});
            small_times.add(ms_since(start));
            shrinking.add(std::chrono::duration<double, std::milli>(shrunk_at - start).count());
            small_encoding.add(ms_since(shrunk_at));
        }
        (void)small->flush([](EncodedVideo&&) {});
    });
    big_layer.join();
    small_layer.join();
    std::printf("  %-6s two layers %ux%u               %6.2f ms a picture (p90 %6.2f)\n",
                to_string(codec), kScreenWidth, kScreenHeight, big_times.mean(), big_times.p90());
    std::printf(
        "  %-6s            and %ux%u            %6.2f ms a picture (p90 %6.2f): "
        "made smaller %.2f, encoded %.2f\n",
        "", kLayerWidth, kLayerHeight, small_times.mean(), small_times.p90(), shrinking.mean(),
        small_encoding.mean());
}

}  // namespace

int main() {
    std::printf("Per picture, %d measured after %d to settle.\n", kMeasured, kWarmup);

    std::printf("\nThe screen made smaller for a smaller layer:\n");
    shrink_on_gpu(kLayerWidth, kLayerHeight);
    shrink_on_gpu(kScreenWidth / 2, kScreenHeight / 2);
    shrink_on_cpu_from_gpu(kLayerWidth, kLayerHeight);
    shrink_in_memory(1920, 1080, 1280, 720);

    std::printf("\nMediaCodec, a picture at a time (each call waits for its frame):\n");
    for (const Codec codec : {Codec::H265, Codec::H264}) {
        const std::string name = to_string(codec);
        encode_and_decode(name + " the screen, from the GPU", codec,
                          on_gpu(kScreenWidth, kScreenHeight), 8'000'000, true);
        encode_and_decode(name + " a layer 1600x720, from the GPU", codec,
                          on_gpu(kLayerWidth, kLayerHeight), 4'000'000, true);
        encode_and_decode(name + " 1920x1080, from memory", codec, in_memory(1920, 1080), 8'000'000,
                          false);
        encode_and_decode(name + " 2560x1440, from memory", codec, in_memory(2560, 1440),
                          12'000'000, false);
        encode_and_decode(name + " 3840x2160, from memory", codec, in_memory(3840, 2160),
                          20'000'000, false);
    }

    std::printf("\nA share of the screen, in one layer and in two at once:\n");
    for (const Codec codec : {Codec::H265, Codec::H264}) {
        one_layer(codec);
        two_layers(codec);
    }
    return 0;
}

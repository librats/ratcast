// pipewire::Capture against a stand-in screen on the user's PipeWire daemon:
// pictures arrive converted, cropped, at the size of the moment and no faster
// than asked, and the capture ends when the node goes. Skipped where there is
// no PipeWire (CI) — the portal in front of it has tests of its own.

#include "linux/pipewire_capture.h"

#include <gtest/gtest.h>

#include <chrono>
#include <condition_variable>
#include <cstring>
#include <functional>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

#include "ratcast/engine/pattern_source.h"
#include "ratcast/engine/video_codec.h"
#include "ratcast/engine/video_convert.h"
#include "test_video_node.h"

#ifdef RATCAST_TESTS_WITH_GBM
#include <algorithm>
#include <atomic>

#include "linux/dma_buf.h"
#include "linux/vaapi.h"
#endif

using namespace ratcast;
using namespace std::chrono_literals;
using test::TestVideoNode;

namespace {

constexpr auto kPatience = 5s;

/// What a capture handed out, for the test thread to wait on.
class Received {
public:
    void add(VideoFrame picture) {
        std::lock_guard lock(mutex_);
        pictures_.push_back(std::move(picture));
        changed_.notify_all();
    }
    void end(Result<void> outcome) {
        std::lock_guard lock(mutex_);
        outcome_ = outcome;
        changed_.notify_all();
    }

    VideoSource::Sink sink() {
        return [this](VideoFrame picture) { add(std::move(picture)); };
    }
    VideoSource::EndHandler ended() {
        return [this](Result<void> outcome) { end(outcome); };
    }

    /// The first picture `match` accepts, waiting for it while `poke` runs
    /// every 10 ms (a node sends only when told to).
    std::optional<VideoFrame> wait_for(const std::function<bool(const VideoFrame&)>& match,
                                       const std::function<void()>& poke) {
        const auto deadline = std::chrono::steady_clock::now() + kPatience;
        std::unique_lock lock(mutex_);
        for (size_t seen = 0;;) {
            for (; seen < pictures_.size(); ++seen) {
                if (match(pictures_[seen])) return pictures_[seen];
            }
            if (std::chrono::steady_clock::now() > deadline) return std::nullopt;
            lock.unlock();
            poke();
            lock.lock();
            changed_.wait_for(lock, 10ms);
        }
    }

    std::optional<Result<void>> wait_for_end() {
        std::unique_lock lock(mutex_);
        changed_.wait_for(lock, kPatience, [&] { return outcome_.has_value(); });
        return outcome_;
    }

    size_t count() {
        std::lock_guard lock(mutex_);
        return pictures_.size();
    }

    bool has_ended() {
        std::lock_guard lock(mutex_);
        return outcome_.has_value();
    }

private:
    std::mutex mutex_;
    std::condition_variable changed_;
    std::vector<VideoFrame> pictures_;
    std::optional<Result<void>> outcome_;
};

VideoFrame screen(uint32_t width, uint32_t height, Timestamp stamp) {
    return draw_pattern({PixelFormat::BGRA, width, height}, 0, stamp);
}

class PipeWireCaptureTest : public ::testing::Test {
protected:
    void SetUp() override {
        node_ = TestVideoNode::create(320, 240);
        if (!node_) GTEST_SKIP() << "no PipeWire daemon here";
    }

    std::unique_ptr<pipewire::Capture> capture(PixelFormat format, uint32_t max_rate = 0) {
        pipewire::CaptureConfig config;
        config.node = node_->node_id();
        config.format = format;
        config.max_frame_rate = max_rate;
        return std::make_unique<pipewire::Capture>(config);
    }

    /// Show `picture` until a picture of `width` x `height` comes out.
    std::optional<VideoFrame> capture_one(Received& received, const VideoFrame& picture,
                                          uint32_t width, uint32_t height,
                                          std::optional<TestVideoNode::Crop> crop = {}) {
        return received.wait_for(
            [&](const VideoFrame& p) { return p.width() == width && p.height() == height; },
            [&] { node_->show(picture, crop); });
    }

    std::unique_ptr<TestVideoNode> node_;
};

}  // namespace

TEST_F(PipeWireCaptureTest, PicturesComeConvertedIntoTheFormatAskedFor) {
    for (PixelFormat format : {PixelFormat::NV12, PixelFormat::I420, PixelFormat::BGRA}) {
        Received received;
        auto source = capture(format);
        ASSERT_TRUE(source->start(received.sink(), received.ended()));

        const Timestamp stamp{1234s};
        std::optional<VideoFrame> picture =
            capture_one(received, screen(320, 240, stamp), 320, 240);
        ASSERT_TRUE(picture) << "no picture in " << int(format);
        EXPECT_EQ(picture->format(), format);
        EXPECT_EQ(read_timestamp(*picture), stamp);
        EXPECT_EQ(picture->color_space(), ColorSpace{});
    }
}

TEST_F(PipeWireCaptureTest, CropsAsTheMetadataSays) {
    Received received;
    auto source = capture(PixelFormat::BGRA);
    ASSERT_TRUE(source->start(received.sink(), received.ended()));

    const VideoFrame full = screen(320, 240, Timestamp{1s});
    std::optional<VideoFrame> picture =
        capture_one(received, full, 200, 100, TestVideoNode::Crop{16, 8, 200, 100});
    ASSERT_TRUE(picture);
    for (uint32_t y = 0; y < 100; y += 33) {
        EXPECT_EQ(
            std::memcmp(picture->plane(0).data + y * picture->plane(0).stride,
                        full.plane(0).data + (y + 8) * full.plane(0).stride + 16 * 4, 200 * 4),
            0)
            << "row " << y;
    }
}

TEST_F(PipeWireCaptureTest, YuvPicturesHaveEvenSizes) {
    Received received;
    auto source = capture(PixelFormat::NV12);
    ASSERT_TRUE(source->start(received.sink(), received.ended()));
    node_->resize(321, 241);
    EXPECT_TRUE(capture_one(received, screen(321, 241, Timestamp{1s}), 320, 240));
}

TEST_F(PipeWireCaptureTest, FollowsTheNodeThroughAResize) {
    Received received;
    auto source = capture(PixelFormat::I420);
    ASSERT_TRUE(source->start(received.sink(), received.ended()));
    ASSERT_TRUE(capture_one(received, screen(320, 240, Timestamp{1s}), 320, 240));

    node_->resize(640, 360);
    std::optional<VideoFrame> bigger =
        capture_one(received, screen(640, 360, Timestamp{2s}), 640, 360);
    ASSERT_TRUE(bigger);
    EXPECT_EQ(read_timestamp(*bigger), Timestamp{2s});
}

TEST_F(PipeWireCaptureTest, EndsWhenTheNodeGoes) {
    Received received;
    auto source = capture(PixelFormat::NV12);
    ASSERT_TRUE(source->start(received.sink(), received.ended()));
    ASSERT_TRUE(capture_one(received, screen(320, 240, Timestamp{1s}), 320, 240));

    node_.reset();  // the window closed
    std::optional<Result<void>> outcome = received.wait_for_end();
    ASSERT_TRUE(outcome) << "the capture did not notice";
    EXPECT_TRUE(*outcome);
}

TEST_F(PipeWireCaptureTest, ANodeThatIsNotThereEndsTheCapture) {
    Received received;
    pipewire::CaptureConfig config;
    config.node = 0x7FFF'FFF0;  // no such node
    pipewire::Capture source(config);
    ASSERT_TRUE(source.start(received.sink(), received.ended()));
    std::optional<Result<void>> outcome = received.wait_for_end();
    ASSERT_TRUE(outcome);
    ASSERT_FALSE(*outcome);
    EXPECT_EQ(outcome->error(), Errc::Unavailable);
}

TEST_F(PipeWireCaptureTest, KeepsToTheMaximumRate) {
    Received received;
    auto source = capture(PixelFormat::NV12, 20);
    ASSERT_TRUE(source->start(received.sink(), received.ended()));
    ASSERT_TRUE(capture_one(received, screen(320, 240, Timestamp{1s}), 320, 240));

    const size_t before = received.count();
    const VideoFrame picture = screen(320, 240, Timestamp{2s});
    const auto until = std::chrono::steady_clock::now() + 1s;
    while (std::chrono::steady_clock::now() < until) {  // ~100 pictures a second
        node_->show(picture);
        std::this_thread::sleep_for(10ms);
    }
    const size_t delivered = received.count() - before;
    EXPECT_GE(delivered, 15u);
    EXPECT_LE(delivered, 22u);
}

TEST_F(PipeWireCaptureTest, StopsAndStartsAgain) {
    Received first;
    Received second;  // both outlive the source
    auto source = capture(PixelFormat::NV12);
    ASSERT_TRUE(source->start(first.sink(), first.ended()));
    EXPECT_FALSE(source->start(first.sink(), first.ended()));  // already running
    ASSERT_TRUE(capture_one(first, screen(320, 240, Timestamp{1s}), 320, 240));

    source->stop();
    const size_t delivered = first.count();
    for (int i = 0; i < 10; ++i) {
        node_->show(screen(320, 240, Timestamp{2s}));
        std::this_thread::sleep_for(10ms);
    }
    EXPECT_EQ(first.count(), delivered);
    EXPECT_FALSE(first.has_ended());  // stopping is not ending

    ASSERT_TRUE(source->start(second.sink(), second.ended()));
    EXPECT_TRUE(capture_one(second, screen(320, 240, Timestamp{3s}), 320, 240));
}

#ifdef RATCAST_TESTS_WITH_GBM

// The same against a stand-in screen that shares DMA-BUFs, as GNOME's and
// KDE's do when asked: a capture asked for GPU pictures offers the layouts
// the GPU reads, the screen fixes on one, and each picture comes NV12 in
// VA-API's memory — cropped and made smaller there, through a resize, past a
// layout that will not import — and goes into a VAAPI encoder as it is.
// Skipped where there is no VA-API device that converts pictures.

namespace {

class PipeWireGpuCaptureTest : public ::testing::Test {
protected:
    void SetUp() override {
        Result<std::shared_ptr<vaapi::Device>> device = vaapi::Device::shared();
        if (!device) GTEST_SKIP() << "no VA-API device here";
        device_ = std::move(*device);
        modifiers_ = device_->modifiers(dmabuf::kXrgb8888);
        ASSERT_FALSE(modifiers_.empty());
    }

    void open_node(bool unreadable_first = false) {
        TestVideoNode::Options options;
        options.modifiers = modifiers_;
        options.unreadable_first = unreadable_first;
        node_ = TestVideoNode::create(320, 240, options);
        if (!node_) GTEST_SKIP() << "no PipeWire daemon here";
    }

    std::unique_ptr<pipewire::Capture> capture() {
        pipewire::CaptureConfig config;
        config.node = node_->node_id();
        config.format = PixelFormat::NV12;
        config.max_frame_rate = 0;
        config.gpu = true;
        return std::make_unique<pipewire::Capture>(config);
    }

    /// A sink that reads each picture out of GPU memory at once — the
    /// capture's pool given back — counting those that came there.
    VideoSource::Sink reading(Received& received) {
        return [this, &received](VideoFrame picture) {
            if (picture.gpu() && picture.gpu()->device() == device_) ++on_gpu_;
            Result<VideoFrame> read = download_frame(picture);
            if (read) received.add(std::move(*read));
        };
    }

    std::optional<VideoFrame> capture_one(Received& received, const VideoFrame& picture,
                                          uint32_t width, uint32_t height,
                                          std::optional<TestVideoNode::Crop> crop = {}) {
        return received.wait_for(
            [&](const VideoFrame& p) { return p.width() == width && p.height() == height; },
            [&] { node_->show(picture, crop); });
    }

    std::shared_ptr<vaapi::Device> device_;
    std::vector<uint64_t> modifiers_;
    std::unique_ptr<TestVideoNode> node_;
    std::atomic<int> on_gpu_{0};
};

}  // namespace

TEST_F(PipeWireGpuCaptureTest, AScreensDmaBufsComeInGpuMemory) {
    open_node();
    Received received;
    auto source = capture();
    ASSERT_TRUE(source->start(reading(received), received.ended()));
    const Timestamp stamp{1234s};
    std::optional<VideoFrame> picture = capture_one(received, screen(320, 240, stamp), 320, 240);
    ASSERT_TRUE(picture);
    EXPECT_GT(on_gpu_.load(), 0);
    EXPECT_EQ(picture->format(), PixelFormat::NV12);
    EXPECT_EQ(picture->color_space(), ColorSpace{});
    EXPECT_EQ(read_timestamp(*picture), stamp);
    const std::vector<uint64_t> fixed = node_->fixed();
    ASSERT_FALSE(fixed.empty());
    EXPECT_NE(std::ranges::find(modifiers_, fixed.front()), modifiers_.end());
}

TEST_F(PipeWireGpuCaptureTest, CropsAndMakesSmallerOnTheGpu) {
    open_node();
    Received received;
    auto source = capture();
    ASSERT_TRUE(source->start(reading(received), received.ended()));

    const VideoFrame full = screen(320, 240, Timestamp{1s});
    std::optional<VideoFrame> part =
        capture_one(received, full, 200, 100, TestVideoNode::Crop{16, 8, 200, 100});
    ASSERT_TRUE(part);
    const VideoFrame::Plane shown{full.plane(0).data + 8 * full.plane(0).stride + 16 * 4,
                                  full.plane(0).stride};
    Result<VideoFrame> cpu =
        convert_frame(VideoFrame(PixelFormat::BGRA, 200, 100, {&shown, 1}, nullptr, Timestamp{}),
                      PixelFormat::NV12);
    ASSERT_TRUE(cpu);
    for (uint32_t y = 0; y < 100; y += 7) {  // luma: the GPU's within rounding
        for (uint32_t x = 0; x < 200; ++x) {
            const int got = part->plane(0).data[y * part->plane(0).stride + x];
            const int wanted = cpu->plane(0).data[y * cpu->plane(0).stride + x];
            ASSERT_NEAR(got, wanted, 3) << "at " << x << "," << y;
        }
    }

    source->limit_size(120);  // drawn smaller by the GPU, not after
    EXPECT_TRUE(capture_one(received, full, 160, 120));
    EXPECT_GT(on_gpu_.load(), 1);
}

TEST_F(PipeWireGpuCaptureTest, FollowsTheScreenThroughAResize) {
    open_node();
    Received received;
    auto source = capture();
    ASSERT_TRUE(source->start(reading(received), received.ended()));
    ASSERT_TRUE(capture_one(received, screen(320, 240, Timestamp{1s}), 320, 240));

    node_->resize(640, 360);
    std::optional<VideoFrame> bigger =
        capture_one(received, screen(640, 360, Timestamp{2s}), 640, 360);
    ASSERT_TRUE(bigger);
    EXPECT_EQ(read_timestamp(*bigger), Timestamp{2s});
}

TEST_F(PipeWireGpuCaptureTest, ALayoutThatWillNotImportIsAskedForNoMore) {
    open_node(true);
    Received received;
    auto source = capture();
    ASSERT_TRUE(source->start(reading(received), received.ended()));
    std::optional<VideoFrame> picture =
        capture_one(received, screen(320, 240, Timestamp{3s}), 320, 240);
    ASSERT_TRUE(picture) << "no layout agreed on after the first";
    EXPECT_EQ(read_timestamp(*picture), Timestamp{3s});
    const std::vector<uint64_t> fixed = node_->fixed();
    ASSERT_GE(fixed.size(), 2u);
    EXPECT_NE(fixed[1], fixed[0]) << "the layout refused was offered again";
}

TEST_F(PipeWireGpuCaptureTest, AnEncoderTakesTheScreenWhereItIs) {
    open_node();
    std::mutex mutex;
    std::condition_variable came;
    VideoFrame kept;
    auto source = capture();
    ASSERT_TRUE(source->start(
        [&](VideoFrame picture) {
            std::lock_guard lock(mutex);
            if (kept.empty() && picture.gpu()) kept = std::move(picture);
            came.notify_all();
        },
        {}));
    const Timestamp stamp{77s};
    {
        std::unique_lock lock(mutex);
        for (int i = 0; i < 200 && kept.empty(); ++i) {
            lock.unlock();
            node_->show(screen(320, 240, stamp));
            lock.lock();
            came.wait_for(lock, 10ms);
        }
    }
    source->stop();
    ASSERT_FALSE(kept.empty());

    VideoEncoderConfig config;
    config.codec = Codec::H264;
    config.encoder = "h264_vaapi";
    config.width = 320;
    config.height = 240;
    config.bitrate = 2'000'000;
    config.device = kept.gpu()->device();
    Result<std::unique_ptr<VideoEncoder>> encoder = open_video_encoder(config);
    if (!encoder) GTEST_SKIP() << "no H.264 VAAPI encoder here";
    EXPECT_TRUE((*encoder)->info().gpu_input);
    std::vector<EncodedVideo> frames;
    ASSERT_TRUE(
        (*encoder)->encode(kept, true, [&](EncodedVideo&& v) { frames.push_back(std::move(v)); }));
    ASSERT_EQ(frames.size(), 1u);
    Result<std::unique_ptr<VideoDecoder>> decoder = open_video_decoder({Codec::H264, {}});
    ASSERT_TRUE(decoder);
    std::optional<Timestamp> decoded;
    const EncodedFrame frame{frames[0].info, Buffer::copy_of(frames[0].payload.bytes())};
    ASSERT_TRUE((*decoder)->decode(frame, [&](VideoFrame&& p) { decoded = read_timestamp(p); }));
    EXPECT_EQ(decoded, stamp);
}

#endif  // RATCAST_TESTS_WITH_GBM

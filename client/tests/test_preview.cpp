// A sender's preview of what it shares: small, of the size it is shown at, all
// the pictures or as few as asked, none twice, and none at all while nobody
// looks.

#include "ratcast/client/preview.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

#include "ratcast/engine/pattern_source.h"
#include "ratcast/engine/video_convert.h"

using namespace ratcast;
using namespace std::chrono_literals;

namespace {

/// What a preview showed.
class Shown {
public:
    VideoSource::Sink sink() {
        return [this](VideoFrame picture) {
            std::lock_guard lock(mutex_);
            pictures_.push_back(std::move(picture));
        };
    }
    size_t count() {
        std::lock_guard lock(mutex_);
        return pictures_.size();
    }
    VideoFrame last() {
        std::lock_guard lock(mutex_);
        return pictures_.empty() ? VideoFrame{} : pictures_.back();
    }
    /// Until `n` have been shown, or a while has passed.
    bool reach(size_t n) {
        const auto deadline = std::chrono::steady_clock::now() + 5s;
        while (count() < n) {
            if (std::chrono::steady_clock::now() > deadline) return false;
            std::this_thread::sleep_for(1ms);
        }
        return true;
    }

private:
    std::mutex mutex_;
    std::vector<VideoFrame> pictures_;
};

VideoFrame picture(Timestamp at, uint32_t width = 64, uint32_t height = 64) {
    return draw_pattern({PixelFormat::NV12, width, height}, 0, at);
}

/// A picture of one grey, of any size: the pattern needs 64 pixels each way.
VideoFrame plain(Timestamp at, uint32_t width, uint32_t height) {
    MutableVideoFrame frame = MutableVideoFrame::allocate(PixelFormat::NV12, width, height);
    for (size_t i = 0; i < 2; ++i) {
        for (size_t y = 0; y < plane_rows(frame.format(), i, height); ++y) {
            std::fill_n(frame.plane(i).data + y * frame.plane(i).stride,
                        plane_row_bytes(frame.format(), i, width), uint8_t{128});
        }
    }
    return std::move(frame).freeze(at);
}

}  // namespace

TEST(Preview, ShowsAtMostItsFrameRate) {
    Preview preview({.frame_rate = 15});
    Shown shown;
    preview.set_sink(shown.sink());
    // 60 a second for two seconds: every fourth shown, the rest passed over.
    constexpr Duration kApart{16'667};
    for (int i = 0; i < 120; ++i) {
        preview.take(picture(Timestamp{10s} + i * kApart));
        if (i % 4 == 0) {
            ASSERT_TRUE(shown.reach(size_t(i / 4 + 1))) << i;
        }
    }
    std::this_thread::sleep_for(20ms);
    EXPECT_EQ(shown.count(), 30u);
}

TEST(Preview, ShowsEveryPictureUnlessLimited) {
    Preview preview;
    Shown shown;
    preview.set_sink(shown.sink());
    // As they come from a screen: early and late, none left out for it.
    constexpr Duration kApart{16'667};
    Timestamp at{10s};
    for (int i = 0; i < 60; ++i) {
        at += i % 2 == 0 ? kApart - 5ms : kApart + 5ms;
        preview.take(picture(at));
        ASSERT_TRUE(shown.reach(size_t(i + 1))) << i;
    }

    // Limited as it goes, and no longer.
    preview.set_frame_rate(15);
    for (int i = 0; i < 60; ++i) {
        at += kApart;
        preview.take(picture(at));
        if (i % 4 == 0) {
            ASSERT_TRUE(shown.reach(size_t(60 + i / 4 + 1))) << i;
        }
    }
    std::this_thread::sleep_for(20ms);
    EXPECT_EQ(shown.count(), 75u);
    preview.set_frame_rate(0);
    for (int i = 0; i < 10; ++i) {
        at += kApart;
        preview.take(picture(at));
        ASSERT_TRUE(shown.reach(size_t(75 + i + 1))) << i;
    }
}

TEST(Preview, ShowsThePictureTheSizeItIsSeen) {
    if (const auto probe = FrameScaler{}.scale(picture(Timestamp{1s}), 32, 32);
        !probe && probe.error() == Errc::Unavailable) {
        GTEST_SKIP() << "no FFmpeg here: made smaller by whole factors only";
    }
    Preview preview({.max_width = 320, .max_height = 320});
    Shown shown;
    preview.set_sink(shown.sink());
    struct {
        PictureSize from, to;
    } const sizes[] = {
        {{1920, 1080}, {320, 180}}, {{1366, 768}, {320, 180}}, {{3440, 1440}, {320, 134}},
        {{1080, 1920}, {180, 320}}, {{800, 600}, {320, 240}},  {{1000, 1000}, {320, 320}},
        {{4000, 2}, {320, 2}},      {{320, 200}, {320, 200}},
    };
    size_t n = 0;
    for (const auto& size : sizes) {
        ++n;
        const Timestamp at{n * 1s};
        const auto [width, height] = size.from;
        preview.take(std::min(width, height) < 64 ? plain(at, width, height)
                                                  : picture(at, width, height));
        ASSERT_TRUE(shown.reach(n)) << size.from.width << "x" << size.from.height;
        EXPECT_EQ(shown.last().width(), size.to.width)
            << size.from.width << "x" << size.from.height;
        EXPECT_EQ(shown.last().height(), size.to.height)
            << size.from.width << "x" << size.from.height;
    }

    // Seen larger: the next picture is.
    preview.set_size(480, 480);
    preview.take(picture(Timestamp{(n + 1) * 1s}, 1920, 1080));
    ASSERT_TRUE(shown.reach(n + 1));
    EXPECT_EQ(shown.last().width(), 480u);
    EXPECT_EQ(shown.last().height(), 270u);
}

TEST(Preview, ShowsNoPictureTwice) {
    Preview preview;
    Shown shown;
    preview.set_sink(shown.sink());
    const auto still = [](Timestamp at) {
        VideoFrame same = picture(Timestamp{1s});
        same.set_capture_time(at);
        return same;
    };
    preview.take(still(Timestamp{1s}));
    ASSERT_TRUE(shown.reach(1));
    preview.take(still(Timestamp{2s}));
    std::this_thread::sleep_for(20ms);
    EXPECT_EQ(shown.count(), 1u) << "the same again";
    preview.take(picture(Timestamp{3s}));
    ASSERT_TRUE(shown.reach(2)) << "another";

    // A view that has shown nothing yet is given it all the same.
    preview.take(still(Timestamp{4s}));
    ASSERT_TRUE(shown.reach(3));
    Shown other;
    preview.set_sink(other.sink());
    preview.take(still(Timestamp{5s}));
    EXPECT_TRUE(other.reach(1));
}

TEST(Preview, ReadsAPictureOutOfGpuMemoryItself) {
    struct Gpu final : GpuDevice {
        GpuApi api() const noexcept override { return GpuApi::D3D11; }
    };
    /// One of the source's few pictures, read by whoever must.
    struct Picture final : GpuPicture {
        explicit Picture(std::thread::id& by) : read_by(by) {}
        Result<void> read(MutableVideoFrame& into) const override {
            for (size_t i = 0; i < 2; ++i) {
                for (size_t y = 0; y < plane_rows(into.format(), i, into.height()); ++y) {
                    std::fill_n(into.plane(i).data + y * into.plane(i).stride,
                                plane_row_bytes(into.format(), i, into.width()), uint8_t{128});
                }
            }
            read_by = std::this_thread::get_id();
            return {};
        }
        const std::shared_ptr<GpuDevice>& device() const noexcept override { return gpu; }
        std::shared_ptr<GpuDevice> gpu = std::make_shared<Gpu>();
        std::thread::id& read_by;
    };
    std::thread::id read_by;
    auto held = std::make_shared<Picture>(read_by);
    Preview preview;
    Shown shown;
    preview.set_sink(shown.sink());
    preview.take(VideoFrame(PixelFormat::NV12, 320, 180, held, Timestamp{1s}, ColorSpace{}));
    ASSERT_TRUE(shown.reach(1));
    EXPECT_FALSE(shown.last().gpu()) << "small enough as it is, and still read out";
    EXPECT_NE(read_by, std::thread::id{});
    EXPECT_NE(read_by, std::this_thread::get_id());
    EXPECT_EQ(held.use_count(), 1) << "back to its source, though it is still shown";
}

TEST(Preview, ShowsAPictureSmall) {
    Preview preview({.max_width = 640, .max_height = 360});
    Shown shown;
    preview.set_sink(shown.sink());
    preview.take(picture(Timestamp{1s}, 2560, 1440));
    ASSERT_TRUE(shown.reach(1));
    EXPECT_EQ(shown.last().width(), 640u);
    EXPECT_EQ(shown.last().height(), 360u);
    EXPECT_EQ(shown.last().capture_time(), Timestamp{1s});

    // One that fits already, as it is.
    const VideoFrame small = picture(Timestamp{2s}, 320, 240);
    preview.take(small);
    ASSERT_TRUE(shown.reach(2));
    EXPECT_EQ(shown.last().plane(0).data, small.plane(0).data);
}

TEST(Preview, TakesNothingWhileNobodyLooks) {
    Preview preview;
    Shown shown;
    preview.take(picture(Timestamp{1s}));
    preview.set_sink(shown.sink());
    std::this_thread::sleep_for(20ms);
    EXPECT_EQ(shown.count(), 0u) << "none kept from before";

    preview.take(picture(Timestamp{2s}));
    ASSERT_TRUE(shown.reach(1));
    preview.set_sink({});
    preview.take(picture(Timestamp{3s}));
    std::this_thread::sleep_for(20ms);
    EXPECT_EQ(shown.count(), 1u);
}

TEST(Preview, StartsAgainWithASourceOnAnotherClock) {
    Preview preview;
    Shown shown;
    preview.set_sink(shown.sink());
    preview.take(picture(Timestamp{100s}));
    ASSERT_TRUE(shown.reach(1));
    preview.take(picture(Timestamp{5s}));
    EXPECT_TRUE(shown.reach(2)) << "long before the last: shown, not waited for";
}

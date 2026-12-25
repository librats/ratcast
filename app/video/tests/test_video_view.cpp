// VideoView drawn for real and read back from windows never shown, on
// whatever the display's Qt Quick draws with (a GPU, or Mesa's software
// rasteriser; CI runs them under Xvfb). Pictures of four colours, in each
// layout and colour space, must come out in those colours, fitted and
// centred, with the rest of the window left as it was. Without a display the
// drawing tests skip: Qt's offscreen platform draws no shaders.

#include "video_view.h"

#include <gtest/gtest.h>

#include <QCoreApplication>
#include <QGuiApplication>
#include <QImage>
#include <QQuickWindow>
#include <QSGRendererInterface>

#include <cmath>
#include <cstdlib>
#include <memory>
#include <optional>
#include <thread>

#include "ratcast/engine/video_codec.h"
#include "ratcast/engine/video_convert.h"
#include "video_node.h"

using namespace ratcast;
using namespace ratcast::app;

namespace {

constexpr int kTolerance = 6;  ///< per channel, of 255: 8-bit samples, filtering

/// Top left, top right, bottom left, bottom right.
constexpr QRgb kQuadrants[4] = {qRgb(220, 30, 30), qRgb(30, 200, 60), qRgb(40, 60, 220),
                                qRgb(240, 240, 240)};

/// A picture of the four colours, one to a quadrant, in `format` and `space`.
VideoFrame quadrants(uint32_t width, uint32_t height, PixelFormat format, ColorSpace space) {
    MutableVideoFrame bgra = MutableVideoFrame::allocate(PixelFormat::BGRA, width, height);
    for (uint32_t y = 0; y < height; ++y) {
        uint8_t* row = bgra.plane(0).data + y * bgra.plane(0).stride;
        for (uint32_t x = 0; x < width; ++x) {
            const QRgb colour = kQuadrants[(y < height / 2 ? 0 : 2) + (x < width / 2 ? 0 : 1)];
            row[4 * x] = uint8_t(qBlue(colour));
            row[4 * x + 1] = uint8_t(qGreen(colour));
            row[4 * x + 2] = uint8_t(qRed(colour));
            row[4 * x + 3] = 0xFF;
        }
    }
    return convert_frame(std::move(bgra).freeze(Timestamp{}), format, space).value();
}

/// Columns a pixel wide, black and white by turns, starting black: what a
/// picture drawn a fraction of a pixel off, or scaled, blurs to grey.
VideoFrame stripes(uint32_t width, uint32_t height) {
    MutableVideoFrame bgra = MutableVideoFrame::allocate(PixelFormat::BGRA, width, height);
    for (uint32_t y = 0; y < height; ++y) {
        uint8_t* row = bgra.plane(0).data + y * bgra.plane(0).stride;
        for (uint32_t x = 0; x < width; ++x) {
            const uint8_t level = x % 2 == 0 ? 0 : 0xFF;
            row[4 * x] = row[4 * x + 1] = row[4 * x + 2] = level;
            row[4 * x + 3] = 0xFF;
        }
    }
    return convert_frame(std::move(bgra).freeze(Timestamp{}), PixelFormat::I420, {}).value();
}

::testing::AssertionResult near(QRgb actual, QRgb expected) {
    const bool close = std::abs(qRed(actual) - qRed(expected)) <= kTolerance &&
                       std::abs(qGreen(actual) - qGreen(expected)) <= kTolerance &&
                       std::abs(qBlue(actual) - qBlue(expected)) <= kTolerance;
    if (close) return ::testing::AssertionSuccess();
    return ::testing::AssertionFailure()
           << "drawn " << qRed(actual) << "," << qGreen(actual) << "," << qBlue(actual)
           << ", wanted " << qRed(expected) << "," << qGreen(expected) << "," << qBlue(expected);
}

class VideoViewTest : public ::testing::Test {
protected:
    void SetUp() override {
        window_ = std::make_unique<QQuickWindow>();
        window_->resize(128, 64);
        window_->setColor(Qt::black);
        view_ = new VideoView(window_->contentItem());
        view_->setSize(QSizeF(128, 64));
        if (draw().isNull()) GTEST_SKIP() << "Qt Quick cannot draw here";
        if (window_->rendererInterface()->graphicsApi() == QSGRendererInterface::Software) {
            GTEST_SKIP() << "Qt Quick's software renderer draws no shaders";
        }
    }

    /// `picture` handed over as a player does, from a thread of its own.
    void show(VideoFrame picture) {
        std::thread player([sink = view_->sink(), &picture] { sink(std::move(picture)); });
        player.join();
        QCoreApplication::processEvents();
    }

    QImage draw() {
        QCoreApplication::processEvents();
        return window_->grabWindow().convertToFormat(QImage::Format_RGB32);
    }

    /// What is drawn at `x`, `y` in the window's units, of which the display's
    /// scale makes more pixels than one.
    static QRgb pixel(const QImage& image, int x, int y) {
        const qreal ratio = image.devicePixelRatio();
        return image.pixel(int((x + 0.5) * ratio), int((y + 0.5) * ratio));
    }

    /// The screen's pixels to one of the window's units.
    qreal ratio() const { return window_->effectiveDevicePixelRatio(); }

    std::unique_ptr<QQuickWindow> window_;
    VideoView* view_ = nullptr;  ///< the window's
};

TEST_F(VideoViewTest, DrawsEachLayoutAndColourSpaceInItsColours) {
    for (PixelFormat format : {PixelFormat::I420, PixelFormat::NV12}) {
        for (ColorSpace space : {ColorSpace{ColorMatrix::BT709, ColorRange::Limited},
                                 ColorSpace{ColorMatrix::BT709, ColorRange::Full},
                                 ColorSpace{ColorMatrix::BT601, ColorRange::Limited},
                                 ColorSpace{ColorMatrix::BT601, ColorRange::Full}}) {
            SCOPED_TRACE(::testing::Message()
                         << "format " << int(format) << ", matrix " << int(space.matrix)
                         << ", range " << int(space.range));
            show(quadrants(64, 64, format, space));
            const QImage image = draw();
            // A square picture in a 128 x 64 window: from x 32 to 96.
            EXPECT_TRUE(near(pixel(image, 48, 16), kQuadrants[0]));
            EXPECT_TRUE(near(pixel(image, 80, 16), kQuadrants[1]));
            EXPECT_TRUE(near(pixel(image, 48, 48), kQuadrants[2]));
            EXPECT_TRUE(near(pixel(image, 80, 48), kQuadrants[3]));
            EXPECT_TRUE(near(pixel(image, 8, 32), qRgb(0, 0, 0))) << "left of the picture";
            EXPECT_TRUE(near(pixel(image, 120, 32), qRgb(0, 0, 0))) << "right of the picture";
        }
    }
    EXPECT_EQ(view_->pictureSize(), QSize(64, 64));
}

TEST_F(VideoViewTest, APictureOfAnotherShapeIsFittedAnew) {
    show(quadrants(64, 64, PixelFormat::I420, {}));
    draw();
    // Tall, and of odd size: from x 48 to 80, chroma rounded up.
    show(quadrants(31, 63, PixelFormat::NV12, {}));
    const QImage image = draw();
    EXPECT_TRUE(near(pixel(image, 54, 12), kQuadrants[0]));
    EXPECT_TRUE(near(pixel(image, 74, 12), kQuadrants[1]));
    EXPECT_TRUE(near(pixel(image, 54, 52), kQuadrants[2]));
    EXPECT_TRUE(near(pixel(image, 74, 52), kQuadrants[3]));
    EXPECT_TRUE(near(pixel(image, 40, 32), qRgb(0, 0, 0)));
    EXPECT_EQ(view_->pictureSize(), QSize(31, 63));
}

TEST_F(VideoViewTest, AResizedViewFitsThePictureAgain) {
    // Each grab of a window not on screen draws a scene graph of its own: the
    // picture is drawn again on the new one without a new picture to show.
    show(quadrants(64, 64, PixelFormat::I420, {}));
    draw();
    window_->resize(64, 128);
    view_->setSize(QSizeF(64, 128));
    const QImage image = draw();
    // Now from y 32 to 96.
    EXPECT_TRUE(near(pixel(image, 16, 48), kQuadrants[0]));
    EXPECT_TRUE(near(pixel(image, 48, 80), kQuadrants[3]));
    EXPECT_TRUE(near(pixel(image, 32, 8), qRgb(0, 0, 0)));
}

TEST_F(VideoViewTest, APictureOfItsSizeIsDrawnPixelForPixelWhereverItLies) {
    // Its own size in the screen's pixels, half a pixel in: drawn where it
    // lies, it would be grey.
    view_->setPosition(QPointF(10.5, 20.25) / ratio());
    view_->setSize(QSizeF(64, 32) / ratio());
    show(stripes(64, 32));
    const QImage image = draw();
    // Snapped to whole pixels, it starts at one of the two next to it.
    const int left =
        near(image.pixel(10, 36), qRgb(0, 0, 0)) && near(image.pixel(11, 36), qRgb(255, 255, 255))
            ? 10
            : 11;
    for (int x = 0; x < 64; ++x) {
        const QRgb wanted = x % 2 == 0 ? qRgb(0, 0, 0) : qRgb(255, 255, 255);
        for (const int y : {21, 36, 51}) {
            EXPECT_TRUE(near(image.pixel(left + x, y), wanted)) << "column " << x << ", row " << y;
        }
    }
}

TEST_F(VideoViewTest, ClearedItDrawsNothing) {
    show(quadrants(64, 64, PixelFormat::I420, {}));
    draw();
    view_->clear();
    EXPECT_TRUE(view_->pictureSize().isEmpty());
    EXPECT_TRUE(near(pixel(draw(), 48, 16), qRgb(0, 0, 0)));
    show(quadrants(64, 64, PixelFormat::I420, {}));
    EXPECT_TRUE(near(pixel(draw(), 48, 16), kQuadrants[0])) << "until the next picture";
}

/// `picture` through a GPU's encoder and decoder, coming out in GPU memory
/// (VA-API's on Linux, Direct3D 11's on Windows); nullopt where there is no such decoder here.
std::optional<VideoFrame> in_gpu_memory(const VideoFrame& picture) {
    for (const Codec codec : {Codec::H264, Codec::H265}) {
        if (!decodes_in_hardware(codec)) continue;
        VideoEncoderConfig config;
        config.codec = codec;
        config.width = picture.width();
        config.height = picture.height();
        config.bitrate = 8'000'000;  // flat quadrants, nearly as they are
        Result<std::unique_ptr<VideoEncoder>> encoder = open_video_encoder(config);
        VideoDecoderConfig decoding;
        decoding.codec = codec;
        decoding.gpu = true;
        Result<std::unique_ptr<VideoDecoder>> decoder = open_video_decoder(decoding);
        if (!encoder || !decoder) continue;
        std::optional<VideoFrame> out;
        (void)(*encoder)->encode(picture, true, [&](EncodedVideo&& video) {
            const EncodedFrame frame{video.info, Buffer::copy_of(video.payload.bytes())};
            (void)(*decoder)->decode(frame, [&](VideoFrame&& p) { out = std::move(p); });
        });
        if (out && out->gpu()) return out;
    }
    return std::nullopt;
}

TEST_F(VideoViewTest, APictureInGpuMemoryIsDrawnAsFromMemory) {
    // Of a size the codecs code in more lines (120 in 128): the picture's
    // part of its buffer drawn, no more — here pixel for pixel.
    const std::optional<VideoFrame> gpu = in_gpu_memory(
        quadrants(256, 120, PixelFormat::NV12, {ColorMatrix::BT709, ColorRange::Limited}));
    if (!gpu) GTEST_SKIP() << "no decoder here hands out pictures in GPU memory";
    Result<VideoFrame> read = download_frame(*gpu);
    ASSERT_TRUE(read);
    const QSizeF size = QSizeF(256, 120) / ratio();
    window_->resize(int(std::ceil(size.width())), int(std::ceil(size.height())));
    view_->setSize(size);

    const uint64_t before = pictures_drawn_in_place();
    show(*gpu);
    const QImage image = draw();
    const uint64_t in_place = pictures_drawn_in_place() - before;
    show(*read);
    const QImage expected = draw();

    // Where Qt Quick draws through EGL (Wayland's), from the GPU's memory.
    if (QGuiApplication::platformName() == QStringLiteral("wayland") &&
        window_->rendererInterface()->graphicsApi() == QSGRendererInterface::OpenGL) {
        EXPECT_GT(in_place, 0u) << "read into memory where it could be drawn in place";
    }
    // On Windows through Direct3D 11, on the GPU that decoded it (not WARP).
    if (window_->rendererInterface()->graphicsApi() == QSGRendererInterface::Direct3D11 &&
        !qEnvironmentVariableIntValue("QSG_RHI_PREFER_SOFTWARE_RENDERER")) {
        EXPECT_GT(in_place, 0u) << "read into memory where it could be drawn in place";
    }
    for (int y = 2; y < 120; y += 4) {
        for (int x = 2; x < 256; x += 4) {
            ASSERT_TRUE(near(image.pixel(x, y), expected.pixel(x, y))) << "at " << x << "," << y;
        }
    }
    EXPECT_TRUE(near(image.pixel(64, 30), kQuadrants[0]));
    EXPECT_TRUE(near(image.pixel(192, 30), kQuadrants[1]));
    EXPECT_TRUE(near(image.pixel(64, 90), kQuadrants[2]));
    EXPECT_TRUE(near(image.pixel(192, 90), kQuadrants[3]));
    EXPECT_EQ(view_->pictureSize(), QSize(256, 120));
}

TEST(VideoView, ItsSinkOutlivesIt) {
    auto view = std::make_unique<VideoView>();
    const VideoView::Sink sink = view->sink();
    view.reset();
    sink(quadrants(16, 16, PixelFormat::I420, {}));  // goes nowhere
    QCoreApplication::processEvents();
}

TEST(VideoNode, FitsAPictureKeepingItsShape) {
    EXPECT_EQ(fitted({1920, 1080}, {0, 0, 960, 1080}), QRectF(0, 270, 960, 540));
    EXPECT_EQ(fitted({640, 480}, {10, 20, 1280, 480}), QRectF(330, 20, 640, 480));
    EXPECT_EQ(fitted({}, {0, 0, 100, 100}), QRectF());
    EXPECT_EQ(fitted({100, 100}, {}), QRectF());
}

TEST(VideoNode, SnapsToTheScreensPixels) {
    EXPECT_EQ(snapped({10.5, 20.25, 64, 32}, 1), QRectF(11, 20, 64, 32));
    EXPECT_EQ(snapped({10.3, 20.7, 64.6, 31.1}, 1), QRectF(10, 21, 65, 31));
    // At 125%, a picture 1920 pixels wide in 1536 of the window's units.
    EXPECT_EQ(snapped({0.3, 140.1, 1536, 864}, 1.25), QRectF(0, 140, 1536, 864));
    EXPECT_EQ(snapped({0.25, 0.75, 10, 10}, 2), QRectF(0.5, 1, 10, 10));
    EXPECT_EQ(snapped({}, 1), QRectF());
}

}  // namespace

int main(int argc, char** argv) {
#ifdef __linux__
    // Without a display, the platform that needs none, rather than none at all.
    if (!qEnvironmentVariableIsSet("QT_QPA_PLATFORM") && !qEnvironmentVariableIsSet("DISPLAY") &&
        !qEnvironmentVariableIsSet("WAYLAND_DISPLAY")) {
        qputenv("QT_QPA_PLATFORM", "offscreen");
    }
#endif
    QGuiApplication app(argc, argv);
    ::testing::InitGoogleTest(&argc, argv);
    return RUN_ALL_TESTS();
}

// OpenH264's encoder on its own API: one picture in, its frame out of the same
// call (EncodeFrame), the layers it hands back already in Annex B — a
// keyframe's parameter sets in a layer ahead of its slices.

#include "openh264/openh264_encoder.h"

#include <wels/codec_api.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <optional>
#include <span>
#include <string_view>
#include <thread>
#include <utility>

#include "ratcast/engine/video_convert.h"
#include "ratcast/stream/frame.h"
#include "video/picture_spacing.h"

#include "librats/util/logger.h"

namespace ratcast::openh264 {
namespace {

/// Told its bitrate again once the pictures' spacing makes it this far off:
/// in flight, at no cost.
constexpr double kRetellOff = 0.1;

/// Pictures of this many pixels or more are encoded on up to kMostThreads
/// threads, a slice each; smaller ones on one, whole: slices cost some
/// compression, and a small picture takes little time anyway.
constexpr uint64_t kThreadedPixels = 1280 * 720;
constexpr unsigned kMostThreads = 4;

/// The quantiser's range: the library's own lowest, and H.264's highest.
constexpr int kMinQp = 12;
constexpr int kMaxQp = 51;

/// What the library says, at its errors only, into the engine's log.
void on_trace(void*, int, const char* message) {
    std::string_view text = message ? message : "";
    while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.remove_suffix(1);
    LOG_WARN("engine", "OpenH264: " << text);
}

class OpenH264Encoder final : public VideoEncoder {
public:
    explicit OpenH264Encoder(const VideoEncoderConfig& config)
        : config_(config),
          info_{"libopenh264", Codec::H264, false, PixelFormat::I420, false},
          spacing_(config.frame_rate_num, config.frame_rate_den) {}

    ~OpenH264Encoder() override { close(); }

    Result<void> open() {
        ISVCEncoder* encoder = nullptr;
        if (WelsCreateSVCEncoder(&encoder) != 0 || !encoder) return fail(Errc::Unavailable);
        encoder_ = encoder;

        int level = WELS_LOG_ERROR;
        WelsTraceCallback callback = &on_trace;
        encoder_->SetOption(ENCODER_OPTION_TRACE_LEVEL, &level);
        encoder_->SetOption(ENCODER_OPTION_TRACE_CALLBACK, &callback);

        SEncParamExt params;
        encoder_->GetDefaultParams(&params);
        const int told = told_bitrate();
        const float frame_rate = float(config_.frame_rate_num) / float(config_.frame_rate_den);
        params.iUsageType = CAMERA_VIDEO_REAL_TIME;  // the screen's turns scene changes on
        params.iPicWidth = static_cast<int>(config_.width);
        params.iPicHeight = static_cast<int>(config_.height);
        params.fMaxFrameRate = frame_rate;
        params.iRCMode = RC_BITRATE_MODE;
        params.iTargetBitrate = told;
        params.iMaxBitrate = told;
        params.bEnableFrameSkip = false;  // a frame for every picture
        // Its defaults (0) stand for 12..42, and at 42 at most a busy picture
        // runs past a low bitrate several times over: all the way to 51.
        params.iMinQp = kMinQp;
        params.iMaxQp = kMaxQp;
        // Keyframes when asked, and every keyframe_interval if set: none of its own.
        params.bEnableSceneChangeDetect = false;
        params.uiIntraPeriod = config_.keyframe_interval;
        params.iTemporalLayerNum = 1;  // each frame refers to the one before
        params.iSpatialLayerNum = 1;
        params.iNumRefFrame = 1;
        params.bEnableLongTermReference = false;
        params.iEntropyCodingModeFlag = 0;  // CAVLC: Constrained Baseline
        params.eSpsPpsIdStrategy = CONSTANT_ID;
        params.bPrefixNalAddingCtrl = false;
        params.bEnableDenoise = false;
        params.bEnableBackgroundDetection = true;
        params.bEnableAdaptiveQuant = true;
        const unsigned threads = thread_count();
        params.iMultipleThreadIdc = static_cast<unsigned short>(threads);

        SSpatialLayerConfig& layer = params.sSpatialLayers[0];
        layer.iVideoWidth = params.iPicWidth;
        layer.iVideoHeight = params.iPicHeight;
        layer.fFrameRate = frame_rate;
        layer.iSpatialBitrate = told;
        layer.iMaxSpatialBitrate = told;
        layer.uiProfileIdc = PRO_BASELINE;
        layer.uiLevelIdc = LEVEL_UNKNOWN;  // worked out from the size and rate
        if (threads > 1) {
            layer.sSliceArgument.uiSliceMode = SM_FIXEDSLCNUM_SLICE;
            layer.sSliceArgument.uiSliceNum = threads;
        } else {
            layer.sSliceArgument.uiSliceMode = SM_SINGLE_SLICE;
        }
        // The colour space, as FFmpeg's encoders signal it (ffmpeg/av.cpp).
        layer.bVideoSignalTypePresent = true;
        layer.uiVideoFormat = VF_UNDEF;
        layer.bFullRange = config_.color_space.range == ColorRange::Full;
        layer.bColorDescriptionPresent = true;
        layer.uiColorPrimaries = CP_BT709;
        layer.uiTransferCharacteristics = TRC_BT709;
        layer.uiColorMatrix =
            config_.color_space.matrix == ColorMatrix::BT601 ? CM_SMPTE170M : CM_BT709;

        if (const int error = encoder_->InitializeExt(&params); error != cmResultSuccess) {
            LOG_INFO("engine", info_.name << " cannot open: " << error);
            close();
            return fail(Errc::Unavailable);
        }
        told_ = told;
        return {};
    }

    const VideoEncoderInfo& info() const noexcept override { return info_; }

    Result<void> encode(const VideoFrame& picture, bool keyframe, Sink sink) override {
        if (picture.format() == PixelFormat::BGRA || picture.width() != config_.width ||
            picture.height() != config_.height || picture.color_space() != config_.color_space) {
            return fail(Errc::InvalidArgument);
        }
        if (picture.gpu() || picture.format() != PixelFormat::I420) {
            // In GPU memory, or in the other 4:2:0 layout.
            Result<VideoFrame> converted =
                convert_frame(picture, PixelFormat::I420, picture.color_space());
            if (!converted) return fail(converted.error());
            return encode(*converted, keyframe, sink);
        }
        if (!encoder_) {  // lost with a failure before: another, starting with a keyframe
            if (Result<void> opened = open(); !opened) return opened;
            keyframe_owed_ = true;
        }

        // It spends its bitrate / frame rate on each picture, whatever the
        // times say: told more as they come further apart.
        spacing_.add(picture.capture_time());
        if (std::abs(double(told_bitrate()) / std::max(told_, 1) - 1) > kRetellOff) {
            apply_bitrate();
        }

        SSourcePicture source{};
        source.iColorFormat = videoFormatI420;
        source.iPicWidth = static_cast<int>(config_.width);
        source.iPicHeight = static_cast<int>(config_.height);
        for (size_t i = 0; i < plane_count(PixelFormat::I420); ++i) {
            source.pData[i] = const_cast<unsigned char*>(picture.plane(i).data);
            source.iStride[i] = static_cast<int>(picture.plane(i).stride);
        }
        // Milliseconds, never going back.
        int64_t ms = picture.capture_time().time_since_epoch().count() / 1000;
        if (last_ms_ && ms < *last_ms_) ms = *last_ms_;
        last_ms_ = ms;
        source.uiTimeStamp = ms;

        if (std::exchange(keyframe_owed_, false) || keyframe) encoder_->ForceIntraFrame(true);
        SFrameBSInfo out{};
        if (const int error = encoder_->EncodeFrame(&source, &out); error != cmResultSuccess) {
            LOG_WARN("engine", info_.name << " failed: " << error);
            close();  // the next picture opens another
            return fail(Errc::Internal);
        }
        if (out.eFrameType == videoFrameTypeSkip || out.eFrameType == videoFrameTypeInvalid) {
            // Never with frame skipping off; the next picture carries on from
            // the last frame out.
            LOG_WARN("engine", info_.name << " gave no frame for a picture");
            return {};
        }
        sink(frame_of(out, picture.capture_time()));
        return {};
    }

    void set_bitrate(uint32_t bits_per_second) override {
        if (bits_per_second == 0 || bits_per_second == config_.bitrate) return;
        config_.bitrate = bits_per_second;
        if (encoder_) apply_bitrate();
    }

    // Nothing is held back between calls; the next picture is a keyframe all
    // the same, as the interface promises.
    Result<void> flush(Sink) override {
        keyframe_owed_ = true;
        return {};
    }

private:
    /// The bitrate to tell it: the config's, over the pictures as they come.
    int told_bitrate() const {
        return static_cast<int>(std::min<uint32_t>(spacing_.told_bitrate(config_.bitrate),
                                                   std::numeric_limits<int>::max()));
    }

    /// Tell it the bitrate, and its most alike. The most is never below the
    /// target, so it goes first on the way up and last on the way down — the
    /// layer's, which the target is checked against, then the stream's.
    void apply_bitrate() {
        const int told = told_bitrate();
        const auto set = [&](ENCODER_OPTION option, int layer) {
            SBitrateInfo bitrate{static_cast<LAYER_NUM>(layer), told};
            return encoder_->SetOption(option, &bitrate) == cmResultSuccess;
        };
        const auto most = [&] {
            return set(ENCODER_OPTION_MAX_BITRATE, SPATIAL_LAYER_0) &&
                   set(ENCODER_OPTION_MAX_BITRATE, SPATIAL_LAYER_ALL);
        };
        const bool up = told > told_;
        if (!(up ? most() && set(ENCODER_OPTION_BITRATE, SPATIAL_LAYER_ALL)
                 : set(ENCODER_OPTION_BITRATE, SPATIAL_LAYER_ALL) && most())) {
            LOG_WARN("engine", info_.name << " kept its bitrate: " << told << " bit/s refused");
            return;
        }
        told_ = told;
    }

    unsigned thread_count() const {
        if (uint64_t{config_.width} * config_.height < kThreadedPixels) return 1;
        return std::clamp(std::thread::hardware_concurrency(), 1u, kMostThreads);
    }

    /// The frame of `out`: its layers one after another, Annex B already.
    EncodedVideo frame_of(const SFrameBSInfo& out, Timestamp capture_time) {
        size_t total = 0;
        for (int layer = 0; layer < out.iLayerNum; ++layer)
            total += layer_size(out.sLayerInfo[layer]);

        EncodedVideo frame;
        frame.payload = allocate_frame_payload(total);
        for (int layer = 0; layer < out.iLayerNum; ++layer) {
            const SLayerBSInfo& info = out.sLayerInfo[layer];
            frame.payload.append(std::span<const uint8_t>(info.pBsBuf, layer_size(info)));
        }
        frame.info.keyframe = out.eFrameType == videoFrameTypeIDR;
        frame.info.number = next_number_++;
        frame.info.capture_time = capture_time;
        // One chain from keyframe to keyframe: each frame needs the one
        // before (and through it everything back to the keyframe).
        if (!frame.info.keyframe && frame.info.number > 0)
            frame.info.references = {frame.info.number - 1};
        return frame;
    }

    static size_t layer_size(const SLayerBSInfo& layer) {
        size_t size = 0;
        for (int i = 0; i < layer.iNalCount; ++i)
            size += static_cast<size_t>(layer.pNalLengthInByte[i]);
        return size;
    }

    void close() {
        if (!encoder_) return;
        encoder_->Uninitialize();
        WelsDestroySVCEncoder(encoder_);
        encoder_ = nullptr;
    }

    VideoEncoderConfig config_;
    const VideoEncoderInfo info_;
    ISVCEncoder* encoder_ = nullptr;
    /// The next picture is a keyframe whether asked for or not.
    bool keyframe_owed_ = false;
    std::optional<int64_t> last_ms_;
    FrameNumber next_number_ = 0;
    PictureSpacing spacing_;
    int told_ = 0;  ///< the bitrate the encoder was told last
};

}  // namespace

Result<std::unique_ptr<VideoEncoder>> open_openh264_encoder(const VideoEncoderConfig& config) {
    if (config.codec != Codec::H264) return fail(Errc::Unavailable);
    auto encoder = std::make_unique<OpenH264Encoder>(config);
    if (Result<void> opened = encoder->open(); !opened) return fail(opened.error());
    return std::unique_ptr<VideoEncoder>(std::move(encoder));
}

}  // namespace ratcast::openh264

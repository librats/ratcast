// GpuScaler on macOS: an NV12 picture on an IOSurface (a capture's, macos/
// pixel_buffer.h) made smaller by VideoToolbox's pixel transfer — on the GPU,
// each sample the mean of what it covers — into an IOSurface of a pool of its
// own, in the same format and colours: what a VideoToolbox encoder takes as it
// is, and anything else reads in place.

#include "video/gpu_scaler.h"

#include <CoreFoundation/CoreFoundation.h>
#include <CoreVideo/CoreVideo.h>
#include <VideoToolbox/VideoToolbox.h>

#include <initializer_list>
#include <memory>
#include <type_traits>

#include "macos/pixel_buffer.h"

#include "librats/util/logger.h"

namespace ratcast {
namespace {

/// Pictures alive at once, at most: as Direct3D 11's pool (nv12_converter.h)
/// — one with the encoder, one kept for a keyframe, a few on their way.
constexpr int64_t kPictures = 6;

struct CfRelease {
    void operator()(const void* ref) const noexcept {
        if (ref) CFRelease(ref);
    }
};

/// A Core Foundation reference of one's own, released with it.
template <typename Ref>
using CfPtr = std::unique_ptr<std::remove_pointer_t<Ref>, CfRelease>;

CfPtr<CFMutableDictionaryRef> dictionary() {
    return CfPtr<CFMutableDictionaryRef>(CFDictionaryCreateMutable(
        kCFAllocatorDefault, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks));
}

CfPtr<CFNumberRef> number(int64_t value) {
    return CfPtr<CFNumberRef>(CFNumberCreate(kCFAllocatorDefault, kCFNumberSInt64Type, &value));
}

}  // namespace

struct GpuScaler::State {
    ~State() {
        if (session) VTPixelTransferSessionInvalidate(session.get());
    }

    /// The pool for pictures of `format` and size, made anew as they change.
    bool ready(OSType new_format, uint32_t new_width, uint32_t new_height) {
        if (pool && new_format == format && new_width == width && new_height == height) return true;
        if (pool) CVPixelBufferPoolFlush(pool.get(), kCVPixelBufferPoolFlushExcessBuffers);
        pool.reset();
        const CfPtr<CFMutableDictionaryRef> attributes = dictionary();
        const CfPtr<CFNumberRef> type = number(int64_t{new_format});
        const CfPtr<CFNumberRef> w = number(int64_t{new_width});
        const CfPtr<CFNumberRef> h = number(int64_t{new_height});
        const CfPtr<CFMutableDictionaryRef> surface = dictionary();
        CFDictionarySetValue(attributes.get(), kCVPixelBufferPixelFormatTypeKey, type.get());
        CFDictionarySetValue(attributes.get(), kCVPixelBufferWidthKey, w.get());
        CFDictionarySetValue(attributes.get(), kCVPixelBufferHeightKey, h.get());
        CFDictionarySetValue(attributes.get(), kCVPixelBufferIOSurfacePropertiesKey, surface.get());
        CVPixelBufferPoolRef made = nullptr;
        if (CVPixelBufferPoolCreate(kCFAllocatorDefault, nullptr, attributes.get(), &made) !=
                kCVReturnSuccess ||
            !made) {
            return false;
        }
        pool.reset(made);
        format = new_format;
        width = new_width;
        height = new_height;
        return true;
    }

    CfPtr<VTPixelTransferSessionRef> session;
    bool unavailable = false;  ///< no session here: not asked again
    CfPtr<CVPixelBufferPoolRef> pool;
    OSType format = 0;
    uint32_t width = 0;
    uint32_t height = 0;
    /// What the pool is asked with: no more than kPictures alive.
    CfPtr<CFMutableDictionaryRef> threshold;
};

GpuScaler::GpuScaler() : state_(std::make_unique<State>()) {}

GpuScaler::~GpuScaler() = default;

Result<VideoFrame> GpuScaler::scale(const VideoFrame& picture, uint32_t width, uint32_t height) {
    CVPixelBufferRef from = macos::pixel_buffer_of(picture);
    if (!from || picture.format() != PixelFormat::NV12) return fail(Errc::Unsupported);
    if (width == 0 || height == 0 || width % 2 != 0 || height % 2 != 0)
        return fail(Errc::InvalidArgument);
    State& state = *state_;
    if (state.unavailable) return fail(Errc::Unsupported);
    if (!state.session) {
        VTPixelTransferSessionRef made = nullptr;
        if (VTPixelTransferSessionCreate(kCFAllocatorDefault, &made) != noErr || !made) {
            LOG_INFO("engine", "no VideoToolbox pixel transfer to make pictures smaller with");
            state.unavailable = true;
            return fail(Errc::Unsupported);
        }
        state.session.reset(made);
        // The whole picture into the whole of the smaller one, each sample
        // the mean of those it covers: text made smaller stays legible as
        // shapes, as libswscale's area filter keeps it.
        VTSessionSetProperty(made, kVTPixelTransferPropertyKey_ScalingMode, kVTScalingMode_Normal);
        VTSessionSetProperty(made, kVTPixelTransferPropertyKey_DownsamplingMode,
                             kVTDownsamplingMode_Average);
        state.threshold = dictionary();
        const CfPtr<CFNumberRef> most = number(kPictures);
        CFDictionarySetValue(state.threshold.get(), kCVPixelBufferPoolAllocationThresholdKey,
                             most.get());
    }
    if (!state.ready(CVPixelBufferGetPixelFormatType(from), width, height))
        return fail(Errc::Internal);

    CVPixelBufferRef created = nullptr;
    const CVReturn made = CVPixelBufferPoolCreatePixelBufferWithAuxAttributes(
        kCFAllocatorDefault, state.pool.get(), state.threshold.get(), &created);
    if (made == kCVReturnWouldExceedAllocationThreshold) return VideoFrame{};  // every one out
    if (made != kCVReturnSuccess || !created) return fail(Errc::Internal);
    const CfPtr<CVPixelBufferRef> into(created);
    // Its colours as the picture's, so that the transfer makes it smaller
    // and nothing else: no attachment the source has not.
    for (const CFStringRef key : {kCVImageBufferYCbCrMatrixKey, kCVImageBufferColorPrimariesKey,
                                  kCVImageBufferTransferFunctionKey}) {
        CVAttachmentMode mode = kCVAttachmentMode_ShouldPropagate;
        if (const CFTypeRef value = CVBufferCopyAttachment(from, key, &mode)) {
            CVBufferSetAttachment(created, key, value, kCVAttachmentMode_ShouldPropagate);
            CFRelease(value);
        } else {
            CVBufferRemoveAttachment(created, key);
        }
    }
    if (const OSStatus status =
            VTPixelTransferSessionTransferImage(state.session.get(), from, created);
        status != noErr) {
        LOG_WARN("engine", "a picture was not made smaller: " << status);
        return fail(Errc::Internal);
    }
    VideoFrame scaled = macos::gpu_frame_of(created, picture.capture_time(), picture.color_space());
    if (scaled.empty()) return fail(Errc::Internal);
    return scaled;
}

}  // namespace ratcast

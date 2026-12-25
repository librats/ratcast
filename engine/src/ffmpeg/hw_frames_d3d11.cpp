// FFmpeg's D3D11 frames on the engine's D3D11 devices (windows/d3d11.h). The
// device context wraps the engine's device, which it keeps, and takes its
// lock, so that FFmpeg, encoders and capture never use the immediate context
// at once. Decoders (hw_decoding.h: D3D11VA's) decode on one device of the
// process's, each picture copied out of the decoder's surfaces: on the GPU
// into a texture a view's device opens (windows/shared_pictures.h), or into
// memory.

#include <d3d11_4.h>  // outside extern "C", where FFmpeg's header would include it

#include <algorithm>
#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <utility>

#include "ffmpeg/hw_decoding.h"
#include "ffmpeg/hw_frames.h"

extern "C" {
#include <libavutil/hwcontext.h>
#include <libavutil/hwcontext_d3d11va.h>
}

#include "ratcast/log.h"
#include "windows/d3d11.h"
#include "windows/nv12_converter.h"
#include "windows/shared_pictures.h"

namespace ratcast::av {
namespace {

/// Frames in a context's pool: an encoder holds one while it works on it
/// (none at all once it returns, at zero latency), and one opens alongside
/// for a bitrate change.
constexpr int kFrames = 8;

void lock(void* multithread) { static_cast<ID3D11Multithread*>(multithread)->Enter(); }
void unlock(void* multithread) { static_cast<ID3D11Multithread*>(multithread)->Leave(); }

/// The codecs the GPU is asked about.
constexpr Codec kCodecs[] = {Codec::AV1, Codec::H265, Codec::H264};

/// What a device context of FFmpeg's keeps of the engine's.
struct Kept {
    std::shared_ptr<d3d11::Device> device;
    // A decoder's:
    std::unique_ptr<d3d11::SharedPictures> pictures;  ///< made with the first
    bool proven = false;                              ///< a picture of its was seen to be decoded
};

/// A device context of FFmpeg's on `device`.
Result<BufferRefPtr> device_context(std::shared_ptr<d3d11::Device> device) {
    if (!device->video()) return fail(Errc::Unavailable);  // FFmpeg needs the video API
    BufferRefPtr device_ref(av_hwdevice_ctx_alloc(AV_HWDEVICE_TYPE_D3D11VA));
    if (!device_ref) return fail(Errc::Internal);
    auto& device_context = *reinterpret_cast<AVHWDeviceContext*>(device_ref->data);
    auto& d3d_context = *static_cast<AVD3D11VADeviceContext*>(device_context.hwctx);
    d3d_context.device = device->get();
    d3d_context.device->AddRef();  // FFmpeg releases it
    d3d_context.lock = lock;
    d3d_context.unlock = unlock;
    d3d_context.lock_ctx = device->multithread();
    device_context.user_opaque =
        new Kept{.device = std::move(device), .pictures = {}, .proven = false};
    device_context.free = [](AVHWDeviceContext* context) {
        delete static_cast<Kept*>(context->user_opaque);
    };
    if (const int error = av_hwdevice_ctx_init(device_ref.get()); error < 0) {
        LOG_INFO("engine", "no D3D11 device for FFmpeg: " << describe(error));
        return fail(errc_of(error));
    }
    return device_ref;
}

/// The profile a sender's stream of `codec` needs decoded at most; null for
/// none the GPU is asked for.
const GUID* profile_of(Codec codec) noexcept {
    switch (codec) {
        case Codec::H264: return &D3D11_DECODER_PROFILE_H264_VLD_NOFGT;
        case Codec::H265: return &D3D11_DECODER_PROFILE_HEVC_VLD_MAIN;
        case Codec::AV1: return &D3D11_DECODER_PROFILE_AV1_VLD_PROFILE0;
        default: return nullptr;
    }
}

/// Whether `device`'s GPU decodes `profile` into NV12, at 1080p at least.
bool decodes(const d3d11::Device& device, const GUID& profile) {
    win::ComPtr<ID3D11VideoDevice> video;
    if (FAILED(device.get()->QueryInterface(IID_PPV_ARGS(&video)))) return false;
    bool listed = false;
    for (UINT i = 0; i < video->GetVideoDecoderProfileCount() && !listed; ++i) {
        GUID one{};
        listed = SUCCEEDED(video->GetVideoDecoderProfile(i, &one)) && one == profile;
    }
    BOOL nv12 = FALSE;
    if (!listed || FAILED(video->CheckVideoDecoderFormat(&profile, DXGI_FORMAT_NV12, &nv12)) ||
        !nv12) {
        return false;
    }
    const D3D11_VIDEO_DECODER_DESC desc{profile, 1920, 1088, DXGI_FORMAT_NV12};
    UINT configs = 0;
    return SUCCEEDED(video->GetVideoDecoderConfigCount(&desc, &configs)) && configs > 0;
}

/// FFmpeg's own decoder of `codec`, which decodes through D3D11VA if it does.
const AVCodec* accelerated_decoder(Codec codec) noexcept {
    return find_accelerated_decoder(codec_id(codec), AV_HWDEVICE_TYPE_D3D11VA);
}

/// Whether `device` decodes `codec`, and FFmpeg does on it.
bool decodes(const d3d11::Device& device, Codec codec) {
    const GUID* profile = profile_of(codec);
    return profile && device.video() && accelerated_decoder(codec) && decodes(device, *profile);
}

/// The device decoders decode on, one for all of the process's. Where it
/// decodes anything it is kept from then on: making one takes some 100 ms,
/// and decoders open on threads that must not wait (a network's). Made anew
/// once lost.
Result<std::shared_ptr<d3d11::Device>> decoding_device() {
    static std::mutex mutex;
    static std::shared_ptr<d3d11::Device>& kept = *new std::shared_ptr<d3d11::Device>;
    std::lock_guard lock(mutex);
    if (kept && !kept->lost()) return kept;
    kept.reset();
    Result<std::shared_ptr<d3d11::Device>> device = d3d11::Device::create();
    if (device && std::ranges::any_of(kCodecs, [&](Codec c) { return decodes(**device, c); }))
        kept = *device;
    return device;
}

ID3D11Device* device_of(const AVBufferRef& frames) noexcept {
    const auto& context = *reinterpret_cast<const AVHWFramesContext*>(frames.data);
    return static_cast<const AVD3D11VADeviceContext*>(context.device_ctx->hwctx)->device;
}

}  // namespace

bool takes_hw_frames(const AVCodec& codec, const GpuDevice& device) noexcept {
    if (device.api() != GpuApi::D3D11) return false;
    for (int i = 0;; ++i) {
        const AVCodecHWConfig* config = avcodec_get_hw_config(&codec, i);
        if (!config) return false;
        if (config->pix_fmt == AV_PIX_FMT_D3D11 &&
            (config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_FRAMES_CTX)) {
            return true;
        }
    }
}

Result<BufferRefPtr> make_hw_frames(const std::shared_ptr<GpuDevice>& device, uint32_t width,
                                    uint32_t height) {
    if (device->api() != GpuApi::D3D11) return fail(Errc::Unsupported);
    Result<BufferRefPtr> device_ref =
        device_context(std::static_pointer_cast<d3d11::Device>(device));
    if (!device_ref) return fail(device_ref.error());

    BufferRefPtr frames(av_hwframe_ctx_alloc(device_ref->get()));
    if (!frames) return fail(Errc::Internal);
    auto& frames_context = *reinterpret_cast<AVHWFramesContext*>(frames->data);
    frames_context.format = AV_PIX_FMT_D3D11;
    frames_context.sw_format = AV_PIX_FMT_NV12;
    frames_context.width = int(width);
    frames_context.height = int(height);
    frames_context.initial_pool_size = kFrames;
    // Bound as a decoder's: an array of NV12 textures takes no other binding
    // (E_INVALIDARG for none or a render target's), and a decoder's frames
    // are what hardware encoders are made to take.
    static_cast<AVD3D11VAFramesContext*>(frames_context.hwctx)->BindFlags = D3D11_BIND_DECODER;
    if (const int error = av_hwframe_ctx_init(frames.get()); error < 0) {
        LOG_INFO("engine",
                 "no D3D11 frames of " << width << "x" << height << ": " << describe(error));
        return fail(errc_of(error));
    }
    return frames;
}

Result<void> fill_hw_frame(AVBufferRef& frames, const VideoFrame& picture, AVFrame& frame) {
    const d3d11::Picture* gpu = d3d11::picture_of(picture);
    if (!gpu || gpu->d3d11().get() != device_of(frames))
        return upload_hw_frame(frames, picture, frame);
    if (const int error = av_hwframe_get_buffer(&frames, &frame, 0); error < 0) {
        LOG_WARN("engine", "no D3D11 frame free: " << describe(error));
        return fail(errc_of(error));
    }

    auto* texture = reinterpret_cast<ID3D11Texture2D*>(frame.data[0]);
    const auto index = static_cast<UINT>(reinterpret_cast<intptr_t>(frame.data[1]));
    const d3d11::Lock lock(gpu->d3d11());
    gpu->d3d11().context()->CopySubresourceRegion(texture, index, 0, 0, 0, gpu->texture(),
                                                  gpu->index(), nullptr);
    return {};
}

bool decodes_on_gpu(Codec codec) {
    static std::mutex mutex;
    static std::map<Codec, bool> known;
    std::lock_guard lock(mutex);
    if (const auto it = known.find(codec); it != known.end()) return it->second;
    const Result<std::shared_ptr<d3d11::Device>> device = decoding_device();
    // All of them at once: a device that decodes nothing is not kept.
    for (const Codec each : kCodecs) known[each] = device && decodes(**device, each);
    return known[codec];
}

Result<HwDecoding> hw_decoding(Codec codec) {
    if (!decodes_on_gpu(codec)) return fail(Errc::Unavailable);
    Result<std::shared_ptr<d3d11::Device>> device = decoding_device();
    if (!device) return fail(device.error());
    Result<BufferRefPtr> context = device_context(std::move(*device));
    if (!context) return fail(context.error());
    return HwDecoding{accelerated_decoder(codec), std::move(*context), false};
}

bool is_lost(const AVBufferRef& device) noexcept {
    const auto& context = *reinterpret_cast<const AVHWDeviceContext*>(device.data);
    return static_cast<const Kept*>(context.user_opaque)->device->lost();
}

std::optional<VideoFrame> take_hw_picture(AVFrame& frame, uint32_t width, uint32_t height,
                                          Timestamp capture_time, bool gpu) {
    if (frame.format != AV_PIX_FMT_D3D11 || !frame.hw_frames_ctx) return std::nullopt;
    const auto& frames = *reinterpret_cast<const AVHWFramesContext*>(frame.hw_frames_ctx->data);
    if (frames.sw_format != AV_PIX_FMT_NV12) return std::nullopt;
    Kept& kept = *static_cast<Kept*>(frames.device_ctx->user_opaque);
    auto* texture = reinterpret_cast<ID3D11Texture2D*>(frame.data[0]);
    const auto index = static_cast<uint32_t>(reinterpret_cast<intptr_t>(frame.data[1]));
    const ColorSpace colors = color_space(frame);

    std::optional<VideoFrame> picture;
    if (gpu) {
        if (!kept.pictures) kept.pictures = std::make_unique<d3d11::SharedPictures>(kept.device);
        if (Result<VideoFrame> copy =
                kept.pictures->copy(*texture, index, width, height, capture_time, colors))
            picture = std::move(*copy);
    }
    if (!picture) {
        // Waited for first, the device's lock free for other decoders.
        MutableVideoFrame memory = MutableVideoFrame::allocate(PixelFormat::NV12, width, height);
        Result<void> read = kept.device->finish();
        if (read) read = kept.device->read(*texture, index, memory);
        if (!read) {
            LOG_WARN("engine",
                     "a decoded picture cannot be read from D3D11: " << to_string(read.error()));
            return std::nullopt;
        }
        picture = std::move(memory).freeze(capture_time, colors);
    }
    // Some drivers (a virtual machine's) say they decode, and decode nothing.
    if (!kept.proven) {
        const Result<VideoFrame> read = download_frame(*picture);
        if (!read) return std::nullopt;
        if (!d3d11::is_drawn(*read)) {
            LOG_WARN("engine", "the GPU says it decodes, and decodes nothing");
            return std::nullopt;
        }
        kept.proven = true;
    }
    av_frame_unref(&frame);
    return picture;
}

}  // namespace ratcast::av

// The stream runs on a StreamThread, which calls back on its loop's thread with
// the loop's lock held: everything below that touches PipeWire objects does so
// there.

#include "linux/pipewire_capture.h"

#include <algorithm>
#include <array>
#include <optional>
#include <span>
#include <utility>
#include <vector>

#include <pipewire/pipewire.h>
#include <spa/buffer/meta.h>
#include <spa/param/format-utils.h>
#include <spa/param/video/format-utils.h>
#include <spa/pod/builder.h>

#include "capture/frame_pacer.h"
#include "linux/dma_buf.h"
#include "linux/pipewire_stream.h"
#include "ratcast/engine/video_convert.h"

#include "librats/util/logger.h"

namespace ratcast::pipewire {
namespace {

/// The largest picture we agree to: an 8K screen, with room for odd sizes.
constexpr uint32_t kMaxSide = 16384;
/// A camera mode at fewer pictures a second than this is taken only if there
/// is no other.
constexpr uint32_t kSmoothRate = 15;

/// The screen's formats a capture reads, as PipeWire and DRM name them.
struct ScreenFormat {
    uint32_t spa;
    uint32_t drm;
};
constexpr ScreenFormat kScreenFormats[] = {
    {SPA_VIDEO_FORMAT_BGRx, dmabuf::kXrgb8888},
    {SPA_VIDEO_FORMAT_BGRA, dmabuf::kArgb8888},
};

/// What a capture asks of a screen: BGRx (or BGRA) in shared memory — or,
/// given `modifiers`, `format` in DMA-BUFs of one of those layouts, which the
/// sender chooses among (DONT_FIXATE) — any size, at most `max_rate` pictures
/// a second (0 for any). Compositors send pictures as the screen changes, so
/// the frame rate itself is variable: 0/1.
const spa_pod* screen_format(spa_pod_builder& b, uint32_t max_rate, uint32_t format = 0,
                             std::span<const uint64_t> modifiers = {}) {
    spa_pod_frame frame;
    spa_pod_builder_push_object(&b, &frame, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
    spa_pod_builder_add(&b, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video),
                        SPA_FORMAT_mediaSubtype, SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), 0);
    if (modifiers.empty()) {
        spa_pod_builder_add(&b, SPA_FORMAT_VIDEO_format,
                            SPA_POD_CHOICE_ENUM_Id(3, SPA_VIDEO_FORMAT_BGRx, SPA_VIDEO_FORMAT_BGRx,
                                                   SPA_VIDEO_FORMAT_BGRA),
                            0);
    } else {
        spa_pod_builder_add(&b, SPA_FORMAT_VIDEO_format, SPA_POD_Id(format), 0);
        spa_pod_builder_prop(&b, SPA_FORMAT_VIDEO_modifier,
                             SPA_POD_PROP_FLAG_MANDATORY | SPA_POD_PROP_FLAG_DONT_FIXATE);
        spa_pod_frame choice;
        spa_pod_builder_push_choice(&b, &choice, SPA_CHOICE_Enum, 0);
        spa_pod_builder_long(&b, int64_t(modifiers[0]));  // the default, then every one
        for (const uint64_t modifier : modifiers) spa_pod_builder_long(&b, int64_t(modifier));
        spa_pod_builder_pop(&b, &choice);
    }

    const spa_rectangle size_default{1920, 1080};
    const spa_rectangle size_min{1, 1};
    const spa_rectangle size_max{kMaxSide, kMaxSide};
    spa_pod_builder_add(&b, SPA_FORMAT_VIDEO_size,
                        SPA_POD_CHOICE_RANGE_Rectangle(&size_default, &size_min, &size_max), 0);

    const spa_fraction variable{0, 1};
    spa_pod_builder_add(&b, SPA_FORMAT_VIDEO_framerate, SPA_POD_Fraction(&variable), 0);
    if (max_rate > 0) {
        const spa_fraction rate_max{max_rate, 1};
        const spa_fraction rate_min{1, 1};
        spa_pod_builder_add(&b, SPA_FORMAT_VIDEO_maxFramerate,
                            SPA_POD_CHOICE_RANGE_Fraction(&rate_max, &rate_min, &rate_max), 0);
    }
    return static_cast<const spa_pod*>(spa_pod_builder_pop(&b, &frame));
}

/// What a capture asks of a camera, one of three in the order they are
/// taken: a mode no larger than `largest` (any size if none) at `least_rate`
/// pictures a second or more (any if 0), in a format it reads.
const spa_pod* camera_format(spa_pod_builder& b, std::optional<spa_rectangle> largest,
                             uint32_t least_rate) {
    spa_pod_frame frame;
    spa_pod_builder_push_object(&b, &frame, SPA_TYPE_OBJECT_Format, SPA_PARAM_EnumFormat);
    spa_pod_builder_add(
        &b, SPA_FORMAT_mediaType, SPA_POD_Id(SPA_MEDIA_TYPE_video), SPA_FORMAT_mediaSubtype,
        SPA_POD_Id(SPA_MEDIA_SUBTYPE_raw), SPA_FORMAT_VIDEO_format,
        SPA_POD_CHOICE_ENUM_Id(5, SPA_VIDEO_FORMAT_YUY2, SPA_VIDEO_FORMAT_YUY2,
                               SPA_VIDEO_FORMAT_NV12, SPA_VIDEO_FORMAT_I420, SPA_VIDEO_FORMAT_BGRx),
        0);
    const spa_rectangle size_max = largest.value_or(spa_rectangle{kMaxSide, kMaxSide});
    const spa_rectangle size_min{1, 1};
    spa_pod_builder_add(&b, SPA_FORMAT_VIDEO_size,
                        SPA_POD_CHOICE_RANGE_Rectangle(&size_max, &size_min, &size_max), 0);
    const spa_fraction rate_min{least_rate, 1};
    const spa_fraction rate_max{1000, 1};
    spa_pod_builder_add(&b, SPA_FORMAT_VIDEO_framerate,
                        SPA_POD_CHOICE_RANGE_Fraction(&rate_max, &rate_min, &rate_max), 0);
    return static_cast<const spa_pod*>(spa_pod_builder_pop(&b, &frame));
}

/// What a picture in `format` reads as here; none for what it cannot read.
std::optional<PixelFormat> pixel_format(uint32_t format) {
    switch (format) {
        case SPA_VIDEO_FORMAT_BGRx:
        case SPA_VIDEO_FORMAT_BGRA: return PixelFormat::BGRA;
        case SPA_VIDEO_FORMAT_YUY2: return PixelFormat::YUY2;
        case SPA_VIDEO_FORMAT_NV12: return PixelFormat::NV12;
        case SPA_VIDEO_FORMAT_I420: return PixelFormat::I420;
        default: return std::nullopt;
    }
}

/// A camera's colours: BT.601 at limited range unless it says otherwise.
ColorSpace color_space_of(const spa_video_info_raw& info) {
    ColorSpace color_space{ColorMatrix::BT601, ColorRange::Limited};
    if (info.color_matrix == SPA_VIDEO_COLOR_MATRIX_BT709) color_space.matrix = ColorMatrix::BT709;
    if (info.color_range == SPA_VIDEO_COLOR_RANGE_0_255) color_space.range = ColorRange::Full;
    return color_space;
}

/// Buffers in memory we can read — or DMA-BUFs, for a format agreed on with
/// a modifier — with the metadata that says whether a picture is whole and
/// which part to show.
int buffer_params(spa_pod_builder& b, bool dma_buf, const spa_pod* params[3]) {
    spa_pod_frame frame;
    spa_pod_builder_push_object(&b, &frame, SPA_TYPE_OBJECT_ParamBuffers, SPA_PARAM_Buffers);
    const int types =
        dma_buf ? 1 << SPA_DATA_DmaBuf : (1 << SPA_DATA_MemFd) | (1 << SPA_DATA_MemPtr);
    spa_pod_builder_add(&b, SPA_PARAM_BUFFERS_dataType, SPA_POD_CHOICE_FLAGS_Int(types), 0);
    params[0] = static_cast<const spa_pod*>(spa_pod_builder_pop(&b, &frame));

    const auto meta = [&b](uint32_t type, size_t size) {
        spa_pod_frame f;
        spa_pod_builder_push_object(&b, &f, SPA_TYPE_OBJECT_ParamMeta, SPA_PARAM_Meta);
        spa_pod_builder_add(&b, SPA_PARAM_META_type, SPA_POD_Id(type), SPA_PARAM_META_size,
                            SPA_POD_Int(static_cast<int32_t>(size)), 0);
        return static_cast<const spa_pod*>(spa_pod_builder_pop(&b, &f));
    };
    params[1] = meta(SPA_META_Header, sizeof(spa_meta_header));
    params[2] = meta(SPA_META_VideoCrop, sizeof(spa_meta_region));
    return 3;
}

}  // namespace

class Capture::Stream final : private StreamThread::Events {
public:
    Stream(const CaptureConfig& config, Clock& clock, const std::atomic<uint32_t>& lines, Sink sink,
           EndHandler ended)
        : config_(config),
          clock_(clock),
          lines_(lines),
          sink_(std::move(sink)),
          pacer_(config.max_frame_rate),
          thread_(*this, std::move(ended)) {}

    Result<void> open() {
        uint8_t storage[8192];
        spa_pod_builder b{};
        spa_pod_builder_init(&b, storage, sizeof storage);
        std::vector<const spa_pod*> params;
        const bool camera = config_.kind == CaptureConfig::Kind::Camera;
        if (camera) {
            const spa_rectangle largest{config_.max_width, config_.max_height};
            params = {camera_format(b, largest, kSmoothRate), camera_format(b, largest, 0),
                      camera_format(b, std::nullopt, 0)};
        } else {
            // NV12 in BT.709 is what the GPU makes of a screen here.
            if (config_.gpu && config_.format == PixelFormat::NV12 &&
                config_.color_space.matrix == ColorMatrix::BT709) {
                if (Result<std::shared_ptr<dmabuf::Importer>> importer = dmabuf::open_importer())
                    importer_ = std::move(*importer);
            }
            params = screen_params(b);
        }
        StreamThread::Config stream;
        stream.fd = config_.fd;
        stream.node = config_.node;
        stream.name = camera ? "ratcast-camera" : "ratcast-capture";
        return thread_.open(
            stream,
            pw_properties_new(PW_KEY_MEDIA_TYPE, "Video", PW_KEY_MEDIA_CATEGORY, "Capture",
                              PW_KEY_MEDIA_ROLE, camera ? "Camera" : "Screen", nullptr),
            params);
    }

private:
    /// What a screen is asked for: DMA-BUFs in each format of the layouts
    /// the GPU reads — those that have not failed to import — then shared
    /// memory.
    std::vector<const spa_pod*> screen_params(spa_pod_builder& b) const {
        std::vector<const spa_pod*> params;
        if (importer_) {
            for (const ScreenFormat& format : kScreenFormats) {
                std::vector<uint64_t> modifiers = importer_->modifiers(format.drm);
                std::erase_if(modifiers, [&](uint64_t modifier) {
                    return std::ranges::find(refused_, modifier) != refused_.end();
                });
                if (!modifiers.empty())
                    params.push_back(
                        screen_format(b, config_.max_frame_rate, format.spa, modifiers));
            }
        }
        params.push_back(screen_format(b, config_.max_frame_rate));
        return params;
    }

    void on_param_changed(uint32_t id, const spa_pod* param) override {
        if (id != SPA_PARAM_Format) return;
        size_.reset();
        format_.reset();
        modifier_.reset();
        if (!param) return;
        // DMA-BUFs of layouts the sender has yet to choose among: it does,
        // and says the format again with the one it chose.
        const spa_pod_prop* modifier = spa_pod_find_prop(param, nullptr, SPA_FORMAT_VIDEO_modifier);
        if (modifier && (modifier->flags & SPA_POD_PROP_FLAG_DONT_FIXATE)) return;

        uint32_t media_type = 0;
        uint32_t media_subtype = 0;
        spa_video_info_raw info{};
        if (spa_format_parse(param, &media_type, &media_subtype) < 0 ||
            media_type != SPA_MEDIA_TYPE_video || media_subtype != SPA_MEDIA_SUBTYPE_raw ||
            spa_format_video_raw_parse(param, &info) < 0 || info.size.width == 0 ||
            info.size.height == 0) {
            return;
        }
        format_ = pixel_format(info.format);
        if (!format_) {
            LOG_WARN("engine", "cannot read pictures of format " << info.format);
            return;
        }
        if (modifier) {
            if (!importer_) return;  // never asked for
            modifier_ = info.modifier;
            fourcc_ = info.format == SPA_VIDEO_FORMAT_BGRA ? dmabuf::kArgb8888 : dmabuf::kXrgb8888;
        }
        size_ = info.size;
        color_space_ = color_space_of(info);
        if (modifier_) {
            LOG_INFO("engine", "capturing " << info.size.width << "x" << info.size.height
                                            << " in GPU memory, modifier 0x" << std::hex
                                            << *modifier_ << std::dec);
        } else {
            LOG_INFO("engine", "capturing " << info.size.width << "x" << info.size.height);
        }

        uint8_t storage[1024];
        spa_pod_builder b{};
        spa_pod_builder_init(&b, storage, sizeof storage);
        const spa_pod* params[3];
        const int count = buffer_params(b, modifier_.has_value(), params);
        pw_stream_update_params(thread_.stream(), params, static_cast<uint32_t>(count));
    }

    void on_remove_buffer(pw_buffer* buffer) override {
        if (importer_) importer_->forget(buffer->buffer);
    }

    /// The layout pictures came in will not import after all: asked for no
    /// more, the stream agrees on another, or on shared memory. With no
    /// buffer held.
    void refuse(uint64_t modifier) {
        LOG_WARN("engine", "a screen's layout 0x" << std::hex << modifier << std::dec
                                                  << " will not import: asked for no more");
        refused_.push_back(modifier);
        uint8_t storage[8192];
        spa_pod_builder b{};
        spa_pod_builder_init(&b, storage, sizeof storage);
        std::vector<const spa_pod*> params = screen_params(b);
        pw_stream_update_params(thread_.stream(), params.data(), uint32_t(params.size()));
    }

    void on_process() override {
        pw_stream* stream = thread_.stream();
        // Only the newest picture matters; older ones go straight back.
        pw_buffer* newest = nullptr;
        while (pw_buffer* buffer = pw_stream_dequeue_buffer(stream)) {
            if (newest) pw_stream_queue_buffer(stream, newest);
            newest = buffer;
        }
        if (!newest) return;

        const Timestamp now = clock_.now();
        std::optional<VideoFrame> picture;
        if (pacer_admits(newest, now)) picture = convert(*newest->buffer, now);
        pw_stream_queue_buffer(stream, newest);
        // Agreeing again takes the buffers away: only once none is held.
        if (const std::optional<uint64_t> refused = std::exchange(refusing_, std::nullopt))
            refuse(*refused);
        if (picture) sink_(std::move(*picture));
    }

    /// Whether `buffer` holds a whole picture that the pacer lets through.
    bool pacer_admits(const pw_buffer* buffer, Timestamp now) {
        const spa_buffer& b = *buffer->buffer;
        if (!size_ || !format_ || b.n_datas < 1 || !b.datas[0].chunk ||
            (b.datas[0].chunk->flags & SPA_CHUNK_FLAG_CORRUPTED) != 0) {
            return false;
        }
        // A DMA-BUF's chunk may say no size at all: senders leave it 0.
        if (b.datas[0].type != SPA_DATA_DmaBuf && b.datas[0].chunk->size == 0) return false;
        const auto* header = static_cast<const spa_meta_header*>(
            spa_buffer_find_meta_data(&b, SPA_META_Header, sizeof(spa_meta_header)));
        if (header && (header->flags & SPA_META_HEADER_FLAG_CORRUPTED) != 0) return false;
        return pacer_.admit(now);
    }

    /// The picture in `buffer`, cropped as its metadata says and converted.
    std::optional<VideoFrame> convert(const spa_buffer& buffer, Timestamp now) {
        const spa_data& data = buffer.datas[0];
        if (data.type == SPA_DATA_DmaBuf) return on_gpu(buffer, now);
        if (!data.data) {
            LOG_WARN("engine", "capture buffer of type " << data.type << " is not mapped");
            return std::nullopt;
        }
        std::optional<VideoFrame> view =
            *format_ == PixelFormat::BGRA ? packed_view(buffer, now) : yuv_view(buffer, now);
        if (!view) return std::nullopt;
        Result<VideoFrame> picture = convert_frame(*view, config_.format, config_.color_space);
        if (!picture) return std::nullopt;
        return std::move(*picture);
    }

    /// The part of a screen's picture its metadata says to show, of even
    /// size for 4:2:0 out; none if that is nothing.
    std::optional<dmabuf::Region> shown(const spa_buffer& buffer) const {
        dmabuf::Region region{0, 0, size_->width, size_->height};
        const auto* crop = static_cast<const spa_meta_region*>(
            spa_buffer_find_meta_data(&buffer, SPA_META_VideoCrop, sizeof(spa_meta_region)));
        if (crop && spa_meta_region_is_valid(crop) && crop->region.position.x >= 0 &&
            crop->region.position.y >= 0) {
            region.x = std::min(static_cast<uint32_t>(crop->region.position.x), size_->width - 1);
            region.y = std::min(static_cast<uint32_t>(crop->region.position.y), size_->height - 1);
            region.width = std::min(crop->region.size.width, size_->width - region.x);
            region.height = std::min(crop->region.size.height, size_->height - region.y);
        }
        if (config_.format != PixelFormat::BGRA) {  // 4:2:0 wants even sizes
            region.width &= ~1u;
            region.height &= ~1u;
        }
        if (region.width == 0 || region.height == 0) return std::nullopt;
        return region;
    }

    /// A screen's picture in DMA-BUFs, made NV12 by the GPU where it is:
    /// the part shown, made smaller as limit_size() asks.
    std::optional<VideoFrame> on_gpu(const spa_buffer& buffer, Timestamp now) {
        if (!importer_ || !modifier_) return std::nullopt;
        const std::optional<dmabuf::Region> region = shown(buffer);
        if (!region) return std::nullopt;
        dmabuf::Picture picture;
        picture.fourcc = fourcc_;
        picture.modifier = *modifier_;
        picture.width = size_->width;
        picture.height = size_->height;
        picture.plane_count = std::min<uint32_t>(buffer.n_datas, picture.planes.size());
        for (uint32_t i = 0; i < picture.plane_count; ++i) {
            const spa_data& data = buffer.datas[i];
            if (data.type != SPA_DATA_DmaBuf || !data.chunk) return std::nullopt;
            picture.planes[i] = {int(data.fd), data.chunk->offset,
                                 uint32_t(std::max<int32_t>(data.chunk->stride, 0))};
        }
        const PictureSize size = fit_lines(region->width, region->height, lines_.load());
        Result<VideoFrame> made = importer_->import(&buffer, picture, *region, size.width,
                                                    size.height, config_.color_space, now);
        if (!made) {
            refusing_ = std::exchange(modifier_, std::nullopt);  // no picture until agreed again
            return std::nullopt;
        }
        if (made->empty()) return std::nullopt;  // every one still held: dropped
        return std::move(*made);
    }

    /// A screen's BGRx picture, cropped as its metadata says.
    std::optional<VideoFrame> packed_view(const spa_buffer& buffer, Timestamp now) const {
        const spa_data& data = buffer.datas[0];
        const std::optional<dmabuf::Region> region = shown(buffer);
        if (!region) return std::nullopt;
        const auto [x, y, width, height] = *region;

        const int32_t chunk_stride = data.chunk->stride;
        const size_t stride =
            chunk_stride > 0 ? static_cast<size_t>(chunk_stride) : size_t{size_->width} * 4;
        const size_t offset = std::min(data.chunk->offset, data.maxsize);
        const size_t first = offset + y * stride + size_t{x} * 4;
        const size_t end = first + (height - 1) * stride + size_t{width} * 4;
        if (end > data.maxsize) {
            LOG_WARN("engine", "capture buffer is smaller than its picture: dropped");
            return std::nullopt;
        }
        const VideoFrame::Plane plane{static_cast<const uint8_t*>(data.data) + first, stride};
        return VideoFrame(PixelFormat::BGRA, width, height, {&plane, 1}, nullptr, now);
    }

    /// A camera's YUV picture: its planes in a block each, or one after the
    /// other in one block, rows a stride apart (the luma's, halved for I420's
    /// chroma, when the block says none).
    std::optional<VideoFrame> yuv_view(const spa_buffer& buffer, Timestamp now) const {
        const PixelFormat format = *format_;
        const uint32_t width = size_->width & ~1u;  // 4:2:0 out wants even sizes
        const uint32_t height = size_->height & ~1u;
        if (width == 0 || height == 0) return std::nullopt;
        const size_t planes = plane_count(format);
        std::array<VideoFrame::Plane, 3> view{};
        const auto fits = [&](const spa_data& data, size_t offset, size_t stride, size_t plane) {
            const size_t rows = plane_rows(format, plane, size_->height);
            return offset + (rows - 1) * stride + plane_row_bytes(format, plane, size_->width) <=
                   data.maxsize;
        };
        if (buffer.n_datas >= planes) {
            for (size_t i = 0; i < planes; ++i) {
                const spa_data& data = buffer.datas[i];
                if (!data.data || !data.chunk) return std::nullopt;
                const size_t stride = data.chunk->stride > 0
                                          ? size_t(data.chunk->stride)
                                          : plane_row_bytes(format, i, size_->width);
                const size_t offset = std::min(data.chunk->offset, data.maxsize);
                if (!fits(data, offset, stride, i)) return std::nullopt;
                view[i] = {static_cast<const uint8_t*>(data.data) + offset, stride};
            }
        } else {
            const spa_data& data = buffer.datas[0];
            const size_t luma_stride = data.chunk->stride > 0
                                           ? size_t(data.chunk->stride)
                                           : plane_row_bytes(format, 0, size_->width);
            size_t offset = std::min(data.chunk->offset, data.maxsize);
            for (size_t i = 0; i < planes; ++i) {
                const size_t stride =
                    i > 0 && format == PixelFormat::I420 ? luma_stride / 2 : luma_stride;
                if (!fits(data, offset, stride, i)) {
                    LOG_WARN("engine", "capture buffer is smaller than its picture: dropped");
                    return std::nullopt;
                }
                view[i] = {static_cast<const uint8_t*>(data.data) + offset, stride};
                offset += stride * plane_rows(format, i, size_->height);
            }
        }
        return VideoFrame(format, width, height, {view.data(), planes}, nullptr, now, color_space_);
    }

    const CaptureConfig config_;
    Clock& clock_;
    const std::atomic<uint32_t>& lines_;  ///< Capture::limit_size()'s
    const Sink sink_;

    // On the loop thread only.
    std::optional<spa_rectangle> size_;  ///< of the negotiated format
    std::optional<PixelFormat> format_;  ///< of its pictures, as read here
    ColorSpace color_space_;             ///< of a camera's YUV
    FramePacer pacer_;
    /// What reads a screen's DMA-BUFs, if asked for and there is one; the
    /// layouts it failed to import; the layout and format of the DMA-BUFs
    /// agreed on, if they were.
    std::shared_ptr<dmabuf::Importer> importer_;
    std::vector<uint64_t> refused_;
    std::optional<uint64_t> refusing_;  ///< one that failed, to be refused
    std::optional<uint64_t> modifier_;
    uint32_t fourcc_ = dmabuf::kXrgb8888;

    StreamThread thread_;  ///< last: it stops calling back before the rest goes
};

Capture::Capture(CaptureConfig config, Clock& clock) : config_(config), clock_(clock) {}

Capture::~Capture() { stop(); }

Result<void> Capture::start(Sink sink, EndHandler ended) {
    std::lock_guard lock(mutex_);
    if (stream_) return fail(Errc::InvalidArgument);
    auto stream =
        std::make_unique<Stream>(config_, clock_, lines_, std::move(sink), std::move(ended));
    if (Result<void> opened = stream->open(); !opened) return opened;
    stream_ = std::move(stream);
    return {};
}

void Capture::stop() {
    std::lock_guard lock(mutex_);
    stream_.reset();
}

}  // namespace ratcast::pipewire

#include "video_node.h"

#include <rhi/qrhi.h>
#include <QSGMaterial>
#include <QSGMaterialShader>
#include <QSGTexture>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <memory>
#include <optional>
#include <utility>

#include "ratcast/engine/video_convert.h"

#ifdef Q_OS_ANDROID
#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <android/hardware_buffer.h>

#include <QOpenGLContext>
#include <QOpenGLFunctions>

#include "ratcast/engine/android.h"
#endif

#ifdef RATCAST_VIDEO_DMA_BUF
#define EGL_NO_X11  // Xlib's macros (None, Bool, Status) break Qt's headers
#include <EGL/egl.h>
#include <EGL/eglext.h>

#include <QOpenGLContext>
#include <QOpenGLFunctions>

#include <atomic>
#include <cstring>

#include "ratcast/engine/dma_buf.h"
#endif

#ifdef Q_OS_WIN
#include <d3d11.h>
#include <wrl/client.h>

#include <atomic>

#include "ratcast/engine/shared_texture.h"
#endif

// Pictures in GPU memory whose planes video.frag reads as textures.
#if defined(RATCAST_VIDEO_DMA_BUF) || defined(Q_OS_WIN)
#define RATCAST_VIDEO_IMPORTED_PLANES
#endif

namespace ratcast::app {
namespace {

/// Releases a QRhi resource once the frames in flight that use it are done.
struct DeleteLater {
    void operator()(QRhiResource* resource) const { resource->deleteLater(); }
};

}  // namespace

/// One plane of the picture as a texture: made on the GPU when first needed
/// or when the picture's size changes, and filled from the picture's memory
/// each time the picture does.
class PlaneTexture final : public QSGTexture {
public:
    PlaneTexture() {
        setFiltering(Linear);
        setHorizontalWrapMode(ClampToEdge);
        setVerticalWrapMode(ClampToEdge);
    }

    /// Plane `index` of `picture`, to be uploaded at the next commit. The
    /// picture stays alive until the next set(): the upload reads it in place.
    void set(const VideoFrame& picture, size_t index) {
        picture_ = picture;
        index_ = index;
        const bool chroma = index > 0;
        size_ = chroma ? QSize(int(picture.width() + 1) / 2, int(picture.height() + 1) / 2)
                       : QSize(int(picture.width()), int(picture.height()));
        format_ =
            chroma && picture.format() == PixelFormat::NV12 ? QRhiTexture::RG8 : QRhiTexture::R8;
        pending_ = true;
    }

    qint64 comparisonKey() const override { return qint64(reinterpret_cast<quintptr>(this)); }
    QRhiTexture* rhiTexture() const override { return texture_.get(); }
    QSize textureSize() const override { return size_; }
    bool hasAlphaChannel() const override { return false; }
    bool hasMipmaps() const override { return false; }

    void commitTextureOperations(QRhi* rhi, QRhiResourceUpdateBatch* batch) override {
        if (!pending_) return;
        pending_ = false;
        if (!texture_ || texture_->pixelSize() != size_ || texture_->format() != format_) {
            texture_.reset(rhi->newTexture(format_, size_));
            if (!texture_->create()) {
                texture_.reset();
                return;
            }
        }
        const VideoFrame::Plane& plane = picture_.plane(index_);
        const size_t rows = plane_rows(picture_.format(), index_, picture_.height());
        QRhiTextureSubresourceUploadDescription upload(QByteArray::fromRawData(
            reinterpret_cast<const char*>(plane.data), qsizetype(plane.stride * rows)));
        upload.setDataStride(quint32(plane.stride));
        batch->uploadTexture(texture_.get(), QRhiTextureUploadEntry(0, 0, upload));
    }

private:
    VideoFrame picture_;
    size_t index_ = 0;
    QSize size_;
    QRhiTexture::Format format_ = QRhiTexture::R8;
    bool pending_ = false;
    std::unique_ptr<QRhiTexture, DeleteLater> texture_;
};

#ifdef RATCAST_VIDEO_IMPORTED_PLANES

namespace {

/// Pictures drawn from GPU memory since the process began: what tests look at
/// to tell this path from the read into memory.
std::atomic<uint64_t> drawn_in_place{0};

}  // namespace

#endif

#ifdef RATCAST_VIDEO_DMA_BUF

// ── A picture in VA-API's memory, through EGL ───────────────────────────────

namespace {

constexpr uint64_t kModifierInvalid = 0x00ffffffffffffffULL;  ///< DRM_FORMAT_MOD_INVALID

/// What importing a DMA-BUF into a texture takes, from the EGL of the
/// OpenGL context current on the render thread; empty where Qt Quick draws
/// through something else (GLX, Vulkan) or the driver lacks a part.
struct EglImport {
    EGLDisplay display = EGL_NO_DISPLAY;
    bool modifiers = false;  ///< EGL_EXT_image_dma_buf_import_modifiers
    PFNEGLCREATEIMAGEKHRPROC create_image = nullptr;
    PFNEGLDESTROYIMAGEKHRPROC destroy_image = nullptr;
    void (*image_target)(GLenum, void*) = nullptr;  ///< glEGLImageTargetTexture2DOES

    static const EglImport* current() {
        if (!QOpenGLContext::currentContext() || eglGetCurrentContext() == EGL_NO_CONTEXT)
            return nullptr;
        // One EGL display a process, as Qt's platforms have it.
        static const EglImport import = [] {
            EglImport found;
            const EGLDisplay display = eglGetCurrentDisplay();
            const char* extensions = eglQueryString(display, EGL_EXTENSIONS);
            const auto has = [&](const char* name) {
                return extensions && std::strstr(extensions, name) != nullptr;
            };
            if (!has("EGL_EXT_image_dma_buf_import") ||
                !QOpenGLContext::currentContext()->hasExtension("GL_OES_EGL_image")) {
                return found;
            }
            found.create_image =
                reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
            found.destroy_image = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(
                eglGetProcAddress("eglDestroyImageKHR"));
            found.image_target = reinterpret_cast<void (*)(GLenum, void*)>(
                eglGetProcAddress("glEGLImageTargetTexture2DOES"));
            if (found.create_image && found.destroy_image && found.image_target) {
                found.display = display;
                found.modifiers = has("EGL_EXT_image_dma_buf_import_modifiers");
            }
            return found;
        }();
        return import.display != EGL_NO_DISPLAY ? &import : nullptr;
    }

    /// Whether `plane` can be imported here at all.
    bool takes(const DmaBufPlane& plane) const {
        return plane.modifier == 0 || plane.modifier == kModifierInvalid || modifiers;
    }
};

}  // namespace

/// One plane of a picture in DMA-BUFs as a texture: an OpenGL texture of the
/// render thread's, an EGLImage of the plane its contents. Made on the render
/// thread, the context current.
class DmaBufTexture final : public QSGTexture {
public:
    DmaBufTexture() {
        setFiltering(Linear);
        setHorizontalWrapMode(ClampToEdge);
        setVerticalWrapMode(ClampToEdge);
    }

    ~DmaBufTexture() override {
        if (image_ != EGL_NO_IMAGE_KHR) import_->destroy_image(import_->display, image_);
        // Qt's context is current where nodes go, but for a window torn down
        // on another thread: its texture goes with it then.
        if (name_ != 0 && QOpenGLContext::currentContext())
            QOpenGLContext::currentContext()->functions()->glDeleteTextures(1, &name_);
    }

    /// `plane`, to be drawn from the next commit on; `keep` holds it. The one
    /// before is kept a frame longer: the GPU may still be drawing from it.
    void set(const EglImport& import, const DmaBufPlane& plane, std::shared_ptr<const void> keep,
             QRhiTexture::Format format) {
        import_ = &import;
        before_ = std::exchange(keep_, std::move(keep));
        plane_ = plane;
        format_ = format;
        size_ = QSize(int(plane.width), int(plane.height));
        pending_ = true;
    }

    qint64 comparisonKey() const override { return qint64(reinterpret_cast<quintptr>(this)); }
    QRhiTexture* rhiTexture() const override { return texture_.get(); }
    QSize textureSize() const override { return size_; }
    bool hasAlphaChannel() const override { return false; }
    bool hasMipmaps() const override { return false; }

    void commitTextureOperations(QRhi* rhi, QRhiResourceUpdateBatch*) override {
        if (!pending_) return;
        pending_ = false;
        QOpenGLContext* context = QOpenGLContext::currentContext();
        if (!context) return;
        QOpenGLFunctions* gl = context->functions();

        std::array<EGLint, 20> attributes{};
        size_t n = 0;
        const auto add = [&](EGLint key, EGLint value) {
            attributes[n++] = key;
            attributes[n++] = value;
        };
        add(EGL_WIDTH, EGLint(plane_.width));
        add(EGL_HEIGHT, EGLint(plane_.height));
        add(EGL_LINUX_DRM_FOURCC_EXT, EGLint(plane_.fourcc));
        add(EGL_DMA_BUF_PLANE0_FD_EXT, plane_.fd);
        add(EGL_DMA_BUF_PLANE0_OFFSET_EXT, EGLint(plane_.offset));
        add(EGL_DMA_BUF_PLANE0_PITCH_EXT, EGLint(plane_.pitch));
        if (plane_.modifier != kModifierInvalid && import_->modifiers) {
            add(EGL_DMA_BUF_PLANE0_MODIFIER_LO_EXT, EGLint(plane_.modifier & 0xffffffff));
            add(EGL_DMA_BUF_PLANE0_MODIFIER_HI_EXT, EGLint(plane_.modifier >> 32));
        }
        attributes[n] = EGL_NONE;
        const EGLImageKHR image = import_->create_image(
            import_->display, EGL_NO_CONTEXT, EGL_LINUX_DMA_BUF_EXT, nullptr, attributes.data());
        if (image == EGL_NO_IMAGE_KHR) return;  // the picture before stays

        // A texture of our own, Qt's wrapped around it: one Qt made would be
        // immutable storage, which an image cannot be given.
        if (name_ == 0) gl->glGenTextures(1, &name_);
        gl->glBindTexture(GL_TEXTURE_2D, name_);
        import_->image_target(GL_TEXTURE_2D, image);
        gl->glBindTexture(GL_TEXTURE_2D, 0);
        if (image_ != EGL_NO_IMAGE_KHR) import_->destroy_image(import_->display, image_);
        image_ = image;

        if (!texture_ || texture_->pixelSize() != size_ || texture_->format() != format_) {
            texture_.reset(rhi->newTexture(format_, size_));
            if (!texture_->createFrom({name_, 0})) texture_.reset();
        }
    }

private:
    const EglImport* import_ = nullptr;
    DmaBufPlane plane_;
    std::shared_ptr<const void> keep_;
    std::shared_ptr<const void> before_;
    QRhiTexture::Format format_ = QRhiTexture::R8;
    QSize size_;
    bool pending_ = false;
    GLuint name_ = 0;
    EGLImageKHR image_ = EGL_NO_IMAGE_KHR;
    std::unique_ptr<QRhiTexture, DeleteLater> texture_;
};

#endif

#ifdef Q_OS_WIN

// ── A picture in Direct3D 11's memory, through a shared texture ─────────────

/// A picture's shared texture, opened on the device Qt Quick draws with, and
/// the picture that holds it.
struct OpenedPicture {
    VideoFrame picture;
    Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;

    /// `picture` opened on `rhi`'s device: no texture where it is drawn with
    /// something else, on another GPU, or the picture is not shared.
    static OpenedPicture open(const VideoFrame& picture, QRhi* rhi) {
        OpenedPicture opened{picture, nullptr};
        if (!rhi || rhi->backend() != QRhi::D3D11) return opened;
        const std::optional<SharedTexture> shared = shared_texture_of(picture);
        const auto* handles = static_cast<const QRhiD3D11NativeHandles*>(rhi->nativeHandles());
        if (!shared || !handles || !handles->dev) return opened;
        auto* device = static_cast<ID3D11Device*>(handles->dev);
        if (FAILED(device->OpenSharedResource(shared->handle, IID_PPV_ARGS(&opened.texture))))
            opened.texture.Reset();
        return opened;
    }
};

/// One plane of a picture's shared texture, NV12, as a texture: a view of it,
/// R8 of its luma or RG8 of its chroma, as the format asked for says.
class SharedPlaneTexture final : public QSGTexture {
public:
    SharedPlaneTexture() {
        setFiltering(Linear);
        setHorizontalWrapMode(ClampToEdge);
        setVerticalWrapMode(ClampToEdge);
    }

    /// The plane of `texture`, kept by the material, of `size` samples, to be
    /// drawn from the next commit on.
    void set(ID3D11Texture2D* texture, QSize size, QRhiTexture::Format format) {
        source_ = texture;
        size_ = size;
        format_ = format;
        pending_ = true;
    }

    qint64 comparisonKey() const override { return qint64(reinterpret_cast<quintptr>(this)); }
    QRhiTexture* rhiTexture() const override { return texture_.get(); }
    QSize textureSize() const override { return size_; }
    bool hasAlphaChannel() const override { return false; }
    bool hasMipmaps() const override { return false; }

    void commitTextureOperations(QRhi* rhi, QRhiResourceUpdateBatch*) override {
        if (!pending_) return;
        pending_ = false;
        if (!texture_ || texture_->pixelSize() != size_ || texture_->format() != format_)
            texture_.reset(rhi->newTexture(format_, size_));
        // Another texture under the same QRhiTexture: its view made anew.
        if (!texture_->createFrom({quint64(reinterpret_cast<quintptr>(source_)), 0}))
            texture_.reset();
    }

private:
    ID3D11Texture2D* source_ = nullptr;
    QRhiTexture::Format format_ = QRhiTexture::R8;
    QSize size_;
    bool pending_ = false;
    std::unique_ptr<QRhiTexture, DeleteLater> texture_;
};

#endif

/// The picture's planes and how they map to colour.
class VideoMaterial final : public QSGMaterial {
public:
    void set_picture(const VideoFrame& picture) {
        nv12_ = picture.format() == PixelFormat::NV12;
        imported_ = false;
        for (size_t i = 0; i < picture.plane_count(); ++i) planes_[i].set(picture, i);
        yuv_to_rgb_ = rgb_from_yuv(picture.color_space());
    }

#ifdef RATCAST_VIDEO_DMA_BUF
    /// `picture`, NV12, drawn from `planes`, its DMA-BUFs.
    void set_picture(const VideoFrame& picture, const EglImport& import,
                     const DmaBufPicture& planes) {
        nv12_ = true;
        imported_ = true;
        imported_planes_[0].set(import, planes.planes[0], planes.keep, QRhiTexture::R8);
        imported_planes_[1].set(import, planes.planes[1], planes.keep, QRhiTexture::RG8);
        yuv_to_rgb_ = rgb_from_yuv(picture.color_space());
    }
#endif

#ifdef Q_OS_WIN
    /// `opened`, a picture with its texture, of `size`, drawn from it.
    void set_picture(OpenedPicture opened, QSize size) {
        nv12_ = true;
        imported_ = true;
        imported_planes_[0].set(opened.texture.Get(), size, QRhiTexture::R8);
        imported_planes_[1].set(opened.texture.Get(), size / 2, QRhiTexture::RG8);
        yuv_to_rgb_ = rgb_from_yuv(opened.picture.color_space());
        // Those before are kept while the GPU may still be drawing from them:
        // as many frames as Qt Quick has on their way to it.
        std::ranges::rotate(opened_, opened_.end() - 1);
        opened_.front() = std::move(opened);
    }
#endif

    /// The texture a sampler binding reads: Y at 1, then U at 2 and V at 3 —
    /// NV12's interleaved pair at both.
    QSGTexture& plane_at(int binding) {
        const int index = binding - 1;
#ifdef RATCAST_VIDEO_IMPORTED_PLANES
        if (imported_) return imported_planes_[index == 0 ? 0 : 1];
#endif
        return planes_[nv12_ && index == 2 ? 1 : index];
    }
    bool nv12() const { return nv12_; }
    const YuvToRgb& yuv_to_rgb() const { return yuv_to_rgb_; }

    QSGMaterialType* type() const override {
        static QSGMaterialType type;
        return &type;
    }
    QSGMaterialShader* createShader(QSGRendererInterface::RenderMode) const override;
    int compare(const QSGMaterial* other) const override {
        // Each picture is its own: never drawn in one batch with another.
        return this == other ? 0 : (this < other ? -1 : 1);
    }

private:
    std::array<PlaneTexture, 3> planes_;
#ifdef RATCAST_VIDEO_DMA_BUF
    std::array<DmaBufTexture, 2> imported_planes_;
#elif defined(Q_OS_WIN)
    std::array<OpenedPicture, 3> opened_;  ///< the one drawn, and the two before
    std::array<SharedPlaneTexture, 2> imported_planes_;
#endif
    bool nv12_ = false;
    bool imported_ = false;  ///< drawn from GPU memory: imported_planes_
    YuvToRgb yuv_to_rgb_{};
};

/// shaders/video.vert and video.frag: the uniform block is
/// { mat4 qt_Matrix; mat4 yuv_to_rgb; float qt_Opacity; int nv12; }.
class VideoShader final : public QSGMaterialShader {
public:
    VideoShader() {
        setShaderFileName(VertexStage, QStringLiteral(":/ratcast/video/shaders/video.vert.qsb"));
        setShaderFileName(FragmentStage, QStringLiteral(":/ratcast/video/shaders/video.frag.qsb"));
    }

    bool updateUniformData(RenderState& state, QSGMaterial* now, QSGMaterial*) override {
        auto* material = static_cast<VideoMaterial*>(now);
        char* data = state.uniformData()->data();
        if (state.isMatrixDirty()) std::memcpy(data, state.combinedMatrix().constData(), 64);
        // Column by column, as GLSL lays a mat4 out; alpha is always 1.
        std::array<float, 16> matrix{};
        for (int column = 0; column < 4; ++column) {
            for (int row = 0; row < 3; ++row) {
                matrix[column * 4 + row] = material->yuv_to_rgb()[row][column];
            }
        }
        matrix[15] = 1;
        std::memcpy(data + 64, matrix.data(), 64);
        if (state.isOpacityDirty()) {
            const float opacity = state.opacity();
            std::memcpy(data + 128, &opacity, 4);
        }
        const qint32 nv12 = material->nv12() ? 1 : 0;
        std::memcpy(data + 132, &nv12, 4);
        return true;
    }

    void updateSampledImage(RenderState& state, int binding, QSGTexture** texture, QSGMaterial* now,
                            QSGMaterial*) override {
        QSGTexture& plane = static_cast<VideoMaterial*>(now)->plane_at(binding);
        plane.commitTextureOperations(state.rhi(), state.resourceUpdateBatch());
        *texture = &plane;
    }
};

QSGMaterialShader* VideoMaterial::createShader(QSGRendererInterface::RenderMode) const {
    return new VideoShader;
}

#ifdef Q_OS_ANDROID

// ── A picture in Android's GPU memory ───────────────────────────────────────

/// The buffer of a picture in GPU memory as an external texture of OpenGL
/// ES's, through an EGLImage of it: drawn where it is, the GPU turning its
/// YUV into colour by what the buffer says it is. Made on the render thread,
/// Qt's context current.
class ExternalTexture final : public QSGTexture {
public:
    ExternalTexture() {
        setFiltering(Linear);
        setHorizontalWrapMode(ClampToEdge);
        setVerticalWrapMode(ClampToEdge);
    }

    ~ExternalTexture() override {
        if (image_ != EGL_NO_IMAGE_KHR) destroy_image_(display_, image_);
    }

    /// `picture`, in `buffer`, drawn from the next commit on. The picture
    /// before is kept a frame longer: the GPU may still be drawing from it.
    void set(const VideoFrame& picture, AHardwareBuffer* buffer) {
        before_ = std::exchange(picture_, picture);
        buffer_ = buffer;
        AHardwareBuffer_Desc desc{};
        AHardwareBuffer_describe(buffer, &desc);
        size_ = QSize(int(desc.width), int(desc.height));
        pending_ = true;
    }

    qint64 comparisonKey() const override { return qint64(reinterpret_cast<quintptr>(this)); }
    QRhiTexture* rhiTexture() const override { return texture_.get(); }
    QSize textureSize() const override { return size_; }
    bool hasAlphaChannel() const override { return false; }
    bool hasMipmaps() const override { return false; }

    void commitTextureOperations(QRhi* rhi, QRhiResourceUpdateBatch*) override {
        if (!pending_) return;
        pending_ = false;
        if (!native_client_buffer_) {
            native_client_buffer_ = reinterpret_cast<PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC>(
                eglGetProcAddress("eglGetNativeClientBufferANDROID"));
            create_image_ =
                reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
            destroy_image_ = reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(
                eglGetProcAddress("eglDestroyImageKHR"));
            image_target_ = reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(
                eglGetProcAddress("glEGLImageTargetTexture2DOES"));
        }
        QOpenGLContext* context = QOpenGLContext::currentContext();
        if (!context || !native_client_buffer_ || !create_image_ || !destroy_image_ ||
            !image_target_) {
            return;
        }
        // An external texture: Qt makes it, the image gives it its contents.
        if (!texture_) {
            texture_.reset(rhi->newTexture(QRhiTexture::RGBA8, size_, 1, QRhiTexture::ExternalOES));
            if (!texture_->create()) {
                texture_.reset();
                return;
            }
        }
        const EGLDisplay display = eglGetCurrentDisplay();
        const EGLint preserved[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
        const EGLImageKHR image = create_image_(display, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID,
                                                native_client_buffer_(buffer_), preserved);
        if (image == EGL_NO_IMAGE_KHR) return;
        QOpenGLFunctions* gl = context->functions();
        gl->glBindTexture(GL_TEXTURE_EXTERNAL_OES, GLuint(texture_->nativeTexture().object));
        image_target_(GL_TEXTURE_EXTERNAL_OES, static_cast<GLeglImageOES>(image));
        gl->glBindTexture(GL_TEXTURE_EXTERNAL_OES, 0);
        // The image before let go of: the texture holds this one now.
        if (image_ != EGL_NO_IMAGE_KHR) destroy_image_(display_, image_);
        image_ = image;
        display_ = display;
    }

private:
    VideoFrame picture_;
    VideoFrame before_;
    AHardwareBuffer* buffer_ = nullptr;  ///< kept by the picture
    QSize size_;
    bool pending_ = false;
    std::unique_ptr<QRhiTexture, DeleteLater> texture_;
    EGLDisplay display_ = EGL_NO_DISPLAY;
    EGLImageKHR image_ = EGL_NO_IMAGE_KHR;
    PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC native_client_buffer_ = nullptr;
    PFNEGLCREATEIMAGEKHRPROC create_image_ = nullptr;
    PFNEGLDESTROYIMAGEKHRPROC destroy_image_ = nullptr;
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC image_target_ = nullptr;
};

class ExternalMaterial final : public QSGMaterial {
public:
    ExternalTexture& texture() { return texture_; }

    QSGMaterialType* type() const override {
        static QSGMaterialType type;
        return &type;
    }
    QSGMaterialShader* createShader(QSGRendererInterface::RenderMode) const override;
    int compare(const QSGMaterial* other) const override {
        return this == other ? 0 : (this < other ? -1 : 1);
    }

private:
    ExternalTexture texture_;
};

/// shaders/video.vert and external.frag (external_gles.frag on OpenGL ES):
/// the uniform block is video.frag's, of which only the matrix and the
/// opacity are read.
class ExternalShader final : public QSGMaterialShader {
public:
    ExternalShader() {
        setShaderFileName(VertexStage, QStringLiteral(":/ratcast/video/shaders/video.vert.qsb"));
        setShaderFileName(FragmentStage,
                          QStringLiteral(":/ratcast/video/shaders/external.frag.qsb"));
    }

    bool updateUniformData(RenderState& state, QSGMaterial*, QSGMaterial*) override {
        char* data = state.uniformData()->data();
        if (state.isMatrixDirty()) std::memcpy(data, state.combinedMatrix().constData(), 64);
        if (state.isOpacityDirty()) {
            const float opacity = state.opacity();
            std::memcpy(data + 128, &opacity, 4);
        }
        return true;
    }

    void updateSampledImage(RenderState& state, int, QSGTexture** texture, QSGMaterial* now,
                            QSGMaterial*) override {
        ExternalTexture& picture = static_cast<ExternalMaterial*>(now)->texture();
        picture.commitTextureOperations(state.rhi(), state.resourceUpdateBatch());
        *texture = &picture;
    }
};

QSGMaterialShader* ExternalMaterial::createShader(QSGRendererInterface::RenderMode) const {
    return new ExternalShader;
}

#endif

// ── The node ────────────────────────────────────────────────────────────────

VideoNode::VideoNode() {
    setGeometry(new QSGGeometry(QSGGeometry::defaultAttributes_TexturedPoint2D(), 4));
    setFlags(OwnsMaterial | OwnsGeometry);
    planes_material();
}

VideoMaterial* VideoNode::planes_material() {
    if (!material_) {
        material_ = new VideoMaterial;
        setMaterial(material_);  // the one before deleted
    }
    return material_;
}

void VideoNode::set_picture(VideoFrame picture, [[maybe_unused]] QRhi* rhi) {
#if defined(Q_OS_ANDROID) || defined(RATCAST_VIDEO_DMA_BUF)
    const bool opengl = rhi && rhi->backend() == QRhi::OpenGLES2;
#endif
    QRectF source(0, 0, 1, 1);
    bool drawn = false;  // where it is
#ifdef Q_OS_ANDROID
    if (AHardwareBuffer* buffer = android::hardware_buffer_of(picture); buffer && opengl) {
        auto* external = dynamic_cast<ExternalMaterial*>(material());
        if (!external) {
            external = new ExternalMaterial;
            setMaterial(external);  // the one before deleted
            material_ = nullptr;
        }
        external->texture().set(picture, buffer);
        AHardwareBuffer_Desc desc{};
        AHardwareBuffer_describe(buffer, &desc);
        source = QRectF(0, 0, double(picture.width()) / desc.width,
                        double(picture.height()) / desc.height);
        drawn = true;
    }
#elif defined(RATCAST_VIDEO_DMA_BUF)
    if (const EglImport* import = opengl && picture.gpu() ? EglImport::current() : nullptr) {
        Result<DmaBufPicture> planes = export_dma_buf(picture);
        if (planes && import->takes(planes->planes[0]) && import->takes(planes->planes[1])) {
            planes_material()->set_picture(picture, *import, *planes);
            source = QRectF(0, 0, double(picture.width()) / planes->planes[0].width,
                            double(picture.height()) / planes->planes[0].height);
            drawn_in_place.fetch_add(1, std::memory_order_relaxed);
            drawn = true;
        }
    }
#elif defined(Q_OS_WIN)
    if (OpenedPicture opened = OpenedPicture::open(picture, rhi); opened.texture) {
        D3D11_TEXTURE2D_DESC desc;
        opened.texture->GetDesc(&desc);
        planes_material()->set_picture(std::move(opened), QSize(int(desc.Width), int(desc.Height)));
        source = QRectF(0, 0, double(picture.width()) / desc.Width,
                        double(picture.height()) / desc.Height);
        drawn_in_place.fetch_add(1, std::memory_order_relaxed);
        drawn = true;
    }
#endif
    if (!drawn) {
        if (picture.gpu()) {  // read out first
            Result<VideoFrame> read = download_frame(picture);
            if (!read) return;
            picture = std::move(*read);
        }
        planes_material()->set_picture(picture);
    }
    picture_size_ = QSize(int(picture.width()), int(picture.height()));
    if (source != source_) {
        source_ = source;
        placed_ = {};  // the geometry made anew by place()
    }
    markDirty(DirtyMaterial);
}

void VideoNode::place(const QRectF& rect) {
    if (rect == placed_) return;
    placed_ = rect;
    QSGGeometry::updateTexturedRectGeometry(geometry(), rect, source_);
    markDirty(DirtyGeometry);
}

uint64_t pictures_drawn_in_place() noexcept {
#ifdef RATCAST_VIDEO_IMPORTED_PLANES
    return drawn_in_place.load(std::memory_order_relaxed);
#else
    return 0;
#endif
}

QRectF fitted(QSizeF picture, const QRectF& bounds) {
    if (picture.isEmpty() || bounds.isEmpty()) return {};
    const QSizeF size = picture.scaled(bounds.size(), Qt::KeepAspectRatio);
    return {bounds.x() + (bounds.width() - size.width()) / 2,
            bounds.y() + (bounds.height() - size.height()) / 2, size.width(), size.height()};
}

QRectF snapped(const QRectF& rect, qreal ratio) {
    if (rect.isEmpty() || ratio <= 0) return rect;
    const auto snap = [ratio](qreal at) { return std::round(at * ratio) / ratio; };
    return QRectF(QPointF(snap(rect.left()), snap(rect.top())),
                  QPointF(snap(rect.right()), snap(rect.bottom())));
}

}  // namespace ratcast::app

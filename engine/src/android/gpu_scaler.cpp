// GpuScaler on Android: an RGBA picture in an AHardwareBuffer (the screen's)
// drawn smaller through OpenGL ES into another, of a pool of its own — read
// where it is through an EGLImage, as SurfaceDrawer reads it, and written
// where it goes through another.

#include "video/gpu_scaler.h"

#include <EGL/egl.h>
#include <EGL/eglext.h>
#include <GLES3/gl3.h>
// After GLES 3's own: the extensions' names, GL_TEXTURE_EXTERNAL_OES.
#include <GLES2/gl2ext.h>
#include <android/hardware_buffer.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <mutex>
#include <utility>
#include <vector>

#include "android/hardware_picture.h"

#include "librats/util/logger.h"

namespace ratcast {
namespace {

/// Pictures alive at once, at most: as Direct3D 11's pool (nv12_converter.h)
/// — one with the encoder, one kept for a keyframe, a few on their way.
constexpr size_t kPictures = 6;
/// The most taps each way a sample of the smaller picture is the mean of.
constexpr int kMostTaps = 4;

// A strip of two triangles over the picture drawn into, its first row the
// buffer's first: a framebuffer's rows and a texture's both start there, so
// unlike a window's (SurfaceDrawer) nothing is turned over.
constexpr const char* kVertexShader = R"(#version 300 es
uniform vec2 extent;
out vec2 at;
void main() {
    vec2 corner = vec2(float(gl_VertexID & 1), float(gl_VertexID >> 1));
    at = corner * extent;
    gl_Position = vec4(corner * 2.0 - 1.0, 0.0, 1.0);
}
)";

// Each sample the mean of what it covers of the picture — as libswscale's
// area filter makes a picture smaller, so that text stays legible as shapes
// — through `taps` x `taps` bilinear reads, each of up to four pixels.
constexpr const char* kAreaShader = R"(#version 300 es
#extension GL_OES_EGL_image_external_essl3 : require
precision highp float;
uniform samplerExternalOES picture;
uniform vec2 texel;
uniform vec2 footprint;
uniform ivec2 taps;
in vec2 at;
out vec4 colour;
void main() {
    vec3 sum = vec3(0.0);
    vec2 step = footprint / vec2(taps);
    for (int j = 0; j < taps.y; ++j) {
        for (int i = 0; i < taps.x; ++i) {
            vec2 offset = (vec2(float(i), float(j)) + 0.5) * step - 0.5 * footprint;
            sum += texture(picture, at + offset * texel).rgb;
        }
    }
    colour = vec4(sum / float(taps.x * taps.y), 1.0);
}
)";

GLuint compile(GLenum stage, const char* source) {
    const GLuint shader = glCreateShader(stage);
    glShaderSource(shader, 1, &source, nullptr);
    glCompileShader(shader);
    GLint compiled = GL_FALSE;
    glGetShaderiv(shader, GL_COMPILE_STATUS, &compiled);
    if (compiled) return shader;
    std::array<char, 512> log{};
    glGetShaderInfoLog(shader, GLsizei(log.size()), nullptr, log.data());
    LOG_WARN("engine", "a shader does not compile: " << log.data());
    glDeleteShader(shader);
    return 0;
}

GLuint link() {
    const GLuint vertex = compile(GL_VERTEX_SHADER, kVertexShader);
    const GLuint fragment = compile(GL_FRAGMENT_SHADER, kAreaShader);
    GLuint program = 0;
    if (vertex && fragment) {
        program = glCreateProgram();
        glAttachShader(program, vertex);
        glAttachShader(program, fragment);
        glLinkProgram(program);
        GLint linked = GL_FALSE;
        glGetProgramiv(program, GL_LINK_STATUS, &linked);
        if (!linked) {
            glDeleteProgram(program);
            program = 0;
        }
    }
    if (vertex) glDeleteShader(vertex);
    if (fragment) glDeleteShader(fragment);
    return program;
}

/// The buffers of one size; frames give theirs back from any thread, and
/// those of a size given up since are let go.
struct Pool {
    std::mutex mutex;
    uint64_t generation = 0;
    size_t out = 0;  ///< buffers of this generation held by frames
    std::vector<AHardwareBuffer*> free;

    ~Pool() {
        for (AHardwareBuffer* buffer : free) AHardwareBuffer_release(buffer);
    }

    void give_back(AHardwareBuffer* buffer, uint64_t of) {
        std::lock_guard lock(mutex);
        if (of != generation) {
            AHardwareBuffer_release(buffer);
            return;
        }
        --out;
        free.push_back(buffer);
    }

    /// Another size: what is free let go, what is out let go as it comes back.
    void start_over() {
        std::lock_guard lock(mutex);
        ++generation;
        out = 0;
        for (AHardwareBuffer* buffer : free) AHardwareBuffer_release(buffer);
        free.clear();
    }
};

}  // namespace

struct GpuScaler::State {
    ~State() {
        if (context != EGL_NO_CONTEXT) {
            if (const Current current(*this); current) {
                glDeleteProgram(program);
                glDeleteTextures(1, &source);
                glDeleteTextures(1, &target);
                glDeleteFramebuffers(1, &framebuffer);
            }
            eglDestroyContext(display, context);
        }
        if (surface != EGL_NO_SURFACE) eglDestroySurface(display, surface);
    }

    /// Ours current on this thread for as long as it lives, whatever was
    /// current before current again after.
    class Current {
    public:
        explicit Current(const State& state)
            : state_(state),
              display_(eglGetCurrentDisplay()),
              draw_(eglGetCurrentSurface(EGL_DRAW)),
              read_(eglGetCurrentSurface(EGL_READ)),
              context_(eglGetCurrentContext()),
              made_(eglMakeCurrent(state.display, state.surface, state.surface, state.context)) {}
        ~Current() {
            if (display_ != EGL_NO_DISPLAY) {
                eglMakeCurrent(display_, draw_, read_, context_);
            } else {
                eglMakeCurrent(state_.display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT);
            }
        }
        Current(const Current&) = delete;
        Current& operator=(const Current&) = delete;
        explicit operator bool() const noexcept { return made_; }

    private:
        const State& state_;
        const EGLDisplay display_;
        const EGLSurface draw_;
        const EGLSurface read_;
        const EGLContext context_;
        const bool made_;
    };

    /// A context of its own, on a pbuffer of a pixel: it draws only into
    /// buffers of its own.
    Result<void> open() {
        display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
        if (display == EGL_NO_DISPLAY || !eglInitialize(display, nullptr, nullptr))
            return fail(Errc::Unavailable);
        const EGLint wanted[] = {EGL_RED_SIZE,
                                 8,
                                 EGL_GREEN_SIZE,
                                 8,
                                 EGL_BLUE_SIZE,
                                 8,
                                 EGL_RENDERABLE_TYPE,
                                 EGL_OPENGL_ES3_BIT_KHR,
                                 EGL_SURFACE_TYPE,
                                 EGL_PBUFFER_BIT,
                                 EGL_NONE};
        EGLConfig config = nullptr;
        EGLint found = 0;
        if (!eglChooseConfig(display, wanted, &config, 1, &found) || found < 1)
            return fail(Errc::Unavailable);
        const EGLint version[] = {EGL_CONTEXT_CLIENT_VERSION, 3, EGL_NONE};
        context = eglCreateContext(display, config, EGL_NO_CONTEXT, version);
        const EGLint size[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
        surface = eglCreatePbufferSurface(display, config, size);
        native_client_buffer = reinterpret_cast<PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC>(
            eglGetProcAddress("eglGetNativeClientBufferANDROID"));
        create_image =
            reinterpret_cast<PFNEGLCREATEIMAGEKHRPROC>(eglGetProcAddress("eglCreateImageKHR"));
        destroy_image =
            reinterpret_cast<PFNEGLDESTROYIMAGEKHRPROC>(eglGetProcAddress("eglDestroyImageKHR"));
        image_target = reinterpret_cast<PFNGLEGLIMAGETARGETTEXTURE2DOESPROC>(
            eglGetProcAddress("glEGLImageTargetTexture2DOES"));
        if (context == EGL_NO_CONTEXT || surface == EGL_NO_SURFACE || !native_client_buffer ||
            !create_image || !destroy_image || !image_target) {
            return fail(Errc::Unavailable);
        }

        const Current current(*this);
        if (!current) return fail(Errc::Unavailable);
        program = link();
        if (!program) return fail(Errc::Unavailable);
        glGenTextures(1, &source);
        glBindTexture(GL_TEXTURE_EXTERNAL_OES, source);
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_EXTERNAL_OES, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        glGenTextures(1, &target);
        glGenFramebuffers(1, &framebuffer);
        glUseProgram(program);
        glUniform1i(glGetUniformLocation(program, "picture"), 0);
        extent = glGetUniformLocation(program, "extent");
        texel = glGetUniformLocation(program, "texel");
        footprint = glGetUniformLocation(program, "footprint");
        taps = glGetUniformLocation(program, "taps");
        return glGetError() == GL_NO_ERROR ? Result<void>{} : fail(Errc::Unavailable);
    }

    /// A buffer of `width` x `height` to draw into, given back to the pool
    /// with the last frame over it; null while every one is out. Fails with
    /// Unavailable where a new one would not be allocated.
    Result<AHardwareBuffer*> take(uint32_t width, uint32_t height, uint64_t& generation) {
        if (width != pool_width || height != pool_height) {
            pool->start_over();
            pool_width = width;
            pool_height = height;
        }
        {
            std::lock_guard lock(pool->mutex);
            generation = pool->generation;
            if (!pool->free.empty()) {
                AHardwareBuffer* buffer = pool->free.back();
                pool->free.pop_back();
                ++pool->out;
                return buffer;
            }
            if (pool->out == kPictures) return nullptr;
            ++pool->out;
        }
        AHardwareBuffer_Desc desc{};
        desc.width = width;
        desc.height = height;
        desc.layers = 1;
        desc.format = AHARDWAREBUFFER_FORMAT_R8G8B8A8_UNORM;
        // Drawn into here; then drawn into an encoder's surface, or read by
        // the CPU for any other encoder.
        desc.usage = AHARDWAREBUFFER_USAGE_GPU_COLOR_OUTPUT |
                     AHARDWAREBUFFER_USAGE_GPU_SAMPLED_IMAGE |
                     AHARDWAREBUFFER_USAGE_CPU_READ_RARELY;
        AHardwareBuffer* buffer = nullptr;
        if (const int error = AHardwareBuffer_allocate(&desc, &buffer); error != 0 || !buffer) {
            {
                std::lock_guard lock(pool->mutex);
                if (generation == pool->generation) --pool->out;
            }
            LOG_WARN("engine", "no buffer of " << width << "x" << height
                                               << " to draw a picture smaller into: " << error);
            return fail(Errc::Unavailable);
        }
        return buffer;
    }

    /// An image of `buffer` for the GL; none where EGL will not make one.
    EGLImageKHR image_of(AHardwareBuffer* buffer) const {
        const EGLint preserved[] = {EGL_IMAGE_PRESERVED_KHR, EGL_TRUE, EGL_NONE};
        return create_image(display, EGL_NO_CONTEXT, EGL_NATIVE_BUFFER_ANDROID,
                            native_client_buffer(buffer), preserved);
    }

    Result<VideoFrame> scale(const VideoFrame& picture, AHardwareBuffer* from, uint32_t width,
                             uint32_t height) {
        const Current current(*this);
        if (!current) return fail(Errc::Internal);
        uint64_t generation = 0;
        const Result<AHardwareBuffer*> taken = take(width, height, generation);
        if (!taken) return fail(taken.error());  // the CPU's way instead
        AHardwareBuffer* into = *taken;
        if (!into) return VideoFrame{};  // every one out: none this time
        std::shared_ptr<const void> owner(into, [pool = pool, generation](const void* given) {
            pool->give_back(static_cast<AHardwareBuffer*>(const_cast<void*>(given)), generation);
        });

        const EGLImageKHR read = image_of(from);
        const EGLImageKHR written = image_of(into);
        const auto done = [&] {
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            if (read != EGL_NO_IMAGE_KHR) destroy_image(display, read);
            if (written != EGL_NO_IMAGE_KHR) destroy_image(display, written);
        };
        if (read == EGL_NO_IMAGE_KHR || written == EGL_NO_IMAGE_KHR) {
            done();
            return fail(Errc::Internal);
        }
        glBindTexture(GL_TEXTURE_2D, target);
        image_target(GL_TEXTURE_2D, static_cast<GLeglImageOES>(written));
        glBindFramebuffer(GL_FRAMEBUFFER, framebuffer);
        glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, target, 0);
        if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
            LOG_WARN("engine", "an AHardwareBuffer is not drawn into: " << glGetError());
            done();
            return fail(Errc::Internal);
        }
        glViewport(0, 0, GLsizei(width), GLsizei(height));

        AHardwareBuffer_Desc desc{};
        AHardwareBuffer_describe(from, &desc);
        const float across = float(picture.width()) / float(width);
        const float down = float(picture.height()) / float(height);
        glUseProgram(program);
        glUniform2f(extent, float(picture.width()) / float(desc.width),
                    float(picture.height()) / float(desc.height));
        glUniform2f(texel, 1.0f / float(desc.width), 1.0f / float(desc.height));
        glUniform2f(footprint, across, down);
        // A tap reads two pixels each way: as many as cover what a sample does.
        glUniform2i(taps, std::clamp(int(std::ceil(across / 2)), 1, kMostTaps),
                    std::clamp(int(std::ceil(down / 2)), 1, kMostTaps));
        glActiveTexture(GL_TEXTURE0);
        glBindTexture(GL_TEXTURE_EXTERNAL_OES, source);
        image_target(GL_TEXTURE_EXTERNAL_OES, static_cast<GLeglImageOES>(read));
        glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
        // Whoever takes the picture — an encoder's own context, the CPU —
        // finds it drawn.
        glFinish();
        const GLenum error = glGetError();
        done();
        if (error != GL_NO_ERROR) {
            LOG_WARN("engine", "a picture was not drawn smaller: " << error);
            return fail(Errc::Internal);
        }
        VideoFrame scaled = android::gpu_frame_of(into, std::move(owner), width, height,
                                                  picture.capture_time(), picture.color_space());
        if (scaled.empty()) return fail(Errc::Internal);
        return scaled;
    }

    EGLDisplay display = EGL_NO_DISPLAY;
    EGLContext context = EGL_NO_CONTEXT;
    EGLSurface surface = EGL_NO_SURFACE;
    PFNEGLGETNATIVECLIENTBUFFERANDROIDPROC native_client_buffer = nullptr;
    PFNEGLCREATEIMAGEKHRPROC create_image = nullptr;
    PFNEGLDESTROYIMAGEKHRPROC destroy_image = nullptr;
    PFNGLEGLIMAGETARGETTEXTURE2DOESPROC image_target = nullptr;
    GLuint program = 0;
    GLint extent = -1;
    GLint texel = -1;
    GLint footprint = -1;
    GLint taps = -1;
    GLuint source = 0;  ///< the picture drawn from
    GLuint target = 0;  ///< the buffer drawn into
    GLuint framebuffer = 0;

    std::shared_ptr<Pool> pool = std::make_shared<Pool>();
    uint32_t pool_width = 0;
    uint32_t pool_height = 0;
};

GpuScaler::GpuScaler() = default;

GpuScaler::~GpuScaler() = default;

Result<VideoFrame> GpuScaler::scale(const VideoFrame& picture, uint32_t width, uint32_t height) {
    AHardwareBuffer* from = android::hardware_buffer_of(picture);
    if (!from || picture.format() != PixelFormat::RGBA) return fail(Errc::Unsupported);
    if (width == 0 || height == 0 || width % 2 != 0 || height % 2 != 0)
        return fail(Errc::InvalidArgument);
    if (!state_) {
        auto state = std::make_unique<State>();
        if (Result<void> opened = state->open(); !opened) {
            LOG_INFO("engine", "no OpenGL ES 3 to make pictures smaller with: " << eglGetError());
            state_ = std::make_unique<State>();  // one with no context: not tried again
            return fail(Errc::Unsupported);
        }
        state_ = std::move(state);
    }
    if (state_->context == EGL_NO_CONTEXT) return fail(Errc::Unsupported);
    return state_->scale(picture, from, width, height);
}

}  // namespace ratcast

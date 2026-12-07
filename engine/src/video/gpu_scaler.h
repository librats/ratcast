#pragma once

/**
 * @file gpu_scaler.h
 * @brief Pictures in GPU memory made smaller where they are.
 *
 * What FrameScaler asks first of a picture in a GPU's memory, rather than
 * read it into memory and make it smaller on the CPU: a share's smaller
 * layers, each from the screen's pictures as large as its largest. Where it
 * can, the picture never leaves the GPU — an encoder of that GPU's pictures
 * reads it where it is, any other reads one already smaller. Direct3D 11's
 * NV12, through the device's video processor (windows/nv12_converter.h);
 * Android's RGBA in AHardwareBuffers (the screen's), drawn smaller through
 * OpenGL ES (android/gpu_scaler.cpp: each sample the mean of what it covers);
 * macOS's NV12 on IOSurfaces, by VideoToolbox's pixel transfer (the mean
 * too), for its encoders to take as they are; each into a pool of its own.
 * Elsewhere none: pictures in memory already.
 */

#include <cstdint>
#include <memory>

#include "ratcast/core/result.h"
#include "ratcast/engine/video_frame.h"

namespace ratcast {

class GpuScaler {
public:
    GpuScaler();
    ~GpuScaler();
    GpuScaler(const GpuScaler&) = delete;
    GpuScaler& operator=(const GpuScaler&) = delete;

    /// `picture`, in GPU memory, made `width` x `height` (even) where it is,
    /// with its capture time and colour space; an empty frame while every
    /// picture made is still held. Fails with Unsupported for a picture not
    /// made smaller so here — another GPU's, another format, a device with
    /// no video processor or OpenGL ES 3 — which the caller reads into
    /// memory instead; with another error where the GPU failed at it (a
    /// buffer it would not allocate, a draw that failed), which the caller
    /// reads into memory as well, and after a few asks the GPU no more.
    /// Not thread-safe.
    Result<VideoFrame> scale(const VideoFrame& picture, uint32_t width, uint32_t height);

private:
    struct State;
    std::unique_ptr<State> state_;
};

}  // namespace ratcast

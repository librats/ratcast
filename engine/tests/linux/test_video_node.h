#pragma once

/**
 * @file test_video_node.h
 * @brief A stand-in for a compositor's screen, or a camera, on the user's
 *        PipeWire daemon.
 *
 * A video source node that sends BGRx pictures in shared memory, the way
 * GNOME's and KDE's screen casts do, with the same metadata, and that can be
 * resized or taken away — what pipewire::Capture has to cope with, without a
 * compositor or a portal dialog in the way. Or one that says it is a camera
 * and sends what cameras send: YUY2, NV12 or I420, rows padded, planes one
 * after the other in a block or a block each. Or a screen that shares
 * DMA-BUFs alone, as GNOME's and KDE's do where the receiver asks: offered in
 * layouts of the GPU's, one of them fixed among those the receiver takes too,
 * buffers allocated by the node itself through GBM (where the tests are built
 * with VA-API; elsewhere create() gives none).
 */

#include <cstdint>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "ratcast/engine/video_frame.h"

namespace ratcast::test {

class TestVideoNode {
public:
    struct Crop {
        int32_t x, y;
        uint32_t width, height;
    };

    struct Options {
        PixelFormat format = PixelFormat::BGRA;  ///< sent as BGRx
        bool camera = false;                     ///< a camera's role, not a screen's
        std::string name = "ratcast test screen";
        bool block_per_plane = false;
        /// A screen sharing BGRx DMA-BUFs alone, in one of these layouts;
        /// none for shared memory.
        std::vector<uint64_t> modifiers = {};
        /// The first layout fixed on described so that no GPU reads it (an
        /// offset past the buffer's end): the receiver's refusing it seen.
        bool unreadable_first = false;
    };

    /// A node of `width` x `height`, ready to be connected to; nullptr when
    /// there is no PipeWire daemon (or it would not take the node).
    static std::unique_ptr<TestVideoNode> create(uint32_t width, uint32_t height, Options options);
    static std::unique_ptr<TestVideoNode> create(uint32_t width, uint32_t height) {
        return create(width, height, Options{});
    }
    ~TestVideoNode();

    uint32_t node_id() const noexcept;

    /// Send `picture` — in the node's format and size — with crop metadata if
    /// `crop`.
    /// Dropped when no one is connected or every buffer is taken.
    void show(const VideoFrame& picture, std::optional<Crop> crop = std::nullopt);

    /// Change the node's size, as a resized window does.
    void resize(uint32_t width, uint32_t height);

    /// The layouts it has fixed on in turn, DMA-BUFs shared.
    std::vector<uint64_t> fixed() const;

    class Impl;

private:
    explicit TestVideoNode(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

}  // namespace ratcast::test

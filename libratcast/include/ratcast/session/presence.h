#pragma once

/**
 * @file presence.h
 * @brief Who a peer is in a call, as it says: a name, whether it is muted or
 * deafened or recording the call, and what it can show of a share — the
 * video codecs it decodes as they come, how fast, and its screen's lines.
 *
 * A session tells its own to every peer as it connects and again whenever it
 * changes (MediaSession::set_presence()); a receiver keeps the last each peer
 * told it. Nothing in it is checked beyond its form: a name is what the peer
 * calls itself, and a decoder's speed what it found or guessed.
 */

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "ratcast/export.h"
#include "ratcast/stream/stream_description.h"

namespace ratcast {

/// A video codec a peer decodes a share of as it comes.
struct VideoDecoding {
    Codec codec = Codec::H264;
    /// By the device's hardware: a phone's, or a GPU's.
    bool hardware = false;
    /// The pixels a second it decodes, in millions — measured as it played,
    /// or guessed until it has — of which a sender takes no more than it
    /// leaves room for; 0: not said, held to nothing.
    uint32_t mpixels = 0;

    friend bool operator==(const VideoDecoding&, const VideoDecoding&) = default;
};

struct Presence {
    /// The longest name, in bytes of UTF-8: 32 characters of any script.
    static constexpr size_t kMaxNameSize = 128;
    static constexpr size_t kMaxIdentitySize = 512;
    /// The most codecs said, and the most lines of a screen.
    static constexpr size_t kMaxDecodes = 16;
    static constexpr uint32_t kMaxScreenLines = StreamDescription::kMaxDimension;

    std::string name;       ///< UTF-8 without control characters; may be empty
    bool muted = false;     ///< not heard: its microphone off
    bool deafened = false;  ///< hears nobody
    /// The video codecs it plays a share of as it comes — on a phone, those
    /// its hardware decodes — best first; what a sender's pictures to it are
    /// coded in follows them, and their size how fast it decodes them.
    /// Empty: not said (a server, which decodes nothing), which holds no
    /// sender to anything.
    std::vector<VideoDecoding> decodes = {};
    /// The lines of its screen — the shorter side, in pixels; the largest of
    /// its screens — which a share is shown at, at most: what a sender's
    /// pictures to it need no more of. 0: not said.
    uint32_t screen_lines = 0;
    /// Who it is, beyond its peer id — the client's (an identity card: whose
    /// device it is, signed by them); bytes this library passes on and never
    /// reads, at most kMaxIdentitySize. Empty: not said.
    std::vector<uint8_t> identity = {};
    /// Recording the call: what it hears, and what it sees or shares.
    bool recording = false;

    /// What it says of `codec`; none where it does not decode it.
    const VideoDecoding* decoding(Codec codec) const noexcept {
        for (const VideoDecoding& decoding : decodes) {
            if (decoding.codec == codec) return &decoding;
        }
        return nullptr;
    }

    friend bool operator==(const Presence&, const Presence&) = default;
};

/// Whether `presence` can be told: a name of at most kMaxNameSize bytes of
/// valid UTF-8 without control characters, at most kMaxDecodes video codecs,
/// each once, a screen of at most kMaxScreenLines, and an identity of at most
/// kMaxIdentitySize bytes.
RATCAST_EXPORT bool is_valid(const Presence& presence) noexcept;

}  // namespace ratcast

#pragma once

/**
 * @file simulcast.h
 * @brief What a share is sent in for the viewers it has: which layers, and
 * which of them each viewer plays.
 *
 * One stream for everyone is held to the least of them: a viewer whose
 * computer decodes 1080 lines in software, or whose screen has no more, or
 * whose path carries less, pulls down those who could take 4K. So a share
 * goes in up to a few layers (simulcast: the same pictures coded apart, each
 * a stream of its own, StreamDescription::simulcast), each viewer playing the
 * one it can take, and no layer is sent that nobody plays.
 *
 * What a viewer can take (reach_of()) is what it says of itself (Presence):
 * the lines of its screen — nothing past them is seen — and how fast it
 * decodes each codec, measured as it played or guessed until it has. AV1
 * first: the most picture for the bits, and decoded well enough in software
 * for 1080 lines on most computers; another codec only where AV1 would not
 * reach as many lines as the screen shows, or 1080. And where it is held to
 * fewer lines for its path (PathCeilings): a path far narrower than the
 * others on its layer, which would pull the layer's bitrate down for all.
 *
 * The sender plans the layers from what its viewers can take
 * (plan_layers()): one for each kind of viewer, merged down to the most it
 * sends — a viewer of a layer merged into one of fewer lines loses the least
 * — and tells each viewer which to play. Its encoders are a limit too: one
 * the CPU codes costs as much again for each layer, so a codec coded in
 * software here goes in one layer, the largest, and the viewers of the rest
 * in a codec the GPU codes (EncoderLimits). A viewer that has not been told
 * yet chooses for itself the same way (choose_layer()).
 *
 * How fast a viewer decodes is guessed at first (guessed_mpixels()), then
 * told as it is found playing (DecoderSpeed): faster as it keeps up, slower
 * at once where it falls behind.
 *
 * Sizes are lines, as video sizes are named — the shorter side — in the
 * steps SizeAdapter goes through (2160, 1440, 1080, 720); 0 is as the
 * pictures come, no fewer. Pure logic: the publisher's planner and the
 * call's choice of layer ask it.
 */

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <span>
#include <vector>

#include "ratcast/core/time.h"
#include "ratcast/session/media_network.h"
#include "ratcast/session/presence.h"
#include "ratcast/stream/stream_description.h"

namespace ratcast {

/// Of what a viewer decodes, what a sender takes: room for pictures that
/// decode slower than most, and for the rest of what the computer does.
inline constexpr double kDecodeRoom = 0.75;

/// `lines` as a limit: 0, none.
constexpr uint32_t as_limit(uint32_t lines) noexcept { return lines == 0 ? UINT32_MAX : lines; }
/// The fewer of two limits in lines, 0 none.
constexpr uint32_t fewer_lines(uint32_t a, uint32_t b) noexcept {
    const uint32_t least = std::min(as_limit(a), as_limit(b));
    return least == UINT32_MAX ? 0 : least;
}

/// The step a screen of `screen_lines` shows a share best at: the nearest of
/// SizeAdapter's (as a ratio: 900 lines take 1080, 1200 take 1080, 1800 take
/// 2160); 0 for a screen not said or of more than the largest step.
uint32_t lines_for_screen(uint32_t screen_lines) noexcept;

/// The most lines, a step, a decoder of `mpixels` million pixels a second
/// keeps up with at `frame_rate`, pictures shaped `aspect` (the longer side
/// over the shorter), with kDecodeRoom: the least step if none; 0 for a
/// decoder whose speed is not said.
uint32_t lines_for_decoder(uint32_t mpixels, uint32_t frame_rate, double aspect) noexcept;

/// The most lines, a step, a path that carries `bits_per_second` takes well:
/// what the size needs (bitrate_for_size() of `at_1080p60`, as SizeAdapter
/// goes up at, 60%) within it; the least step if none.
uint32_t lines_for_path(uint64_t bits_per_second, uint32_t frame_rate, double aspect,
                        uint32_t at_1080p60) noexcept;

/// What a software decoder of `codec` is taken to manage, in million pixels a
/// second, on a computer of `threads` hardware threads, until it has been
/// measured: a laptop's eight decode AV1 at 1080 lines and 60 a second.
uint32_t guessed_mpixels(Codec codec, unsigned threads) noexcept;

/// What a viewer can take of a share.
struct ViewerReach {
    Codec codec = Codec::AV1;  ///< what it plays it in
    uint32_t lines = 0;        ///< the most lines, a step; 0: as the pictures come
    friend bool operator==(const ViewerReach&, const ViewerReach&) = default;
};

/// What `viewer` can take of a share coded in one of `codecs` — the sender's,
/// best first, those it has an encoder for — at `frame_rate`, shaped
/// `aspect`, sent at no more than `most_lines` (what is asked of the share
/// and what its pictures have; 0 none): the first of them it decodes fast
/// enough for as many lines as its screen shows (lines_for_screen()), or 1080
/// where it shows more or did not say — no more than the share is sent at:
/// another codec for lines it never gets would be a layer more for nothing;
/// else the one it decodes the most lines of, the first of those alike. The
/// lines are what it can take, whatever the share is sent at. A viewer that
/// says nothing of what it decodes takes the first, as many lines as its
/// screen shows; one that decodes none of them too (it plays nothing
/// whatever is sent).
ViewerReach reach_of(const Presence& viewer, std::span<const Codec> codecs, uint32_t frame_rate,
                     double aspect, uint32_t most_lines = 0);

/// The screen (Presence::screen_lines) each of `viewers` is taken to have
/// where one layer is all their sender's encoders allow: the largest of
/// theirs — 0, as the pictures come, where a viewer is not known or does not
/// say. A screen of fewer lines shows a layer of more as well, only smaller:
/// it holds nobody else down, as a slow decoder must.
uint32_t screen_for_all(std::span<const std::optional<Presence>> viewers) noexcept;

/// A viewer as the planner sees it.
struct SimulcastViewer {
    ViewerReach reach;
    /// Every codec it decodes, which a layer of another codec merged with
    /// its own may be coded in instead; empty: any.
    std::vector<Codec> decodes = {};
    /// What it takes in a codec not coded in software here
    /// (EncoderLimits::software), where no layer more of its own is; none
    /// where it decodes none of those.
    std::optional<ViewerReach> otherwise = std::nullopt;
};

/// What the sender's encoders allow of a share's layers. A layer in a codec
/// the GPU codes costs next to nothing; one the CPU codes, as much again as
/// the one before.
struct EncoderLimits {
    /// Codecs whose encoder here is the CPU's.
    std::vector<Codec> software = {};
    /// Layers in those at most, all together (one or more).
    size_t most_software = 1;
    /// Codecs no layer has been coded in yet, the encoder not known: one
    /// layer of each at most, to find out.
    std::vector<Codec> untried = {};
};

/// A layer: its codec and the most lines it is sent at (0: as the pictures
/// come).
struct LayerPlan {
    Codec codec = Codec::AV1;
    uint32_t lines = 0;
    friend bool operator==(const LayerPlan&, const LayerPlan&) = default;
};

struct SimulcastPlan {
    std::vector<LayerPlan> layers;  ///< the most lines first
    std::vector<size_t> layer_of;   ///< each viewer's, by its index in what was given
    /// Each viewer's: whether it was moved off what it takes for the
    /// encoders (EncoderLimits), to what it takes otherwise or a layer there is.
    std::vector<bool> moved = {};
};

/// The layers of a share for `viewers`, at most `most_layers` (one or more):
/// one for each codec and lines they can take — no more than `top_lines`
/// (asked of the share; 0 none), and as many as `source_lines` (what the
/// pictures have; 0 not known) or more all one, `top_lines`.
///
/// No more in software than `encoders` allow, nor more than one of a codec
/// untried: of those, the layers of the most lines kept, the viewers of the
/// others each on what it takes otherwise (SimulcastViewer::otherwise) where
/// that is allowed, else on the layer of the most lines no more than it
/// takes that it decodes, or the fewest it decodes, or the fewest. Not with
/// one layer at most, which is within them whatever it is.
///
/// Then merged where there are more than `most_layers`: the merge that loses
/// its viewers the fewest steps (a step down for each, half a step more for
/// another codec), into a layer of no more lines in a codec they all decode —
/// with one layer, the one every viewer takes: the fewest lines of them.
/// With no viewers, one layer of `preferred` at `top_lines`.
SimulcastPlan plan_layers(std::span<const SimulcastViewer> viewers, size_t most_layers,
                          uint32_t top_lines, uint32_t source_lines, Codec preferred,
                          const EncoderLimits& encoders = {});

/// Which of `layers` — a share's, as announced — a viewer that can take
/// `reach` and decodes what `viewer` says (empty: any) plays: of those it
/// decodes, the one of the most lines no more than it takes (by a tenth),
/// its own codec first among those alike; else the one of the fewest lines.
/// None where it decodes none.
std::optional<size_t> choose_layer(const ViewerReach& reach, const Presence& viewer,
                                   std::span<const StreamDescription> layers);

/// The lines of a picture as video sizes are named: the shorter side.
inline uint32_t lines_of(const StreamDescription& description) noexcept {
    const VideoFormat* video = description.video();
    return video ? std::min(video->width, video->height) : 0;
}

/// Viewers held to fewer lines for their paths, each for a while.
///
/// A viewer's path is narrow where it is known to carry less than half what
/// its layer needs — at the lines it is planned at, not at those its rate
/// control brought it down to: the narrow path is what brought it there —
/// while another on the layer is not known to carry less than twice as much:
/// the layer's bitrate follows the slowest of its viewers, so the one pulls
/// the rest down. It is held to the lines its path
/// takes (lines_for_path()) — given a layer of its own, which its path
/// steers alone — for a minute; then let go, tried at its own lines again,
/// and held twice as long each time its path is found narrow again within two
/// minutes of being let go, up to sixteen.
class PathCeilings {
public:
    /// Whether a path known to carry `capacity` is narrow on a layer that
    /// needs `needs`, beside the others' paths on it (`others`: what each is
    /// known to carry; none, not known: not full).
    static bool narrow(uint64_t capacity, uint64_t needs,
                       std::span<const std::optional<uint64_t>> others) noexcept;
    /// The lines a viewer whose path is known to carry `capacity` is to be
    /// held to on a layer planned at `lines` (the pictures' shorter side, as
    /// many as they come at for a layer planned at no limit), shaped
    /// `aspect`, beside the others' paths on it: those its path takes
    /// (lines_for_path()) where it is narrow for what the layer needs at
    /// `lines` (bitrate_for_size() of `at_1080p60`) and they are fewer; 0,
    /// none.
    static uint32_t ceiling(uint64_t capacity, std::span<const std::optional<uint64_t>> others,
                            uint32_t lines, uint32_t frame_rate, double aspect,
                            uint32_t at_1080p60) noexcept;

    /// `viewer` held to `lines` from `now`: for a minute, or longer after
    /// being let go lately (above). Held already, the lines are kept the
    /// fewer.
    void hold(const PeerId& viewer, uint32_t lines, Timestamp now);
    /// The lines `viewer` is held to at `now`; 0: none.
    uint32_t lines(const PeerId& viewer, Timestamp now) const;
    /// When `viewer` is, or was last, let go; none if it never was held.
    std::optional<Timestamp> until(const PeerId& viewer) const;
    /// `viewer` is gone: what was held of it with it.
    void forget(const PeerId& viewer);

private:
    struct Held {
        uint32_t lines = 0;
        Timestamp until{};
        Duration held{};  ///< how long it was held, the last time
    };
    std::map<PeerId, Held> held_;
};

/// How fast a viewer's software decoder of one codec is told to be
/// (VideoDecoding::mpixels), from what it is seen to do as the pictures play.
///
/// Faster than said where the slow pictures decode fast: by the time nine in
/// ten of them take, judged only of pictures that move (twenty a second or
/// more), and no more than twice what was said at a time. Slower where it
/// decodes near what it is found to manage: small pictures keep its threads
/// idle and say less of it than it has. No more often than every ten seconds.
///
/// A screen's pictures that hardly change decode in next to no time, and say
/// more of the decoder than it has once they move. So where it falls behind
/// — busy most of the time, its frames overflowing as they wait, or busy
/// all of it — what it manages (what it decodes in a second of decoding) is
/// told at once, and it is held to that for a while: a minute, then twice
/// as long each time it falls behind again within two minutes of being let
/// go, up to sixteen (as PathCeilings holds a path).
class DecoderSpeed {
public:
    /// What the player was seen to do over a few seconds.
    struct Look {
        uint32_t width = 0;  ///< of its pictures, now
        uint32_t height = 0;
        Duration over{};           ///< the time looked at
        uint64_t pictures = 0;     ///< decoded and handed on over it
        Duration decoding{};       ///< spent decoding over it
        Duration slow{};           ///< nine in ten frames decode within; 0: not known yet
        bool fell_behind = false;  ///< its frames overflowed as they waited, over it
    };

    /// What to tell in place of `said` (0: not said) at `now`, if anything.
    std::optional<uint32_t> look(const Look& look, uint32_t said, Timestamp now);
    /// What it is held to at `now`, since it fell behind; 0: nothing.
    uint32_t ceiling(Timestamp now) const noexcept;

private:
    void hold(uint32_t mpixels, Timestamp now);

    std::optional<Timestamp> told_at_;
    uint32_t ceiling_ = 0;
    Timestamp until_{};
    Duration held_{};  ///< how long it was held, the last time
};

}  // namespace ratcast

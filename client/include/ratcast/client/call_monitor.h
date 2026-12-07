#pragma once

/**
 * @file call_monitor.h
 * @brief What a call does, as it does it: each stream sent and played and
 * each path, a report an interval, with how well each goes.
 *
 * Every count a call keeps grows from its start. A CallSnapshot takes them
 * all at once; compare() turns two snapshots into a CallReport of the
 * interval between them — per second, the frame rates, bitrates, sizes,
 * codecs and times of what is sent and played (each peer's camera and voice
 * apart), the pictures' frame time and
 * its jitter, what was lost, late or made up, each path's round trip and
 * loss. A publisher or player that started over in between reads from zero,
 * and a stream played in place of another — a share's other layer — from its
 * own start. Of a share in layers, each layer sent says which it is and why
 * each of its viewers is on it, and the one played which of those offered it
 * is and what holds it there: this side's screen or decoder, or the sender.
 *
 * Each part of a report has a Quality and the reason for it:
 *   - pictures sent: poor when frames were dropped for a viewer's full queue,
 *     the encoder failed or is slower than the pictures come, or skipped
 *     more than a tenth of them; fair when it skipped any, takes more than
 *     half a picture's time, or rate control cut the bitrate;
 *   - sound sent: poor when blocks were dropped or the encoder failed;
 *   - a feed sent: poor when the session refused frames, fair when bytes
 *     were no packet;
 *   - pictures played: poor when frames were lost, dropped or failed to
 *     decode, or decoding is slower than the frames come; fair when frames
 *     came late or decoding takes more than half a frame's time;
 *   - sound played: poor when more than 2% of it was made up for frames that
 *     never came (or failed to decode), or nothing has come for over a
 *     second, fair when any was made up;
 *   - a feed played: poor when frames were lost, fair when late;
 *   - sound and pictures: fair when they played more than 100 ms apart;
 *   - a path: poor when live messages expired on it, fair when it lost more
 *     than 2% or a message waits more than 100 ms to go.
 * The call's is the worst of them, with its part named.
 *
 * CallMonitor keeps the last snapshot and reports what changed since;
 * report_lines() writes a report for a console, a line a part,
 * report_sections() lays it out for a panel, and report_parts() hands its
 * parts out by name, with what each counted, for QualityLog (quality_log.h)
 * to follow.
 */

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "ratcast/client/call.h"
#include "ratcast/client/playback_meter.h"
#include "ratcast/core/time.h"

#include "librats/core/types.h"

namespace ratcast {

enum class Quality : uint8_t { Good, Fair, Poor };

/// "good", "fair", "poor".
const char* to_string(Quality quality) noexcept;

/// A quality and the reason it is not good: the worst of what was seen.
struct Verdict {
    Quality quality = Quality::Good;
    std::string reason;  ///< empty while good

    /// At least as bad as `quality`, for `reason` if that makes it worse.
    void at_least(Quality quality, std::string_view reason);
    /// At least as bad as `other`, its reason prefixed with `part`.
    void at_least(const Verdict& other, std::string_view part);
};

/// Everything a call counts, at one moment.
struct CallSnapshot {
    Timestamp at{};
    Duration cpu{};  ///< the process's CPU time
    std::vector<SentStreamStats> sent = {};
    std::optional<ReceivedVideoStats> video = {};
    std::optional<AudioPlayerStats> sound = {};
    std::map<PeerId, ReceivedVideoStats> cameras = {};
    std::map<PeerId, AudioPlayerStats> voices = {};
    std::optional<DataPlayerStats> feed = {};
    PlayoutClockStats sync = {};
    std::vector<std::pair<PeerId, librats::PathStats>> paths = {};
    std::vector<PeerId> relayed = {};  ///< of those, the paths through a relay
};

/// What `call` counts, at `now`.
CallSnapshot snapshot(const Call& call, Timestamp now);

// Rates are per second over the interval; times are means over it.

struct SentStreamReport {
    StreamId stream = 0;
    std::string label;
    MediaKind kind = MediaKind::Video;
    std::string encoder;  ///< pictures and sound
    bool gpu_input = false;
    uint32_t width = 0;  ///< pictures
    uint32_t height = 0;
    uint32_t lines = 0;        ///< what they are sent at, at most; 0: as they come
    bool scaled_here = false;  ///< made smaller by the publisher over the interval
    double source_fps = 0;     ///< pictures, or blocks of sound, from the source
    double fps = 0;            ///< frames sent
    double bitrate = 0;        ///< of those frames, bits per second
    uint32_t target = 0;       ///< what rate control aims at; 0 without it
    Duration encode_time{};
    /// Pictures or blocks of sound the encoder never took; a feed's bytes
    /// that were no packet.
    uint64_t skipped = 0;
    uint64_t keyframes = 0;
    uint64_t dropped = 0;  ///< frames not sent to a viewer whose queue was full
    size_t viewers = 0;
    size_t relayed = 0;  ///< of the viewers, those another viewer passes it on to
    std::optional<SentLayer> layer = std::nullopt;  ///< of a share in layers
    Verdict verdict;
};

struct ReceivedVideoReport {
    PeerId peer;  ///< whose
    std::string decoder;
    uint32_t width = 0;
    uint32_t height = 0;
    double fps = 0;      ///< pictures handed on
    double bitrate = 0;  ///< of the stream received
    Duration decode_time{};
    FramePace pace;           ///< frame time and its jitter
    uint64_t lost = 0;        ///< frames that never came
    uint64_t late = 0;        ///< came after their time
    uint64_t dropped = 0;     ///< came and were never shown: undecodable, or dropped to start again
    Duration buffer{};        ///< pictures are held back for, past the fastest frames
    size_t passed_on_to = 0;  ///< viewers this side passes the stream on to
    double passed_on_bitrate = 0;  ///< what it passes on to them, all of it
    bool sealed = false;           ///< came sealed end to end, and opened
    uint64_t unopened = 0;         ///< dropped unread: no key for them, or passed on unsealed
    std::optional<PlayedLayer> layer = std::nullopt;  ///< of a share in layers
    Verdict verdict;
};

struct ReceivedSoundReport {
    PeerId peer;  ///< whose: a voice's; none for the sound with the pictures
    std::string decoder;
    double fps = 0;     ///< frames played
    Duration delay{};   ///< the jitter buffer's
    Duration target{};  ///< what it aims at
    uint64_t lost = 0;
    uint64_t late = 0;
    Duration recovered{};  ///< brought back by FEC
    Duration concealed{};  ///< made up
    /// The delay moved in sound rather than in silence, each a seam that may
    /// be heard: frames played over to bring it down, sound made up to raise it.
    uint64_t dropped = 0;
    Duration expanded{};
    Verdict verdict;
};

struct ReceivedFeedReport {
    double bitrate = 0;  ///< written out
    uint64_t lost = 0;
    uint64_t late = 0;
    Duration buffer{};  ///< held past the fastest
    Verdict verdict;
};

struct PathReport {
    PeerId peer;
    Duration rtt{};
    uint64_t bandwidth = 0;  ///< bits per second, as librats estimates the path
    /// Estimated with the path kept busy: what it carries, not a floor.
    bool busy = false;
    Duration queue{};      ///< what a message waits behind to go
    double loss = 0;       ///< share of the bytes resolved, 0..1
    uint64_t expired = 0;  ///< live messages whose lifetime ran out
    double repair = 0;     ///< FEC sent, bits per second
    bool relayed = false;  ///< through a relay (a server), not straight
    Verdict verdict;
};

struct CallReport {
    Duration interval{};
    double cpu = 0;  ///< the process's, a share of one core in percent
    std::vector<SentStreamReport> sent;
    std::optional<ReceivedVideoReport> video;
    std::optional<ReceivedSoundReport> sound;
    std::vector<ReceivedVideoReport> cameras;  ///< by peer
    std::vector<ReceivedSoundReport> voices;
    std::optional<ReceivedFeedReport> feed;
    LatencyHistogram apart;  ///< sound and pictures, either way
    Verdict in_step;         ///< of how far apart
    /// What the watched's viewers all play at, from capture, if in step.
    std::optional<Duration> together;
    std::vector<PathReport> paths;
    Verdict verdict;  ///< the worst of the parts
};

/// What happened between two snapshots of a call, `earlier` taken first.
CallReport compare(const CallSnapshot& earlier, const CallSnapshot& now);

/// A count of a part of a report, as what a spell of trouble saw adds them
/// up: summed over it ("lost", "made up"), or the most of any report in it
/// ("rtt", "longest gap").
struct ReportTally {
    enum class Fold : uint8_t { Sum, Max };

    const char* name = "";
    double value = 0;
    Fold fold = Fold::Sum;
    const char* unit = "";  ///< "", "ms", "%" or "bytes"
};

/// A part of a report — a stream sent or played, the sound and pictures in
/// step, a path — known by a name that tells it from the others for as long
/// as it lasts: "sent screen 1", "pictures of 1a2b3c4d", "path to 1a2b3c4d".
struct ReportPart {
    std::string name;
    Verdict verdict;
    std::string line;  ///< as report_lines() writes it
    std::vector<ReportTally> tallies;
    /// Sound played: the delay its jitter buffer aims at, in milliseconds.
    std::optional<double> aim_ms = {};
};

/// The parts of a report in report_lines()' order, the call not among them.
std::vector<ReportPart> report_parts(const CallReport& report);

/// A report for a console: a line a part, the call's quality last.
std::vector<std::string> report_lines(const CallReport& report);
/// Those lines as a console prints them, the first under "[  12s]" for
/// `second`, the rest beneath it; each ends in a newline.
std::string report_text(const CallReport& report, unsigned second);

/// A part of a report for a panel: what it is, how it goes, and what was
/// measured, as a label and a value each.
struct ReportSection {
    std::string title;
    Verdict verdict;
    std::vector<std::pair<std::string, std::string>> rows;
};

/// A report for a panel: the call first (its CPU, its quality), then a
/// section a part.
std::vector<ReportSection> report_sections(const CallReport& report);

/// Reports on a call: each what changed since the one before.
class CallMonitor {
public:
    /// `call` must outlive the monitor; the first report counts from now.
    explicit CallMonitor(const Call& call, Clock& clock = SteadyClock::instance());

    CallReport report();

private:
    const Call& call_;
    Clock& clock_;
    CallSnapshot last_;
};

}  // namespace ratcast

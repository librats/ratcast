#include "common/tool.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <csignal>
#include <thread>

#include "ratcast/client/simulcast.h"
#include "ratcast/engine/pattern_source.h"
#include "ratcast/engine/video_codec.h"

#include "librats/util/logger.h"

namespace ratcast::tools {
namespace {

std::atomic<bool> g_interrupted{false};

extern "C" void on_interrupt(int) { g_interrupted.store(true); }

std::optional<uint32_t> parse_number(std::string_view text) {
    uint32_t value = 0;
    const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), value);
    if (error != std::errc{} || end != text.data() + text.size()) return std::nullopt;
    return value;
}

}  // namespace

std::optional<Codec> parse_codec(std::string_view name) {
    if (name == "av1") return Codec::AV1;
    if (name == "h265" || name == "hevc") return Codec::H265;
    if (name == "h264") return Codec::H264;
    return std::nullopt;
}

std::optional<std::pair<uint32_t, uint32_t>> parse_size(std::string_view text) {
    const size_t x = text.find('x');
    if (x == std::string_view::npos) return std::nullopt;
    const std::optional<uint32_t> width = parse_number(text.substr(0, x));
    const std::optional<uint32_t> height = parse_number(text.substr(x + 1));
    if (!width || !height || *width == 0 || *height == 0) return std::nullopt;
    return std::pair{*width, *height};
}

std::optional<std::vector<VideoDecoding>> parse_decodes(std::string_view text) {
    std::vector<VideoDecoding> decodes;
    // The next of `rest` up to `separator`, taken off it.
    const auto take = [](std::string_view& rest, char separator) {
        const size_t at = rest.find(separator);
        const std::string_view part = rest.substr(0, at);
        rest = at == std::string_view::npos ? std::string_view{} : rest.substr(at + 1);
        return part;
    };
    while (!text.empty()) {
        std::string_view item = take(text, ',');
        const std::optional<Codec> codec = parse_codec(take(item, ':'));
        if (!codec || std::ranges::find(decodes, *codec, &VideoDecoding::codec) != decodes.end())
            return std::nullopt;
        VideoDecoding decoding{.codec = *codec, .hardware = true};
        if (!item.empty()) {
            const std::string_view by = take(item, ':');
            if (by != "hw" && by != "sw") return std::nullopt;
            decoding.hardware = by == "hw";
            if (!item.empty()) {  // its speed: software's only
                const std::optional<uint32_t> mpixels = parse_number(item);
                if (decoding.hardware || !mpixels || *mpixels == 0) return std::nullopt;
                decoding.mpixels = *mpixels;
            } else if (!decoding.hardware) {
                decoding.mpixels = guessed_mpixels(*codec, std::thread::hardware_concurrency());
            }
        }
        decodes.push_back(decoding);
    }
    if (decodes.empty()) return std::nullopt;
    return decodes;
}

void catch_interrupts() {
    std::signal(SIGINT, on_interrupt);
    std::signal(SIGTERM, on_interrupt);
#ifdef SIGBREAK
    std::signal(SIGBREAK, on_interrupt);  // Windows: Ctrl-Break, what scripts can send
#endif
#ifdef SIGPIPE
    std::signal(SIGPIPE, SIG_IGN);  // a reader of a feed out that went: a failed write
#endif
}

bool interrupted() noexcept { return g_interrupted.load(); }

void set_verbose(bool verbose) {
    librats::Logger::getInstance().set_log_level(verbose ? librats::LogLevel::DEBUG
                                                         : librats::LogLevel::WARN);
    set_codec_logging(verbose);
}

Timestamp WallClock::now() const noexcept {
    return Timestamp{
        std::chrono::duration_cast<Duration>(std::chrono::system_clock::now().time_since_epoch())};
}

WallClock& WallClock::instance() noexcept {
    static WallClock clock;
    return clock;
}

namespace {

/// Stamps of a clock this host's is not synchronised with read as nonsense.
std::optional<Duration> plausible(Duration latency) {
    if (latency < Duration::zero() || latency > std::chrono::seconds(10)) return std::nullopt;
    return latency;
}

}  // namespace

std::optional<Duration> stamped_latency(const VideoFrame& picture) {
    const std::optional<Timestamp> stamp = read_timestamp(picture);
    if (!stamp) return std::nullopt;
    return plausible(WallClock::instance().now() - *stamp);
}

std::optional<Duration> stamped_latency(Timestamp capture_time, Timestamp play_time) {
    return plausible(WallClock::instance().now() - SteadyClock::instance().now() +
                     (play_time - capture_time));
}

}  // namespace ratcast::tools

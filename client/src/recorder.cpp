#include "ratcast/client/recorder.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <map>
#include <utility>

#include "librats/util/logger.h"
#include "ratcast/engine/audio_codec.h"
#include "ratcast/engine/audio_frame.h"
#include "ratcast/engine/media_writer.h"

namespace ratcast {
namespace {

using namespace std::chrono_literals;

constexpr uint32_t kRate = 48'000;
constexpr uint8_t kChannels = 2;
constexpr int64_t kFrameSamples = kRate / 50;  ///< 20 ms, what is coded at a time
constexpr Duration kFrame = 20ms;
/// How often the recorder's thread looks at what came.
constexpr Duration kTick = 10ms;
/// Within this of where they say they go, an input's blocks follow on from
/// the one before; past it, they start again where they say.
constexpr int64_t kFollow = kRate / 20;  // 50 ms
/// Further than this from where they follow on, a sample is made or dropped
/// to keep to their times.
constexpr int64_t kNudge = kRate / 1000;  // 1 ms
/// The most of the timeline held ahead of what is coded.
constexpr int64_t kAhead = int64_t(kRate) * 10;
/// How slowly the pictures' offset from capture follows what it is told: a
/// sixty-fourth of the way with each picture.
constexpr int64_t kSmoothing = 64;
constexpr Duration kKeyframeEvery = 1s;
/// Of the pictures written, the numbers kept to check references against.
constexpr size_t kWrittenKept = 64;

int64_t samples_in(Duration duration) { return duration.count() * kRate / 1'000'000; }
Duration duration_of(int64_t samples) { return Duration(samples * 1'000'000 / kRate); }

struct Picture {
    PeerId peer;
    StreamDescription description;
    FrameInfo info;
    Buffer payload;
    Timestamp at;
};

struct Block {
    uint64_t input;  ///< 0 the call's output; an own stream's id + 1
    std::vector<float> samples;
    uint8_t channels = 0;
    Timestamp at;
};

struct OwnSound {
    StreamDescription description;
    FrameInfo info;
    Buffer payload;
};

/// One file of the recording.
struct Part {
    std::unique_ptr<MediaWriter> writer;
    std::string path;
    Timestamp start;                 ///< its sound from here on
    std::optional<Timestamp> until;  ///< ending: its sound up to here
    // A part of pictures: whose, which stream — a share's, whichever of its
    // layers (StreamDescription::simulcast) — in which codec, and the layer
    // written now.
    std::optional<PeerId> peer;
    StreamId stream = 0;
    Codec codec = Codec::H264;
    StreamId layer = 0;
};

}  // namespace

std::string recording_part_path(const std::string& path, uint32_t part) {
    if (part <= 1) return path;
    const size_t slash = path.find_last_of("/\\");
    size_t dot = path.rfind('.');
    if (dot == std::string::npos || (slash != std::string::npos && dot < slash) ||
        dot == (slash == std::string::npos ? 0 : slash + 1)) {
        dot = path.size();
    }
    return path.substr(0, dot) + " (" + std::to_string(part) + ")" + path.substr(dot);
}

struct Recorder::Impl {
    Impl(RecorderConfig config, Clock& clock, std::unique_ptr<AudioEncoder> encoder)
        : config(std::move(config)), clock(clock), encoder(std::move(encoder)) {}

    const RecorderConfig config;
    Clock& clock;
    Timestamp started{};

    std::mutex lifecycle;  ///< serialises stop()
    std::thread thread;

    // What came, for the thread to take.
    std::mutex mutex;
    std::condition_variable wake;
    bool stopping = false;
    std::vector<Picture> pictures;
    std::vector<Block> blocks;
    std::vector<OwnSound> own;

    // The thread's own.
    std::unique_ptr<AudioEncoder> encoder;
    std::map<StreamId, std::unique_ptr<AudioDecoder>> decoders;
    Timestamp origin{};                   ///< the timeline's sample 0
    int64_t coded = 0;                    ///< samples of the timeline coded
    std::vector<float> timeline;          ///< from `coded` on, interleaved stereo
    std::map<uint64_t, int64_t> follows;  ///< where each input's next block goes
    std::optional<Part> part;             ///< written now
    std::optional<Part> ending;           ///< the one before, until its sound is in
    uint32_t parts = 0;
    // The pictures'.
    std::optional<PeerId> offset_of;   ///< whose pictures the offset is
    std::optional<Duration> offset;    ///< from capture to shown, smoothed
    std::vector<FrameNumber> written;  ///< the last few numbers written
    std::optional<FrameNumber> last_written;
    bool awaiting_keyframe = false;
    std::optional<Timestamp> keyframe_asked;
    std::atomic<bool> told_rate{false};  ///< of heard()'s, on the output's thread
    uint64_t ended_bytes = 0;            ///< of the parts finished

    mutable std::mutex stats_mutex;
    RecorderStats stats;

    void run();
    void take(std::vector<Picture>& pictures, std::vector<Block>& blocks,
              std::vector<OwnSound>& own);
    void place(uint64_t input, std::span<const float> samples, uint8_t channels, Timestamp at);
    void code(int64_t until);
    void write_sound(const EncodedAudio& frame);
    void write_picture(Picture& picture);
    void ask_keyframe(const PeerId& peer, StreamId stream);
    Result<Part> open_part(Timestamp start);
    void end(std::optional<Part>& which);
    void failed(Errc error);
    void count();
};

void Recorder::Impl::failed(Errc error) {
    std::lock_guard lock(stats_mutex);
    if (!stats.failed) {
        LOG_WARN("client", "recording " << stats.path << " stopped: " << to_string(error));
        stats.failed = error;
    }
}

Result<Part> Recorder::Impl::open_part(Timestamp start) {
    const uint32_t number = parts + 1;
    Part next;
    next.path = recording_part_path(config.path, number);
    next.start = start;
    MediaWriterConfig writer{.path = next.path, .audio = MediaWriterAudio{}};
    if (config.kind == RecordingKind::Sound) writer.container = MediaContainer::Ogg;
    Result<std::unique_ptr<MediaWriter>> opened = open_media_writer(writer);
    if (!opened) return fail(opened.error());
    next.writer = std::move(*opened);
    parts = number;
    LOG_INFO("client", "recording into " << next.path);
    std::lock_guard lock(stats_mutex);
    stats.path = next.path;
    stats.parts = number;
    return next;
}

void Recorder::Impl::end(std::optional<Part>& which) {
    if (!which) return;
    if (Result<void> finished = which->writer->finish(); !finished) failed(finished.error());
    ended_bytes += which->writer->bytes();
    which.reset();
}

void Recorder::Impl::count() {
    uint64_t bytes = ended_bytes;
    for (const std::optional<Part>* open : {&part, &ending}) {
        if (*open) bytes += (*open)->writer->bytes();
    }
    std::lock_guard lock(stats_mutex);
    stats.bytes = bytes;
}

void Recorder::Impl::place(uint64_t input, std::span<const float> samples, uint8_t channels,
                           Timestamp at) {
    const int64_t length = int64_t(samples.size() / channels);
    if (length == 0) return;
    const int64_t said = samples_in(at - origin);
    int64_t from = said;
    size_t skip = 0;  // of the block's samples, at its start
    bool repeat = false;
    if (const auto it = follows.find(input);
        it != follows.end() && std::abs(said - it->second) <= kFollow) {
        from = it->second;
        if (said - from > kNudge) {
            repeat = true;  // behind its times: one sample twice
        } else if (from - said > kNudge) {
            skip = 1;  // ahead of them: one sample left out
        }
    }
    const int64_t placed = length - int64_t(skip) + (repeat ? 1 : 0);
    follows[input] = from + placed;

    auto sample_at = [&](int64_t i, int channel) {
        // i of what is placed, into the block's own.
        const int64_t own = repeat ? std::max<int64_t>(i - 1, 0) : i + int64_t(skip);
        return samples[size_t(own) * channels + (channels == 1 ? 0 : size_t(channel))];
    };
    const int64_t first = std::max(from, coded);
    const int64_t last = std::min(from + placed, coded + kAhead);
    if (last <= first) return;
    const size_t needed = size_t(last - coded) * kChannels;
    if (timeline.size() < needed) timeline.resize(needed, 0.0f);
    for (int64_t t = first; t < last; ++t) {
        float* out = &timeline[size_t(t - coded) * kChannels];
        for (int channel = 0; channel < kChannels; ++channel) {
            out[channel] += sample_at(t - from, channel);
        }
    }
}

void Recorder::Impl::code(int64_t until) {
    while (coded + kFrameSamples <= until) {
        MutableAudioFrame block = MutableAudioFrame::allocate({kRate, kChannels}, kFrameSamples);
        std::span<float> out = block.samples();
        const size_t have = std::min(timeline.size(), out.size());
        for (size_t i = 0; i < have; ++i) out[i] = std::clamp(timeline[i], -1.0f, 1.0f);
        std::fill(out.begin() + ptrdiff_t(have), out.end(), 0.0f);
        timeline.erase(timeline.begin(), timeline.begin() + ptrdiff_t(have));
        const Timestamp at = origin + duration_of(coded);
        coded += kFrameSamples;
        const AudioFrame frame = std::move(block).freeze(at);
        const Result<void> encoded = encoder->encode(
            frame, [this](EncodedAudio&& coded_frame) { write_sound(coded_frame); });
        if (!encoded) failed(encoded.error());
    }
    // A part ended once its sound is in.
    if (ending && ending->until && origin + duration_of(coded) >= *ending->until) end(ending);
}

void Recorder::Impl::write_sound(const EncodedAudio& frame) {
    const Timestamp at = frame.info.capture_time;
    Part* into = nullptr;
    if (ending && ending->until && at < *ending->until && at >= ending->start) {
        into = &*ending;
    } else if (part && at >= part->start) {
        into = &*part;
    }
    if (!into) return;
    if (Result<void> put = into->writer->write_audio(frame.payload.bytes(), at, kFrame);
        !put && put.error() != Errc::InvalidArgument) {
        failed(put.error());
    }
}

void Recorder::Impl::ask_keyframe(const PeerId& peer, StreamId stream) {
    const Timestamp now = clock.now();
    if (keyframe_asked && now - *keyframe_asked < kKeyframeEvery) return;
    keyframe_asked = now;
    if (config.keyframe_needed) config.keyframe_needed(peer, stream);
}

void Recorder::Impl::write_picture(Picture& picture) {
    const StreamDescription& description = picture.description;
    const FrameInfo& info = picture.info;

    // Another sender, stream or codec: the part ends where these begin. A
    // share's layers are one stream: another of them in the same codec goes
    // on in the part, as a size the sender changed to does.
    const StreamId stream = description.simulcast != 0 ? description.simulcast : description.id;
    if (part && part->peer &&
        (*part->peer != picture.peer || part->stream != stream ||
         part->codec != description.codec)) {
        end(ending);
        part->until = picture.at;
        ending = std::move(part);
        part.reset();
    }
    // Another layer: its frames numbered apart from the one before's, so
    // nothing written follows on to them — from its keyframe on.
    if (part && part->peer && part->layer != description.id) {
        part->layer = description.id;
        written.clear();
        last_written.reset();
    }

    // When it is shown, followed smoothly.
    if (offset_of != picture.peer) {
        offset_of = picture.peer;
        offset.reset();
    }
    const Duration said = picture.at - info.capture_time;
    offset = offset ? *offset + (said - *offset) / kSmoothing : said;
    const Timestamp at = info.capture_time + *offset;

    const bool follows_on = info.references.empty()
                                ? last_written && info.number == *last_written + 1
                                : std::ranges::all_of(info.references, [&](FrameNumber reference) {
                                      return std::ranges::find(written, reference) != written.end();
                                  });
    if (!info.keyframe && (!part || awaiting_keyframe || !follows_on)) {
        if (part) awaiting_keyframe = true;
        {
            std::lock_guard lock(stats_mutex);
            ++stats.dropped;
        }
        ask_keyframe(picture.peer, description.id);
        return;
    }

    if (!part) {
        const VideoFormat* format = description.video();
        if (!format) return;
        const uint32_t number = parts + 1;
        Part next;
        next.path = recording_part_path(config.path, number);
        next.start = at;
        next.peer = picture.peer;
        next.stream = stream;
        next.layer = description.id;
        next.codec = description.codec;
        Result<std::unique_ptr<MediaWriter>> opened = open_media_writer(
            {.path = next.path,
             .video = MediaWriterVideo{description.codec, format->width, format->height,
                                       format->frame_rate_num, format->frame_rate_den},
             .audio = MediaWriterAudio{}});
        if (!opened) {
            failed(opened.error());
            return;
        }
        next.writer = std::move(*opened);
        parts = number;
        part = std::move(next);
        LOG_INFO("client", "recording " << to_string(description.codec) << " of "
                                        << picture.peer.short_hex() << " into " << part->path);
        std::lock_guard lock(stats_mutex);
        stats.path = part->path;
        stats.parts = number;
    }

    if (Result<void> put = part->writer->write_video(picture.payload.bytes(), at, info.keyframe);
        !put) {
        if (put.error() == Errc::Malformed || put.error() == Errc::InvalidArgument) {
            // Not a keyframe a file can start from: wait for the next.
            std::lock_guard lock(stats_mutex);
            ++stats.dropped;
            return;
        }
        failed(put.error());
        return;
    }
    if (info.keyframe) {
        written.clear();
        awaiting_keyframe = false;
    }
    written.push_back(info.number);
    if (written.size() > kWrittenKept) written.erase(written.begin());
    last_written = info.number;
    std::lock_guard lock(stats_mutex);
    ++stats.pictures;
}

void Recorder::Impl::take(std::vector<Picture>& pictures_in, std::vector<Block>& blocks_in,
                          std::vector<OwnSound>& own_in) {
    // Own sound, decoded into blocks at its capture times.
    for (OwnSound& sound : own_in) {
        auto& decoder = decoders[sound.description.id];
        if (!decoder) {
            Result<std::unique_ptr<AudioDecoder>> opened = open_audio_decoder(
                {sound.description.codec, {kRate, kChannels}, sound.description.codec_config});
            if (!opened) continue;
            decoder = std::move(*opened);
        }
        Result<AudioFrame> decoded = decoder->decode({sound.info, std::move(sound.payload)});
        if (!decoded) continue;
        place(uint64_t(sound.description.id) + 1, decoded->samples(), decoded->format().channels,
              decoded->capture_time());
    }
    for (const Block& block : blocks_in)
        place(block.input, block.samples, block.channels, block.at);
    if (config.kind == RecordingKind::Video) {
        for (Picture& picture : pictures_in) {
            if (stats.failed) break;
            write_picture(picture);
        }
    }
}

void Recorder::Impl::run() {
    std::vector<Picture> pictures_in;
    std::vector<Block> blocks_in;
    std::vector<OwnSound> own_in;
    bool stop = false;
    while (!stop) {
        {
            std::unique_lock lock(mutex);
            wake.wait_for(lock, kTick, [&] { return stopping; });
            stop = stopping;
            pictures_in.swap(pictures);
            blocks_in.swap(blocks);
            own_in.swap(own);
        }
        bool failing = false;
        {
            std::lock_guard lock(stats_mutex);
            failing = stats.failed.has_value();
        }
        if (!failing) {
            take(pictures_in, blocks_in, own_in);
            // What may still come late is waited for; once stopping, not.
            const int64_t until =
                stop ? coded + int64_t(timeline.size() / kChannels) + kFrameSamples - 1
                     : samples_in(clock.now() - config.window - origin);
            code(until);
            count();
        }
        pictures_in.clear();
        blocks_in.clear();
        own_in.clear();
    }
    end(ending);
    end(part);
    count();
}

Result<std::unique_ptr<Recorder>> Recorder::start(RecorderConfig config, Clock& clock) {
    if (config.path.empty()) return fail(Errc::InvalidArgument);
    Result<std::unique_ptr<AudioEncoder>> encoder =
        open_audio_encoder({.format = {kRate, kChannels},
                            .content = AudioContent::Music,
                            .bitrate = config.bitrate,
                            .frame_duration = kFrame});
    if (!encoder) return fail(encoder.error());

    auto impl = std::make_unique<Impl>(std::move(config), clock, std::move(*encoder));
    impl->started = clock.now();
    impl->origin = impl->started;
    if (impl->config.kind == RecordingKind::Sound) {
        Result<Part> part = impl->open_part(impl->origin);
        if (!part) return fail(part.error());
        impl->part = std::move(*part);
    }
    LOG_INFO(
        "client",
        "recording " << (impl->config.kind == RecordingKind::Video ? "pictures and sound" : "sound")
                     << " from now on");
    std::unique_ptr<Recorder> recorder(new Recorder(std::move(impl)));
    Impl& running = *recorder->impl_;
    running.thread = std::thread([&running] { running.run(); });
    return recorder;
}

Recorder::Recorder(std::unique_ptr<Impl> impl) : impl_(std::move(impl)) {}

Recorder::~Recorder() { (void)stop(); }

Result<void> Recorder::stop() {
    std::lock_guard lifecycle(impl_->lifecycle);
    if (impl_->thread.joinable()) {
        {
            std::lock_guard lock(impl_->mutex);
            impl_->stopping = true;
        }
        impl_->wake.notify_one();
        impl_->thread.join();
        std::lock_guard lock(impl_->stats_mutex);
        LOG_INFO("client", "recording stopped, " << impl_->stats.parts << " file(s), "
                                                 << impl_->stats.bytes << " bytes");
    }
    std::lock_guard lock(impl_->stats_mutex);
    if (impl_->stats.failed) return fail(*impl_->stats.failed);
    return {};
}

void Recorder::picture(const PeerId& peer, const StreamDescription& description,
                       const FrameInfo& info, Buffer payload, Timestamp at) {
    if (impl_->config.kind != RecordingKind::Video) return;
    std::lock_guard lock(impl_->mutex);
    if (impl_->stopping) return;
    impl_->pictures.push_back({peer, description, info, std::move(payload), at});
}

void Recorder::heard(std::span<const float> samples, const AudioFormat& format, Timestamp at) {
    if (format.sample_rate != kRate || format.channels < 1 || format.channels > 2) {
        if (!impl_->told_rate.exchange(true)) {
            LOG_WARN("client", "recording: sound heard at " << format.sample_rate << " Hz in "
                                                            << int(format.channels)
                                                            << " channels left out");
        }
        return;
    }
    Block block{0, std::vector<float>(samples.begin(), samples.end()), format.channels, at};
    std::lock_guard lock(impl_->mutex);
    if (impl_->stopping) return;
    impl_->blocks.push_back(std::move(block));
}

void Recorder::sound(const StreamDescription& description, const FrameInfo& info, Buffer payload) {
    if (description.kind() != MediaKind::Audio) return;
    std::lock_guard lock(impl_->mutex);
    if (impl_->stopping) return;
    impl_->own.push_back({description, info, std::move(payload)});
}

RecorderStats Recorder::stats() const {
    std::lock_guard lock(impl_->stats_mutex);
    RecorderStats stats = impl_->stats;
    stats.recorded = impl_->clock.now() - impl_->started;
    return stats;
}

}  // namespace ratcast

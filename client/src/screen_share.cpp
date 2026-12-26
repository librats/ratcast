#include "ratcast/client/screen_share.h"

#include <algorithm>
#include <filesystem>
#include <fstream>
#include <system_error>
#include <utility>

#include "ratcast/engine/audio_device.h"
#include "ratcast/engine/screen_capture.h"
#include "ratcast/log.h"

namespace ratcast {
namespace {

/// Where the desktop's choice for a share of this kind is kept.
std::filesystem::path token_path(const ScreenShareConfig& config) {
    return std::filesystem::path(config.data_dir) /
           (config.window ? "window.token" : "screen.token");
}

Result<void> publish_sound(Call& call, std::unique_ptr<AudioSource> source,
                           const ScreenShareConfig& config) {
    // Music: Opus codes it in CELT, which has no FEC, and silence is rare.
    AudioPublisherConfig sound;
    sound.stream = kScreenSoundStream;
    sound.label = "sound";
    sound.lifetime = config.latency;
    sound.encoder.content = AudioContent::Music;
    sound.encoder.bitrate = config.audio_bitrate;
    sound.encoder.dtx = false;
    sound.encoder.expected_loss = 0;
    if (Result<AudioPublisher*> published = call.publish(std::move(source), sound); !published)
        return fail(published.error());
    return {};
}

}  // namespace

Result<ScreenShareSources> open_screen_share(const ScreenShareConfig& config,
                                             std::stop_token cancel) {
    ScreenCaptureOptions options;
    options.monitors = !config.window;
    options.windows = config.window;
    options.desktop_duplication = config.desktop_duplication && !config.window;
    options.max_frame_rate = config.video.frame_rate_num;
    options.gpu = config.gpu;
    options.choose = config.choose;
    if (!config.data_dir.empty())
        std::getline(std::ifstream(token_path(config)), options.restore_token);

    Result<std::unique_ptr<ScreenCapture>> capture = open_screen_capture(options, cancel);
    if (!capture) return fail(capture.error());
    if (!config.data_dir.empty() && !(*capture)->restore_token().empty()) {
        std::error_code ignored;  // unkept, the next share asks again
        std::filesystem::create_directories(config.data_dir, ignored);
        std::ofstream(token_path(config)) << (*capture)->restore_token() << "\n";
    }

    const bool alone = config.window && config.only_window_sound;
    const uint32_t process = config.sound && alone ? (*capture)->sound_process() : 0;
    ScreenShareSources sources{.pictures = std::move(*capture)};
    if (config.sound && alone && process == 0) {
        LOG_WARN("client", "the window's application cannot be heard alone: no sound shared");
    } else if (config.sound) {
        Result<std::unique_ptr<AudioSource>> sound = open_audio_capture(
            {.format = {48'000, 2}, .node = process, .source = AudioCaptureSource::Applications});
        if (!sound) return fail(sound.error());
        sources.sound = std::move(*sound);
    }
    return sources;
}

Result<void> publish_screen_share(Call& call, ScreenShareSources sources,
                                  const ScreenShareConfig& config) {
    SimulcastConfig share;
    share.most_layers = config.layers;
    share.fit_one_layer = config.fit_one_layer;
    VideoPublisherConfig& video = share.video;
    video.stream = kScreenStream;
    video.label = config.window ? "window" : "screen";
    video.lifetime = config.latency;
    video.encoder = config.video;
    video.start_bitrate = std::min(video.start_bitrate, config.video.bitrate);
    video.max_lines = config.max_lines;
    video.adapt_size = config.adapt_size;
    video.bitrate_by_size = true;
    if (Result<SimulcastPublisher*> published =
            call.publish(std::move(sources.pictures), std::move(share));
        !published) {
        return fail(published.error());
    }
    if (!sources.sound) return {};
    Result<void> sound = publish_sound(call, std::move(sources.sound), config);
    if (!sound) call.unpublish(kScreenStream);
    return sound;
}

Result<void> switch_screen_share(Call& call, ScreenShareSources sources,
                                 const ScreenShareConfig& config) {
    if (Result<void> switched = call.switch_source(kScreenStream, std::move(sources.pictures));
        !switched) {
        return switched;
    }
    if (!config.sound) return {};
    // Another sound altogether: a stream anew, nothing to carry on.
    call.unpublish(kScreenSoundStream);
    if (sources.sound) (void)publish_sound(call, std::move(sources.sound), config);  // logs why not
    return {};
}

Result<void> set_screen_share_size(Call& call, uint32_t max_lines, bool adapt) {
    return call.set_video_size(kScreenStream, max_lines, adapt);
}

Result<void> set_screen_share_layers(Call& call, size_t layers, bool fit) {
    return call.set_video_layers(kScreenStream, layers, fit);
}

void unpublish_screen_share(Call& call) {
    call.unpublish(kScreenStream);
    call.unpublish(kScreenSoundStream);
}

}  // namespace ratcast

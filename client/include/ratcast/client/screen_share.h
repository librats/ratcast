#pragma once

/**
 * @file screen_share.h
 * @brief Sharing a screen or a window, with the sound the computer plays.
 *
 * Two steps, as a UI takes them: open_screen_share() asks the desktop what to
 * share — its own dialog, which waits on the user, so off the UI thread; where
 * the desktop has none (X11's), and on Windows, whose own offers screens and
 * windows alike, the application's, `choose` — and
 * opens the computer's sound beside it: what the applications play, never this
 * one's own, so that a call's voices do not go back out with the film — or, beside a window, what
 * its application alone plays, where asked and the system tells whose the window is (Windows);
 * publish_screen_share() puts both on a call. The desktop's choice may be kept in a data directory,
 * so the next share of the same kind asks no more where the desktop allows that (GNOME, KDE,
 * Windows, macOS 15.2 on): for a sender run unattended; the app asks every time.
 *
 * The pictures go as a rate-controlled video stream (kScreenStream) — in
 * layers, as many as the viewers need (SimulcastPublisher): each viewer
 * sent no more than its screen shows, its decoder keeps up with and its path
 * carries — the sound as music: stereo, full band, no DTX or FEC
 * (kScreenSoundStream).
 * switch_screen_share() shows another screen or window in their place as the
 * share goes on — its viewers kept watching, the sound as it was or that of
 * what is shown now —
 * and unpublish_screen_share() stops both, and the call goes on.
 */

#include <memory>
#include <stop_token>
#include <string>

#include "ratcast/client/audio_publisher.h"
#include "ratcast/client/call.h"
#include "ratcast/client/simulcast_publisher.h"
#include "ratcast/client/video_publisher.h"
#include "ratcast/core/result.h"
#include "ratcast/engine/audio_source.h"
#include "ratcast/engine/screen_capture.h"
#include "ratcast/engine/video_codec.h"
#include "ratcast/engine/video_source.h"

namespace ratcast {

inline constexpr StreamId kScreenStream = 1;
inline constexpr StreamId kScreenSoundStream = 2;

struct ScreenShareConfig {
    bool window = false;  ///< a single window, not a whole screen
    bool sound = true;    ///< and what the other applications play
    /// With `window` and `sound`: what the window's application plays, alone.
    /// Where that cannot be told from the rest (ScreenCapture::sound_process()
    /// is 0), no sound: never more than was asked for.
    bool only_window_sound = false;
    /// Windows: duplicate the selected monitor via DXGI. Never widen a window share.
    bool desktop_duplication = false;
    /// The pictures kept in GPU memory, for a hardware encoder to read where
    /// they are, where the system can (ScreenCaptureOptions::gpu).
    bool gpu = true;
    /// Where the desktop's choice is kept, one file per kind; "": asked each
    /// time.
    std::string data_dir = {};
    /// Where the desktop has no dialog of its own (X11), and in place of it on
    /// Windows, the application's, which waits on the user as the desktop's
    /// would; none: the main screen, the top window; on Windows, the desktop's
    /// dialog (ScreenCaptureOptions::choose).
    ScreenChooser choose = {};
    /// Codec and encoder, the most rate control goes up to — for 1080 lines
    /// at 60 frames a second, other sizes and rates in proportion
    /// (bitrate_for_size()) — and the frame rate at most; the size comes from
    /// the screen.
    VideoEncoderConfig video = default_video();
    /// Sent at no more than this many lines (fit_lines(); 0: as the screen
    /// has), and with `adapt_size` at fewer as the path and the encoder need
    /// (SizeAdapter); set_screen_share_size() changes them as it goes.
    uint32_t max_lines = 0;
    bool adapt_size = true;
    /// The most layers the pictures go in at once (SimulcastConfig::
    /// most_layers); 1: one stream for everyone, at `max_lines` whatever
    /// their screens and computers, in a codec they all decode — or with
    /// `fit_one_layer` (SimulcastConfig's) no more than the largest screen
    /// of them shows, held down by a decoder too slow for it.
    /// set_screen_share_layers() changes both as it goes.
    size_t layers = 3;
    bool fit_one_layer = false;
    uint32_t audio_bitrate = 128'000;
    /// How long a frame is worth delivering.
    Duration latency = std::chrono::milliseconds(200);

    static VideoEncoderConfig default_video() {
        VideoEncoderConfig video;
        video.bitrate = 8'000'000;
        return video;
    }
};

/// What is shared: the screen's pictures, and its sound if asked.
struct ScreenShareSources {
    std::unique_ptr<VideoSource> pictures = {};
    /// None: no sound shared, or the window's application cannot be heard
    /// alone (only_window_sound).
    std::unique_ptr<AudioSource> sound = {};
};

/// Ask the desktop for a screen or a window (the dialog, unless the choice
/// kept from last time stands) and open the other applications' sound. Fails with
/// Cancelled when the user declined or `cancel` was requested, Unavailable
/// when this system cannot capture the screen or its sound.
Result<ScreenShareSources> open_screen_share(const ScreenShareConfig& config,
                                             std::stop_token cancel = {});

/// Publish `sources` on `call` as `config` says. Fails as Call::publish does;
/// then nothing is published.
Result<void> publish_screen_share(Call& call, ScreenShareSources sources,
                                  const ScreenShareConfig& config);

/// Share the pictures of `sources` on `call` in place of those shared, the
/// share going on, its viewers kept. Without `config.sound`, the sound shared
/// is as it was: what the other applications play is the same whichever window
/// is shown. With it, `sources`' is shared in its place, or none where there is
/// none (one that cannot start leaves the share without). Fails as
/// Call::switch_source does — InvalidArgument when nothing is shared — and
/// what was shared before still is.
Result<void> switch_screen_share(Call& call, ScreenShareSources sources,
                                 const ScreenShareConfig& config);

/// The pictures shared on `call` sent at no more than `max_lines` lines, and
/// with `adapt` at fewer as needed, from now on (ScreenShareConfig::max_lines,
/// adapt_size). Fails with InvalidArgument when nothing is shared.
Result<void> set_screen_share_size(Call& call, uint32_t max_lines, bool adapt);

/// The pictures shared on `call` sent in at most `layers` from now on
/// (ScreenShareConfig::layers; 1, one for everyone — with `fit`, planned for
/// them: fit_one_layer). Fails with InvalidArgument when nothing is shared.
Result<void> set_screen_share_layers(Call& call, size_t layers, bool fit = false);

/// Stop sharing on `call`: the pictures and the sound withdrawn.
void unpublish_screen_share(Call& call);

}  // namespace ratcast

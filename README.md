# ratcast

<p align="center">
  <a href="https://github.com/librats/ratcast">
    <picture>
      <source media="(prefers-color-scheme: dark)" srcset="docs/logo-dark.png">
      <img alt="ratcast" src="docs/logo.png" width="480">
    </picture>
  </a>
</p>

<p align="center">
  <a href="https://github.com/librats/ratcast/actions/workflows/ci.yml"><img alt="CI" src="https://github.com/librats/ratcast/actions/workflows/ci.yml/badge.svg"></a>
  <a href="https://github.com/librats/ratcast/releases"><img alt="Release" src="https://img.shields.io/github/release/librats/ratcast.svg"></a>
  <a href="LICENSE"><img alt="MIT License" src="https://img.shields.io/badge/License-MIT-blue.svg"></a>
  <a href="https://isocpp.org/"><img alt="C++20" src="https://img.shields.io/badge/C%2B%2B-20-blue.svg"></a>
</p>

<p align="center"><b>Peer-to-peer calls and screen sharing for watching things together.</b><br><a href="https://ratcast.app">ratcast.app</a></p>

One person shares a movie, a game or a desktop, and the others watch it live while everyone talks,
at the screen's full resolution — 1440p and 4K at up to 60 fps. There is no account to create and
no service in the middle. You make a room, send the link, and
the picture goes straight from the sharer to each viewer, encrypted end to end.

ratcast is built on [librats](https://github.com/librats/librats). It comes in two parts:

- **ratcast**: the desktop app for Windows and Linux, with macOS (Apple Silicon) in preview,
  and the Android app, [on Google Play](https://play.google.com/store/apps/details?id=app.ratcast)
  (in preview too): watching a share, talking, a camera, and sharing the phone's screen with
  its sound.
- **libratcast**: the media transport underneath it. You can use it on its own, much like SRT
  or librist.

## Features

- **Rooms by link.** Make a room, copy its link (`https://ratcast.app/r/#…`, clickable in any
  messenger) and send it to whoever should join: it opens the app. Peers find each other
  through the DHT. A server is optional.
- **Friends, no account.** You are a key made on your device: send your link
  (`https://ratcast.app/u/#…`) or click someone's name in a room to ask to be friends, and
  your phone or another computer becomes you by a QR code — through a server, or the DHT
  when none is reached. See which friends are online or in a room, and call one: each of
  their devices rings. Your friends and your key stay on your devices; save a backup if you
  like.
- **Groups.** A room that lasts, for those who meet often: make one, send its link
  (`https://ratcast.app/g/#…`) once, and see from the start who is in it now — a click and
  you are there, and who shares. Its members' devices keep it; no server holds it. A link
  that got out is reset: the old one lets nobody in, the members are given the new one.
- **Share a screen or a window with its sound, at full resolution.** The picture goes out at the
  screen's own size — 1440p and 4K at up to 60 fps — so a movie or a game looks as it does on
  the sharer's screen. Where the connection or the computer cannot carry that, it steps down to
  1440p, 1080p or 720p, and back up once they can; or it keeps to the resolution and frame rate
  set (Settings, Sharing). Viewers hear what your applications play, but never the call's own
  voices; with a window, on Windows, only what its application plays, if you like.
- **Voice that is easy to listen to.** Echo cancellation, noise suppression and automatic gain
  (WebRTC AudioProcessing) are built in. You can mute or deafen yourself and see who is speaking.
- **Camera.** Each side can show itself next to the share. Without a share, everyone is a tile
  in a grid, and whoever speaks is ringed. In a room of more than seven, you see the cameras of
  the last six to speak.
- **Text chat, with files.** Write to the room next to the call, each message under its
  author's avatar. Links open in the browser, and whoever joins later sees the last hundred
  messages. Attach images and files of any size — chosen, dropped on the window or pasted — and
  they go straight from a device that has them to whoever asks, on a lane below the call's, so a
  file never holds up the picture. Images come by themselves; other files when you download them.
- **Recording.** Record the room into a file on your device: the share you watch or send with
  the room's sound (Matroska, its pictures kept as they came, never coded again, so recording
  costs next to nothing), or the sound alone (Opus). The sound is the room as you have it: the
  share's, the others' voices and your own.
- **Settings.** Pick the microphone, speaker and camera if the system's defaults are not the
  ones, even in the middle of a call. The window can go to the tray when minimized or closed,
  and the room goes on.
- **Twelve languages.** English, Chinese, Hindi, Spanish, Arabic (laid out right to left), French,
  Portuguese, Russian, German, Japanese, Korean and Turkish. The app speaks the system's
  language, or the one chosen in its settings.
- **Hardware encoding.** AV1, HEVC and H.264 run on NVENC, AMF, Quick Sync or VA-API when a GPU
  has them, and HEVC and H.264 on VideoToolbox on a Mac. Otherwise SVT-AV1, libaom or OpenH264
  encode on the CPU. On Windows, macOS, Android and Linux (Wayland, VA-API) the screen goes to
  the encoder without leaving the GPU. Windows (D3D11VA), Android and Linux (VA-API) decode on
  the GPU too, and the pictures watched go from the decoder to the screen the same way (on Linux
  where Qt draws through EGL: Wayland).
- **Low latency on real networks.** Rate control follows the path, and FEC and retransmission
  repair losses within each frame's deadline. On one host a picture takes about 18 ms from
  capture to the screen. The numbers for lossy and distant paths are in
  [docs/bench.md](docs/bench.md).
- **Encrypted end to end.** Connections use the Noise protocol, and every frame is also sealed
  with SFrame. A server that forwards a share can't read it.
- **Gets through NATs.** It tries port mapping and hole punching first, then falls back to a
  relay through another member of the room or a `ratcast-server` when nothing else works.
- **Updates itself.** The app installs new releases from GitHub, but never while a call is on.
  **What's new** in its menu tells what each release changed.

## Download

On Android, install ratcast from
[Google Play](https://play.google.com/store/apps/details?id=app.ratcast). For the desktop, get the
latest build from [Releases](https://github.com/librats/ratcast/releases).

| Platform | Package | Notes |
|---|---|---|
| Android 10+ arm64 (preview) | [Google Play](https://play.google.com/store/apps/details?id=app.ratcast) | Watch, talk, show a camera and share the screen; Google Play keeps it up to date. A room's link opens the app. Without Google Play, `ratcast-<version>-android-arm64.apk` from Releases installs too (allow installing from that app; a newer APK installs over it) |
| Windows 10/11 x64 | `ratcast-<version>-windows-x64-setup.exe` | Installs for your user, no administrator rights needed. It is not signed: Windows may warn before the first start. Or take `ratcast-<version>-windows-x64.zip`, unzip it and run `ratcast.exe` |
| Linux x86_64 | `ratcast-<version>-linux-x86_64.AppImage` | glibc 2.39+ and PipeWire 1.0+ (Ubuntu 24.04, Debian 13, Fedora 40 or newer). The GPU encodes and decodes through the system's VA-API driver where there is one (on Fedora, RPM Fusion's `mesa-va-drivers-freeworld` for H.264 and HEVC) |
| macOS 14+ Apple Silicon (preview) | `ratcast-<version>-macos-arm64.dmg` | Drag `ratcast` into Applications. It is not notarized: open it the first time with right-click → **Open** |

## Using it

1. **Make a room** and send the link it shows to your friends.
2. They open the link — it opens the app, which joins — or paste it and press **Join**. The
   `rats://…` link the page opens works too, and on the command line: `ratcast rats://…`.
3. Press **Share**, choose a screen or a window, and decide whether to share its sound.
   The others press **Watch**. On Windows, and on Linux under X11 (XFCE, MATE, Cinnamon),
   ratcast itself shows the screens or the windows to choose among (on Windows with a live
   preview of each); elsewhere the desktop's dialog does.

While watching, press **F** or double-click the picture to go full screen, and **Esc** to leave
it. **Ctrl+I** shows how the call is going: bitrate, latency and losses.

<p align="center">
  <img alt="A ratcast room with its links and the stats panel open" src="docs/ratcast-screen.png" width="720">
</p>

The app keeps its identity and log (`ratcast.log`) in `%LOCALAPPDATA%\ratcast` on Windows, in
`~/.local/share/ratcast` on Linux and in `~/Library/Application Support/ratcast` on macOS. To find
them, use **Open log folder**.

## Network topology

Every room starts as a mesh. Each member connects to each, and the sharer sends its own copy of
the picture to every viewer. When the sharer's uplink can't carry all the copies, the share is
rearranged one viewer at a time:

- **Through a server.** A `ratcast-server` forwards the share like an SFU, so the sharer uploads
  one copy for all the viewers the server takes. Viewers whose connection the server relays anyway,
  such as those behind symmetric NATs, always get the share this way.
- **Through another viewer.** A viewer with spare uplink passes the frames on as they came,
  without re-encoding. This is used when there is no server, or when a frame through the server
  would arrive too late.
- **Directly**, as before, for the viewers the uplink still has room for.

Sound always comes straight from the sharer. Keyframe requests and SFrame keys also go directly
between the sharer and each viewer. Frames stay sealed on every hop, and a server is never given
a key.

<p align="center">
  <img alt="A room of seven: the sharer sends one copy to a ratcast-server, which forwards it to V2, V3 and V4 (V4 behind a symmetric NAT, its connection relayed by the server), and one copy to V1, which passes it on to V5 and V6" src="docs/network-topology.png" width="760">
</p>

In this room of seven, the sharer uploads two copies instead of six.

## Running a server

Calls usually connect directly. A `ratcast-server` on a public host helps the rest. Rooms behind
strict NATs can meet there, and it relays a connection when no direct path can be punched. It
can also forward a share, so the sharer uploads one copy no matter how many people watch. It
can't read anything it carries, and calls work fine without one.

The server needs only librats and libratcast, with no media libraries and no Qt:

```bash
git clone --recursive https://github.com/librats/ratcast.git
cd ratcast
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DRATCAST_SERVER_ONLY=ON -DRATCAST_BUILD_TESTS=OFF
cmake --build build --parallel 2
sudo cmake --install build                  # /usr/local/bin/ratcast-server
sudo cp server/ratcast-server.service /etc/systemd/system/
sudo systemctl enable --now ratcast-server
journalctl -u ratcast-server -f             # its id, then what it does each minute
```

The server listens on port **7700, both UDP and TCP** (change it with `--port`), so open both in
the firewall. Enter it in the app's *Settings*, under *Network* (`HOST` or `HOST:PORT`), or pass
`--server HOST` to the tools. The app meets your friends and your rooms at it, beside the
project's servers, and names it in your rooms' links (`?via=HOST`), so guests need no settings.
A build can name a default server with `-DRATCAST_DEFAULT_SERVER=HOST`. `ratcast-server --help`
lists the limits you can set; `--carry-mbps` bounds everything it relays and forwards. When a
line of its log says **AT ITS LIMITS**, some users are being turned down: raise the limit it names.

Its log is a line of numbers every so often (`--stats-every`), and a line as something happens:

```
2026-12-27 18:57:41 server s2.example.org (us) connected
2026-12-27 18:59:03 server s2.example.org (us) disconnected
2026-12-27 18:59:10 peers 412 (servers 1 of 2: s3.example.org), devices 350 here, 512 in the network, registered 2060 (keys 1980, at others 1544), relaying 3 (84.1 MB so far), punches 57, forwarding 2 to 9 (310.5 MB), 14.2 Mbit/s
```

| | |
|---|---|
| `peers` | connections now: one for each device with the app open, one more while it is in a room, and the other servers |
| `servers` | the others of its network that are connected, of how many in the list, and which, unless all are |
| `devices` | devices with the app open, one at several servers counted once; not people, who may have a few |
| `registered` | who can be met here, under how many keys, and how many the other servers told of |
| `relaying` | connections carried because no direct path works, and what they moved since the start |
| `punches` | messages passed on to help direct connections through NATs, since the start |
| `forwarding` | shares passed on now, to how many viewers |
| `Mbit/s` | what it moves for others now, relayed and forwarded |

Not every server of the list has to run: one is enough, and the others are taken in as they come up.
A server that is stopped is seen to go at once; one that crashed or was cut off, after some 45
seconds of silence. `--log-level info` adds who comes, goes and is relayed, by peer id.

### Several servers as one network

Servers can form one network: whoever is connected to any of them is met by those at any other.
A client keeps to the two that answer first and takes another when one is lost or blocked, and
what has to be relayed goes through the server on the shortest way between the two. Which servers
are in it is said by a list signed with a key you keep, so no server can add another by itself:

```bash
ratcast-server-list keygen network.key         # prints the public key; keep the file off the servers
ratcast-server                                 # each server prints its id as it starts

cat > servers.list <<END                       # a server a line: id, region, addresses
ratcast servers
server 5b1f… eu s1.example.org 203.0.113.5
server 90ac… us s2.example.org 198.51.100.7
END
ratcast-server-list sign network.key servers.list
```

Start each server with `--list-key PUBLIC-KEY`, and give the signed list to any one of them with
`--list servers.list`: the others, and every client, take it from there. To add or remove a server
later, edit the file and sign it again; no server is restarted and no app is rebuilt. Give the
servers a `--data-dir`, which keeps their ids and the list. The apps know a network by its key:
build them with `-DRATCAST_SERVER_KEYS=KEY` (several by `;`, one of them a reserve) and put the
list in `libratcast/servers.list`. A build without a list meets at every server of
`-DRATCAST_SERVERS=HOST;…` (`s1.ratcast.app` by default).

## Building

```bash
git clone --recursive https://github.com/librats/ratcast.git
cd ratcast
cmake --preset debug          # or: core (libraries only, no Qt), release, asan, tsan
cmake --build --preset debug
ctest --preset debug
```

If you already cloned without `--recursive`, run `git submodule update --init --recursive`.

**Requirements:** CMake 3.25+, Ninja and a C++20 compiler: GCC 14+, Clang 19+, Apple Clang 16+ or
MSVC 19.44+ (Visual Studio 2022 17.14). The media libraries are optional:
FFmpeg, OpenH264 (H.264 in software on its own API: without it, FFmpeg's `libopenh264` if it
has it, which makes keyframes of its own), libopus, PipeWire (Linux), XCB (`xcb-shm`,
`xcb-randr`, `xcb-xfixes`, `xcb-composite`: a screen or a window under X11), VA-API (`libva`,
`libva-drm`, `libdrm`, `gbm`, `egl`: the screen to VAAPI's encoders without leaving the GPU,
and decoding on it, Linux) and `webrtc-audio-processing-1`, found through pkg-config. Fedora's own Mesa leaves
H.264 and HEVC out of its VA-API driver: RPM Fusion's `mesa-va-drivers-freeworld` has them.
Without one of them, the parts that need it are left out. The app also needs Qt 6.6+ with Qt Quick,
Qt Shader Tools, Qt SVG and QtGui's private headers, and Qt's Linguist tools (6.7+) for its
translations. On Debian and Ubuntu, install
`qt6-declarative-dev qt6-shadertools-dev qt6-svg-dev qt6-base-private-dev qt6-l10n-tools
qt6-tools-dev`. With the Qt installer, add the Qt Shader Tools module. Without the Linguist tools
the app speaks English only; without Qt it is skipped and the libraries still build.

Programs are built into `build/<preset>/bin`.

<details>
<summary><b>Windows</b></summary>

You need Visual Studio 2022 17.14 or newer (MSVC) and the Windows SDK. The media libraries come from
[vcpkg](https://vcpkg.io), and WebRTC's AudioProcessing comes from the overlay port in this
repository:

```powershell
vcpkg install ffmpeg[avcodec,avformat,swscale,nvcodec,amf,qsv,dav1d,svt-av1,aom,openh264] `
    opus pkgconf webrtc-audio-processing sdl3 --overlay-ports=cmake/vcpkg-ports --triplet x64-windows
```

These FFmpeg features cover every encoder the engine may pick; the `openh264` one brings
OpenH264's port, which the engine also links for its own H.264 encoder. The GPU encoders (NVENC, AMF,
Quick Sync) get their runtimes from the drivers. Never add `gpl` or `version3`: the app is MIT
and ships FFmpeg under LGPL 2.1.

Then configure with vcpkg's toolchain and Qt's prefix, for example in a `CMakeUserPresets.json`:

```json
{
  "version": 6,
  "configurePresets": [{
    "name": "msvc", "generator": "Visual Studio 17 2022", "architecture": "x64",
    "binaryDir": "${sourceDir}/build/${presetName}",
    "toolchainFile": "C:/vcpkg/scripts/buildsystems/vcpkg.cmake",
    "cacheVariables": { "CMAKE_PREFIX_PATH": "C:/Qt/6.10.3/msvc2022_64" }
  }],
  "buildPresets": [{ "name": "msvc-debug", "configurePreset": "msvc", "configuration": "Debug" }],
  "testPresets": [{ "name": "msvc-debug", "configurePreset": "msvc", "configuration": "Debug" }]
}
```

The app captures screens through Windows.Graphics.Capture (Windows 10 1903+), sound through
WASAPI and cameras through Media Foundation. Sharing the applications' sound without the call's
own needs Windows 10 2004 or newer.

`cmake --install` lays out a folder that runs on a bare Windows. It holds the programs, their
DLLs, Qt and MSVC's runtime.

</details>

<details>
<summary><b>macOS</b></summary>

You need macOS 14 or newer and Xcode 16's command-line tools or newer. FFmpeg, OpenH264, Opus and SDL3 come from
Homebrew. WebRTC's AudioProcessing isn't in Homebrew, so it comes from the overlay port in this
repository through [vcpkg](https://vcpkg.io):

```bash
brew install ffmpeg openh264 opus sdl3 pkgconf
vcpkg install webrtc-audio-processing --overlay-ports=cmake/vcpkg-ports --triplet arm64-osx \
    --x-install-root=$PWD/vcpkg-installed
export PKG_CONFIG_PATH=$PWD/vcpkg-installed/arm64-osx/lib/pkgconfig
cmake --preset debug -DCMAKE_PREFIX_PATH=~/Qt/6.10.3/macos
```

Homebrew's FFmpeg is fine for building, but it includes GPL encoders. The release bundles an
LGPL build from vcpkg instead (`ffmpeg[core,avcodec,avformat,swscale,dav1d,svt-av1,aom,openh264]`
with the `arm64-osx-dynamic-release` triplet in `cmake/vcpkg-triplets`).

The app is a bundle, `ratcast.app`. It captures screens and windows through ScreenCaptureKit and
the system's picker, sound through Core Audio and cameras through AVFoundation. H.264 and HEVC
are encoded on VideoToolbox. Sharing the applications' sound uses Core Audio's process taps,
which need macOS 14.2. macOS asks for permission to use the microphone, the camera and the
applications' sound the first time each is used. The command-line tools capture the main screen,
which needs the Screen Recording permission for the terminal they run in.

`cmake --install` puts Qt and the libraries the app links into the bundle (macdeployqt).

</details>

<details>
<summary><b>Releases</b></summary>

[`release.yml`](.github/workflows/release.yml) builds the Windows zip and installer (Inno Setup,
`app/installer/windows.iss`), the Linux AppImage,
the macOS DMG (with the same bundle zipped for the updater) and the Android APK on every push
to `main` and publishes them as a GitHub release for each `v*` tag. The APK is signed with the
key in the repository's secrets (`ANDROID_KEYSTORE`, the keystore in base64, with
`ANDROID_KEY_ALIAS`, `ANDROID_KEYSTORE_PASSWORD` and `ANDROID_KEY_PASSWORD`), so that each
release installs over the one before; without them, with a key made for the run. The Windows and Linux packages carry the
same FFmpeg encoders; on macOS the GPU's encoders are VideoToolbox's. The bundle is signed ad
hoc, not notarized. The version comes from `-DRATCAST_VERSION`, or else from the last
`v*` tag. Only the desktop's release builds update themselves (`-DRATCAST_UPDATES=ON`). They check GitHub
shortly after start and then every six hours, and verify each download against its SHA-256. The
AppImage is replaced at once. The Windows folder and the macOS bundle are replaced at the next
start, or at once with **Restart now**.

A release's notes are written from the commits since the one before
([`release-notes.py`](.github/scripts/release-notes.py)), and the app shows them under **What's
new**. A commit is told by its subject if it touches what is shipped; it says it better with
trailers, `Changelog: new: …` (or `fixed:`, `changed:`), one for each thing to tell, or
`Changelog: none`. Notes edited on GitHub show in the app as edited.

</details>

## libratcast

libratcast moves encoded frames between peers. It has no codecs and no capture, so it is useful
without the rest of ratcast, and the server links only this library.

- **Deadline-bound delivery.** Each frame either arrives in time or is dropped, so the stream
  never stalls behind an old one. Losses are repaired with FEC and retransmission.
- **Rate control** follows librats' path measurements. When one peer receives several streams,
  they share its path.
- **One-to-many.** One sender can feed many viewers, directly or through a server.
- **Every frame is encrypted with SFrame**, with a key for each sender.
- **Tools.** `ratcast-send` and `ratcast-recv` can carry an MPEG-TS feed in and out.
  `bench/netem.py` compares the transport with SRT and librist on emulated networks.

libratcast has a C API, [`ratcast/ratcast.h`](libratcast/include/ratcast/ratcast.h), built on
librats' own ([`rats.h`](external/librats/src/librats/bindings/rats.h)). librats creates the node
and connects it, and ratcast carries the media:

```c
rats_config_t config = {.protocol = RATCAST_PROTOCOL};  /* reaches ratcast-send */
rats_t node = rats_create(&config);
ratcast_t media;
ratcast_handlers_t handlers = {.user = app, .stream_announced = on_stream,
                               .frame_received = on_frame};
ratcast_attach(node, &handlers, NULL, &media);  /* before rats_start() */
rats_start(node);
rats_connect(node, "sender.example", 7700);

/* on_stream: subscribe to what the sender offers; a feed in order, 200 ms behind */
ratcast_subscribe(media, peer_id, stream->id, 200000);
```

A sender offers streams with `ratcast_add_stream()` and sends encoded frames with
`ratcast_send_frame()`. [`test_capi_c.c`](libratcast/tests/test_capi_c.c) is a complete program.

To try the transport on one machine, run `ratcast-send --source pattern --audio tone` and
`ratcast-recv rats://127.0.0.1:7700`.

## More

- [librats](https://github.com/librats/librats): the P2P layer underneath.
- [`website/`](website): the project's site, [ratcast.app](https://ratcast.app)

## License

[MIT](LICENSE). ratcast has no GPL dependencies.


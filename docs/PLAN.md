# ratcast — plan

ratcast is two things built together:

- **libratcast**: a media transport library on top of [librats](https://github.com/librats/librats),
  meant to stand on its own against librist, SRT and the WebRTC media stack.
- **ratcast**: a Discord-calls-like desktop application (later Android) for voice, video
  and screen sharing, built for the case where **one person streams and the others watch**:
  movies and games together.

## Decisions

| Topic | Decision |
|---|---|
| Transport | librats live messages (deadline-bound, FEC, BBRv3, `PathStats`), extended in-tree as needed |
| UI | Qt 6 / QML (QRhi for zero-copy video), same code for Android later |
| Servers | Optional SFU / relay nodes are allowed; P2P stays the default for small rooms. The project's are one network, in a list its key signs (17); anyone's own is a network of its own |
| Scope, first stages | Calls and streams; text chat in a room (7.1) |
| Identity | A person is a key of their own, each device a librats node whose key the person's signs; friends and groups kept by their members (14, 15); an account (a name, a login) optional, on a service, pointing at the key (16) |
| License | MIT, open source. No GPL dependencies (no x264) |
| Language | C++20 for ratcast and librats |

## Layers

```
app/          Qt UI: rooms, call view, settings, tray
client/       UI-agnostic core: identity, rooms, members, chat, call orchestration
engine/       media I/O: capture, encode/decode, audio processing, render helpers
libratcast/   media transport: frames, layers, jitter buffer, sync, rate control,
              fan-out tree, SFrame E2EE, C API
librats       secure P2P transport (external/librats)
```

Each layer uses only those below it. `libratcast` knows nothing of codecs or capture: it moves
encoded frames, so it is useful without the rest and the SFU links only it.

## libratcast

- **Media framing** on top of live messages: stream id, sequence, capture timestamp, frame type,
  a dependency descriptor (which frames this one references, which spatial/temporal layer it is
  in), audio level for speaker selection without decoding.
- **Latency profiles**, the one knob trading latency for quality (librist's `buffer`):
  `call` (~150 ms), `game` (~100–200 ms), `cinema` (0.8–2 s: retransmission has time to repair
  nearly everything, so the picture stays clean on long, lossy paths).
- **Rate control** fed by `PathStats` (`bandwidth_bps`, `live_expired`, repair overhead):
  fast down, careful up.
- **Loss recovery**: keyframe requests with debounce and aggregation, intra-refresh for `game`,
  reference invalidation driven by per-message delivery feedback.
- **One-to-many**: a capacity-aware forwarding tree (viewers with spare uplink re-forward without
  transcoding), simulcast / SVC layer selection per receiver, SFU mode for big rooms and hard NATs.
- **E2EE**: SFrame (RFC 9605) so relays and SFUs forward what they cannot read; room key from
  the owner over Noise first, MLS (RFC 9420) later.
- **Synchronized playout**: clock sync over librats ping, a common playout delay so every viewer
  sees the same frame at the same moment.
- **Interop**: C API, `ratcast-send` / `ratcast-recv` CLI with MPEG-TS in/out, `rats://` URLs,
  a public netem benchmark against librist, SRT and libwebrtc.

## Media engine

| | Screen / window | Per-app audio | Camera |
|---|---|---|---|
| Windows | Windows.Graphics.Capture, DXGI Duplication fallback | WASAPI process loopback | Media Foundation |
| macOS | ScreenCaptureKit and its picker (14+) | Core Audio process taps (14.2+) | AVFoundation |
| Linux | PipeWire + xdg-desktop-portal, X11 fallback | PipeWire node capture | PipeWire / V4L2 |
| Android | MediaProjection | AudioPlaybackCapture | Camera2 |

- Audio: Opus (voice 24–48 kbit/s with DTX + FEC, music/stream 128–256 kbit/s stereo).
  WebRTC AudioProcessing (AEC3, AGC2, NS); RNNoise / DeepFilterNet as an option.
  Exclude the call's own playback from shared audio.
- Video: AV1 > HEVC > H.264. Hardware through FFmpeg (NVENC, AMF, QSV, VideoToolbox, VA-API /
  Vulkan Video, MediaCodec), low-latency settings. Software: SVT-AV1, dav1d, OpenH264.
- Zero-copy GPU path: captured texture → GPU colour conversion → hardware encoder; decoded
  texture → QRhi. Required for 1440p/4K60 games.
- Content-aware: encode films at their own frame rate, skip unchanged frames, 4:4:4 / screen-content
  mode for text.

## Scaling

- Voice: full mesh up to ~10–15; beyond that forward once and select the top-3 speakers by level.
- Video: simulcast / SVC + last-N.
- Stream 1→N: forwarding tree; SFU node past ~50 viewers or with poor uplinks.

## Repository layout

```
ratcast/
├── CMakeLists.txt        top level: options, module order
├── CMakePresets.json     debug / release / core (no Qt) / asan / tsan
├── cmake/                build helpers (compiler defaults, librats, FFmpeg, PipeWire, testing)
├── external/librats/     submodule, developed together with ratcast
├── libratcast/           media transport library          → ratcast::ratcast
│   ├── include/ratcast/  public headers ("ratcast/<name>.h")
│   ├── src/              private sources
│   └── tests/
├── engine/               media I/O
├── client/               UI-agnostic client core: media pipelines, rooms, chat
├── app/                  Qt 6 / QML desktop application    → ratcast
├── server/               headless SFU / relay node         (stage 5)
├── tools/                ratcast-send / ratcast-recv
├── bench/                micro-benchmarks; netem.py: the tools across an emulated network
└── docs/
```

Modules are added when their stage starts; each follows the libratcast shape
(`include/ratcast/<module>/`, `src/`, `tests/`).

Text chat goes on the session's control lane, beside presence (7.1): each message from its
author to every member over their Noise connection, the last hundred kept by every member and
told to whoever connects.

## Dependencies

| Dependency | For | Linux | Windows | macOS |
|---|---|---|---|---|
| FFmpeg ≥ 6 (avcodec, avformat, avutil, swscale) | encode, decode, demux | system | vcpkg, LGPL build we ship | Homebrew to build; vcpkg's LGPL build we ship |
| PipeWire ≥ 0.3.50 | screen capture, audio | system | — | — |
| GIO (GLib) | xdg-desktop-portal over D-Bus | system | — | — |
| libdrm, GBM, EGL, Vulkan | DMA-BUF import, GPU colour conversion (stage 4) | system | — | — |
| SDL3 | windows of the CLI tools | system | vcpkg | Homebrew |
| Qt ≥ 6.6 with Quick, Shader Tools, SVG, QtGui private headers (QRhi) | app | system | official installer / aqtinstall | official installer / aqtinstall |
| libopus ≥ 1.3 | audio | system (`libopus-dev`) | vcpkg | Homebrew; vcpkg's we ship |
| WebRTC AudioProcessing 1.x | voice: echo, noise, gain | system (`libwebrtc-audio-processing-dev`) | vcpkg, overlay port in `cmake/vcpkg-ports` | vcpkg, the same overlay port |
| GoogleTest | tests | fetched by CMake | fetched by CMake | fetched by CMake |

A vcpkg manifest is added with the first dependency Windows or macOS needs. Each dependency is
optional at its module boundary: a missing one disables the backend that needs it, never the build.

Licensing: distribution FFmpeg builds often include GPL encoders (libx264, libx265). ratcast never
selects them, so it behaves the same against an LGPL FFmpeg; software fallbacks are SVT-AV1
(BSD) and OpenH264 (BSD).

## Roadmap

Two tracks:

- **Stages** — ratcast's roadmap. Each ends in a result a viewer or a benchmark can see, and has
  a *done when* that says how it is checked. Steps are numbered within their stage (`1.2`).
- **librats track** — the transport work ratcast needs, done in the submodule. It is a list of
  its own, in priority order, with stable ids (`L2`), so that it never holds the stages up as a
  whole.

A step names the librats items it depends on: **needs** — the step's *done when* waits for it;
**better with** — the step works without it, measurably worse on some paths. A step goes ahead
before its needs are met, with the gap measured in `docs/bench.md`; the librats item is taken up
when it is first in the librats order or when nothing else in the stage can move without it.

The current stage and the next are broken into steps; later ones stay coarse until reached.
Stages keep their numbers when their order changes (steps and `docs/bench.md` refer to them):
the app (6) comes before watching together (5), as one viewer is enough for its first version,
the call monitor (9) right after the app, the room (10) after it and full screen (11) after
that, before 5; Android (13) taken out of 8 and done before it; people (14), groups (15) and
accounts (16) after Android; one network of servers (17) before accounts.
Every step ends with tests (and benchmarks when it moves a number) and leaves the code in its
final place and shape: stage 0 is a walking skeleton, not a throwaway prototype.

| Stage | Result | librats needs |
|---|---|---|
| **0. Skeleton** ✅ | screen → encoder → libratcast → librats → decoder → window, on Linux; latency and behaviour on emulated networks measured | L1 ✅ |
| **1. A stream that holds** ✅ | one video stream to a few viewers plays on every emulated path: rate control, fast joining, smooth playback on lossy paths | L2 (c) ✅, L3 ✅; L2 (a, b) put off |
| **2. Sound** ✅ | audio, A/V sync; latency profiles put off to stages 5 and 6 | L4 ✅ |
| **3. Standalone library** ✅ | MPEG-TS in and out, `rats://` URLs, a benchmark against librist and SRT, C API | — |
| **4. Platforms** — in part | GPU paths and hardware codecs; Windows ✅ (its GPU path too), macOS ✅ written (its GPU path and VideoToolbox too), to be tried on a Mac; netsim ✅ | — |
| **5. Watch together** ✅ | one-to-many: a sender's budget, synchronised playout, forwarding tree, SFU and E2EE, simulcast; cinema put off | L5 ✅ |
| **6. App** ✅ | Qt app MVP, one to one: invites, voice with AEC / NS, screen / window / app-audio share, camera; on Linux first, the other OSes as stage 4 reaches them | — |
| **7. Conferences** ✅ | text chat, a link that holds, each member heard as loud as the listener sets, active speaker, last-N, grid, settings; moderation, push-to-talk and sounds put off to stage 8 | — |
| **8. Beyond** | cinema mode, HDR, moderation, push-to-talk, rooms past a mesh, polish | — |
| **9. Call monitor** ✅ | what a call does, as it does it: quality, bitrate, size, frame time, whether each end keeps up — a line a second in the console, a panel in the app | — |
| **10. Room** ✅ | a voice lobby for a few, as Discord's: everyone with everyone, all talking from the start, who is there and who speaks, mute and deafen, anyone's screen or camera on and off while the room goes on | — |
| **12. Getting through** — in part | a call that holds as a member's address changes (a VPN, another network); servers found without being typed in, the room's met at by all its members alike; joining fast and seen to be | L23 ✅, L24 ✅, L25 ✅ |
| **11. Full screen** ✅ | a share watched on the whole screen with nothing else on it, the controls and the cursor there while the mouse moves; the picture pixel-exact; the screen kept awake while watching | — |
| **13. Android** | the app on phones: a share watched first, then talking, the camera and the screen shared; the call held in the background | — |
| **14. People** ✅ | one person on all their devices; friends added once by a link, seen online, called with a ring — no server but stage 12's, no account | L26 ✅ |
| **15. Groups** | a room that lasts: joined once by its link, who is in it now seen from the list, a click to join; laid out to grow into a community as Discord's when one is wanted | — |
| **16. Accounts** (optional) | a service beside the P2P: a name to be found by, a phone that rings with the app closed, everything back with every device lost | — |
| **17. One network of servers** — in part | the project's servers as one: whichever a member reaches, it is met by those at any other; friends and rooms alike; what a server carries carried by a near one with room; a server added with no release | L28 ✅, L29 ✅, L30 ✅ |

### Stage 0 — Skeleton ✅

**0.0 Tooling.** ✅ `.clang-format`, CI on Linux / Windows / macOS for the libraries (app on Linux),
ASan + UBSan job. *Done:* every push builds and tests on three OSes.

**0.1 libratcast foundations.** ✅
- `Buffer`: refcounted immutable bytes from a pool, with slices — the one way media bytes travel.
- Time: `Timestamp` / `Duration` in microseconds on a monotonic clock; an injectable `Clock` for
  virtual-time tests.
- `EncodedFrame`: stream, frame number, capture time, key / delta, layer ids, references, payload.
- Wire format v0: versioned compact header (varints); `Result<T>` errors, no exceptions.

*Done:* header codec round-trips and rejects truncated or garbage input in tests; the send path
allocates nothing per frame beyond the payload.

**0.2 libratcast over librats.** ✅
- `MessageType::Media` in librats; libratcast's `MediaService` is a librats `Subsystem`.
- Reliable control: stream announce (codec, codec config, resolution, frame rate),
  subscribe / unsubscribe, keyframe request.
- Video frames as live messages, one frame per message, lifetime from the latency profile.
- Receiver: orders by frame number, drops frames whose references are missing, requests a keyframe
  (debounced) on a gap; per-stream stats.

*Done:* two nodes in one process exchange a synthetic stream; tests cover lost delta and key frames,
joining mid-stream, the sender leaving.

**0.3 engine: media model and codecs.** ✅
- `VideoFrame`: CPU planes (NV12, I420, BGRA) or a GPU handle (D3D11 since 4.3, IOSurface since
  4.4; DMA-BUF, VA surface later) behind one refcounted type.
- Interfaces: `VideoSource`, `VideoEncoder` (runtime bitrate, forced keyframe), `VideoDecoder`.
- FFmpeg backend: hardware encoders first (NVENC, VAAPI, QSV, AMF, VideoToolbox), then SVT-AV1 /
  OpenH264; low-latency settings (no B-frames, ~1-frame VBV); decoding with hwaccel when available.
- Pattern source: synthetic frames with the capture time burned in — for tests and latency.

*Done:* encode → decode round trip for every encoder present; bitrate changes take effect.

Notes from 0.3: hardware encoders are wired up but untested (no GPU in the dev VM) — checking
NVENC / QSV / AMF / VideoToolbox, in-band parameter sets and dynamic bitrate on real machines is
4.2. Software encoders cannot change bitrate in flight through FFmpeg and are reopened, with a
keyframe; since 1.1 the new encoder is opened alongside the old one, so a change no longer stops
the stream. SVT-AV1 at 1080p60 takes ~8 ms a picture here, libaom ~19 ms (too slow for 60 fps).
Hardware decoding (hwaccel) is not in yet: decode is software (dav1d, FFmpeg's H.264 / HEVC).

**0.4 engine: Linux capture.** ✅ (VAAPI and DMA-BUF moved to 4.1)
- xdg-desktop-portal ScreenCast over GIO: screen or window, restore token so the picker is shown
  once; a connection of its own per cast, so the portal closes the session even after a crash.
- PipeWire stream: BGRx in shared memory, crop metadata, renegotiation on resize; the capture ends
  when the node goes (the registry says so), pictures held to a maximum rate.
- BGRA → NV12 / I420 on the CPU, in the same pass that empties the buffer; `ColorSpace` (BT.709 /
  BT.601, limited / full) on `VideoFrame`, signalled by encoders, read back by decoders.
- File source (FFmpeg demux + decode, libswscale for other formats) for machines without capture,
  and the base of cinema mode.

*Done:* captures a GNOME Wayland desktop and a single window; survives resize and the window
closing.

Notes from 0.4: the dev VM (VMware, vmwgfx) has no VA-API driver, so VAAPI encoding and the
DMA-BUF path it needs cannot run here; they move to 4.1 with the other GPU paths, to be built and
tested on an Intel or AMD machine. Meanwhile capture asks for shared memory, which the
compositor fills from the GPU itself. The pointer is drawn in by the compositor (embedded mode),
which works the same for both memory kinds; metadata mode pays off once the cursor travels as a
stream of its own. Tested against a stand-in PipeWire node and a fake portal on a private bus, and
against real mutter through `org.gnome.Mutter.ScreenCast`. Conversion: 1.0 ms for 1080p, 5.2 ms
for 4K (1.8x and 1.6x faster than libswscale). Mutter sends a picture only when the screen
changes, so the sender in 0.5 must keep the last picture to encode a requested keyframe from.
PipeWire 1.6 leaks a stream destroyed while it is still connecting; teardown waits that out.

**0.5 Tools.** ✅ on one host (two machines: by hand) — `ratcast-send` (source → encoder → MediaService) and `ratcast-recv`
(MediaService → decoder → SDL3 window, or `--headless`); connect by address or by peer id (DHT,
`--announce` / `--peer`); `--source screen|window|file|pattern`, `--codec`, `--bitrate`, `--fps`,
`--latency`; stats once a second, with each viewer's path (RTT, estimate, loss, expired) on the
sender and capture-to-picture latency on the receiver when the pattern's stamps can be read.
*Done:* one machine streams its desktop to another over a real network.

Notes from 0.5: the pipelines are the `client` module's (`VideoPublisher`, `VideoPlayer`), so the
app reuses them; the tools only parse options and print. The publisher keeps only the newest
picture (skips, never queues), repeats the last one when a keyframe is wanted from a still screen,
and starts a new encoder on a size change with frame numbers carrying on. `request_keyframe()` on a
session now breaks the stream until the keyframe arrives and repeats the request (a sender ignores
one too soon after its last keyframe). Loopback, release build, SVT-AV1 + dav1d at 8 Mbit/s:
capture to decoded picture 14.7 ms at 720p60, 22 ms at 1080p60 (encode 8.4 / 10.3 ms, decode
3.2 / 3.5 ms), no losses. A real second machine and the portal dialog are still to be tried by
hand. UBSan found undefined left shifts in librats' curve25519 (negative values, int overflow);
fixed there, librats' 1035 tests pass under it.

**0.6 Baseline.** ✅ (one host; two hosts by hand) Glass-to-glass latency with the pattern
source, CPU, bitrate, behaviour under `tc netem` loss, delay, jitter, reordering and caps, written
to `docs/bench.md`. Also the first seconds of a stream: the frame expiring after a large keyframe.
*Done:* we know which librats items to do first.

Notes from 0.6: `bench/netem.py` runs the tools in two network namespaces of an unprivileged user
namespace (no root), the veth between them shaped per direction; `PlaybackMeter` (client) measures
what a viewer sees — the wait for the first picture, stalls, latency percentiles — and the tools
print it, with CPU, as a `summary` line; the pattern is stamped with the time of day, so two hosts
with synchronised clocks measure latency too. On one host, 1080p60 AV1 at 8 Mbit/s: 18 ms capture
to decoded picture (p50), 21 ms to the window; SVT-AV1 takes a core, dav1d a quarter, librats under
1%. Clean and lossy paths (1–5%, bursts) play at one-way delay + 18 ms, p95 +40–60 ms from
repairs, a few short stalls. Three problems, all in the transport's first seconds or its loss
detection: joining takes 0.5 s at 50 ms RTT and 2 s at 200 ms (the initial window paces a
keyframe out slower than its lifetime; the frame behind it is shed by Startup's floor rate — the
0.5 integration test's expired frame); 2% reordering reads as 20% loss and leaves 26 fps; jitter
ends BBR's Startup early. Hence the order of the librats track below.

### Stage 1 — A stream that holds ✅

One sender, one video stream, a few viewers. The stream adapts to the path, starts quickly and
gets over losses without the viewer noticing — on every path `bench/netem.py` emulates. Audio,
many viewers and other platforms are later stages.

*Done when* `bench/netem.py --repeat 3` shows:
- at least 55 fps in every scenario but `cap-drop`, which is back to full rate within 2 s of
  each change of the path;
- the first picture within about four round trips plus 150 ms (now 0.7 s at 100 ms RTT,
  1.45 s at 200 ms), and no stall right after it (now 0.1–0.2 s on most paths);
- no scenario playing worse with rate control than at a fixed bitrate (✅ since L2 (c): `jitter`,
  `reorder` and `reorder-2` play at 59–60 fps like the clean paths).

Measured whole after 1.1–1.3 (`docs/bench.md`, "Stage 1, measured whole"), and closed with two
gaps put off rather than chased now:
- 58–60 fps everywhere ✅; `cap-drop` back at full rate within a second when the path widens ✅,
  but about three seconds after it narrows, and `reorder` loses a few frames at bitrate changes
  that a fixed bitrate does not (58 against 60 fps). Both are keyframes: each change of a
  software encoder's bitrate is one. That is 1.1's leftover "fewer keyframes", for when a
  measurement or a user asks;
- the first picture within four round trips + 150 ms with no stall after it up to 50 ms RTT ✅
  (328 ms at 50); at 100 and 200 ms 616 and 1178 ms, then 0.15 and 0.4 s of stall — librats
  L2 (a, b), put off: joining faster is not urgent.

Order it was done in: 1.1, 1.3, 1.2 with L3.

**1.1 Rate control.** ✅ The encoder's bitrate from the viewers' `PathStats`: fast down on expiring
frames or a growing queue, careful up, starting low so that the first keyframe is small. Left:
- ✅ the start's false cut: frames expiring while the transport is in Startup are no overuse;
- ✅ a narrowing path in one cut, by what it delivered rather than by BBR's lagging estimate;
- fewer keyframes: every bitrate change of a software encoder is a keyframe (7 in a 15 s run
  against 3 at a fixed bitrate, 15 on `cap-6`) — once ramped, change less often and in larger
  steps; encoders that change in flight (hardware, 4.2) need no keyframe at all;
- ✅ a resolution ladder for paths too narrow for the picture at any bitrate (below); a frame
  rate one is left: 30 fps is the user's to set for now.

librats: **needs** L2 (c) ✅ (on `jitter` the estimate rate control follows was what Startup
left, 1–2 Mbit/s on a 1 Gbit/s path).

Notes from 1.1: `RateController` (libratcast) turns each viewer's path samples — librats'
`on_peer_path`, every 100 ms — into one bitrate per stream, the slowest viewer's: start at
2 Mbit/s, ×1.5 a second up, cut to 85% of what a full path carries (busy two samples running,
its estimate settled) on expired frames, a full queue or a quarter-lifetime wait, careful +8%
steps back towards where it filled up. The round trip is no signal (jitter alone lifts it). The
publisher hands the bitrate to the encoder; encoders FFmpeg cannot change in flight open a new
one alongside and switch with a keyframe (SVT-AV1 at 1080p: a 25–31 ms picture instead of a
55 ms stop). netem: `cap-6` from 30 to 59 fps, joining a third faster; it follows BBR's estimate
wherever that goes, so `jitter` and `reorder-2` played at 1.5–3.5 Mbit/s with more stalls than at
a fixed 8 — until L2 (c), below. Two streams to one viewer (camera and screen) each take the
whole path for now: they share it in stage 6.

Notes on the ladder (2026-11-23): a share goes out at 2160, 1440, 1080 or 720 lines
(`SizeAdapter`, `client/size_adapter.h`), the bitrate rate control aims at against what each size
needs (`bitrate_for_size()`: 8 Mbit/s for 1080p60, others by pixels a second to the power 0.75 —
22.6 for 4K60, which is also the screen's most now): down after 3 s below 35% of it, straight to
the largest size kept; up after 10 s at 60% of the next, twice as long after a step up that came
straight back; a level down when the encoder skips a fifth of the pictures (coming at a quarter
of the frame rate or more: a film at 24 as well; not the first picture after none came for a
second, nor what came while the encoder was at it — a laptop's GPU woken took 650 ms for a
picture it codes in 8, 2026-12-09), and back up to that many lines only while what
a picture took it there — made to fit and encoded, the encoder thread's time — is 70% of the
time between pictures as they come now (a film at 24 or 30 after a page scrolled at 60 was too
much; nothing judged on a still screen), or that is five minutes old: tried again while the
pictures move, the next time after twice as long (up to 40) if it falls behind again.
Each change
is a keyframe, so 5 s pass after one before the next. The capture draws the smaller picture
where that is cheaper (`VideoSource::limit_size()`: the D3D11 video processor as it makes NV12,
ScreenCaptureKit's size, Android's virtual display); the rest is scaled by libswscale in the
publisher (`FrameScaler`; Linux's PipeWire pictures). The app's settings: Automatic (the
default), the screen's own, or at most 1440p, 1080p or 720p; 60 or 30 fps. Through
`ratcast-netsim` at 3 Mbit/s a 4K30 share went to 720p within 8 s.

After L2 (c) (librats as of 2026-10-20; `bench/netem.py --repeat 3`, rate-controlled, before →
after): `jitter` 53 → 60 fps, 1.7 → 5.7 Mbit/s over the run, 9 → 2 cuts, p95 156 → 88 ms,
stalls 2.6 → 0.2 s; `reorder` 54 → 59 fps, 1.4 → 5.3 Mbit/s, stalls 2.6 → 0.5 s; `reorder-2`
58 → 60 fps, 3.4 → 5.6 Mbit/s, no stalls. The jittery paths now ramp and hold like the clean
ones (5.6–5.7 Mbit/s over a 15 s run, ramp included); the clean and lossy rows are unchanged.

Then (`docs/bench.md`, "The start and a narrowing path"): the start's cut came from frames
expiring while BBR was in Startup, pacing at 2.74× an estimate that is only how far it got; a
sample pacing at more than twice its estimate now counts for nothing but a full queue, and every
path but the narrow ones ramps to 8 Mbit/s in four seconds with no cut (5.9–6.3 Mbit/s over a
run). A cut goes to 85% of the lesser of BBR's estimate and what the path delivered between two
busy samples: after `cap-drop`'s fall to 4 Mbit/s the estimate took 3.5 s to come down, the
delivery said 4 at once — 55 fps and 1.5 s of stalls, from 50 fps and 2.9 s. The cut's new
encoder had been hiding the start's expired frame with its keyframe; now an expiry on a
subscriber's path is a keyframe needed at once (and a keyframe asked for while a new encoder
opens comes with it), which leaves a 0.1–0.2 s stall after the first picture — 1.2's.

**1.2 Joining.** A joining viewer's keyframe is allowed to arrive late, and the viewer is caught
up rather than asked again; keyframe requests from several viewers in one window are answered
with one keyframe. *Done:* the first-picture target above at every distance. Done in ratcast with
L3 ✅; left, put off: L2 (a, b), without which the target is out of reach from ~150 ms RTT up
(below).
librats: **needs** L3 ✅ (the sender learns the keyframe is on its way or expired) and, for the
long paths, L2 (a, b) (initial window, shedding by Startup's rate).

Notes from 1.2: where the time went (one run each, timestamps on both ends): the viewer
subscribes two round trips after it dials (handshake, then the announce), the sender hears of it
half a round trip later — and its first keyframe, ~25 KB, cannot leave in the 200 ms − one-way it
had behind a fresh connection's 4-packet window: it expired, the next met a window only a little
wider, and at 200 ms RTT six went before one arrived (1.45–1.7 s to the first picture); the frames
behind the one that did expired too, which is the stall after it. Now a subscriber's first
keyframe goes with four round trips more than the stream's lifetime, and every frame after it
with what the one before got less half the time since — each due after the one before, as EDF
sends them; ms rounding made a shared deadline reorder them — so the viewer gets the keyframe
late and plays the frames behind it catching up (`MediaSession`, "Joining"). Each frame is
tagged (L3): the sender hears at once that the joining keyframe arrived (joined) or was given up
(sent again), ignores the receiver's requests while it is on its way, and asks for a keyframe the
moment a frame to a subscriber is given up on — no longer from the path's expiry count, which
says how many, not which, and comes up to a sample later. A frame given up on behind the
joining keyframe brings the next one at once: it goes right behind it, as late. The receiver
waits for its first keyframe however late (`FrameTracker`; before, frames behind a gap it left
were dropped after the lifetime, and a keyframe repaired late on a long lossy path came to
nothing). One `netem` run each (6 s, `docs/bench.md`), before → after: first picture `rtt-50`
328 → 328 ms, no stall after it (was 0.1 s); `rtt-100` 681 → 601–621 ms, stall after it 113 →
136 ms; `rtt-200` 1448 → 1164–1188 ms, stall 191 → ~400 ms; `loss-2` 330 → 323–384 ms. What is left on the long
paths is librats' (L2 (a, b)): the 4-packet window holds the keyframe ~3 round trips, and while
it does, BBR's Startup paces at its floor (~0.5 Mbit/s at 200 ms), by which the frames behind it
are shed as unable to leave in time — up to 8 of them at 200 ms, and the keyframe after.

**1.3 Smooth playback on lossy paths.** ✅ The stalls on lossy paths (3–8 in 15 s, `burst` the
most) are frames that arrived, late: a packet FEC did not rebuild is sent again, a round trip
and its detection later (~+70 ms at 50 ms RTT), and the frames behind it, there already, wait
for it in decode order. Frames actually lost are 1–3 a run, mostly at the start, and since 1.1
an expiry on a subscriber's path is a keyframe at once. So the player shows pictures on a
schedule — capture time on this clock plus a delay that covers how late frames have been
arriving lately, growing at once to a late frame, shrinking slowly back — up to a limit
(the stream's lifetime: no frame comes later), which 2.3's profiles set. *Done:* no more than
one stall in 15 s on `loss-*` and `burst` past the start, for ~60–70 ms more latency there, and
~20 ms on clean paths for even motion (below). If repairs still come too late for it, more FEC
for live messages (fewer repairs that wait a round trip) is librats' to offer. Left:
- SVT-AV1's low-delay structure makes every fourth frame ~3× the size of the others and ~12 ms
  slower to encode, so frames reach even a local viewer in clumps every 66 ms — motion that
  judders, shown as it comes; the buffer evens it out for ~20 ms on every path. An encoder
  setting without the structure (`hierarchical-levels=0` changes nothing) or a hardware encoder
  (4.2) would let it shrink to nothing on clean paths.
Reference invalidation, LTR and intra-refresh move to 4.2: neither SVT-AV1 nor libaom offers
them through FFmpeg, and lost frames are few; intra-refresh on hardware encoders is worth more
against the keyframes of 1.1 (`cap-6`).

Notes from 1.3: `PlayoutSchedule` (client) times each picture at its capture time on this clock
— arrival less capture time, least over 10–20 s, is the clocks' offset plus the path — plus a
delay; `VideoPlayer` decodes at once and hands pictures on when due (`--buffer MS` in
`ratcast-recv`, 0 for the old way). Late frames come in runs, up to one on time; the delay covers
the second latest run of ten seconds, not the latest (one run is a stall whatever the delay, and
the worst moment of ten seconds is not worth every picture's latency), grows at once and shrinks
at 5% speed. Runs within 200 ms of a keyframe do not count: it took long to send, and at a new
bitrate the encoder opening alongside slows the one at work for a few frames before it, the new
one is slow for a few after — counted, a ramp held the delay at 50 ms on a clean path. One
`netem` run each: `burst` 8 → 1 stalls at 47 → 125 ms (p50), `loss-2` 3 → 2 (both at the start)
at 49 → 111 ms, `rtt-50` 48 → 66 ms, `local` 16 → 34 ms.

### Stage 2 — Sound ✅

Audio next to the video, in sync, and the latency profile as the one knob over both.
*Done when* the pattern source's audio and video play in sync (within 40 ms) across the netem
scenarios, audio stays uninterrupted under 2% loss and next to a keyframe's burst, and the tools
take `--latency call|game|cinema`. The profiles were put off (2.3): the stage closed on the rest.

- **2.1 Audio:** ✅ PipeWire capture and playback, Opus (voice with DTX + FEC, music stereo),
  adaptive jitter buffer. librats: **needs** L4 (audio must not wait behind a keyframe);
  L6 only if Opus in-band FEC + RED turn out not to be enough. In steps:
  - (a) ✅ Opus in the engine: `AudioFrame`, `AudioEncoder` / `AudioDecoder` over libopus — any
    block size in, frames out; DTX that sends nothing in silence; in-band FEC; a gap filled by
    the next frame's FEC or by concealment. ~0.1 ms a frame to encode (`docs/bench.md`). FEC
    brings a single lost frame back nearly whole; of two in a row the first is concealed and
    the second, from FEC after concealment, comes out at a quarter of its level — bursts are
    what RED or L6 would be for, if a measurement asks;
  - (b) ✅ sound in and out: `AudioSource` and `AudioOutput` (pulled by the device, told when
    the sound will be heard), PipeWire capture — a microphone, the whole of what the computer
    plays, or one node — and playback, the tone source. The PipeWire plumbing video capture had
    is shared now (`pipewire::StreamThread`);
  - (c) ✅ audio over the session: `MediaSession` sends an audio stream's frames with neither
    keyframe requests nor joining nor outcomes, and hands them on as they arrive
    (`FrameTracker` without `in_order`); `JitterBuffer` (libratcast `stream/`, codec-agnostic,
    tested in virtual time) plays them by capture time behind a delay that covers 97% of their
    lateness plus a frame — so the frame after a lost one is there for its FEC — and grows where
    sound is made up anyway, shrinks in silence; L4 sends sound ahead of a keyframe;
  - (d) ✅ client and tools: `AudioPublisher` (source → encoder thread → session) and
    `AudioPlayer` (session → jitter buffer → decoded on the output's own pull), `VirtualOutput`
    (sound played in real time to nobody: headless viewers, tests), `--audio` in `ratcast-send`
    (tone, mic, system) and `ratcast-recv` (speaker, virtual, off), `bench/netem.py --audio`.
    On single runs (`docs/bench.md`): 56 ms from capture to speaker on a clean path; 2% loss
    without a break (FEC brings back 10 of 11 frames); keyframes every 2 s next to the sound
    cost nothing where the path has room. L4 halves the harm where the stream fills the queue:
    `cap-6` 180 → 100 ms at the median, lost frames 16 → 8. A path narrower than the stream
    still breaks the sound for a moment, in the bottleneck's queue, which no rank overtakes:
    that is rate control's margin.
- **2.2 A/V sync:** ✅ a common playout clock per sender (`PlayoutClock`, client), shared by its
  audio and video players. The pictures are held until the sound captured with them is heard.
  Where the pictures need longer (decoding, frames sent again on lossy paths), the sound waits
  for them: a floor under the jitter buffer's target, reached by making up a frame every 100 ms
  after a second short of it (`JitterBuffer::set_min_delay()`). `ratcast-recv --no-sync` only
  measures. On single runs (`docs/bench.md`): apart ≤ 2 ms at the median and ≤ 16 ms at p95 on
  `local`, `jitter`, `loss-2` and `burst`, against 24 ms (clean) and 44 ms at p95 (2% loss) not
  in step. The 1% beyond are pictures late on their own, as late without it. The cost: on a
  clean path the pictures wait for the sound's 56 ms, which 2.3's `call` and `game` profiles
  start from.
- **2.3 Latency profiles** — put off. Every knob a profile would set already follows the path
  (the jitter buffer, the playout schedule, rate control, lip sync), and the one left, the
  frames' lifetime, is `--latency MS`; a profile is the user's choice, which waits for the app.
  `call` / `game` go to stage 6, `cinema` to stage 5, where it is real work (seconds of buffer,
  held encoded rather than decoded). Left with them, as the stage's closing run shows
  (`docs/bench.md`, "Stage 2, measured whole"): lip sync makes the pictures wait for the sound,
  so the sound's latency is theirs — 30 → 57 ms on `local`, 80 → 209 ms on `cap-drop`. Two
  things to take out of it: the frame for FEC kept on clean paths (keep it only where the path
  loses packets), and a jitter-buffer delay that stays wherever a spike pushed it while there is
  no silence to cut (a tighter drop threshold, or time-stretching). Meanwhile `--no-sync` plays
  the pictures at stage 1's latencies.

Closed with all 16 scenarios measured three times (`docs/bench.md`): the pictures within 1 ms of
the sound at the median and 34 ms at p95 at worst (`cap-6`); the sound without a break under
every loss and next to keyframes, one break each where the path cannot carry the lifetime or the
stream (`rtt-200`, `cap-drop`).

### Stage 3 — Standalone library ✅

libratcast usable and measured on its own, against what it is meant to replace.
*Done when* `docs/bench.md` has the comparison with librist and SRT on the same scenarios.

librist and SRT carry an MPEG-TS byte stream, so that comes first: the comparison is the same TS
across the same paths. In steps:

- **3.1 MPEG-TS through ratcast:**
  - (a) ✅ libratcast: data streams (`MediaKind::Data`, `Codec::MpegTs`), carried as sound is —
    every message stands alone, no keyframes, handed on as it arrives — and a `DeliveryBuffer`
    (`stream/`, tested in virtual time) that hands them on in order at a fixed delay past the
    fastest, skipping what did not come in time: what SRT calls TSBPD with too-late drop, and
    librist its buffer;
  - (b) ✅ the tools: `ratcast-send --input` and `ratcast-recv --output` for TS over UDP
    (multicast joined), files (a recording played in real time by its PCR) and pipes;
    `ratcast-recv rats://host:port` or `rats://<peer id>`. The engine reads and writes the
    feeds (`open_ts_input()` / `open_ts_output()`, POSIX for now); the client's
    `DataPublisher` finds the 188-byte packets and sends six to a frame — a librats datagram
    — and `DataPlayer` writes them out through a `DeliveryBuffer`, what it holds at the
    feed's end included. A feed piped through on one host comes out byte for byte.
- **3.2 Benchmark** ✅ against librist and SRT (libwebrtc if practical). librats: L9 optional.
  - (a) ✅ the harness: `ratcast-tsprobe` — a stamped constant-bitrate TS probe (`send`) and its
    meter (`meter`: latency, loss after repair, continuity-counter jumps, the longest gap; the
    client's `TsProbeWriter` / `TsProbeMeter`); `bench/peers.sh`, SRT 1.5.7's
    `srt-live-transmit` and librist 0.2.20's `ristsender` / `ristreceiver` built from pinned
    commits without root; `bench/netem.py --feed`, each of the three over the same scenarios,
    with what crossed the link each way and each end's CPU. A first look (one run, 8 s): on
    `loss-2` ratcast loses 0.9% where SRT and librist lose nothing — all of it in the first
    second after joining, frames that expired in the sender's queue (`live_expired`), none
    after; it sends more back (0.35 Mbit/s against 0.05) and takes 2–3× their CPU. The
    joining loss is the round trip, not the loss (`rtt-50` 1.4%, `rtt-100` 6.8%, `rtt-20`
    none): librats' `LiveSender::shed` judges what cannot leave in time by BBR Startup's
    pacing rate, a fraction of what it is a few round trips on, and drops frames of a
    full-rate feed that would have made it (`docs/bench.md`, "Why ratcast loses on joining");
  - (b) what the first look asks for (`docs/bench.md`, "Why ratcast loses on joining" and "Where
    the rest goes"), each checked with a small run, then the comparison. In order:
    1. ✅ librats L2 (b): until the controller has a verdict on the path it sends no slower than
       live data is offered — the feed's own rate, measured by the connection — so shedding by
       the pacing rate no longer judges a full-rate feed by Startup's first few packets a round
       trip. Joining now loses nothing: `rtt-50` 1.4% → 0, `rtt-100` 6.8% → 0, `loss-2` 0.9% → 0
       (`docs/bench.md`, "Joining, fixed");
    2. ✅ `DataPublisher` sends full frames, six packets each; what is left of a read waits for
       the next, or until the input has been quiet for `hold` (5 ms; `TsInput::start` takes the
       quiet it reports, so no timer of the publisher's own), the input's end or stop(). A
       frame's capture time is its first packet's read, so what waited plays out on time.
       1520 → 886 packets a second at 8 Mbit/s, the link's overhead +7–10% → +3–7%, the
       feedback 0.37 → 0.21 Mbit/s. A feed slower than ~2 Mbit/s, read more than 5 ms apart,
       still goes as a full frame and a short one;
    3. ✅ `DataPlayer` is woken only by a frame due sooner than the one it waits for, and writes
       the frames due together at once: the viewer's `futex` 4000 → 1300 a second, `sendto`
       1500 → 865, its system calls ~9500 → ~5650 (srt-live-transmit ~3900). CPU, one host:
       7.5 / 8.1% → 6.2 / 6.2% against SRT's 2.8 / 3.1% — the rest per reactor turn in
       librats (L15) and a timer wake-up per frame at the viewer's writer (`docs/bench.md`,
       "Full frames, the writer woken less");
    4. librats L13, tried and put off: the ACKs are what librats' BBR reads the queue off, and
       fewer of them cost live video more than the 0.22 Mbit/s back they save (`docs/bench.md`,
       "Fewer ACKs, tried"); doing it right takes receive timestamps;
    5. ✅ the full table: `bench/netem.py --feed --repeat 3`, every scenario (`docs/bench.md`,
       "Against SRT and librist, measured whole"). Nothing lost where the path has room, by any
       of the three; the same latency, ratcast's p99 the closest to its median (4–8 ms against
       8–16); over capacity librist loses least, then ratcast, then SRT, which alone holds its
       latency. Where ratcast is behind: joining (~2 round trips more than librist), CPU (twice
       theirs: L15), feedback (0.2 Mbit/s against 0.02–0.05: L13), and `reorder` — every packet
       on its own delay — 0.35% lost to BBR's ProbeRTT, whose window is half a BDP at an outlier
       minimum round trip (L16).

    Left as they are: joining ~100 ms slower than librist (the handshake, then the stream's
    announcement and subscription, before the first frame: L2 (a) and 1.2's leftovers), and
    librats' portable cipher (L14).
- **3.3 C API** ✅ (`ratcast/ratcast.h`, in libratcast): media streams over a librats node made
  in C. librats' C ABI makes the node and connects it — discovery, NAT traversal, relays —
  and `ratcast_attach()` adds ratcast to it before `rats_start()`, through librats'
  `rats_attach_subsystem()` (`bindings/rats_extend.h`, C++ only: the door for libraries that
  layer a C API of their own on librats'). A sender offers streams — a description, bitrate
  limits if rate-controlled — and sends their encoded frames (copied once); a receiver
  subscribes to what peers announce and gets frames at a handler, with the announcements,
  withdrawals, keyframe and bitrate requests as handlers too, and the stats. A stream
  subscribed with a delay comes out in order and evenly on a thread of its own, as SRT and
  librist hand on a feed: a `DeliveryThread` (`stream/`: a DeliveryBuffer played out, which
  the client's `DataPlayer` now runs on too), its withdrawal told once what it held has gone
  out; a handler may unsubscribe its own stream. Zero-initialisable structs, every enum
  int-based, nothing unwinds across it. Tested on two real nodes from C++ (`test_capi.cpp`) and
  from C (`test_capi_c.c`, built as C11). Not in it: a feed's packet framing (`DataPublisher`'s
  six packets to a frame — a C sender sends whole packets, `RATCAST_DATA_FRAME_SIZE` bytes at
  most a frame) and the engine's capture and codecs, which bindings of the app will want
  (Android, stage 13).

netsim, the userspace impairment proxy (delay, jitter, loss, bursts, bandwidth caps; no root, any
OS; scripted scenarios in CI), moved to stage 4: it is for the other platforms, and
`bench/netem.py` covers Linux.

Closed with the full table, every scenario measured three times against SRT and librist (3.2 (b)
5; `docs/bench.md`, "Against SRT and librist, measured whole"): nothing lost where the path has
room, the same latency with ratcast's p99 the closest to its median, and over capacity between
librist and SRT. 3.3 moved nothing on the wire; what it touched of the feed's path, `DataPlayer`
now on a `DeliveryThread`, was checked with a small run (`local`, `loss-2` three times: as in
the table). Left where ratcast is behind, each with its librats item: joining ~2 round trips
slower than librist (L2 (a), 1.2's leftovers), CPU twice theirs (L15), feedback 0.2 Mbit/s
against 0.02–0.05 (L13), and `reorder`'s 0.35% lost to ProbeRTT (L16).

### Stage 4 — Platforms

The engine on every desktop OS, with the GPU paths high resolutions need, before the app is built
on it. *Done when* `ratcast-send` / `ratcast-recv` run on Linux, Windows and macOS with hardware
encoding, and a 1440p60 game is captured and encoded without a CPU copy.

- **4.1 Linux GPU path** ✅: DMA-BUF capture → VAAPI encoding with colour conversion on the GPU,
  hardware decoding (on an Intel or AMD machine; the dev VM has no VA-API). Taken up on an AMD
  laptop (Ryzen 7 5700U, VCN 2.2; Mesa's VA driver from RPM Fusion, Fedora's has no H.264 or
  HEVC), in steps:
  - **(a) VAAPI's encoders** ✅: h264_vaapi, hevc_vaapi and av1_vaapi in the table, after AMF.
    They take nothing but VA surfaces: an encoder opens a device of its own through FFmpeg
    (`make_own_hw_frames()`, `hw_frames.cpp`: whatever kind of frames a codec takes, the GPU
    the system names first) and every picture is uploaded into it (`upload_hw_frame()`, which
    D3D11's path shares). Rate control is set once, as they open: a new bitrate opens another
    alongside. Every codec test passes for H.264 and HEVC here (this GPU encodes no AV1); the
    encoder itself costs under a millisecond of CPU a picture, the upload 2.2 ms at 1080p and
    5 ms at 4K (`docs/bench.md`).
  - **(b) DMA-BUF capture** ✅: a screen asked for GPU pictures (`ScreenCaptureOptions::gpu`,
    NV12 in BT.709) offers the compositor DMA-BUFs in the layouts the GPU reads — DRM
    modifiers, EGL's word for them on the same render node — before shared memory; the
    compositor fixes on one; each buffer is imported once as a VA surface over its memory
    (`dma_buf.h`, `vaapi_importer.cpp`) and each picture drawn into NV12 by the video
    processor (`vaapi::Converter`, a pool of six), cropped as its metadata says and made
    smaller there as `limit_size()` asks. Pictures in VA-API's memory are `GpuApi::Vaapi`
    (`linux/vaapi.h`: one device a process, `Device::shared()`), which VAAPI's encoders take
    as the surfaces they are (`hw_frames_vaapi.cpp`: FFmpeg's frames on the device's own
    display, no copy), the `GpuScaler` makes smaller where they are, and anything else reads
    back. A layout that fails to import is offered no more and the stream agrees again.
    radeonsi (Mesa 26.2) turns RGB into BT.601 by a matrix of its own, so BT.601 stays on the
    CPU; its chroma filter reaches a pixel past the 2 x 2 it stands for; and its way out of
    refusing a compressed layout corrupts the heap — a plane outside its buffer is refused
    before it gets there. Tested against GBM's buffers in every layout the GPU reads, and a
    stand-in screen that shares DMA-BUFs as mutter does (fixing the layout, allocating the
    buffers, one layout unreadable). On GNOME: 5% of a core against 26% through memory, and
    twice the pictures (`docs/bench.md`).
  - **(c) Hardware decoding through VAAPI** ✅: where the GPU decodes a codec as senders code it
    (its VA driver's VLD entry for H.264 High, HEVC Main, AV1 Profile 0), FFmpeg's own decoder
    opens on the engine's VA-API device (`hw_decoding.h`, `hw_frames_vaapi.cpp`) and hands
    VCN each picture, which comes out read into memory in the decoder's thread or, asked for
    (`VideoDecoderConfig::gpu`), as the device's surface — one an encoder of the device takes
    as it is. `decodes_in_hardware()` says so, and viewers tell senders (no lines held back for
    their decoder); `VideoDecoderConfig::hardware` (`ratcast-recv --cpu-decoding`) keeps it to
    the CPU. A stream the GPU refuses falls to FFmpeg's software path in the same decoder.
    Every picture is the CPU decoder's to the bit; it finds its way back at a keyframe after a
    loss and follows a new size. The CPU a 1080p picture takes falls from 7 ms to 2.5, 4K HEVC
    from a core to a third, at 1–3 ms more a picture (`docs/bench.md`). This GPU decodes no
    AV1, so AV1's path is untried. The app's view draws the surfaces where they are: the
    engine hands a VA-API picture out as the DMA-BUFs of its planes (`ratcast/engine/dma_buf.h`,
    `vaExportSurfaceHandle`), which `VideoNode` imports through EGL as OpenGL textures (R8 and
    GR88; textures of its own, Qt's wrapped around them) for the shader that draws pictures
    from memory; the decoder hands a picture out decoded, so the render thread waits for
    nothing. The app asks for them where its windows can (`VideoView::drawsGpuPictures()`:
    OpenGL on EGL — Wayland, X11 with xcb_egl; GLX and Vulkan read them out). The app's
    process at 1080p60: 33% of a core against 52% through memory, at 4K 26 against 53, and a
    picture is no later than the CPU's decoder makes it.
  - **(d) The release** ✅: the AppImage with VA-API — FFmpeg's `vaapi` feature built by vcpkg
    against the runner's libva (`cmake/vcpkg-ports/libva`, the system's in vcpkg's place: 2.20,
    the oldest the AppImage meets), the engine with `RATCAST_WITH_VAAPI=ON`, `*_vaapi` among
    the codecs the package check wants. The AppImage carries no libva, libdrm or GBM: a
    machine's VA drivers fit its own libva alone (each exports the entry of the libva it was
    built for) and lie where only it looks. For a system with none, the runner's libva lies
    apart (`usr/lib/libva-fallback`), found through a hook of AppRun's
    (`app/installer/libva-fallback.sh`) only where ldconfig knows of no libva: it finds no
    driver, and the app is the CPU's. The package check starts the AppImage both ways.
    Under the sanitizers every test passes, VA-API's with the rest: ThreadSanitizer is told of
    Mesa's VA driver for AMD and libdrm's (`cmake/tsan.supp`: their job queues hand work over
    through barriers it does not see); AddressSanitizer found a test's own fault, a capture
    outliving what it handed its sound to (`heard_sound.h` now shares it). Not tried: KWin's
    DMA-BUFs (GNOME's only), AV1 on VA-API (this GPU has none).
- **4.2 Hardware encoders on real machines:** NVENC, QSV, AMF, VideoToolbox — in-band parameter
  sets, bitrate changed in flight (no keyframe per change, 1.1), intra-refresh in place of
  keyframes and LTR / reference invalidation where the encoder has them (from 1.3).
- **4.3 Windows:** in two steps.
  - **(a) The engine on Windows** ✅: every backend Linux has, on the system's own APIs
    (`engine/src/windows/`), so that the tools and the app run there as on Linux, on the software
    codecs and NVENC. Sound through WASAPI: shared-mode streams of float samples in the format
    asked for, activated by the default device's interface path so that they follow the default
    as the user changes it, each on a thread of its own woken by the device, in the multimedia
    scheduler's Pro Audio class; capture times from the device's performance-counter stamps,
    play times from the audio clock's position and never before what is queued has gone through
    the audio engine (which says nothing of its own latency once it converts: a device period at
    least). The microphone; the system's sound, a loopback of the default output; the
    applications', a process loopback that leaves out this process's tree (Windows 10 2004 on);
    and a node is a process id, its tree's sound. A loopback hears nothing while nothing plays:
    silence in its place once the device has been quiet for three periods, so the blocks run on
    as Linux's do. Screens and windows through Windows.Graphics.Capture: the system's picker,
    which offers both whatever the options say — so the app offers the screens or the windows
    itself, as under X11 (`ScreenCaptureOptions::choose`: screens by their model, the windows
    Alt+Tab goes through by title and program, each with what it shows, live: a capture made
    small by the GPU, ten pictures a second, open while its tile is in sight —
    `ScreenChoice::preview`, `ChoicePreviews` —, one picture on Windows 10, whose border cannot be
    taken off), the picker left to `ratcast-send` —, a restore token naming a screen by its display device and a window by its
    program and class; BGRA frames copied out of the GPU into memory the CPU reads and converted by `convert_frame()`; the pointer drawn in, no yellow border
    (Windows 11), no more pictures drawn than taken (24H2). The frame pool grows with a window,
    never shrinks, and asks the window to draw itself again into the larger frames; a window of
    this process's own says nothing when it closes (the item's Closed comes for another's), so a
    captured window is looked at five times a second. Cameras through Media Foundation: an
    asynchronous source reader, the mode taken by Linux's rule, YUY2, NV12, I420 and RGB32 (bottom
    row first, turned the right way up) into 4:2:0, the device's stamp as the capture time; a node
    is a hash of the device's path. MPEG-TS feeds over Winsock, standard input and output and
    files, a file played by its PCR on a high-resolution waitable timer (Sleep steps in 15.6 ms).
    Voice processing: WebRTC AudioProcessing 1.3 through a vcpkg overlay port
    (`cmake/vcpkg-ports`), its tests passing unchanged. Windows' own Voice Capture DSP was tried
    first and dropped: 16-bit mono at 22 kHz at most out, a crash in filter mode with noise
    suppression or gain control asked for, no resources with voice detection. A Visual Studio
    build links each vcpkg library's build by configuration (`RatcastPkgConfig.cmake`):
    pkg-config found the debug ones for Release too, which mixes MSVC's two runtimes.
    Tested on a Windows 11 machine with an NVIDIA GPU: WASAPI against its own playback (a
    process's tone heard in blocks that follow on, a process exiting ending its capture, this
    process left out of the applications' sound and heard when another is), screen capture
    against a window the test draws (its colour, its size as it grows, ending as it closes, no
    faster than asked, found again by its token) and the primary screen, each camera format out
    of Media Foundation buffers and the camera there (a capture card at 1080p59.94), the TS
    tests now on Windows too. Tests that use what the machine has one of — sound devices, the
    desktop, cameras, a GPU's encoder sessions — run one at a time
    (`ratcast_add_test(... EXCLUSIVE ...)`): side by side, NVENC refused sessions. The app starts;
    `ratcast-send --source screen --audio apps` to `ratcast-recv` carries the screen at 1080p
    through av1_nvenc with the applications' sound in step to ~1 ms. `bench/netem.py --netsim`
    runs on Windows (Ctrl-Break stops the tools there), and netsim waits on a 1 ms timer there.
    Left out: Media Foundation's encoders. h264_mf, Windows' software H.264, holds a picture back
    even in low-latency mode, and a GPU's through Media Foundation answers asynchronously; Intel's
    and AMD's encoders come through QSV and AMF in an FFmpeg built with them. On a loaded
    machine, under ctest's full parallelism, netsim's and the audio pipeline's real-time tests
    miss their marks now and then, as before; one at a time they pass.
  - **(b) The GPU path** ✅: Windows.Graphics.Capture's D3D11 textures into a hardware encoder
    with no copy through the CPU. Direct3D 11 throughout — what the capture gives, what FFmpeg's
    NVENC, QSV and AMF take, and what Qt's QRhi draws with on Windows; Vulkan or OpenGL would only
    add a hand-over between APIs. A `VideoFrame` may now carry a picture in GPU memory
    (`GpuPicture`, of a `GpuDevice`), which code of the same API reads where it is and anything
    else downloads (`download_frame()`; `convert_frame()` does it itself). Capture asked for GPU
    pictures (`ScreenCaptureOptions::gpu`, which screen sharing sets) converts each into NV12 on
    the GPU's video processor (`ID3D11VideoProcessor`, in the colour space asked for, within 3
    levels of `convert_frame()`), into a pool of six textures: with all of them held, a picture
    is dropped, as capture APIs do. Told the device (`VideoEncoderConfig::device`, which
    `VideoPublisher` takes from the pictures), `open_video_encoder()` opens a candidate that
    takes D3D11 frames on a frames context of that device (`engine/src/ffmpeg/hw_frames.h`), and
    each picture is copied into one of its frames on the GPU; FFmpeg takes the device's own lock.
    Any other encoder downloads the pictures, so software ones work as before; a GPU encoder
    uploads pictures in memory. Where the GPU cannot convert (WARP), or stops, pictures come
    through memory as before. The pool's frames are bound as a decoder's: an array of NV12
    textures takes nothing else. Measured on the Windows machine's 1080p60 desktop
    (`docs/bench.md`): the sender's CPU from 29% of a core to 4%, at the same frame rate. Its
    screens are 1080p; 1440p and 4K pictures from the GPU are encoded in tests, not captured.
    Left out: a choice of adapter — the device is the default adapter's, and on a machine whose
    screens are on another GPU an encoder that will not open on it opens from memory.
  - **(c) Hardware decoding through D3D11VA** ✅: as VAAPI's (4.1 c), behind the same
    `hw_decoding.h`: where the GPU decodes a codec as senders code it (its profiles for H.264
    High, HEVC Main, AV1 Profile 0, into NV12), FFmpeg's own decoder opens on a D3D11 device of
    the engine's (`hw_frames_d3d11.cpp`), one for the process and kept once it is found to decode:
    making one takes some 100 ms, which held a network thread as a player started. FFmpeg names
    libdav1d first for AV1, so its own `av1` is looked for by the device it decodes on
    (`find_accelerated_decoder()`; VAAPI's AV1 was never reached before that). The app's window is
    drawn by a device of Qt's, and a decoder's array of surfaces is its device's alone: each
    picture is copied on the GPU into an NV12 texture of its own size that both devices open
    (`windows/shared_pictures.h`, `ratcast/engine/shared_texture.h`) and waited for in the
    decoder's thread, and `VideoNode` draws its planes through views of R8 and RG8. A GPU that
    shares no NV12, another way of drawing (Vulkan, WARP) and the tools read pictures into memory.
    A keyframe the GPU does not decode — a size it does not take, a driver that decodes nothing,
    a GPU reset — goes to another decoder in place of its own: the GPU's anew if it was lost, else
    the CPU's. FFmpeg's AV1 goes on at another size (a share's layer switched) with the decoder it
    made for the first, which NVIDIA's driver refuses and VirtualBox's turns into garbage: the
    GPU's decoder is made anew there. Every picture is the CPU decoder's to the bit (`GpuDecodingTest`, on NVIDIA; in a
    Windows 10 VM on VirtualBox's driver too, which decodes on the host's GPU and shares nothing;
    the app watching there as well).
    1080p60 costs a viewer 7–11% of a core against 26–33% on the CPU, 4K 8–9 against 35–56, each
    picture 3–12 ms sooner (`docs/bench.md`). Not tried: AMD's and Intel's GPUs, a GPU reset.
- **4.4 macOS:** as 4.3 (a) and (b) on Windows, every backend Linux has on the system's own
  APIs (`engine/src/macos/`, Objective-C++ where the API is Objective-C), macOS 14 at least
  (ScreenCaptureKit's picker came with it), Apple Silicon first. No Mac at hand: built and tested
  by CI's runner (`macos-media`), which has no sound device, camera or screen recording leave,
  so those tests skip there and a Mac must try them by hand. In steps:
  - **(a) The build:** ✅ in part — the deployment target, Objective-C++ in the build and in
    clang-format, the app a bundle (`ratcast.app`: its `Info.plist` with the usage descriptions
    the system asks the user's leave with — without one, a process that opens the microphone or a
    camera is killed — and its icon), the screen kept awake by a power assertion; CI's
    `macos-media` builds the engine with FFmpeg, Opus, WebRTC's AudioProcessing (vcpkg's overlay
    port) and the app, and runs every test.
  - **Video encoding:** VideoToolbox's H.264 and HEVC on its own API
    (`engine/src/macos/videotoolbox_encoder.h`), under FFmpeg's names in the encoder table:
    FFmpeg's wrapper takes a picture and returns what the session finished by then, so each frame
    came out a call late. Each picture is copied into the session's pool, encoded and waited for
    (`VTCompressionSessionCompleteFrames`); frames leave in Annex B, a keyframe's parameter sets
    ahead of it; the bitrate changes in flight; low-latency rate control for H.264 and HEVC where
    the encoder has it (HEVC's without it, told less after pictures came apart, kept spending
    nearly three times the bitrate for over a second).
  - **(b) Sound:** ✅ written, to be tried on a Mac — Core Audio (`engine/src/macos/core_audio.h`).
    A capture is an IOProc on a device: the microphone's — the one chosen by its UID, or the
    default, opened anew as the default changes — or, for what the computer plays, a private
    aggregate device of a process tap alone (macOS 14.2; as Chromium hears it): a global tap
    (the system's sound, or one output's by its UID), one that leaves a process out (the
    applications'), or one process's own (a node is a process id; one that has never played has
    no tap and fails, one that exits ends the capture). The device's float samples are mapped to
    the channels asked (one is all mixed; one of the device's heard on each) and converted to the
    rate asked by an AudioConverter; each block stamped by the device's host time less its
    latency, through the SampleClock. Playback is the default output's unit, which follows the
    default by itself, or AUHAL on a device chosen, which ends as it goes; the unit converts
    from the format asked, the play time its stamp plus the device's and the unit's latency.
    Changes are handled on a serial queue of the stream's own. Every program of ours outside a
    bundle carries an Info.plist in itself (`cmake/program.plist.in`, linked into `__TEXT`) with
    the usage descriptions. CI installs BlackHole, a loopback device, for the tests to play to and
    hear from; the leave to hear other applications the runner may not give, and those skip.
  - **(c) Screens and windows:** ✅ written, to be tried on a Mac — ScreenCaptureKit
    (`engine/src/macos/screen_capture.mm`). The user chooses in the system's picker
    (`SCContentSharingPicker`, macOS 14), which needs no leave to record the screen beyond the
    choice; its observer's answer is waited for off the UI thread, the picker shown on the main
    queue — an application's: a process with none (the command-line tools, tests) captures the
    main screen instead, never waiting on a main queue nothing serves. A restore token names a
    screen by its display's UUID (`display:`), a window by its application's bundle id
    (`window:`, the largest of its windows), and is found again among what ScreenCaptureKit
    lists, which does need that leave; a choice in the picker is told only from macOS 15.2, so
    before it there is no token. Pictures come as the stream's pixel buffers, NV12 in the colour
    space asked (its matrix and range) or BGRA, each locked and held by the frame that carries
    it — no copy, the stream's queue six deep; I420 is converted from NV12. A window's capture
    follows its size (the content rectangle by its scales, as OBS reads it); the source's
    minimum frame interval and the frame pacer keep to the rate; only complete pictures are
    handed on. The capture ends with success when the user stops it from the menu bar or the
    content goes, with a failure on any other error.
  - **(d) Cameras:** ✅ written, to be tried on a Mac — AVFoundation
    (`engine/src/macos/camera_capture.mm`): the built-in, external and Continuity cameras, a
    node a hash of the device's unique id (the id). The mode by the rule Linux and Windows
    keep, of those in a format read here (4:2:0, YUY2, UYVY, BGRA; compressed ones not taken),
    set with the device locked until the session runs, at the rate asked where the range
    allows. The session hands out NV12 in the camera's own colour space (its matrix
    attachment; BT.601 without one), each buffer held by its frame (`pixel_buffer.h`, shared
    with the screen's), stamped by the session's clock turned to the host's. The user's leave
    asked the first time, start() waiting for the answer. Unplugged, the capture ends with
    success; the session's error ends it with a failure.
  - **(e) The package:** ✅ written, to be tried on a Mac — `release.yml`'s `macos` job:
    FFmpeg (LGPL: dav1d, SVT-AV1, libaom, OpenH264; VideoToolbox's encoders are the engine's
    own), Opus and WebRTC's AudioProcessing from vcpkg (`arm64-osx-dynamic-release`, libraries
    by @rpath), the bundle filled by macdeployqt through Qt's deploy script (`-libpath=` vcpkg's
    and the prefixes' libraries), its symbols aside (dSYM), the licenses in its Resources, and
    signed ad hoc as a whole — Apple Silicon runs nothing unsigned; not notarized, so a first
    start is opened from the Finder's menu. Checked: Qt's TLS plugin there, nothing linked from
    outside the system and the bundle, FFmpeg LGPL with every codec, the app up after 10 s. A
    DMG for people, the bundle zipped by ditto for the updater (`-macos-arm64.zip`): the bundle
    is a folder as Windows' is, unpacked by ditto (which keeps the frameworks' links) into its
    `.update` and put in place at the next start, the program found by its path within the
    folder (`Contents/MacOS/ratcast`). Each update is signed anew, ad hoc: macOS asks its leave
    for the microphone, the camera and the screen again after one.
  - **(f) The GPU path:** ✅ written, to be tried on a Mac — ScreenCaptureKit's IOSurfaces into
    VideoToolbox with no copy through the CPU. ScreenCaptureKit already converts on the GPU,
    into NV12 in the colour space asked, so all that was left was the copy into the encoder's
    pool. Asked for GPU pictures (`ScreenCaptureOptions::gpu`, as on Windows), the capture hands
    its NV12 pixel buffers out unlocked as pictures in GPU memory (`GpuApi::CoreVideo`, one
    device: `macos::core_video_device()`; `gpu_frame_of()` in `pixel_buffer.h`), and
    VideoToolbox's encoder, opened for that device, takes each buffer into its session as it is
    (`VideoEncoderInfo::gpu_input`); one not in the session's format is copied in as before.
    The GPU's memory is the CPU's on Apple's machines, so anything else — FFmpeg's software
    encoders, `convert_frame()` — reads such a picture where it is: `download_frame()` asks the
    picture for a frame over its memory first (`GpuPicture::mapped()`: the buffer locked for
    reading), and copies only where there is none (D3D11). Tested against pixel buffers the test
    puts on IOSurfaces: read in place and copied out as they were, converted as the same picture
    in memory is, and every encoder's round trip from them (`engine/tests/macos/
    test_gpu_pictures.cpp`); the screen's GPU pictures where the runner lets it record.
    Left out, as on Windows: hardware decoding into textures for the app to draw.
- **4.5 netsim** ✅ (from stage 3): `ratcast-netsim`, a UDP proxy whose two directions are
  emulated links following netem's rules — loss at random or in Gilbert-Elliott bursts, a queue
  of `limit` packets, a delay with each packet's own jitter or, with a `rate`, in order at it,
  `reorder` — in netem's own words, so `bench/netem.py --netsim` runs every scenario through it
  on loopback: no namespaces, no tc, no root, any OS (librats' sockets and poller). The link is
  tested in virtual time against netem's shares and orders, the proxy on loopback, and ratcast
  repairing 5% loss across it between two real nodes (`tools/tests`, every OS in CI); CI's
  Linux release job runs three scenarios through it end to end. Against netem (`docs/bench.md`,
  "netsim, against netem") the same paths to a few milliseconds, but under a cap: netem on the
  sender's own veth takes librats' GSO runs for one packet each, which adds ~30 ms to ratcast's
  p99 on `cap-drop`; netsim, which sees packets as a router does, does not. Its timers are the
  host's: on this VM up to 10 ms late.
- **4.6 Linux under X11:** in two steps, the X11 fallback of the table above.
  - **(a) Screens** ✅: most X11 desktops — XFCE, MATE, Cinnamon (Linux Mint's), a window manager
    alone — have no portal that casts: xdg-desktop-portal answers there with version 0 and
    nothing offered, a backend of another desktop's named for ScreenCast that never starts (a
    user's log, XFCE: wlr's, skipped for want of `WAYLAND_DISPLAY`). Under X11 (a display, no
    Wayland compositor) a screen is read from the X server as Chrome and OBS read it there
    (`engine/src/linux/x11_capture.h`, XCB): RandR 1.5's monitors, each named by its output and
    a restore token by that name, or the whole screen as one; a thread of its own reads the
    monitor's part of the root window at the frame rate through MIT-SHM (a plain GetImage where
    the server is on another machine), draws the pointer in from XFixes' image, converts the
    picture, and looks for its monitor again each second and as a read fails — moved or resized,
    read where it is now; unplugged, the capture ends with success. No picker on the system's
    side: the application's (`ScreenCaptureOptions::choose`, `ScreenShareConfig::choose`), asked
    on the opening thread, which waits on it as on the portal's dialog; none, the primary
    monitor (`ratcast-send`). The app lays the screens out as they stand on the desktop
    (`CallController::screenChoices`, `chooseScreen()`), a single screen shared unasked. Tested
    against an Xvfb of the tests' own: its monitors made by SetMonitor, its root painted and read
    back, the pointer, a monitor moved and unplugged.
  - **(b) Windows** ✅: those the window manager lists (EWMH's `_NET_CLIENT_LIST_STACKING`, the
    top one first; with none, the root's mapped children with a name), less panels, menus,
    tooltips and the like and this process's own; each named by its title and its program
    (`WM_CLASS`), which a restore token names (`engine/src/linux/x11_windows.h`). A window is read
    from its own picture: its frame redirected (Composite, automatic) for as long as the
    capture's connection lasts, so that it is all there whatever lies over it — where the server
    has no Composite, what shows of it. GTK's shadow around a window that draws its own frame
    (`_GTK_FRAME_EXTENTS`) is left out. Its size and place asked with each picture: resized, it is
    read at its new size; minimised, nothing comes until it is back; closed, the capture ends.
    The app lists the windows by title, program and size (`screenChoices`' `window`, `program`);
    the portal is no longer asked under X11, nor anything told Unsupported. Tested as (a), the
    test standing in for a window manager: the list and what it leaves out, a window under
    another read whole, the shadow, resized, hidden and back, closed.
  - Left: XDamage, so that a still screen sends nothing as a compositor's does (it is read at
    the frame rate); a window's picture in the list.

Put off after 4.5: 4.1–4.4 need machines the dev VM is not — an Intel or AMD GPU with VA-API,
NVIDIA, Windows, a Mac — and are taken up a step at a time as one is at hand. The app (stage 6)
goes ahead meanwhile on Linux with the software codecs, which carry a one-to-one call and a
1080p screen; high resolutions and the other OSes come to it with these steps. 4.3 (a) came with
a Windows machine at hand: the app and the tools run there now. 4.4 came through CI's macOS
runner: the app is a bundle there, released as a DMG for Apple Silicon.

### Stage 5 — Watch together ✅

The main use case: one person streams, many watch. The app (6) and the room (10) made it a
mesh: whoever shares sends a copy to each viewer, over the path straight to them, and the one
encoder follows the narrowest of those paths. That holds for a few on a wide uplink. *Done
when* a share reaches every viewer of a room on an uplink that carries one copy or two, each
viewer at the quality its own path allows (one far narrower than the others too: 5.4), all of
them seeing the same picture at the same moment, and the sharer's voice heard as quickly as
anyone's.

- **5.1 A sender's budget across its paths** ✅: the copies to all viewers fit the uplink they
  share. Each viewer's rate controller sees its own path, not the uplink, so a sharer to
  several fills the network's queue below its cap and its own voice waits behind its pictures
  (10.5: 186 ms against 81–86 on `cap-6`, four in a room). Found first: what fills it — the
  copies' steady rate, or bursts (a keyframe to each viewer at once). Then rate control over
  the sum: a queue that grows on every path at once is the uplink's, and the encoder comes down
  for it. *Done when* on `--room 4 --share cap-6` the sharer's voice is heard as quickly as the
  others' and the share plays without stalls, at the most the uplink carries.
  Done so: what filled it was the copies' steady rate — each path, looking as wide as the
  uplink, let the one encoder climb to 3 Mbit/s for two viewers (6 of 6), and the third
  viewer's copy and keyframe overflowed it — and, once that was held, their bursts: a frame's
  three copies left together, each paced at its own path's 4–5 Mbit/s, past the uplink for
  10–15 ms a frame, the sharer's voice queued behind them. `SharedUplink`
  (`session/shared_uplink.h`) finds the uplink full when every path with copies says so within
  a second — expiries, or the round trip 25 ms over its least of ten seconds in two samples
  running, before the overflow (a path younger than a second need not; a sample 300 ms late is
  a stalled node, and none count for a second) — takes what they carried over the last second
  (`PathSignal::carried`) for what it carries, the most found kept a minute and found again
  only while the copies carry more than their 85% of it, and keeps every rate-controlled stream
  to its part, in proportion to its most: at once when found (`RateController::limit()`), as a
  ceiling to every raise after, and before a joining viewer's keyframe. Each path with copies
  is paced to its part of the uplink (librats L20: `MediaNetwork::set_send_ceiling`), so the
  frames wait in the sender's queue, its sound first, rather than in the uplink's. The jitter
  buffer gives up a frame when over its aim by more than a frame and a quarter, not a half: it
  stayed up to 30 ms over for good in sound that never pauses. Found on the way and fixed: rate
  control stuck for good a hair short of where a cut at a ceiling left it (85%, rounded down),
  half of all such cuts — `cap-drop` never climbed back after its narrow five seconds.
  `docs/bench.md`, "A sender's budget (5.1)": a minute of `cap-6`, four in a room, the copies
  held at 1.35 Mbit/s each from the 5th second, 1 stall and no break of a voice, the sharer
  heard at 97 ms and the others at 93 (seconds 20–60; before, 155 and 117). Left: the one
  overflow before the uplink is known, as the third viewer joins, which raises every voice's
  buffer for the ten seconds it remembers lateness.
- **5.2 Synchronised playout** ✅: every viewer sees a frame at the same moment, so a room reacts
  to a film together. Each viewer's clock against the sender's over librats' round trips (L10
  not needed), its latency told to the sender, and a common playout delay — the slowest
  viewer's and a margin — told back; `PlayoutClock` plays to it. *Done when* viewers on
  different paths (`local`, `rtt-100`, `loss-2` in one room) show the same frame within a few
  tens of milliseconds.
  Done so: a viewer probes the sharer's clock on the media lane (`ClockProbe` / `ClockEcho`,
  reliable, ahead of the frames), stamped on the clock the sharer's frames are captured on
  (`SessionConfig::capture_clock`: the tools' stamped pattern and tone are on the time of day),
  and takes the round trip that took least of the last ten seconds (`PeerClock`). It tells the
  sharer what it needs from capture to playing, on the sharer's clock, as that moves by 5 ms or
  more (`PlayoutNeed`): the more of its sound's and its pictures' own needs —
  `JitterBuffer::wanted()`, the pictures' schedule and decoding — never what they play at, so
  the needs do not chase each other. The sharer tells all who said the most of them and 10 ms
  (`CommonDelay`, `PlayoutDelay`), up at once and down once every need stayed lower for five
  seconds; one viewer alone has nobody to be in step with and no delay. The viewers'
  `PlayoutClock`s play to it (`Call` every 100 ms: `set_playout_need()`, `common_playout()`):
  the sound's floor raised to it, the pictures held to the sound, or to it where there is no
  sound. `docs/bench.md`, "Playing in step (5.2)": the three viewers' picture latency 18.9 /
  81.9 / 104.4 ms each in its own time, 122.9 for all three in step (within the histogram's
  3%), the common delay 156 ms. Left: a delay that rises lifts every viewer's pictures at once
  (a hold, which a stall of the VM's made a stall); and it is held within the stream's
  lifetime, past which a viewer much quicker than the slowest stays ahead.
- **5.3 Forwarding tree** ✅: viewers with spare uplink re-forward without
  transcoding, taking the copies off the sender's. librats: **needs** L5 (absolute deadlines: a
  frame's time left goes with it, so latency does not add up per hop). Who gets the stream through
  whom, from each member's uplink (5.1's budget) and paths; a relay that leaves hands its viewers
  on. *Done when* a room of four on a sender's uplink that carries one copy plays at every viewer.
  The sender stays the one every viewer subscribes to and asks for keyframes (a room is a mesh:
  each member is connected to each); only the frames go through the tree. In steps:
  1. L5 ✅ (below).
  2. Relaying ✅: a viewer the sender names a relay forwards the frames it receives of a share to
     the viewers handed to it, as they came, each with the time it has left; it keeps each of
     them as the sender keeps a subscriber (from a keyframe on, held back while its queue is
     full, a joining one's first keyframe given longer), asks the sender for the keyframes they
     need, and tells it what their paths say, so the encoder fits the narrowest path of the tree.
     Sound stays direct: small, and what pictures are held to (the tree's to choose, step 3).
     Done so: the sender keeps each subscriber as a copy sent from it or through a relay;
     `relay_through()` hands one to another subscriber (never into a loop), and the relay is told
     everyone it passes the stream on to (`Forward`, said again when its link lost a race). It
     passes each frame on as it comes, before its own tracker puts it in order (`RelayedFrame`:
     whose it is, then the frame message as its sender wrote it, 33 bytes more), with what is
     left of librats' deadline — over TCP, its lifetime again less half the round trip it came
     over — and keeps its viewers as the sender keeps subscribers, the same code (`Fanout`): from
     a keyframe, held back while a queue is full, a joining keyframe given longer, a frame given
     up on or too late a keyframe asked of the sender, once a `min_keyframe_interval`. Each path
     sample of a viewer it passes on to goes back as `RelayedPath` — the stream's part of that
     path, and of the relay's uplink once known — which the sender's rate control follows as it
     does a path of its own; the relay's uplink counts those copies, the sender's no longer. A
     relay that stops watching or goes away leaves its viewers to the sender, from a keyframe.
     Tested over the in-memory network (`RelayTest`: from a keyframe on, the time left, a frame
     lost past the relay, the viewer's path in rate control, the relay's uplink, leaving, a
     chain) and on three librats nodes. Left: a viewer the relay is not connected to gets
     nothing, and nobody says so (step 3: `CannotReach`); a relayed viewer still asks the sender
     for keyframes while its first is on its way from the relay.
  3. The tree ✅: the sender hands viewers to relays once its uplink is found full with the
     copies short of what one alone would get — to the viewer whose uplink is known to have room,
     and the nearest; a relay whose uplink fills hands some back. A relay that leaves hands its
     viewers on; one lost sends them back to the sender.
     Done so, in the session, as events come (`SessionConfig::relays`, on by default;
     `ratcast-room --no-relay`): when the sender's uplink is found full, a viewer joins or a
     relay leaves, while each copy of a picture stream gets less than ¾ of its most, the last
     viewer to come that passes nothing on goes through the subscriber the fewest hops from the
     sender, passing on to the fewest, then the nearest (the sender's round trip to it: all it
     knows of where it is) — until no copy is short or one is left. Sound is not relayed. Every
     node tells its peers when its uplink is found full and when that is forgotten (`Uplink`);
     a full relay is chosen no more and hands its last viewer back to the sender if its uplink
     has room for one more copy, else on to another relay. A relay not connected to a viewer
     handed to it says so (`CannotReach`) and is not tried for it again. The monitor shows the
     tree: "viewers 3 (2 relayed)", "passing on to 2 at …"; `ratcast-room`'s summary
     `relayed`, `passed_on_to`, `passed_on_mbps`. A 20-second room of four on `cap-6` (the
     sharer's uplink one copy wide, the others free): m0 → m1 → {m2, m3} from the 3rd second,
     m1 passing on 4.6 Mbit/s, every viewer at 59 fps.
  4. Measured ✅: a room of four, the sharer's uplink one copy wide (`--member-paths`).
     Done so: `docs/bench.md`, "Forwarding tree (5.3)". All copies from the sharer, 0.8–1
     Mbit/s each, 55 fps and 71 stalls a minute; through the tree 58–59 fps. Two things the
     measuring found, fixed: the one copy left from the sharer was held to its part of an uplink
     found while the copies were starting (3.34 Mbit/s of 6, a minute) — one path alone is its
     own, left to its rate control (`Copies::per_most()`, no pacing ceiling either); and a relay
     was chosen with no word of time, the far one (100 ms from the others) handed both, which
     on `loss-2` saw 2 fps. Now a relay is taken only if a frame through it arrives with a
     repair on its last hop within ¾ of its lifetime (`in_time()`), by the least round trips of
     the last ten seconds — before the hand-off the sharer's own (between two viewers, at least
     their difference), after it the relay's word (`RelayedPath` carries the rise of its round
     trip now) — and a relay found too far is passed over as one not connected (`CannotReach`).
     With the viewers on `rtt-100`, `local`, `loss-2`: m0 → {m1, m2 → m3}, every viewer at 58–59
     fps, 15 stalls where all from the sharer had 58.
     The one copy left from the sharer sawed with its rate control — up to the stream's most
     while the encoder sends 4–5.5 of it, cut where frames expire, every 7 s: settled in rate
     control (1.1), a path taken for grown only once it carried well past where it filled up,
     and the steps past a ceiling found again where it was twice as far apart each time, up to
     8 s — half the cuts and raises (`docs/bench.md`, "Probing past a ceiling").
     Left: an uplink found full while the copies start is found narrower than it is (4.06 and 4.6 of 6)
     and held for a minute; a relayed viewer still asks the sender for keyframes while its first
     is on its way from the relay; "nearest" is the sender's round trip, not the relay's to the
     viewer.
- **5.5 The `cinema` latency profile** (from 2.3; put off to stage 8, cinema mode): seconds of buffer for retransmission to
  repair anything, held as encoded frames (decoded 1080p is ~3 MB a picture), lip sync over it.
- **5.6 SFU and E2EE**: the `server` node for big rooms and hard NATs (librats: **better with**
  L8, L11); SFrame E2EE once a relay that is not a member carries the frames, room key from the
  owner over Noise (MLS later). Viewers relaying in 5.3 are members, entitled to the share.
  Optional throughout: a call that reaches no server works as before.
  1. Meeting and carrying ✅ (librats L21 (c)): `server/`, `Server` and `ratcast-server` — a
     node calls behind NATs meet at (`Rendezvous`) and are carried by where no punch gets
     through (`Relay` serving: the packets of the end-to-end connection forwarded, nothing
     read; 20 Mbit/s each way per connection, no hour's cap). Calls take servers from
     `CallConfig::servers` (the app's settings, defaulting to the build's
     `RATCAST_DEFAULT_SERVER`; the tools' `--server`), or from a member that names one; a
     server is no member (`Call::servers()`), a path through it says so (`Call::relayed()`,
     the monitor's "relayed"). `CallConfig::dht` false meets at servers alone. Built alone
     on a bare host (`RATCAST_SERVER_ONLY`), run as a system service
     (`server/ratcast-server.service`, README's "Running a server"); on a public host, a
     viewer found the sender by peer id at it alone, over the internet.
  2. The SFU ✅: the server's session is a forwarder (`SessionConfig::forwarder`, wire
     `Forwarder` said on connect) — the 5.3 tree's relay that is no viewer: a sender whose
     uplink is short hands it viewers before any member, making it a subscriber once two or
     more copies go from here (one alone gains nothing) and dropping it as it is left none;
     the forwarder subscribes as it is handed viewers, lets go as it is left none, keeps no
     frame and asks for no keyframe of its own. Viewers whose connection the server carries
     anyway (`MediaNetwork::relayed()`, librats' `TransportKind::Relay`) go through it
     whatever the uplink: one copy for all of them where each took one through the same
     server. Tested in virtual time (`ForwarderTest`) and on librats nodes (`Server`);
     measured behind NATs (`bench/nat.py --viewers 3`, `docs/bench.md`): three viewers
     behind symmetric NATs, the sender sends 2.2 Mbit/s where it sent 6.5; three behind cone
     NATs with the sender's uplink 5 Mbit/s wide, each gets 2.8 Mbit/s where it got 0.7–0.9.
     Left: sound for big rooms (top speakers, forwarded once); `Forward` names 64 viewers at
     most.
  3. Sealed end to end ✅: every frame's payload sealed (`session/sframe.h`: SFrame, RFC
     9605's header, key schedule and AAD, over librats' ChaCha20-Poly1305 under a suite of
     the private-use range: no AES in librats, and no library added for it), the frame's
     header left for those passing it on to read and authenticated with the payload. Not a
     room key from an owner: a room has no owner once its maker leaves, and anyone may share —
     each sender keys its own frames and gives the key (wire `FrameKey`) to each viewer as it
     subscribes, on the connection between them (Noise, end to end even where a server
     carries it), to those it may (`SessionConfig::entitled`; a Call never to a server; a
     forwarder never); a new key when one it gave a key to goes, told to the rest and sealed
     under a second later. A frame passed on by another comes sealed or not at all — a server
     cannot pass off frames of its own. Tested: the header byte for byte, nothing altered
     opens (`SFrame`), and in sessions (`SealingTest`, `ForwarderTest`: the viewers open, the
     forwarder has no key). Sealing a 16 KiB frame takes ~30 µs (`bench_session`): 8 Mbit/s
     is 0.2% of a core. Left: who is entitled is who a Call takes for a member — anyone with
     the link, as before; MLS for rooms that want a membership of their own.
- **5.4 Simulcast** ✅: one viewer no longer pulls everyone down — the share in layers, each
  viewer playing the one its screen, its decoder and its path take. Asked for by a measurement
  after all: a viewer with a 1080-line screen and a laptop's CPU (i7-8550U, UHD 620) was sent a
  share of 3456 x 2160 — what the sharer had — and decoded AV1 in software at 11–30 ms a picture
  and 150–390% CPU, for a screen that shows a quarter of it; the sharer's NVENC took 18–24 ms
  for each, its size flapping between 2400 and 2160 lines. Nobody knew what the other could
  show or decode.
  Done so: a viewer says what it shows of a share (`Presence`): the lines of its largest
  screen (`screen_lines`, the app's from `QScreen`s, told again as screens come and go) and, for
  each codec it decodes as it comes (`VideoDecoding`), whether in hardware and how fast, in
  million pixels a second (`mpixels`) — in software guessed from the threads it has
  (`guessed_mpixels()`: 30 a thread for AV1 and H.265, 45 for H.264; a laptop's eight decode
  1080 lines at 60) until the pictures played say better: the slowest tenth of the last frames
  but keyframes (`VideoPlayerStats::slow_decode_time`), told as it moves by a quarter, at most
  every ten seconds — up only from pictures that move (twice at most at a time), down only
  where it decodes near what it is found to manage (small pictures keep its threads idle). On
  the wire after all an earlier build reads, which reads none of it (`Presence` after the
  identity, now always written; `Announce` after the codec config): servers need not change.
  What a viewer can take (`reach_of()`, `simulcast.h`): AV1 first — the most picture for the
  bits, and decoded well in software at 1080 lines — another codec only where AV1 would not
  reach as many lines as its screen shows, or 1080; as many lines as its screen shows (the
  nearest step, 900 lines taking 1080) and its decoder keeps up with at the share's rate with a
  quarter to spare (`lines_for_decoder()`, `kDecodeRoom`); fewer where its path is held
  (below). The sender (`SimulcastPublisher`, which a screen share is now, `ScreenShareConfig::
  layers` = 3) plans up to that many layers for its viewers (`plan_layers()`): one for each
  codec and lines they take, no more than the share is asked for nor than the pictures have,
  merged where there are more by what loses the viewers the fewest steps (a step down each,
  half a step more for another codec), into a layer of no more lines in a codec they all
  decode; with one layer, one stream held to the least of them — where the encoders allow no
  more (every codec coded by the CPU here) or the others failed, the viewers still planned for
  and no path held, as it would hold all; one layer asked (the app's "One stream, as set",
  `set_screen_share_layers(1)`) is the share held as asked, whatever the viewers say,
  in a codec they all decode, or asked fitted (the app's "One stream, fitted to them",
  `set_screen_share_layers(1, true)`, `fit_one_layer`: one encoder, as on a weak computer or a
  narrow upload) planned for them as where the encoders allow no more — no more lines than the
  largest screen of them shows. Each layer a `VideoPublisher`
  on a stream of its own (the share's id, then `kLayerIdStep` apart), announced as a layer of
  the share (`StreamDescription::simulcast`) — its own subscribers, rate control, relays,
  forwarder and keys, nothing in libratcast special to it but the word `Layer` (a sender's to
  a viewer: play this one, `MediaSession::suggest_layer()`) and a peer that connects hearing of
  a share's layers the smallest first — coded at its lines (its own `SizeAdapter` under them)
  and in its codec (`VideoPublisher::hold_codec()`); the pictures one source's, fanned out
  (the largest layer's size asked of the source, a screen drawn smaller by the GPU; the others
  scaled on the CPU), the last kept for a layer that starts on a still screen. Planned a few
  times a second and at once as a viewer comes or says something new; each planned layer
  kept where it is if it can — a change of lines or codec starts its encoder over — then where
  its viewers play, else started; each viewer told which to play; a layer planned for nobody
  let go once nobody plays it (2 s), or after 20 s all the same. The viewer (`Call`) plays the
  layer it is told, or the one it takes itself until it is (`choose_layer()`: the most lines
  it takes, by a tenth, in a codec it decodes); the player switches to another as it goes
  (`VideoPlayer::switch_to()`): subscribed at once, the one before played until the new one's
  first frame — a keyframe — and then let go, the pictures unbroken (both are the source's
  capture times); a layer withdrawn, another in its place, the share ended only with the last.
  A recording takes the largest of this side's layers, and a part goes on across the layers
  watched in one codec (the share's id for the stream, `StreamDescription::simulcast`; another
  layer from its keyframe, its frames numbered apart), as across a size the sender changed to; a
  layer in another codec begins the next part. The path (`PathCeilings`): a viewer whose path is known to carry less than half what
  its layer needs while another on it is not known to carry less than twice as much — the
  layer's rate follows its slowest, so the one pulls the rest down — is held to the lines its
  path takes (`lines_for_path()`), a layer of its own its rate control steers alone, for a
  minute; tried again after, held twice as long each time it is found narrow again within two
  minutes, up to sixteen. Not a narrow uplink: every copy through it carries the same
  (`SharedUplink`), and none is held. The log says what each viewer takes and why, each plan
  as it changes, each viewer told, each switch and how long it took, each path held, each
  speed told. Tested: the planner's rules (`test_simulcast.cpp`: the steps of a screen, a
  decoder and a path; the log's laptop taking AV1 at 1080; AV1 first and the codec past it; the
  plans, merged and not, a phone's layer of its own; the layer each plays; a path held, its
  backoff); the wire (both ways with an earlier build); sessions (a layer suggested, to whom,
  the smallest first); a share in layers over a loopback (a viewer alone its own layer made
  smaller; two apart, each its layer, the one switching to its own, the layer let go as its
  viewer goes); and a call on real nodes (each viewer the layer of what it shows, the share
  ending once as its layers go). Measured on one host only (`ratcast-send --layers`, a
  headless `ratcast-recv`: 1080p60 at 60 fps, no stall); the room under netem with a viewer
  far narrower than the others (`bench/netem.py --room 4 --share --member-paths
  local,local,cap-3`, `ratcast-room --layers 1` against the default 3) is left to a Linux
  host. Left: hardware decoding on macOS (VideoToolbox; FFmpeg's software today, which
  the speed says), what is learnt of the decoder kept across runs, the
  layers below the largest scaled by the GPU, temporal layers (a viewer whose decoder keeps up
  with half the frame rate).

Closed with every test passing (625; ASan 625, TSan 588), what is left of it small. Left for
later:
- 5.1: the one overflow before the uplink is known, as a third viewer joins, which raises every
  voice's buffer for ten seconds.
- 5.2: a common delay that rises holds every viewer's pictures at once; held within the stream's
  lifetime, a viewer much quicker than the slowest stays ahead.
- 5.3: an uplink found full while the copies start is taken for narrower than it is, for a
  minute; a relayed viewer asks the sender for keyframes while its first is on its way from the
  relay; "nearest" is the sender's round trip, not the relay's to the viewer.
- 5.6: sound for big rooms (top speakers, forwarded once: with stage 7's active speaker);
  `Forward` names 64 viewers at most; a share forwarded through a server not yet seen on a real
  path (the server met calls over the internet, but its two ends were on one network); who is
  entitled is who has the link, MLS for rooms that want a membership of their own.
- 5.5 (cinema, stage 8), put off as above; 5.4 (simulcast) done after (above).

### Stage 6 — App ✅

The Qt 6 / QML app, one to one: one shares a screen and talks, the other watches and talks back,
over the path straight between them. Linux first, on the software codecs; Windows and macOS as
stage 4 brings them. *Done when* two people on two hosts call each other from an invite link,
one shares a screen with its sound, both talk with echo cancelled, and the tools and the app run
on the same call code.

- **6.1 A call in `client`** ✅: `Call`, what `ratcast-send` and `ratcast-recv` wired together by
  hand, as one object the app and the tools share — a librats node with its identity kept in a
  data directory; invites (`rats://PEER-ID` when discoverable through the DHT, `rats://ADDRESS:PORT`
  for each of the host's addresses, loopback and link-local left out) and dialing one; publishing
  sources it owns, each publisher hearing the keyframe requests and bitrates of its stream; playing
  the first video, sound and feed the other side offers, in step, and the next of a kind when one
  ends; events for a UI (joined, left, playing or failed to, ended, a source ran out), never under
  its locks, none once it is being destroyed. `rats_url.h` reads and writes the links. Both tools
  are a `Call` and a printer now, their output and summaries unchanged (a small netsim run of
  video, sound and the feed: as in `docs/bench.md`); `ratcast-send` prints the real invites. Tested
  between real nodes on loopback: both sides sending pictures and sound and playing the other's,
  hanging up ending what the other played, a stream withdrawn and offered again, a call that plays
  nothing never subscribing, a source running out, ids in use, invites; TSan and ASan clean.
- **6.2 Pictures in QML** ✅: `VideoView` (`app/video`, QML module `Ratcast.Video`), a Qt Quick
  item that draws the newest picture a player hands its `sink()` from any thread, the older ones
  skipped. The planes go up as they are — R8 for Y, U and V, RG8 for NV12's chroma, rows read in
  place at their stride — into textures made through QRhi when the size changes, and a shader
  (Qt Shader Tools at build time) turns them into colour with `rgb_from_yuv()`, the engine's
  inverse of its conversion (BT.709 / BT.601, limited / full); no Qt Multimedia. Fitted, its shape
  kept, centred; the newest picture is kept so that a scene graph made anew (the window hidden and
  shown, the GPU lost) draws it again. The sound needs nothing from Qt: `AudioOutput` plays it.
  Tested drawn for real, read back from windows never shown: both layouts in the four colour
  spaces, an odd size, a picture of another shape and a resized view refitted, clearing; the
  matrix against the conversion on the CPU. CI draws them on Mesa behind Xvfb; ASan clean (Mesa's
  and fontconfig's lifelong allocations suppressed). Qt 6.6 is the floor now, for QRhi.
- **6.3 The first app** ✅: share a screen or a window with the computer's sound, or join from a
  `rats://` link (typed, or on the command line: `ratcast rats://…`); the sharer sees who is
  watching and the links to send, with a copy button; the viewer sees the picture, hears the
  sound, and is told when the sharer goes. `client/screen_share.h` opens a share — the desktop's
  dialog, its choice kept in the data directory — and publishes it (pictures rate-controlled up
  to 8 Mbit/s, the sound as music), which `ratcast-send` now shares too. `app/call`'s
  `CallController` keeps the state for QML (Idle → Choosing → Sharing; Idle → Joining ⇄
  Watching), runs the dialog off the GUI thread and drops what an earlier call or share says
  late; the sharer's identity is kept (its peer-id link holds across runs) and a viewer has one
  of its own. Tested between two controllers on loopback with the pattern and a tone standing in
  for the desktop: share, join, watch, leave either side; a share that runs out, is declined,
  fails, or is called off while the dialog is open; a link that is none. Tried live: the app
  watching `ratcast-send`'s pattern, rate control climbing as with `ratcast-recv`.
- **6.4 Voice both ways** ✅: both sides talk. The engine's `AudioProcessor` is WebRTC's
  AudioProcessing (BSD, `RATCAST_WITH_WEBRTC_APM`): AEC3 against what the speaker plays, noise
  suppression, AGC2, voice detection; blocks of any length in, 10 ms out with their capture times,
  the echo's delay from play and capture times (tested in virtual time: 36 dB of a speaker's echo
  taken out, 18 dB of steady hiss, a vowel told from silence). `AudioMixer` lets several players
  share one output, so a call plays the sharer's voice — a sound stream labelled `voice`, in its
  own time — beside the screen's sound, which stays in step with the pictures. Client's
  `VoiceChannel` puts the processor between the microphone and the speaker it wraps; muted, it
  sends silence, which DTX makes next to nothing, so unmuting is at once; it says who is speaking
  and who is heard, held 300 ms. The app: a microphone and a voice for each side, a mute button
  that holds from one call to the next, a dot for each side speaking; no microphone is said and
  the call goes on. Tested through calls on loopback (each hears the other, a muted side is not
  heard) and through two controllers; ASan / TSan clean. Left for 6.6, and done there: a sharer's
  whole-system sound also carried the viewers' voices as the sharer's speaker played them — they
  heard themselves, late — and the sharer's microphone heard the screen's sound with nothing to
  cancel it against.
- **6.5 Camera, and two streams on one path** ✅: a camera beside the screen; each stream took the
  whole path (1.1), so the path's rate is shared between them now.
  - **(a) The path shared, the camera in engine** ✅: the rate-controlled streams a peer watches
    share its path — each told of its part of what the path carries and delivered (`share_of()`),
    in proportion to the most it may take, which leaves nothing over for a stream at its most
    while the others want more; an overused path cuts them all, together to 85% of what it
    delivered (tested in virtual time: a screen of 8 Mbit/s and a camera of 2, 1.36 and
    0.34 Mbit/s from 2 delivered; a stream the peer does not watch takes no part).
    `list_cameras()` / `open_camera()`: PipeWire's video sources of a camera's role (V4L2 and
    libcamera devices both), captured as a screen is, in the formats cameras send — YUY2 (a new
    read-only `PixelFormat`, into 4:2:0 by `convert_frame()`: 46 µs at 720p), NV12, I420, BGRx, a
    block for all planes or one each — in their own colour space (BT.601 unless they say); the
    first mode no larger than asked at 15 pictures a second or more, else no larger, else any.
    MJPEG modes are not taken yet (a USB 2 camera's 720p at 30 is often only MJPEG). Tested
    against a stand-in camera node: listed, a screen not; each format and layout back into 4:2:0
    exactly; one with only larger modes taken as it is; the end when it goes; ASan / TSan clean.
    `ratcast-send --source camera`. No camera on the dev VM: not tried on a real one yet.
  - **(b) The camera in a call** ✅: either side may send its camera beside the rest — a video
    stream labelled `camera` (`kCameraLabel`), small (640 x 480, 30 a second, 1 Mbit/s at most,
    a ninth of a path shared with an 8 Mbit/s screen) — and a call plays the other side's camera
    apart from its screen, in its own time, as a voice is apart from the screen's sound;
    `with_preview()` shows the sender what goes. The app: a camera button that holds from one call
    to the next and turns itself off (said) where there is no camera; the other side's camera in
    a corner over the picture, one's own below it as a mirror shows it; a camera going ends the
    camera, not the share. `ratcast-send --source camera` sends it as the picture itself.
    Found on the way: a picture starting to play wiped any notice, so "no microphone" and "no
    camera" were gone a moment after they were said; only "the other side left" goes now.
    Tested through calls on loopback (each picture where it belongs, at its size; a camera
    turned off, the screen going on; a camera nobody shows, never received) and two controllers
    (each side's camera at both ends, off again, kept across calls; none there: off, said, the
    call going on); ASan / TSan clean. The C API's test withdrew its feed before the last frames
    were in, which a loaded machine could see overtaken; it waits for them now.
- **6.6 App audio** ✅: a share's sound is what the applications play, never the call's own
  voices: `open_audio_capture()`'s `Applications` source, on Linux a PipeWire filter of its own
  with a left and a right input, which links itself to the output ports of every node playing
  sound ("Stream/Output/Audio") whose client is not this process (its `application.process.id`,
  so a sandbox would not fool it; the daemon's pid where it says none) — left to left, right to
  right, centres and mono to both, the LFE to neither, PipeWire adding up what comes in; mono is
  the two sides' mean. Clients, nodes and ports are followed in the registry, so a player started
  later is heard as it starts; the filter is processed with nothing linked, so the sound runs on,
  silent. It has no converter: a graph at another rate than 48 kHz ends it (Unsupported; the
  graph is asked for 48 kHz). The echo: `VoiceChannel` takes the system's sound (the default
  output's monitor) as what can come back in place of what its speaker plays, while the
  microphone runs — the film the sharer's microphone hears is cancelled, the viewers' voices
  still are, and so is any other application on either side. `ratcast-send --audio apps` shares
  the same. Tested on the user's daemon, each test at a pitch of its own, measured there
  (Goertzel), as tests run side by side: this process's tone heard in both channels when another
  is left out, not heard when it is, the sound going on without it, a player starting later heard
  at the two sides' mean; the system's sound as the echo in virtual time (a film the speaker never
  played: 84% of it comes back without, < 1% with); ASan / TSan clean. Found on the way: the
  daemon's word that an object just went (a port before its link was made, a client as it was
  bound) came as an error on the core, which ended the capture; only the connection lost does
  now. Later: a choice of one application (a picker; the desktop's dialog does not say whose a
  window is); linking needs the daemon's permission to make links, which a Flatpak sandbox will
  have to be given.
- **6.7 Latency profiles** (from 2.3) — put off again: nothing in a one-to-one call asks for a
  choice yet, every knob a profile would set already follows the path, and the one setting there
  is (200 ms) serves both a film and a talk. Back when a use wants another — a game's pictures
  not waiting for its sound, `cinema`'s seconds of buffer in stage 5 — as `call` / `game` for the
  user to choose: lifetimes, jitter-buffer depth, keyframe policy, encoder settings, the sound's
  frame for FEC only on lossy paths.

Closed with every test passing (448; ASan and TSan clean) and all 16 scenarios measured three
times through the call code (`docs/bench.md`, "Stage 6, measured whole"): every path as in stage
2 or better, joining a round trip and more sooner, `rtt-200` without a stall or a break in the
sound. What the *done when* asks ran on one host: the app watching `ratcast-send` from a link,
the voice with its echo cancelled by WebRTC's processing, the applications' sound from PipeWire;
the call between two people on two hosts (the desktop's dialog, two microphones) is left to its
first real use. Left for later: cameras' MJPEG modes, one application's sound picked, the camera
portal for sandboxes, the latency profiles (6.7).

### Stage 9 — Call monitor ✅

Between the app's first version and watching together: what a call does, while it does it, for
whoever is in it and whoever debugs it. The library counts nearly everything already (each
publisher's, player's and stream's stats, the path's samples); the tools print it a line a second
and the app shows none of it. *Done when* the app, in a screen share and in a voice call, shows
on a button a panel of what each stream does and how well, prints the same a line a second when
asked, and the tools print it from the same code.

- **9.1 `CallMonitor` in `client`** ✅: a snapshot of every count a call keeps — what it sends
  (each published stream: its publisher's and the session's view), what it plays, the paths to
  its peers, the process's CPU time — and a report of what changed between two snapshots, per
  second: for each stream sent, its size, encoder, the source's and the encoder's frame rate,
  bitrate against what rate control aims at, encode time, pictures skipped, keyframes, frames
  dropped for a full queue; for the pictures played, size, decoder, frame rate, bitrate, decode
  time, *frame time* (the interval between pictures handed on: median, p95, longest) and its
  jitter (how much one interval differs from the one before), lost, late, dropped, the buffer;
  for the sound, the jitter buffer's delay and target, lost, late, recovered by FEC, concealed;
  A/V apart; per peer, round trip, bandwidth, queue, loss, expired live messages, repair. Each
  part gets a quality — good, fair, poor — with the reason for the worst of it (an encoder
  slower than the frames, pictures lost, sound made up, a path that loses), and the call the
  worst of its parts. The report as text, one line a part; `ratcast-send` and `ratcast-recv`
  print it (their summaries unchanged). The report from two snapshots is a plain function,
  tested on made-up counts; the monitor over a real call between two nodes on loopback.
  Done so: `Call::sent_stats()` (each published stream, its publisher's counts by kind and the
  session's), `FramePace` in `VideoPlayerStats` (the pictures as the player hands them on),
  `LatencyHistogram::since()` (counts that only grow, read per interval), `CpuMeter` moved from
  the tools into `client`. The tools' lines a second are the report's now, `ratcast-recv`'s
  latency from the pattern's stamps beneath it.
- **9.2 The monitor in the app** ✅: `ratcast --stats` prints the report every 2 seconds (`--stats-every S`);
  `CallController` carries the latest report for QML and a quality; the window a button (and a
  key) for a panel over the pictures with it, and the quality as a dot beside the button —
  in a voice call too, the sound and the path alone. Perhaps: pictures counted as `VideoView`
  draws them, not only as the player hands them on.
  Done so: `report_sections()` in `client` lays a report out for a panel (a section a part, the
  call first, rows of label and value) and `report_text()` for a console, the tools' too;
  `CallController` reports every second (`stats`, `quality`, `qualityReason`) and prints every
  `statsEvery` seconds; the panel scrolls over the pictures, top left. The app keeps C's
  `LC_NUMERIC`, as Qt advises: the user's locale had written the report's numbers with commas.
  Tested: both sides of a call between two controllers report (the call first, the sharer's
  sent screen, the viewer's pictures), the printed lines, nothing left after leaving. Not done:
  pictures counted as drawn — left for when a slow display is suspected.

Closed with every test passing (463; ASan clean, TSan 445) — on the way a race in a test of the
app's cameras (Watching is the screen's player started, not its first picture) — and a small
netem run (`local`, `loss-2`, with sound, once each) as in stage 6: the tools' summaries read as
before, the numbers where they were, the CPU the same. What the monitor showed at once, for
later: in the app, with a real speaker, the pictures play 35–50 ms from the sound (0.5 ms in
`ratcast-recv` to a virtual output) — the output's own delay not yet in the lip sync; and the
app's console carries librats' INFO lines, which the tools keep to warnings.

### Stage 10 — Room ✅

The app as a place to be together, not only a screen to watch: a few people in one call, as
in Discord's voice channels, each hearing everyone and seeing who is there, any of them sharing
a screen or a camera when they like. Stage 6 made a call one to one around a share: it starts
with a screen, the others dial only the sharer, and `Call` plays the first voice and camera
offered. Everyone with everyone (a mesh) over librats' peer exchange: a screen goes to each who
watches it, which holds for 3–5 people; more is stage 5's. *Done when* three or four apps in one
room talk from the moment they join, each seeing the others listed with who speaks and who is
muted or deafened, and any of them shares a screen, a window or a camera and stops it while the
room goes on, the others watching whose share they choose.

- **10.1 `Call` plays everyone** ✅: a voice and a camera for each peer, in their own time,
  the voices mixed; the pictures and the sound with them of the one watched — chosen
  (`watch()`), or, until then, the first offered, as before — and only those received, so a
  share nobody watches costs nothing. The monitor reports each peer's voice and camera. Tested
  on three nodes: one hears and sees two, switches between their screens and to none.
  Done so: `Call` keeps a member a peer (its voice, its camera) beside the one pictures and
  sound watched; `CallPlayback::cameras` asks where each peer's camera goes; `watch(peer)` /
  `watch(nullopt)`, and with nothing chosen the pictures and the sound are the first offerer's,
  the next offered taking over when they end (a chosen peer's share ending leaves nothing).
  `MediaSession::offered()` lists what peers offer, played or not; `PlayoutClock::forget()`
  starts the clock afresh for another sender. `camera_stats()` / `voice_stats()` by peer,
  `ReceivedVideoStats::peer`; the monitor's lines and sections a camera and a voice a peer
  ("voice 1a2b3c4d", "Voice of 1a2b3c4d"), another's pictures counted from zero, the console's
  names a column of 15. The app shows any peer's camera in its one view until 10.4.
  Tested: three nodes on loopback (everyone's voice and camera, one leaving; the screen watched,
  switched, none, a chosen share ending; with nothing chosen, the next share taking over), the
  monitor on made-up peers, `offered()`, `forget()`; debug and ASan 470, TSan 452.
- **10.2 Everyone with everyone** ✅: every member listens; a member joins by any member's link and
  finds the rest through librats' peer exchange (`PeerExchange`), hole punching where a dial
  fails; leaving and coming back. librats: **needs** L18, L19 ✅.
  Done so: `CallConfig::mesh` — a `PeerExchange` that introduces whoever asks (L19) and a
  `HolePunch` on the node, and the call listens whatever `listen` says; the app's calls are
  rooms, a viewer listening too. On the way, L18: a member was heard by two of three when two
  dialed each other at once — what a session says once on connect went with the link that lost
  the race; it is said again on `on_peer_rerouted`. Tested: four members on loopback, two
  joining through one at once and a third through one of them, each hearing all three voices,
  one leaving and coming back through another (10 runs of 10, and under TSan); the session
  saying again what a lost link took; librats' node and peer-exchange tests. Not here: punching
  is librats' and tested there (loopback has no NAT); a link lost without leaving is not dialed
  again — the member rejoins; an invite by peer id from a member who joined by peer id (the
  room's key) — with 10.4's invites.
- **10.3 Who is there** ✅: each member's name and state — muted, deafened — told to the others
  over the session's control messages (a wire change in `libratcast`); the name set in the app
  and kept.
  Done so: `Presence` (`ratcast/session/presence.h`: a name of at most 128 bytes of UTF-8
  without control characters, muted, deafened) and a control message of its own (kind 7, no
  new wire version: an older build counts it rejected); `MediaSession::set_presence()` tells
  every peer, each that connects and each rerouted (L18), one lock keeping a change and a
  connect in order; `presence(peer)` and `presence_changed` keep what each said, forgotten with
  the peer. `Call::set_presence()` / `presence()` / `CallHandlers::presence`. The app's
  controller says who it is as a call starts, and again on mute and on a new name (`name`:
  the login name until changed; whitespace runs and controls not told, cut at whole
  characters), and lists the others (`members`: short id, name, muted, deafened); the window
  a name field, kept by QtCore's `Settings`. Not here: the C API (no user of it needs names);
  deafened is told as false until 10.4 has it; names shown as plain text (a peer's name is
  its own word — QML's auto rich text must not read it) with 10.4's list.
  Tested: the name's form (UTF-8, overlong, surrogates, C0/C1 controls, length), the codec
  (round trips, every cut, a name that is none), the session (told now and on connect, a
  change to all, again when rerouted, forgotten, refused), a call on real nodes, two
  controllers listing each other, muting and renaming (a long name with controls arriving
  clean); debug and ASan 485, TSan 466.
- **10.4 The app as a room** ✅: make a room or join one by link, everyone talking from the start;
  the members listed — name, speaking, muted, deafened, camera, sharing; mute, deafen (nobody
  heard, the microphone off too, as in Discord), camera, share a screen or a window and stop it
  without leaving; a member's share watched on a click, the cameras beside it.
  Done so: `CallController` is a room now — Idle → InRoom (made) or Idle → Joining → InRoom
  (joined, once a member answers) — with sharing (`share()`, `stopSharing()`, `choosing` while
  the desktop's dialog is open), watching (`watch(id)`, `watching`), deafening, and the members
  in `MembersModel`, whose rows change in place (who speaks changes a few times a second; a
  list made anew would make QML make every delegate, and every camera's view, anew). Each
  member's camera goes to the view QML gives for it (`setCameraView(id, view)`), the call's
  players asking for it by peer as a camera starts. Below the app: `AudioPlayerStats::heard`
  (when what a player played was last louder than -45 dBFS) and `Call::speaking()`;
  `VoiceChannel::set_deafened()` (the speaker plays silence, which is what the echo canceller
  hears); `unpublish_screen_share()` and the share's stream ids public; a room member who joined
  by peer id hands out that id (the room's key in the DHT). The window: the members down the
  side (a dot for who speaks, muted / deafened, Watch on a member's share), invites to copy;
  the share in the middle with Stop watching, the cameras beside it or, with no share, a grid;
  the controls along the bottom (Mute, Deafen, Camera, Share — a screen, a window, with its
  sound — Stop sharing, the quality and Stats, Leave). Names others chose are shown as plain
  text: QML would read `<b>` in one as markup. Found on the way: a model role named `id` (QML's
  reserved word) would have broken the first member's delegate — caught on a screenshot stand.
  Tested: the members model (rows gone, come and changed in place, nothing told when nothing
  changed); a room made and joined, a third through the second meeting the first, names, who
  speaks, muted and deafened as the others see them, sharing and stopping and sharing again,
  watching none and again, every camera in a view of its own, the dialog called off by stopping
  and by leaving, a share that runs out, no camera, no microphone, the monitor; deafening in
  `VoiceChannel`; `Call::speaking()`; a share stopped with the call going on. Debug and ASan 490,
  TSan 466 of 467 (`PipeWireApplicationsTest.OneThatStartsLaterIsHeard`, the real daemon's
  capture under TSan and a full suite's load, twice; alone, 3 of 3).
- **10.5 Checked** ✅: three or four members on loopback and over netem's paths, a small run.
  Done so: `ratcast-room`, a room's member without a window (a `Call` in a mesh, as the app's):
  a stamped tone for a voice, the stamped pattern shared as a screen if asked, every voice and
  the share watched played to nobody, each voice's latency, breaks and losses measured
  (`VoiceMeter`, a `PlaybackMeter` a peer; `CallPlayback::heard` says whose sound it is).
  `bench/netem.py --room N` puts each member in a namespace of its own on a bridge, its uplink
  the scenario's forward direction, each joining through the one before. Measured
  (`docs/bench.md`, "A room"): everyone meets everyone on every path, the last to join hearing
  all in 34–43 ms on the bare link and 0.3–0.6 s at 50–100 ms round trips; a voice in a room is
  a voice in a call (60 ms bare, 111 ms at 100 ms RTT); the sharer sends a copy to each viewer.
  Found: on a narrow uplink the sharer's voice waits in the network's queue behind its
  pictures (186 ms against 81–86 for the others on `cap-6`) — each viewer's rate controller
  sees its own path, not the uplink they share; a burst of loss keeps a tone's delay up for
  the jitter buffer's 10 s memory. Tested: the meter (each voice from start, together, intervals),
  `heard` telling whose (three nodes), the histogram's sum.

Closed with every test passing (493; ASan clean, TSan 470 — the PipeWire capture test that
failed twice under 10.4's TSan runs passed) and 10.5's small netem run. Left for later: a link
lost without leaving is not dialed again (the member rejoins); presence is not in the C API;
punching is librats' and untested here (loopback has no NAT); the app's room has not been
clicked through on two hosts; the sharer's uplink is stage 5's (above).

- **10.6 A share switched, and seen by its sharer** ✅ (after the stage closed): a member
  sharing a game and wanting to show a player in its place had to stop sharing and share
  again — its viewers saw the share end, and each chose it anew; and a sharer had no way to see
  what it sent.
  Done so: `VideoPublisher::switch_source()` — the next source started first, its pictures
  taken from then on (each source numbered: pictures and an end from one switched from are
  dropped), the one before stopped; the stream stays announced, numbers carry on, a new
  encoder only for another size, colour space or GPU (`update_stream()`, as a window resized);
  a source that cannot start leaves the one before. `Call::switch_source(stream, source)` (the
  published held by `shared_ptr`, so that starting a source is not done under the lock the
  network's keyframe requests take), `switch_screen_share()`: the pictures in place, the sound
  as it was (the other applications' is the same whichever window is shown). The app:
  `share()` while sharing switches — the desktop's dialog for the pictures alone, the share
  going on while it is open; called off, nothing changes; answered after the share ended,
  nothing is switched. The button reads Sharing and opens Show another screen, Show another
  window, Stop sharing. The preview: `Preview` (client), the pictures `with_preview()` hands it
  made small on a thread of its own, the newest only, to fit the pixels they are shown on
  (`CallController::sharePreviewSize`, from QML: drawn pixel for pixel) by `FrameScaler` — on the
  GPU where they are, read out only once small; `shrink_frame()`'s whole factors without FFmpeg.
  All that are shared (60 a second at most), or 15 as the settings ask for a slow computer
  (`sharePreviewFrameRate`). One the same as the last is not shown again: on a screen shared
  with its own preview on it each would make the next, 30–36 a second on a still desktop.
  0.6 ms a picture at 1440p (`docs/bench.md`, "A sharer's preview"); with no sink nothing is
  taken.
  `CallController::sharePreview`, a view QML gives: `Main.qml` draws it in a corner of the
  stage while sharing, its shape the picture's (an upright window too), dragged to another
  corner, hidden on a button (and then not made at all), both kept in the settings, and paused
  while the window is not the one in use — a game played over it — the last picture left with
  "paused" (as Discord's: shown, it costs some 4% of a core with the compositor's share, and the
  GPU's drawing, measured in `docs/bench.md`); not on a phone, which shares the screen it would
  be shown on. `with_preview()` moved from `camera.h`
  to `preview.h`. Found on the way: a QML property named `picture` read the share's view of
  that id instead (ids come first), caught on a screenshot. Tested: `shrink_frame()` against
  each block's mean in both layouts with sizes no multiple of the factor, the factor, what it
  refuses; the preview's rate, size, nothing without a sink, a source on another clock; a
  publisher switched to another size and back with the stream never withdrawn and nothing
  undecodable, a source that cannot start, the end heard only of the current; a call's share
  switched with its viewer playing on and the sound going on; the room's sharer switching, the
  viewer watching throughout, the sharer seeing both, no sound opened for the switch, a switch
  called off. Left: a window's title is not shown (the portal does not say it); the label of a
  stream switched from a window to a screen stays "window".
- **10.7 A window's sound alone** ✅ (Windows; asked for, off at first): a game shared as a
  window went out with the music and the messengers playing beside it.
  Done so: `ScreenCapture::sound_process()`, the process a window is of (a Store app's own, not
  the system's that frames it), whose sound and its children's a process loopback hears
  (`AudioCaptureOptions::node`); 0 where this process descends from it — a file manager's or a
  terminal's window ratcast was started from — as the call's voices would go back out.
  `ScreenShareConfig::only_window_sound` opens it in place of the applications'; where it is not
  known, no sound is shared, and the app says so: never more than was asked for.
  `switch_screen_share()` takes the sound of what is shown now where either is a window's alone,
  as a stream anew, or leaves it as it was. The app: `CallController::onlyWindowSound`, kept, in
  the share button's menu and Settings, Sharing, where `Environment::window_sound` says the
  system can. Measured with two tones, a window's and another process's: 0.049 and 0.00002 of
  them heard, 0.056 and 0.048 with the applications'. A process loopback hears no further than a
  process's children, for all the "tree" its name says (Windows 11 28000: a grandchild's tone is
  not there). Left: an application that plays through a grandchild (WebView2's: its audio
  service is the browser process's child, not the application's) is silent; macOS (a tap takes a
  list of processes, and a browser's or a Mac App Store application's helpers are not its
  children), Linux (X11 says `_NET_WM_PID`, the portal nothing).

### Stage 11 — Full screen ✅

Watching as a film is watched: the share on the whole screen, nothing else on it. The room
shows a share between the members and the controls; nothing stops the screen saver; the picture
is placed in fractions of a pixel, so a share the screen's own size may lie half a pixel off and
blur. *Done when* a share is watched full screen on the monitor the window is on, the controls
and the cursor show while the mouse moves and go after a moment still, the room going on
throughout; a picture of the screen's size is drawn pixel for pixel; and the screen stays on
while a share is watched.

- **11.1 The mode** ✅: in on F, a double click on the share or a button; out on Esc, F, a
  double click or a button. The window full screen where it is; only the share, on black, the
  members, cameras and controls gone. Moving the mouse brings a bar along the bottom (Mute,
  Deafen, Stop watching, leave full screen, the quality) and whose share it is along the top;
  still for 2.5 s, they fade with the cursor, never while the mouse is over them or a menu is
  open. A share that ends, or is no longer watched, ends full screen and says so.
  Done so: in `Main.qml` — the window's own full screen (`showFullScreen()`, the window as it
  was — maximised or not — when it ends, and ended too if the desktop takes it out); the stage
  the whole window, on black, the side, the cameras and the controls hidden; a double click on
  the share, F and Esc, and a Full screen button beside Stop watching. The controls fade after
  2.5 s still, with the cursor, held only while the mouse is over them: over the bands they lie
  in, moving still wakes them. Another share played in its place, or none, ends it with "*name*
  stopped sharing" over the stage for 5 s. `CallController::watched`: the member watched as a
  row of the members, for whose share it is. Tested: the controller's `watched` (by name,
  cleared); on the screenshot stand (a stand-in controller) — in and out by F, Esc, a double click
  and the button, not without a share, the controls there and gone after a still moment, the
  ending said, the window back to its size; names plain text there too.
- **11.2 Pixel for pixel** ✅: the picture's place snapped to the screen's pixels (HiDPI's scale
  included), so one the screen's size is drawn one to one, and a scaled one without a
  half-pixel shift. Tested by reading back a picture drawn at an odd offset.
  Done so: `VideoView` fits the picture, then moves each edge to the nearest of the screen's
  pixels (`snapped()`: through the scene, at the window's device pixel ratio, so a mirror
  transform and the item's position count), and places it anew when it moves or the ratio
  changes (another screen); the node draws where the view says. The fault was real: a
  picture of its view's size half a pixel in was drawn all grey (127, 127, 127) for black
  and white columns a pixel wide; now column for column. Tested: that picture read back from
  a window, at 10.5, 20.25; the snapping at ratios 1, 1.25 and 2.
- **11.3 The screen kept on** ✅: while a share is watched, full screen or not: the desktop
  portal's Inhibit (idle) on Linux, a power request on Windows; in `engine`, tested against the
  fake portal.
  Done so: `keep_screen_awake()` (`ratcast/engine/screen_awake.h`), held until destroyed and
  asked on a thread of its own, so the GUI never waits on a portal starting; on Linux
  `portal::inhibit_idle()` — Inhibit with the idle flag (8) and a reason, the request it answers
  with closed to let go, a connection of its own so a process that dies lets go too; on Windows
  `PowerCreateRequest` / `PowerSetRequest(PowerRequestDisplayRequired)`, a handle where
  `SetThreadExecutionState` would bind it to a thread; elsewhere a warning. `CallController`
  holds one while `watching` is someone (`Environment::keep_screen_awake`, which tests stand
  in for). Tested: the fake portal asked with flag 8 and the reason and its request closed when
  let go; a portal without Inhibit and no portal (Unavailable, never waiting); the controller
  keeping one while watching and none after stopping or leaving. On this host's GNOME,
  `org.gnome.SessionManager.IsInhibited(8)` read false, true while held, false after.
- **11.4 Checked** ✅: screenshots of the stand — the room with the Full screen button, full
  screen with its controls and after a still moment without them, the ending said — and the
  screen kept on against this host's GNOME (11.3). What a real monitor shows — smoothness at 60
  Hz and faster, the cursor gone, the share pixel for pixel — is the user's to see: the VM has
  no screen to look at, and the stage closed on the user's word without that report.

Closed with every test passing (509; ASan 509, TSan 474). Left for later: a monitor of another
refresh rate than the share's frame rate is drawn at the window's own pace (the newest picture
each frame), not paced to the share's; the cursor's hiding and the bars' fading not seen on a
real desktop.

### Stage 7 — Conferences ✅

The room of stage 10 as a place people stay in: what they say in writing, a link that holds
through a network's change, each heard as the listener likes, the cameras of many, and someone
to keep order. *Done when* four or five apps in one room chat (a late joiner sees what was
said), one loses its network for ten seconds and comes back by itself, each hears the others
as loud as they set, the cameras are a grid with whoever speaks shown, and the room's maker
sends one out. Steps are taken in the order the user picks, not their numbers'.

- **7.1 Text chat** ✅: messages over the session's control lane (a wire message of their own),
  from the peer that sent them over its Noise connection; a late joiner given the last ones by
  any member; a panel in the app, shown as plain text, links opened on a click, a count unread.
  Done so: `MediaSession::say()` sends a `Chat` (its time by the sayer's wall clock, its text:
  UTF-8 of up to 4000 bytes, no control characters but line breaks and tabs — `chat.h`) to every
  peer entitled to its frames (`SessionConfig::entitled`; never a forwarder, so the Call's
  servers are told nothing); the author is the connection's, its name the one its presence
  gives. Every member keeps what it knows was said, the last 100 (`ChatLog`, `chat_kept`), in
  the order it was said — by time, then author, so that members who know the same list it
  alike — each message once, known by author and time. A peer that connects asks
  (`ChatAsk`, on connect and again after a lost race, with what else is said once) and each
  member tells it what it knows, a `ChatTold` a message, author and name in it: one who comes
  later reads what was said before, and one back after its link was lost (7.2) what was said
  while it was away; told by several, it is kept once. A server never asks and never answers,
  and one not yet known for one is asked for nothing it can answer. `MediaNetwork::local_id()`
  is new: the session names itself as the author of what it tells. `Call::say()` stamps by the
  host's clock, `Call::chat()`, `CallHandlers::said` (what is new here, not one's own);
  `ratcast-room` prints what is said. The app: `ChatModel` (rows in the order said, a message
  told late put in its place; `html`: the text escaped, its http(s):// and www. links made
  links, nothing else; `continued`: by the author of the one before within 5 minutes, shown
  under it; `unread`, counted while nobody reads — the pane hidden or the window behind),
  `CallController::say()` (ends trimmed, line breaks kept, other control characters dropped; a
  notice for too long), a new room's chat empty; `Main.qml`: a pane on the right on a "Chat"
  button that counts the unread, names in plain text, a text selectable, links opened in the
  browser, Enter sends, Shift+Enter breaks the line; the palette's link colour one the dark
  window shows. Not here: what one member says another said is taken on its word — a message
  is not signed by its author; two members of a room who cannot reach each other read each
  other only when one comes again through a third; the C API has no chat. Tested: the log
  (order, once, the last kept), what a message may be, the wire's (round trips, every cut,
  what is no message); the session in virtual time — said to every peer by its author and
  name, two at once told apart and in order, a late joiner told by two and keeping each once
  under the name it was said by, what was said while away told on coming back and a race lost
  asking again, the last kept, nothing said to nor heard from a server or a peer not entitled,
  what is no message refused; a call on real nodes — said to every member, read by a late
  joiner through another, told on coming back after a link was lost; the app — the model's
  order, continuing and unread, its html showing any text as written and making links of web
  links alone, two controllers and a third coming later.
  Files, later (2026-11-23): a message carries up to 10 (`ChatAttachment`: a name, a size, the
  id its bytes are known by — BLAKE2b's, `file_id()` — an image's size and a JPEG of it of 4 KB
  at most), appended to `Chat` and `ChatTold` (a build before them reads the text alone, and
  drops a message of files with none). The bytes go apart: a member asks one that may have them
  (`FileAsk`, the sayer first, then each other member; `FileNone` for none), who sends them
  through librats' `FileTransfer` — its lane below every other, so a file never holds up a
  frame — and what comes is kept only if its id is the one asked for (`FileExchange`,
  `client/src/file_exchange.h`: a thread of its own, an offer told from another of the same
  member by its size, one such awaited of a member at a time; `Call::fetch_file()`,
  `CallConfig::files_dir`). Whoever has a file sends it on: it can be had while anyone who has
  it is in the room. The app: each message under its author's avatar, in the colour of whose
  they are (`ChatModel::know()`); files attached by a clip, dropped on the window or pasted
  (an image saved as a PNG first), read through off the GUI thread (`attachments.h`); another's
  image up to 16 MB fetched by itself into the cache — emptied as the next room starts — any
  other file as asked, put among the downloads; an image seen whole over the window. Not
  here: a receiver taking files from several members at once is not paced against the share it
  watches (the sender's side is: FileChunk's lane); a file is not resumed when its sender goes
  part way, but asked again of the next.
- **7.2 A link that holds** ✅: a member whose link is lost without leaving is dialed again (stage
  10 left it to rejoin), shown as coming back meanwhile, through a server where no punch gets
  through. librats: **needs** L22 ✅.
  Measured first (`bench/netem.py --room 3 --cut-off S@A`, the last member's network gone, new
  here): a link silent for less than librats' idle timeout (45 s) already held — 15 s cut, the
  room whole again as the network came back, the longest any voice was not heard 15.0 s — and
  one silent for longer did not: every link of the member timed out, nobody dialed anyone, and
  the room stayed apart. Now (`docs/bench.md`, "A room that mends"): a 60 s cut, the room
  whole 0.1–0.5 s after the network is back, on the bare link and at 100 ms round trips.
  Done so: a member's link that is lost (L22: closed by neither side — gone quiet past the idle
  timeout, or stopped answering) is not its leaving. `Call` keeps it a member, `away()`, its
  name kept (`presence()` says what it last said, until it leaves), and librats'
  `ReconnectionService` dials it again where it was last known — the address it listens at and
  the endpoint its packets came from — as it dials this side (each side lost the other), for
  `CallConfig::redial_for` (2 min), starting over when the host's network changes; it is
  `joined` again when back, `left` when not (`CallHandlers::lost`, then one of the two). A
  member that hangs up says goodbye (L22) and is left at once. Before a link is lost, a member
  whose link has gone unanswered for 2 s is `interrupted()` (L22's `unanswered_since`: asked
  and not answered, which a quiet member that is only asked nothing never is). The app lists
  the away with the rest, and both kinds as `reconnecting` — an orange dot, "reconnecting…".
  `CallConfig::lost_after` sets librats' idle timeout (the tests' 1.5–4 s). A room met by peer
  id or at a server comes back through those as well: they find a returning member as they
  found it first (DHT, `Rendezvous` dialing its servers and registering again). Not here: a
  member that cannot be dialed at any address it had and meets nobody by key (both behind NATs
  in a room joined by address, no server) waits for the other to dial it, which it may not
  manage; the 15 s cut leaves the voices' delay raised for the jitter buffer's 10 s memory
  (10.5's). Tested: librats — a stopping node's goodbye (PeerClosed), when a path was last
  heard and since when it is unanswered, a lost peer dialed again through a path that went
  dead and back, one not back given up on and told, one that left not dialed, the C ABI's;
  ratcast — on real nodes through a UDP path that goes dead (`client/tests/udp_path.h`): a
  member cut off is interrupted, lost, dialed again and back, never left, known by name
  throughout; one gone while away is away by name, then left in time; one that hangs up is
  left at once, never lost; the controller lists a member cut off by name, reconnecting, until
  back. Debug 636 passed; the new tests under TSan clean (librats' own suite, 1113, in
  its release build).
- **7.3 Each heard as the listener likes** ✅ (in part): how loud each member's voice plays on
  this side alone, muted here, kept for the next room. Push-to-talk and sounds as members
  come, go and share put off to stage 8.
  Done so: an `AudioMixer` input has a volume (`set_volume()`, 0 to any, applied as it is
  pulled — a silent one still pulled, so its player keeps its time and its `heard`); `Call`
  keeps a volume for each peer (`set_volume()` / `volume()`), its voice's input set to it as it
  plays and whenever changed, for a peer not yet heard too. The app's controller keeps how each
  member is heard (`setVolume()`, 0 to 200 %, `setMutedHere()`, the volume kept under it) by peer
  id in the settings, the members' rows saying both (`volume`, `mutedHere`); a click on a name
  opens a slider, Mute for me and Reset, and a row says "60%" or "off for you". Who speaks is
  seen as before, and the others are told nothing. A member is known by peer id, and one who
  makes a room and one who joins a room are two identities (the guest's of 10.4): each kept
  apart. Tested: the mixer's inputs at their volumes (alone and with others, clamped, silent and
  still pulled, below 0 and NaN); a call on real nodes, a voice set silent before it plays yet
  heard speaking, then up and down as it plays, measured at the speaker; two controllers, Bob at
  half as loud and muted at Ann's speaker, still speaking, kept and found by another controller
  on the same settings, nothing kept once back to as he comes; the rows' roles. Debug 582
  passed (the rest skipped for hardware).
  The share's sound too, beside the voices — a film turned down under the talk: `Call`'s
  `set_share_volume()` sets the input of the sound with the pictures watched, whoever's it is,
  as it starts and when changed; the controller's `shareVolume` (0 to 200 %, kept by QML's
  `Settings`), a slider over the share and among full screen's controls. Tested: a call's
  share sound silent from before it plays, then up and down, the voices as they come whatever
  it is; Bob's speaker with Ann's share silent from before the room, then at full and half.
- **7.4 Active speaker and a grid** ✅: the cameras a grid, whoever speaks marked or made larger;
  last-N — only the cameras of the last N to speak received, the rest a name — once rooms pass
  five or six.
  Done so: `CallPlayback::most_cameras` (0: every one) — past it, the cameras of the last to
  speak play and the rest are not received (only what plays is). Who that is, `choose_cameras()`
  (`camera_choice.h`): the most recently heard (a voice's `AudioPlayerStats::heard`), a camera
  shown keeping its place against one that never spoke, and for `kKeepCamera` (2 s) after its
  member last did — two talking at once, the one shown stays, and nothing flickers; ties as
  offered, by peer id. `Call` looks a few times a second (a thread of its own, run while cameras
  are limited, stopped first as it hangs up), a camera offered while there is room plays at once;
  one let go is `ended`, its place's `playing`; `Call::cameras()` says whose play. The app:
  `CallController::kMostCameras` = 6 (a room of seven sees all), each member's `cameraShown`,
  `cameras` the shown; the stage without a share a grid of everyone — a tile a member and one
  for this side, its camera or its name's first letter ("camera hidden" for one on and not
  shown), ringed green while it speaks, as many columns as make the tiles largest; with a share,
  the cameras shown in a column beside it, as before. Not here: made larger — the speaker is
  ringed, the grid stays even; a room's cameras come at one size each, a tile larger only scaled
  (simulcast, 5.4, is a share's). Tested: the choice (all when few, the last to speak, the first offered while
  nobody speaks, kept against the silent and through the moment, taken by one heard past it); a
  call on real nodes showing one camera of two — the first offered, kept against one never heard,
  given up to the other as it speaks (received no more), kept while both speak, back as the other
  stops; two controllers' cameras at one shown, the shown one muted and the other in its place.
- **7.5 Order** (put off to stage 8): the room's maker (its peer id in the link) asks a member to mute, sends one
  out and keeps them out — each member drops them — and invites that let in only who has one;
  who keeps order when the maker leaves. First of it, a room's key: today a member is anyone
  connected but a server (`Call`'s `joined`, `entitled` — `FrameKey` included), and a
  `rats://PEER-ID` link is the maker's lasting identity, the same for every room it makes, its
  members' addresses found in the DHT by anyone who knows that id. A link `rats://ROOM-ID#SECRET`
  instead — a room id drawn for each room (a lasting one by choice), the meeting key (DHT,
  `Rendezvous`) from both, an address link carrying the secret too — and a peer a member only
  once it has proven the secret (`HMAC(secret, "join" ‖ its id ‖ ours)`: Noise already binds
  the ids, so librats changes nothing), before `joined` and any `FrameKey`, named by no peer
  exchange until then and dropped if it does not in a few seconds.
- **7.6 Rooms past a mesh** (when there are such; put off to stage 8): sound through a server, the top speakers by
  level (5.6's); simulcast (5.4 ✅, a share's: cameras' still at one size); Forward's 64.
- **7.7 Settings** ✅: a place for what the user sets, laid out for more to come; the
  microphone, the speaker and the camera chosen where the defaults will not do; the window
  kept in the tray.
  Done so: the engine lists the devices — `list_audio_inputs()`, `list_audio_outputs()`
  (`AudioDeviceInfo`: an id that lasts from one run to the next, a name), `CameraInfo::id` — and
  opens the one of an id: `AudioCaptureOptions::device` / `AudioOutputOptions::device`, the
  default followed as before with none, and in its place while the one chosen is not there (a
  system sound capture hears what the output of its id plays: the echo of the speaker chosen);
  `CameraOptions::id`, the first camera in its place. On Linux a PipeWire node's name, which
  the stream asks the session manager for (`target.object`), the nodes listed by
  `pipewire::list_nodes()` (`pipewire_registry.h`, the cameras' lister made general); on
  Windows an endpoint's id from MMDevice's enumerator, activated by it (`IMMDevice::Activate`,
  a loopback too), and a camera's symbolic link. `SwitchableOutput`: an output whose device
  changes while it plays, the one before stopped and the same pull started on the next. The
  app: `CallController`'s `microphoneDevice`, `speakerDevice`, `cameraDevice` ("" the default),
  kept in the settings (`devices/<device>/id` and `name`) and chosen among `listDevices()`'s
  (one chosen and not there listed as it was, `missing`); in a room the speaker switched with
  no gap in what plays, the echo captured from it, the microphone and the camera sent anew.
  `SettingsDialog.qml` (a section a page: Devices, Network — the server, moved from the
  start — and Window), on a button on the start and in the room; the window minimized or
  closed to the tray if set (Qt Labs Platform's `SystemTrayIcon`, kept by QML's `Settings`): its
  icon shows it again, its menu mutes, leaves and quits (Qt closes the windows to quit: closing
  then closes). Not here: minimized to the tray on Wayland, which never tells a window it was
  minimized (closed to it works there); devices as they come and go told without a look
  (the dialog looks as it opens, and on "Look again").
  Tested: on PipeWire, against stand-in devices (a source sending a tone, a sink hearing),
  each listed with the system's own, a microphone chosen heard rather than the default,
  speakers chosen played to and what they play heard, one not there the default; a camera
  chosen by its id whatever its node; on Windows the endpoints listed, one played to and one
  heard (one not there, the default); `SwitchableOutput` by hand (what plays goes on to the
  next, a switch while stopped waits for the start, one of another format or that will not
  start leaves the one before playing, the device's end heard); the controller's choices
  listed, kept for the next run (one gone listed as it was) and opened, and in a room the
  headset played on at once with the echo from it, the microphone and the camera opened anew,
  heard and seen as before.

Closed with every test passing (682), on what a room of friends needs: the done-when's last
part, the room's maker sending one out, went with 7.5. Left for later, in stage 8:
- 7.3: push-to-talk; sounds as members come, go and share.
- 7.5: order — a room's key (a secret in the link, proven before a peer is a member), the
  maker muting a member, sending one out and keeping them out, invites that let in only who has
  one.
- 7.6: rooms past a mesh — sound through a server, the top speakers by level, cameras in layers
  (a share's are, 5.4), more than `Forward`'s 64.

### Stage 12 — Getting through

A room met by a link, over the internet, as people use it: someone switches a VPN on, a laptop
goes from Wi-Fi to a phone, an ISP hands out another address — and the call goes on; the
servers that help members meet and carry what no punch gets through found without anyone
typing them in, and many of them; joining in a second or two, and showing what it is doing
meanwhile. *Done when* a member's address changing mid-call costs a few seconds, not a minute;
a room is met at a server nobody named, the same one for every member; and joining says where
it is.

- **12.1 A link that holds as a member moves** ✅: a member whose address changes keeps its
  server connection (librats' migration) but lost its straight links to members behind NATs of
  their own until they timed out, 45 s, and were dialed again (7.2) — 58 s without a picture
  measured. Now (librats L23): the server, seeing a registered member move, tells the others
  where it is now and it where they are (Moved); both dial; a link that still does not answer
  1 s on is replaced by a circuit through the server, held beside the dead link as its standby
  and taking over from it at both ends, with no member lost; a member whose link to another goes
  dead speaks to its servers at once, which is how they see it moved; and the app's
  `lost_after` is 15 s (`CallController::kLostAfter`), not 45. `bench/nat.py --move S`
  (`--mover`) changes a NAT's address mid-run. Measured (`docs/bench.md`, "A peer that
  moves"): 2–3 s without a picture between two cone NATs, against 58; 0 through the server, as
  before. Met by address with no server (`--no-server`: the sender's port forwarded): the viewer
  moving costs nothing (its link follows it), the sender moving is never got over — nothing
  says where it went; the same before as after. Tested in librats: the standby at both ends over a link cut both ways and one way,
  one that answers kept and the standby closed in time, one gone with its peer; the server's
  Moved; a moved peer dialed though connected, relayed only if its link is dead; a dead link
  re-registering; a circuit replacing a dead direct link end to end; the peer table's two new
  rules. Left: the circuit is not given up for a direct link afterwards within a run (the NAT
  state that blocks the dials outlives it); without a server, the DHT's 10 s rounds are all a
  move has.
- **12.2 Servers that know each other** ✅: a server announces itself in the DHT under the
  protocol's key of servers (`ratcast-server --announce`, off by default as relaying spends its
  owner's bandwidth; `servers_key()`: "ratcast/0/servers"), connects to the others found there
  and tells each call it helps of them (librats L24: Rendezvous' Servers, as the call connects
  and as it registers again once another came). A call keeps what it is told in its data
  directory (`KnownServers`, the file `servers`: the most lately told of first, 64 at most, one
  not told of for 30 days forgotten), after the list the build carries (`RATCAST_SERVERS`,
  "degitx.com"); `Call::known_servers()`. Nothing waits for the DHT: a call starts from what it
  has, and learns more from any server it meets. Tested: three servers in a DHT of their own
  find each other and a call is told of the two it is not at (`server_tests`); Rendezvous'
  Servers, once, never of the peer itself, from a server alone; the list kept, aged, capped and
  read past a bad line; a call keeping what it is told for the next. Left: the list is not used
  to meet yet (12.3); a server is known by the address it is seen at, so the build's
  `degitx.com` and its IP are two entries until 12.3 resolves them.
- **12.3 The room's server, the same for all** ✅: of the servers a member knows (12.2), the
  first two by a hash of the room's key and each server's IP (librats L25: rendezvous hashing,
  one server by IP), registered with both — two members whose lists differ by a server each
  still meet (`CallConfig::chosen_servers`, the app's `kChosenServers`; the creator and a guest
  keep one list, `CallConfig::known_servers_file`). And a link names the servers a room is met
  at that a member may not know of — `rats://PEER-ID?via=HOST[:PORT]` (`RatsLink`,
  `parse_rats_link()`): the ones the maker named (the app's setting, the tools' `--server`) go
  into its invites, and whoever joins by one meets there too and names them on; the app's and
  the tools' links take them. Tested: the same choice whatever the order, the keys spread
  evenly over the servers, one by IP, two lists that differ in part sharing a server for every
  key; nodes and two calls that named no server meeting at the one they chose; an invite naming
  the room's server, a guest joining by it meeting there and naming it on; the app joining by a
  link's server. Left: weights (a server's capacity in its Hello: compatible, see L25); a
  chosen server that does not answer is not swapped for the next (the second chosen covers
  it); a dual-stack server told of at its IPv6 address by one server and its IPv4 by another is
  two to the hash.
- **12.4 Joining seen**: what the joining screen says while it lasts — servers, found, through
  the server — and a hint when nobody is found.
- Later: servers trusted by key and a guard against one who runs many (Sybil), a room's key
  (7.5) making the hash unguessable; connections to a server or two made as the app opens.

### Stage 13 — Android

The app on Android phones and tablets: a share watched first — the main use, and the shortest
way to a package — then talking, the camera and the screen shared. The layers below the app
build for Android as they are: librats already does (its logger to logcat, `ifaddrs` for old
APIs), libratcast and the client are plain C++. What is new is the engine's backends
(`engine/src/android/`, on the NDK's C APIs: AAudio, `AMediaCodec`, Camera2, `AImageReader`), a
little Java for what the NDK does not reach — the screen's consent, other applications' sound,
the foreground service — kept in the engine and handed the JavaVM and the application's
context at start (`ratcast::android::attach()`), so that nothing of it needs Qt, and the app
laid out for touch. Android 10 (API 29) at least, for AudioPlaybackCapture; arm64-v8a first.
*Done when* a phone joins a room by a `rats://` link and watches a share smoothly, talks with
the others with its echo cancelled, and shares its own screen with its applications' sound to
a desktop, the call held while the app is in the background.

- **13.1 The build** — in part: the `android` preset (the NDK's toolchain under vcpkg's,
  `arm64-android-release`: FFmpeg a shared library as LGPL wants, Opus and WebRTC
  AudioProcessing — its overlay port built for Android unchanged — static), everything below
  the app building unchanged; the tests run on a device by ctest through
  `cmake/android-run.cmake` (the build's `CMAKE_CROSSCOMPILING_EMULATOR`: each program
  stripped and pushed, with libc++ and FFmpeg's libraries, when it changed), 548 of them
  passing on an Android 13 device (the video ones on MediaCodec's encoders since 13.5). The engine's
  sound already on AAudio (from 13.2/13.3: playback and the microphone, their tests on a
  device). `android-app` builds the app with Qt for Android into an APK
  (`app/android/AndroidManifest.xml`; the data directory in the application's own storage).
  Left: a CI job that builds it and runs the tests on an emulator.
- **13.2 Watching** — in part: sound out through AAudio (`engine/src/android/aaudio.cpp`: a
  low-latency callback stream, the time the sound will be heard from
  `AAudioStream_getTimestamp()`, opened again when the default device changes); pictures
  decoded by MediaCodec (`mediacodec_decoder.cpp`, tried before FFmpeg by
  `open_video_decoder()`): the hardware decoder only — the system's software ones do no
  better than FFmpeg's — and Qualcomm's `.low_latency` component of it where there is one,
  low latency and decode-order output asked for, read in byte buffers by the layout the
  output format describes (`image-data`, Android's MediaImage2) and copied into a pooled NV12
  picture, its colour from the format (the BT.709-primaries-with-BT.601-matrix pair the
  engine's encoders signal for SD comes wrapped, as 86); `decode()` waits for the picture of
  the frame it was given, longer for the first. Measured on an Android 13 device (Qualcomm
  QCS5430), a desktop's 1080p60 pattern: H.264 in hardware 58 fps, 12.5 ms in the decoder and
  2 ms to copy a picture, against 21 fps for AV1 in dav1d (16 ms a picture, the processors
  at 180 %). The app watches: `VideoView` draws on Qt's OpenGL ES backend as it is; a
  `rats://` link opens the app and joins (an intent filter; Qt hands the URL to
  `QDesktopServices`' handler, `app/src/main.cpp`), cold or while it runs; the screen kept on
  by a wake lock (`screen_awake.cpp`, through `ratcast::android::attach()`: the Java VM and
  the Context the app gives the engine as it starts); the data directory in the application's
  own storage; the updater off (`RATCAST_UPDATES` is the release packages'). A share coded in
  what its viewers decode as it comes: each side's Presence says which video codecs it decodes
  so (`Presence::decodes`, from `live_video_decoders()`: on Android its hardware's, elsewhere
  every one there is a decoder for; told by a `Call` that plays pictures from the start), and
  `VideoPublisher` codes in the configured codec while its viewers (`MediaSession::viewers()`)
  all decode it, otherwise in the first of AV1, H.265 and H.264 they all do
  (`codec_for_viewers()`), looked at with each keyframe — a viewer joining asks for one — and
  every second, a new encoder with a keyframe when it changes; a codec no encoder opens for is
  passed over; a viewer that says nothing (a server) holds it to nothing; `--encoder` or
  `follow_viewers = false` keep it. A desktop sharing to the Android device above went from
  av1_nvenc to hevc_nvenc as it joined: 60 fps in its hardware, against 21 in dav1d. On a phone
  (Snapdragon 732G, Android 13) the same: AV1's first picture in dav1d, H.265 from 0.3 s on in
  its hardware (an OMX component, no low-latency one), 59 fps, 11.7 ms in the decoder. AAudio
  there starts a stream some 140 ms after its first pulls, and stamps the first after that
  seconds in the past: a stamp that puts a pull's play time before now is not taken. Left:
  a viewer back under the same id after its process was killed, not having left, gets the
  pictures again but not the sound with them (left and joined again, both); viewers behind a forwarder (a server) are not seen by the sender; pictures handed out
  while the decoder works on the next (one waited for at a time caps 1080p at ~69 fps here).
- **13.3 Talking** — in part: a call's sound is voice communication's (`call` in
  `AudioCaptureOptions` / `AudioOutputOptions`, set by the app: the microphone through AAudio's
  voice-communication preset, which puts the platform's echo canceller and noise suppressor on
  it, the sound out with the voice-communication usage; elsewhere the flag does nothing), the
  AudioProcessor still hearing the speaker as on desktops (Android gives no other
  application's sound to cancel). `RECORD_AUDIO` asked for through Qt's `QPermission` as a
  room starts (`CallController::Environment::ask_microphone`; refused, the room goes on
  unheard, with a notice). While in a room the system is told of the call (`enter_call()`,
  `ratcast/engine/in_call.h`; Java of the engine's own, `engine/src/android/java`, built into
  the app's package): the audio mode a call's, its sound to a headset where one is connected
  and to the loudspeaker otherwise (`setCommunicationDevice()`, following headsets as they
  come and go; before Android 12 the speakerphone) — or to the output the user chose in the
  settings, of those a call can go to (`list_audio_outputs()`, `android/call_route.h`: the
  loudspeaker, the earpiece, a headset; by kind, Android telling no Bluetooth headset's name
  without `BLUETOOTH_CONNECT`), while it is there —, audio focus held, and a foreground
  service (`CallService`, its notification opening the app) of the media-playback type and,
  once the microphone is allowed, the microphone's: the voice heard with the app in the
  background, all of it given back as the room is left. On the Android 13 device a call's
  sound goes Qualcomm's VoIP way (48 kHz, stereo, the loudspeaker's voice tuning) and the
  microphone with the platform's canceller and suppressor on it, heard behind another
  application; on the phone the system's dialog asks for the microphone, and it is heard with
  the launcher in front. The network followed as it moves (12.1): netlink's route socket is closed to
  applications, so librats' NetworkMonitor polls the addresses every 5 s there. Left: the
  platform's canceller against WebRTC's on phones (both run now), the earpiece as a choice
  (13.7), a Bluetooth headset's microphone before Android 12 (SCO), notifications' leave
  (`POST_NOTIFICATIONS`, Android 13: without it the service's notification is not shown).
- **13.4 Camera** — done: Camera2 through the NDK (`engine/src/android/camera_capture.cpp`):
  the cameras that make pictures as cameras do listed, front ones first (a call's camera),
  named "Front camera" and "Back camera", their node a hash of the camera id; the largest
  YUV_420_888 size no larger than asked at 15 a second or more, the auto-exposure's range with
  the most pictures up to the rate asked, the preview template; pictures through an
  `AImageReader`, on its thread, turned upright in one pass by the sensor's orientation and the
  display's rotation (looked at twice a second) into NV12 or I420 by their row and pixel steps
  (`camera_picture.h`, tested on its own), BT.601 at full range, stamped by boot time where
  the camera says so. Taken away, the capture ends; failing, it fails. `CAMERA` asked for
  through `QPermission` as the camera is turned on (`Environment::ask_camera`; a camera on
  before the room is asked for once the microphone is answered: Android asks one at a time),
  and the foreground service then of the camera's type too, so that it is seen with the app in
  the background. The app offers the camera on Android and, with more than one, "Switch
  camera" in the room's menu (the next listed). With no encoder for a codec, a publisher
  passes it over for the next (`codec_for_viewers()`: of AV1, H.265 and H.264, the first with
  one where the viewers decode none alike): on Android, AV1 has none, and H.265 is MediaCodec's
  (13.5). On the phone (Snapdragon 732G): 640 x 480, 30 a second, turned to 480 x 640,
  both cameras seen on a desktop, the back one with the app in the background. MIUI opens a
  camera to a process under `adb shell`, gives it no pictures and may hang closing it, so the
  capture test runs outside an application only when asked (`RATCAST_TEST_CAMERA`). The
  sender's own camera is shown as a mirror shows one, all but a back one (`CameraInfo::facing`,
  `CallController::cameraMirrored`): that one as it sees, as the others do.
- **13.5 Sharing the screen** — done: MediaProjection, only Java's
  (`engine/src/android/java/ratcast/engine/ScreenShare.java`; `android/projection.h`): the
  system's dialog asks each time, shown by an activity of the engine's own over the app
  (`ScreenConsent`, translucent, kept through a turn), its answer waited for off the GUI thread
  as the desktop's dialogs are (the room's `Choosing…`, a cancel closing it); allowed, the
  foreground service is made a projection's first — Android makes no projection otherwise —
  then the projection (`CallService` held by what needs it, the call and the share, each
  `hold()`/`release()`, stopped once nothing does). The screen is mirrored into a VirtualDisplay
  drawing into an `AImageReader` of RGBA (`engine/src/android/screen_capture.cpp`), no larger
  than 1920 on its long side (a phone's 1080 x 2400 as 864 x 1920), each picture converted as
  it comes (`convert_frame()` reads RGBA as BGRA's loops with red and blue traded); the screen
  turned is looked for twice a second and mirrored into a reader of the turned size, the
  display resized (Android 14 makes one display a projection); a reader is deleted only once no
  callback of its is at work — deleting holds its lock until its callbacks' thread is over, and
  a callback reading a picture waits for that lock, which hung the first turn (the camera had the
  same, fixed with it). The projection stopped ends the capture with success. What the other
  applications play: an AudioRecord of the projection's (AudioPlaybackCapture; media, games and
  the unknown, this process left out by its uid, a call's voices never heard), opened beside the
  screen (`android/playback_capture.h`: `Applications` takes the projection the screen holds,
  `Projection::current()`) and read 10 ms at a time on its own thread; it needs RECORD_AUDIO,
  and without it the app shares the screen alone. Encoded by MediaCodec on its own API
  (`android/mediacodec_encoder.h`, the table's `h264_mediacodec` and `hevc_mediacodec`):
  the hardware's encoder only, each picture copied into its buffer as its input format lays
  it out (`android/mediacodec.h`, shared with the decoder) and its frame waited for, constant
  bitrate, no B-frames, Android 11's latency key and Qualcomm's low-latency one, keyframes
  only on `request-sync`, the bitrate changed in flight (`video-bitrate`), the parameter sets
  put ahead of each keyframe; the codec tests pass on it. The app offers the screen in the
  room's menu on Android ("Share the screen"; never a window). On the phone (Snapdragon 732G,
  Android 13): 864 x 1920 in H.265 to a desktop at 8 Mbit/s (decoded there in 2–10 ms),
  with what the applications play; turned to its side and back six times, each followed in
  half a second with an encoder of the new size; shared with the app in the background and
  the screen locked; stopped from the app, by leaving, and refused in the dialog, the display
  and the service let go each time. `bench_codec` there: MediaCodec takes 25–27 ms a picture
  at 720p as at 1080p — the latency of its OMX encoder, not its speed — so a picture waited for
  at a time holds the screen to some 37 a second; on the Android 13 panel's encoders (Codec2)
  12.5 ms at 720p, 17 ms at 1080p. Left: on encoders as slow to answer, a picture in flight
  while the next is taken (one frame's latency for the rate; the last held until the next
  comes or a flush); a single application where Android 14 QPR2 offers it is shared as the
  system draws it, its own size not followed (`onCapturedContentResize`); the app's own stats
  and events wait while it is in the background (Qt's GUI thread is paused there).
- **13.6 The GPU path** — done: pictures in Android's GPU memory, `AHardwareBuffer`s
  (`GpuApi::HardwareBuffer`; `engine/src/android/hardware_picture.h`), each held with the
  `AImage` that gives it back to its reader for as long as any copy of the frame lives, the
  reader with it; read by the CPU only for what does not draw them (through the image, which
  finds the planes of a vendor's format — Qualcomm's decoders render in their own NV12, whose
  buffer locked shows one plane). The screen, GPU pictures asked for (`gpu`, as the app and
  `ratcast-send` ask): RGBA buffers handed out as the VirtualDisplay draws them, nothing
  converted; a reader's callbacks reach the capture through a link of the reader's own, cut
  before the reader is let go of, as a picture may keep it past the capture.
  MediaCodec's encoder opened for that device takes its pictures through its input surface
  (`android/surface_drawer.h`: an EGL context of its own, OpenGL ES 3, each picture drawn
  over the surface through an EGLImage of its buffer, stamped with its time; one in memory
  drawn from its planes by the picture's matrix), and turns the RGB into YUV itself: by
  BT.601's matrix whatever the format asks — Qualcomm's OMX encoders and the panel's Codec2
  alike — and at full range while signalling limited, so BT.601 at limited range is asked for
  and signalled there, which the tests check against `convert_frame()`'s colours. Decoded
  pictures, asked for (`VideoDecoderConfig::gpu`, `VideoPlayerConfig::gpu`, set by the app),
  rendered by MediaCodec into an `AImageReader`'s surface, each taken there as its frame comes
  out; `VideoView` draws them where they are on Qt's OpenGL ES (an external texture of Qt's
  made, the buffer's EGLImage bound to it, `external_gles.frag`'s `samplerExternalOES` in
  qsb's place for GLSL ES — the GPU turning YUV into colour by what the decoder says of it),
  the picture before kept a frame for the GPU still drawing from it; on any other backend
  read out first. On the phone (Snapdragon 732G): its screen to a desktop in H.265 through
  the surface, 864 x 1920, upright and in its colours, the screen's 58 pictures a second
  reaching the encoder and its 27 ms holding it to 38 as before; a desktop's 1080p60 pattern
  watched at 60 a second, 15 ms in the decoder, full screen on its side as well, the
  process's EGL memory the same over minutes. `bench_codec` (a second decoder, asked for GPU
  pictures, beside the first): 1080p H.265 20.8 ms a picture against 37.1 with the copy out,
  H.264 16.8 against 32.9, 720p 12.9 and 11.3 against 16.8 and 15.3. Left: Qt's Vulkan
  backend on Android draws a copy (Qt picks OpenGL ES there unless told); a full-range share
  drawn into a surface goes at limited range.
- **13.7 The app for touch** — in part: `Main.qml` in one column when narrow (under 720 wide:
  a phone held upright, or a window as narrow) — the share as wide as the screen with its
  buttons and the sound under it, the cameras in a strip below, the members under that (the
  first invite only, the others on asking), chat and stats over the room, and along the
  bottom mute, the call's quality, chat, leave and a menu of the rest (deafen, the camera,
  sharing, stats, settings); the settings' sections as tabs. Sizes there are bound, not
  anchors let go: an anchor taken away leaves the size it gave. On Android: Back steps out
  of full screen, the chat and the stats, and in a room sends the app behind
  (`moveTaskToBack`, `app/src/main.cpp`: a window cannot be minimized there), the room
  going on; a share full screen turns the phone on its side (sensor landscape), and back
  after; a touch brings full screen's controls as the mouse does; the chat's box not
  focused as it opens, the keyboard not covering what was said; what Android has none of
  (a window to share, a folder to open, a tray) not offered. The release
  packages an APK (`release.yml`'s `android` job: the `android-app` preset as a release,
  aligned and signed by apksigner with the key in the repository's secrets, or one made for
  the run; checked for the app on arm64 at API 29, every library its libraries link, FFmpeg
  LGPL with its codecs, the engine's Java), offered by the website and README; no updater,
  Android installs a newer APK over the old. Left: a link handed to Android's share sheet,
  edge to edge on Android 15 (Qt's safe areas).

### Stage 14 — People ✅

People who know each other found again without a link each time: one person on all their
devices, friends added once, seen online and called with a ring. No server beyond stage 12's,
no account: the first run asks a name and an avatar. *Done when* Ann adds Bob by a link opened
in a messenger, each sees the other online, Ann rings Bob and he answers on one of his
devices, and Ann's phone, added by a QR code from her PC, is Ann to Bob.

- **14.1 A person and their devices** ✅: a person's key (Ed25519; a small vendored library,
  Monocypher, CC0 / BSD-2) in the data directory; each device the librats node it is today,
  under a certificate the person's key signs. Shown as a name, an avatar and a tag of the key
  (`Ann · 4F2K`): names are not unique. A device added from another by a QR code, which hands
  over the key and the person's list of friends and groups, synced as two of their
  devices meet. Backup: the key in a file. Today's identity becomes the first device.
  Done so: `identity.h` — `PersonKey` (Monocypher's EdDSA, Ed25519 over BLAKE2b, in
  `external/monocypher`; kept as `person.key`, one broken never replaced), `Certificate` (a
  node's peer id and when, signed), `IdentityCard` (a certificate and the person's room secret,
  told in a call's presence: `Presence::identity`, bytes libratcast passes on unread, appended
  to its wire message as a later field), `PersonId::tag()` (four characters of Crockford's
  base32 of the key's hash). Every node of a device — a room's maker, a guest, the home node —
  is the person's by its card (`CallConfig::identity`, `Call::identity()`). Later a room's node
  became one of a moment: a peer id of its own each room and nothing kept, so that no room is
  tied to another by it (the data folder holds the person's and the home node's alone;
  `forget_rooms_nodes()` takes away what rooms' nodes kept before), its DHT started from the
  home node's contacts (`CallConfig::dht_seed_dir`, `People::home_dir()`; librats'
  `DhtDiscovery::Config::seed_dir`: another node's table read for its contacts, never its id). The home node
  (`people.h`, `People`): a librats node of its own in the data directory's `home`, up while the
  app runs, met at servers under keys only the right peers work out — the person's link's and
  room secret's (a MAC of the person under each), their devices' (of the key's secret), a
  device link's — which `Rendezvous::set_keys()` changes as it runs (librats; a server keeps 16
  keys a peer now, 4 before, and an older one keeps the first: the person's own are first). What
  the person knows — name, friends, requests both ways, the secrets — is `people.json`, merged
  between their devices as they meet, whatever changed last winning. A device link
  (`https://ratcast.app/d/#PERSON.SECRET`, 10 minutes, a QR code — qrcodegen, MIT, in
  `external/qrcodegen` — for a phone's camera, whose App Link opens the app) opened on another
  device has it prove the secret; the user is asked, and allowed, the key and the book go over
  Noise. Backup: the key and the book in a text file, restored in place. The app:
  `PeopleController` (Ratcast.Call), the name the person's on every device, the settings' "You"
  (name and tag, a device added or this one made another's, backup and restore); an avatar is
  a letter on a colour of the tag. Tested: keys, MACs, base64url, certificates and cards, cut and
  tampered; presence's identity on the wire; a call's card checked against its peer; a device
  that becomes its person, refused, or whose link was taken back; devices kept alike; a backup
  restored. Left: pictures for avatars; a device revoked; the person's key rotated.
- **14.2 Links that open the app** — rooms' ✅: `https://ratcast.app/u/#…` (a person), `/g/#…`
  (a group), `/r/#…` (a room) — clickable in every messenger, which `rats://` is not. What
  follows `#` never reaches a server: the static page reads it in an effect, opens `rats://…`
  and offers the download to one without the app. Android App Links; `rats://` links keep
  working.
  Done so, for rooms: `to_web_link()` (`rats_url.h`), the rats:// link without its scheme after
  `https://ratcast.app/r/#`, which `parse_rats_link()` takes as it takes rats:// (escaped or
  not; the site's www., http, `/r` too); the app's invites are web links, its field and its
  command line take both. The website's `/r/` (`Opener.tsx`, prerendered without the link, kept
  from search engines): opens `rats://` at once, a button to again, the download, the rats://
  link to copy. The app (`app/src/links.h`): on Android a second intent filter, the site's
  `/r/` with `autoVerify`, its https links handed to the window and every other the app opens
  (the chat's) on to the browser; on macOS the bundle's `CFBundleURLTypes`, the link a
  `QFileOpenEvent`; on Windows `rats://` registered for the user as the app starts (a release
  package takes it over, another build keeps one whose program is there), on Linux the desktop
  entry's `MimeType` and, for an AppImage, an entry of its own made the default by `xdg-mime`.
  A link the system starts a second process with on Windows and Linux is handed to the one
  running with the same data folder (`SingleInstance`, a local socket), which joins it and
  comes to the front; started with no link, or in a room already, the new process ends all
  the same — one app to a person, never them twice in a room — a link to that room bringing
  the window up, one to another asking whether to leave for it. Tested: the web links both ways, as messengers hand them on, and what is
  none; the controller's invites; on Windows by hand — the scheme registered, a link opened by
  the system joined, one given to a second process taken by the first. A room's rats:// link
  is `rats://r/SECRET` (as a group's is `rats://g/…`), the page opening that: Android and macOS
  hand the app its links as `QUrl`s, which lowercase a host, and a secret in the host's place
  came lowercased — a link to no room, or to another; `rats://SECRET` is taken still, and the
  web link is as it was (`/r/#SECRET`). Left: the fingerprints in the site's
  `/.well-known/assetlinks.json` (`website/public/`; the SHA-256 of the key Play signs with and
  of release.yml's, which needs the `ANDROID_KEYSTORE` secret: without it each release's APK has
  a key of its own): until they are there, Android opens
  the page, whose button opens the app; QR codes; macOS, Linux and Android tried by hand.
- **14.3 Friends** ✅: a personal link (the person's key and a secret, reset at will) opened sends
  a request, shown on the other's devices: accept or decline; Add friend at a member's name in
  a room too. Until accepted nothing reaches but the request: no ringing by strangers.
  Done so: `https://ratcast.app/u/#PERSON.SECRET` (`parse_person_link()`, `rats://u/…`; the
  site's `/u/` and `/d/` the room's page made general, `Opener.tsx`). Whoever opens it registers
  under the person's key for it and, meeting their home node, sends a proof of the secret (a
  MAC of both peer ids); a request from a room is the same with the room secret of the member's
  card. A request waits on the asker's devices until both are online; accepted, the two share a
  secret (for 14.4), and two who asked each other are friends with one (the lower key's).
  Declined, the asker is told; a link reset refuses the old secret from then on. The app: the
  friends beside the start (narrow, in a drawer): one's link copied or as a QR code and made
  anew, a friend's link to add, the requests both ways, the friends; a link opened or pasted —
  a person's asks, a device's asks first — wherever; in a room each member's tag beside the
  name, a friend marked, Add friend in the member's popup, and how loud a member is heard kept
  for their person, whichever node or room they come in. Tested: asked by link and accepted,
  kept the next run, a request that waits for the other to come online, declined and told, a
  reset link refused, asked from a room, asked both ways at once; on the controller, a member's
  tag, asked and a friend, heard as set in the next room from another node.
- **14.3b With no server** ✅: what 14.1 and 14.3 do at a server, done through the DHT as well,
  so that a person's link, a device link and their devices keeping alike work where no server
  is reached — the same steps, only slower (a search every half minute, where a server
  introduces at once). Done so: the home node runs a `DhtDiscovery` of its own beside its
  `Rendezvous`, under the same keys, which it changes as they do (librats, L27): each both
  announced and searched, at both ends — the person's own (their link's, their room secret's,
  their devices', a device link made here) and those of others (an outgoing request's, a
  device link opened here) alike. Not the asker searching alone and the one asked announcing
  alone: two behind NATs get through only by dialing each other at once (L21), so each must
  find the other. The router asked to forward a port (UPnP, NAT-PMP), STUN
  asked where the node is seen; two behind NATs that map a port per peer still never meet so
  (no relay without a server). An outgoing request now says whether a device of theirs was
  told (`FriendRequest::delivered`): "looking for them…" until then, "waiting for them to
  accept" after. Tested: asked by link and accepted, a request that waits for the other to come
  online, a device that becomes its person and keeps alike — all with no server, over a DHT of
  the test's own. Left: a LAN with no internet (mDNS, keyed so as not to tell strangers on
  it who is there).
- **14.4 Presence** ✅: online, or in a room, seen by friends — each device registered under its
  person's presence key, friends' watched (librats: L26). Done so: a presence secret of the
  person's key (the same on each of their devices, no new state), told to a friend as they
  become one and whenever their home nodes meet (Presence, on the people channel), kept with
  the friend in what is known and so on the person's other devices; under it two keys, online
  and in a room, each device registered at the servers under the first while it runs and the
  second while `People::set_in_room()` says so (the call controller, as it enters a room and
  leaves); every friend's two watched (`Rendezvous::set_watched()`), `Friend::online` and
  `in_room` read from the counts — a friend met counted online too, all there is with no
  server: the DHT has nothing to watch with. The app: a dot on a friend's avatar, "online", "in
  a room" or "offline" under the name, those in a room first. Tested: two friends seeing each
  other online, one gone and back seen at the server without meeting, in a room and out, and a
  device that became the person seeing the friends at once. Left: a friend removed still holds
  the secret and may watch (a new one given to the rest: with revocation, below); friends from
  before this see each other once their home nodes meet.
- **14.5 Ringing** ✅: a call to a friend a room of two, rung on each of their devices online,
  stopped on the others once answered on one; declined or missed told back. On Android only
  while the app runs (pushes are 16's).
  Done so: each device registered under its person's ring key as well (of the presence
  secret, apart from the online key, so that a caller is not counted there), which the caller
  registers under while it rings: the server introduces its home node to every device of
  theirs online, each told of the ring on the people channel (Ring: an id and the room's
  link, inside Noise). One answers (Rung, to the caller and to the person's other devices,
  which stop); the caller tells the rest to stop as well (Unring: hung up, missed, answered
  elsewhere), and a timer on the home node makes an unanswered ring Missed on both sides
  (`PeopleConfig::ring_for`, 45 s; where it is rung, 5 s more). `People::ring()`,
  `hang_up()`, `answer()`, `rings()`, `PeopleHandlers::rung` / `ring_ended`. The app: a call
  button beside a friend online, which makes a room if there is none and rings to its first
  invite; "Calling Ann…" in the room, with a button to stop; a friend's ring a dialog (the
  window flashed), answered by leaving the room one is in and joining theirs; declined, not
  answered, missed told as the room's notice; leaving the room stops the ring. Tested: a
  friend rung on two devices, met only for it, answered on one — the caller told, the other
  stopped; declined, missed and taken back told on both sides; no friend and no room not
  rung; on the controllers, a ring that makes the room and is answered into it. Left: a ring's
  sound; with no server, only a device met already is rung.

Later: direct messages kept between calls, statuses (idle, do not disturb), blocking, device
revocation.

### Stage 15 — Groups

A room that lasts: friends who meet often keep one, joined once by its link. A group is meant
to grow into a community as Discord's servers are — channels, roles, history, moderation —
when one is wanted; none of that is built now, but the group is laid out so that it comes as
more of the same, with no group moved or remade. *Done when* four join a group by one link,
see from the list who is in it now and join with a click, and the link reset keeps out one who
had the old.

- **15.1 A group**: a room with a name and a lasting link (`ratcast.app/g/#…`: an id and a
  secret — 7.5's room key, proven before a peer is a member, before `joined` and any
  `FrameKey`), kept with its members by each member's devices; its maker resets the link at
  will (the old refused, members kept). Laid out for a community:
  - the group's id is a key of its own, the maker's: whatever changes the group is signed by
    one allowed to (the maker alone for now; roles later say who else);
  - its state is a log of signed changes (`{type, version, data}`: named, link reset, joined,
    left), held by every member and caught up as members meet; a change of a type a member
    does not know is kept and passed on, not shown — channels, roles and bans come as new
    types, and apps of both kinds share a group;
  - its room is its channel 0: the meeting key comes from the group and a channel id
    (`main`), so another voice channel is another id;
  - a link reset is a new epoch of the secret, given to every member — what a ban will be,
    given to all but one;
  - a member is a person (14.1's key), not a device: what is kept of members, and roles later,
    is by person.

  Done: `group.h` — `GroupId` (the public key of a key pair
  of a person's kind, kept by the maker with what they know, so that each of their devices may
  change the group), `GroupLink` (`/g/#GROUP.SECRET`, `rats://g/…`; the website's page, the
  App Links, the system's links), `channel()` (a room's secret, of the group's secret and a channel's
  name: never worked out from the id alone), `GroupLog` (changes `{seq, type, version, data}`
  signed by the group's key, in one order everywhere — by seq, then signature, so that two of
  the maker's devices renaming at once agree — those of a type not known kept and passed on;
  Named the one type now). A group's room is a room like any other (`rats_url.h`'s
  `RoomSecret`, of the group's secret and the channel's name: `channel()`), its members met
  under its key: nobody's, whoever comes first, with no peer dialed. So, too, is every room
  the app makes: once, a secret of its own (`RoomSecret::random()`, the link
  `https://ratcast.app/r/#SECRET?via=…`) — the next room another, whoever had this one's link
  kept out of that — where it was the maker's node, its peer id the same from one room to the
  next. Rooms by peer id are the tools' (a sender found through the DHT); links by address
  stay, for a network with no server nor the internet; a link by peer id still opens. A
  friend rung to a group's room is told its name: answering is joining the group. People keeps
  each group with what the person knows (`people.json`, merged across their devices: its
  membership by when it last changed, its log whatever), and its log goes between members as
  their home nodes meet: while a device is in the group's room, or knows nothing of it yet, it
  is registered under the group's key too (of the secret), and those met there prove the
  secret and tell each other their logs, once each, and again as the maker renames — no home
  node kept in touch with every member for nothing. `People::make_group()`, `join_group()`,
  `rename_group()`, `leave_group()`, `groups()`, `set_in_room(in, group)`. Tested: a group's
  link both ways, its keys per channel and secret; a log signed and forged, merged in one
  order, a change of a type not known passed on as it came; a group joined by link caught up
  by its maker in its room, renamed by its maker alone and told, kept across runs; its id with
  a secret guessed told nothing; who is in its room seen from the list and gone; kept, changed
  and left on each of the person's devices; three calls under one key meeting, one under
  another meeting none; on the controllers, a group made and entered, joined by its link into
  the same room, named there, seen from the list.

  The link's reset (`People::reset_group_link()`): a change of its own in the log (Reset: the
  new secret's mark, `secret_mark()`, never the secret, and the members it keeps, by person —
  126 at most), the new secret given to the kept as they meet one who has it (Rekey: a proof
  of the old secret, the new one, the log; taken only if the log's last reset marks it,
  `GroupLog::current()`). Members are known as they meet: each device keeps those that proved
  the secret to it and those they told of (a Group message carries the members its sender
  knows), so the maker keeps whom any member met. Those met as it is reset are given it at
  once; the rest later — each device with the new secret is registered under the group's key
  of the old one and under a key that says it was reset (`reset_key()`, at the servers), which
  every member watches: one with only the old secret, seeing someone there, meets them under
  it and is given the new one if it is kept, told nothing if not. Its room moves with it: those
  in the old one are taken into the new (`CallController`). A member's devices settle on the
  secret the log marks whatever they merged (`GroupEntry::settle()`), so a link of before the
  reset, opened again, changes nothing. Not covered: one who missed two resets (the secret
  before the last alone is met under), one never met by a member before the reset, and with no
  server a member away at the reset (nothing to watch: the DHT has no counts). Tested: the
  reset's change, its mark and the last one standing; a member met given it at once, one away
  given it as they come back, one with the old link alone told nothing, the new link letting
  in, the old one opened again by a member changing nothing; on each of the person's devices;
  on the controllers, two in the room both moved into the new one.
- **15.2 Who is there**: who is in the group's room now and who shares there, seen from the
  list without being in it; a click joins; a notice as someone starts sharing. Inside, the room
  is stage 10's and 7's as they are.
  Done: how many are there (each device watching the room's key at the servers, L26:
  `Group::present`); who they are and who shares (`Group::here`), each device there telling
  the members met that it is — in, sharing, out again (the `Here` message, to a member that
  proved the secret) — and the members outside meeting them for it while the count is not
  nought (their home nodes registered under the group's key then too: a group with nobody in
  its room keeps nobody in touch); a notice as one starts sharing, or is found sharing as met,
  while this device is not there (`PeopleHandlers::shares`: a banner with Join, the window's
  icon flashing, the tray's message when the window is in it); a click joins. Not told: this
  person's own devices in the room (counted, not named), an app of a version before. Tested:
  three members, one in the room and sharing, another coming in, one more joining as she
  shares, all leaving; on the controllers, a member outside told who is in and of her
  share.
- **15.3 The app**: groups listed beside friends (14) on the start page.
  So far: the groups above the friends (`GroupsPanel.qml`), each with how many are in its room
  and a button to join it; a group made by name and entered at once, its link the room's
  invite (copied, or as a QR code), renamed by its maker, left; a group's link opened anywhere
  joins it and its room; the room named after its group; a friend rung from a group's room
  rung into the group. In a room the same list is a button away (a drawer, those asking
  counted on the button), what is watched going on: a friend rung into this room, another
  group's room entered in its place. Being friends is told as it happens, over anything, a
  share full screen too (`PeopleHandlers::friend_news`, `PeopleController::friendNews`): one
  asking, answered from the notice; an answer; this side's own asking.

Later, when a community is wanted, each a new type of change in the same log: text and voice
channels, roles and what they allow, kick and ban (7.5, stage 8), a chat whose history stays
(messages signed by their authors, a log per channel), many members (presence by librats'
PubSub, keepers always on that hold a group's log), the app laid out as Discord's.

### Stage 16 — Accounts (optional)

What only a service always on can give, beside the P2P and never instead of it: a name to be
found by, a phone that rings with the app closed, everything back with every device lost. The
app without signing in is the app after stage 15; the service carries no media and reads
nothing. *Done when* Ann signs in with Google and takes `@anya`, Bob finds her by it, Ann's
phone rings for Bob's call with the app closed, and her new phone, the old one lost, signs in
and has her friends and groups back.

- **16.1 A name**: signing in by OAuth (Google, Apple, GitHub); a unique name (`@anya`) bound to
  the person's key by its signature; found by it as by 14.3's link; `ratcast.app/@anya`.
- **16.2 Pushes**: a device's push token (FCM on Android) kept by the service; a ring for a
  device that is off a push that only wakes the app, shown as a full-screen call.
- **16.3 Backup**: the person's key and list sealed by a passphrase and kept by the service.
- **16.4 The policy**: the privacy policy says what the service keeps (the name, the key, the
  sign-in's subject, push tokens, backups).

Later: a mailbox for what was sent while one was off.
Not decided until reached: who hosts the project's service, how names are kept from abuse.

### Stage 17 — One network of servers

Today each server is an island: two meet through servers only at one they both reach, so the
room picks the same two for everyone by a hash (12.3), the home node registers at every one it
knows, and a server blocked for one member alone is of no use to the rest, who cannot tell.
Friends seen online and rung hang on the build's one server. Wanted: the project's servers know
together who is where, and a member enters by any of them. Members still connect straight to
each other wherever they can. *Done when* two members, each reaching another server only, meet
in a room, see each other online and ring each other; a pair no punch joins is carried by the
server nearest to both that has room; a server stopped mid-call costs those it carried a few
seconds and the others nothing; and a fourth server is taken into use by apps already
installed.

Three things kept apart, that are one choice today:

- **the directory** — who is where, who is online, who is rung: small, the same at every server;
- **the carrying** — relayed connections and forwarded shares: heavy, at one server, chosen by
  how near it is and how loaded;
- **the DHT** — a way of its own to a room, needing none of them, as now.

Whose servers: the project's network is closed. Each of its servers sees the addresses of all
its users and which keys are watched by whom, and a false record of one is told by all, so only
servers the project's list names are in it. A server of one's own (the settings, a link's
`via`) is a network of its own beside it, for rooms and for friends both. A stranger's is met
at only when named so, never learnt of.

- **17.1 Three servers**: `s1`, `s2`, `s3.ratcast.app`, port 7700, at different providers and
  in different regions, in `RATCAST_SERVERS` in place of `degitx.com`. That is enough for more
  than one server to help with the code as it is: every member has the same list, a room is met
  at two of the three, friends at all. `degitx.com` stays up, a name of `s1`'s host, for the
  versions that know no other. And measured before anything below is built: whether a server at
  another address and another provider gets through on a network that blocks `degitx.com` (and
  another port of the same one: a redirect in its firewall, no code). If neither does, it is the
  protocol that is blocked, and no number of servers helps: a transport that passes for HTTPS is
  then the work to weigh, not in this stage.
  Done so far: a server held more people than it was let. Its bounds are options, and higher:
  `--max-keys` 65536 (4096 was some 800 people, five keys each), `--max-peers` 8192 (1024); what
  they turn down is counted (`ServerStats::refused`) and printed under the stats line, where it
  was a friend who looked offline and nothing to say why. In librats: `Node::refused_peers()`,
  `Rendezvous::refused()`, `Relay::refused_circuits()`; and `PeerNetwork::peer_info()`, one peer
  looked up where answering each registration, probe and circuit copied the whole peer table.
  And its log says which servers of its network are connected, a line as one comes or goes,
  and how many devices have the app open, here and in the whole network
  (`Rendezvous::registered_peers()`), one at two servers counted once and nobody remembered.
  Left, on the servers themselves: the other two, `RATCAST_SERVERS` once they answer, and the
  measurement.
- **17.2 The list** ✅ (L28): a server is known by its key (its peer id), not its address, and
  has as many addresses as it likes: names, IPv4, IPv6, ports. `ServerList` (libratcast,
  `servers/`): a text, a version that only grows and a line for each server — its peer id, a word
  for its region, its addresses —, signed by the project's key (Monocypher's EdDSA, as
  `PersonKey`'s). The build carries the public key and one in reserve (`RATCAST_SERVER_KEYS`)
  and the list as it was (`RATCAST_SERVER_LIST`, `libratcast/servers.list`): addresses as well as
  names, so that a blocked or failing DNS does not take every server at once. A newer one,
  properly signed, takes its place and is kept in the data directory (`ServerListStore`, one for
  the whole app), anything else is dropped; it is passed on between nodes on a channel of its own
  (`ServerListExchange`: a server says which version it has, whoever has an older one asks,
  whoever has a newer one gives it), which librats knows nothing of.
  A fourth server is so added with no release: it is started and says its id; the list with it
  in, signed on the maintainer's own machine (`ratcast-server-list sign`; the private key is on
  no server), is put on any one server (`--list FILE`, read again as it changes); the others have
  it within moments, and each app as it next speaks to any of them. One taken out goes the same
  way. What the servers say of a new one unsigned would do as well while all are honest; signed,
  one broken into adds nobody.
  `KnownServers`, `CallConfig::chosen_servers` and `ratcast-server --announce` are gone;
  another's network is a list and a key of its own (`--list-key`). Until there is a signed list, a
  client meets at every server of `RATCAST_SERVERS`. Tested: what is and is not read, altered,
  signed by another, by the reserve key, across line ends; kept, and older than the build's; the
  newer one reaching everyone through a chain of nodes, from a client too.
  Left: the project's own key and list, made as its servers are up.
- **17.3 The directory** ✅ (L29): each server of the list is connected to each other one, by its
  key, and tells it what is registered with it: the key's hash, the peer, its addresses —
  changes as they come, everything as two connect. A server speaks only for the peers connected
  to it; its records go 30 s after its link does, so a short cut unregisters nobody. Every server
  holds the whole: 10 000 people online are some 10 MB, so there is nothing to divide yet, and
  dividing it later changes nothing for a client. Registering at one server introduces to those at
  every other, each told by its own server, at once but for the way between the two, which the
  dense dials cover; a peer that moved (L23) and a key watched (L26) alike, a key's count being of
  distinct peers over all servers. Told with a peer: which servers it is at.
- **17.4 The app on it** ✅: `Call` and `People` keep to two servers of the list, the first two
  that connect of all dialed at once — the race is the measure of near —, and dial the others as
  one is lost; no choice by hash (12.3), no registering everywhere. A room's member goes to a
  server of each other member as well, where it is at none of theirs: two that need one to be
  relayed or forwarded through have one both are at. The home node takes the settings' server too,
  which only rooms did (`People::set_servers()`). The settings say which servers it is at, which
  are in reserve and which do not answer (`People::servers()`). README and the privacy policy say
  what the servers share.
- **17.5 Carried by the right one** ✅ (L30): only what no straight path takes, or a share its
  sender's uplink is short for. No table of round trips told in advance, as first planned: a relay
  asked says how far the target is from it, and how long its answer took says how far it is from
  here, so the shortest whole way is known where it is chosen. Two Americans are carried in
  America, two Europeans in Europe, one of each where the whole way is shortest of the servers
  either is at. A share to forward goes to the nearest server on the way to its viewer, not to the
  first that will do. A server has a bound on all it carries together (`--carry-mbps`, relayed and
  forwarded; none by default): from three quarters of it others are taken first, at it nothing
  more is, and senders take a viewer off it (`MediaSession::hold_uplink()`). With no server both
  reach, a member that reaches both carries them, as before.
- **17.6 Rung with no server** ✅: a person's ring key announced and searched in the DHT as well,
  the caller's side only while it rings; the button is there for every friend while no server is
  reached. Slower (a round of the home node's DHT is 30 s); who is online stays the servers' to
  tell.

Tested over real nodes on loopback: two at a server each meeting, watched and counted once over
both; the nearest kept and one lost replaced; a server that comes later told all there is; one
lost for good forgotten; a stranger's word dropped; a peer's server joined before a relay is asked
for; servers that connected before they were a network. Left: the same over emulated paths
(`bench/nat.py` with several servers): a member cut off from each in turn, a server stopped while
it carries.

Not here: servers run by anyone in one network (a guard against one who runs many); hiding from
a server which keys are watched by whom; a pair carried over two servers in a row. That a peer
proves a room's secret before it is a member is 7.5's.

### Stage 8 — Beyond

Cinema mode (5.5), HDR, polish; from stage 7, moderation (7.5, but the room's key: 15.1),
push-to-talk and the room's sounds (7.3), rooms past a mesh (7.6).

- **8.1 Recording** ✅: the room into a file, as a recorder of the screen keeps one — the
  share watched or sent with the room's sound (Matroska), or the sound alone (Ogg Opus) —, on
  the device of whoever records it, nowhere else.
  Done so: the pictures are never coded again. `open_media_writer()` (engine,
  `media_writer.h`, libavformat) puts encoded frames into the container as they are, the
  track's parameter sets taken from its first keyframe (FFmpeg's `extract_extradata`: the
  encoders carry them in band), which Matroska's muxer makes avcC / hvcC / av1C of; a change of
  size goes on in the same track, its keyframe carrying the new sets. The sound is coded once
  more, being a mix: `Recorder` (client, `recorder.h`) lays what was heard — the call's
  output after its mixer, `AudioMixer::set_tap()`: the share's sound and the others' voices, as
  loud as they played — and what this side sent of its own — its voice, its share's sound,
  decoded from the frames its publishers send (`VideoPublisherConfig::sent`,
  `AudioPublisherConfig::sent`) — on one timeline by their times, each input's blocks end to end
  within 50 ms of where they say they go, a sample made or dropped past 1 ms to keep to them
  (a device's clock drifts from the system's); held 500 ms for what comes late, then coded in
  20 ms frames of stereo Opus. The pictures: those this side shares (their capture times are
  this clock's), or else those it watches, timed as they will be shown —
  `PlayoutClock::shown_after()`, the offset its own lip sync aims at, followed smoothly as the
  sender's clock drifts. A frame whose references were lost on the way is left out until the
  next keyframe, which the recorder asks of whoever sends them (also as it begins); pictures of
  another sender or codec end the file and begin the next part, " (2)" before its extension, the
  sound going on into the part before until they start. `Call::record()` /
  `stop_recording()` / `recording()`; the app's `CallController` (`recording`,
  `startRecording(video)`, the time and size each second, a failure to write a notice), the
  files named by the moment in the user's videos or music folder (`Environment::videos`,
  `music`), the button beside Share with its two choices, its time beside it, and a notice of
  the file kept with its folder a click away; `ratcast-recv --record FILE` (`.opus`: the sound
  alone).
  Tested: the writer's files read back by FFmpeg — every codec an encoder opens here, across a
  change of size, every picture decoded, the sound's length, what it refuses; the recorder on a
  clock the test moves, its files decoded — a sine heard and another sent, each as loud where it
  belongs, two senders two parts with the sound split where the second begins, a loss waited
  out to the next keyframe, asked for; two calls over librats recording what one shares and the
  other watches, and the sound alone; the controller's files in their folders, one recording at a
  time, stopped as the room is left, and none without a folder.
  Not here: telling the others that one records (a `Presence` flag, shown beside the member);
  a folder chosen in the settings; recording on its own without pictures yet (a recording of
  pictures starts with the first).

## librats track

Transport work for ratcast, done in the submodule (its own `CLAUDE.md` and `ARCHITECTURE.md`,
committed in its repository). Ids are stable — stage steps and `docs/bench.md` refer to them —
and the list is in priority order:

- **needed** — a ratcast stage cannot be done without it; in the order the stages come;
- **improves** — ratcast works without it, measurably worse on some paths or at some scale;
- **optional** — there is an alternative, or no measurement asks for it yet.

| # | id | item | tier | for | status |
|---:|---|---|---|---|---|
| | L1 | Reordering is not loss for live data | needed | 0.6 | ✅ |
| | L2 (c) | BBR on a jittery path | needed | 1.1 | ✅ |
| | L3 | Per-message delivered / expired feedback | needed | 1.2 | ✅ |
| | L4 | Priorities inside `Priority::Live` | needed | 2.1 | ✅ |
| | L2 (b) | A live flow's start: shedding by Startup's rate | needed | 3.2 (feeds); 1.2 (long paths) | ✅ |
| | L18 | What was said on a link that lost a cross-connect race | needed | 10.2 | ✅ |
| | L19 | Peer exchange that closes a small mesh | needed | 10.2 | ✅ |
| | L20 | A send ceiling for a peer | needed | 5.1 | ✅ |
| | L5 | Absolute deadlines when forwarding | needed | 5.3 | ✅ |
| | L21 (a) | Two behind NATs meeting in the DHT: dialed again, the router's port | needed | 6, 10 (over the internet) | ✅ |
| | L21 (b) | The same: the shared socket's own external port, by STUN | needed | 6, 10 (over the internet) | ✅ |
| | L21 (c) | The same: a node both reach to meet and relay through | needed | 6, 10 (over the internet) | ✅ |
| | L22 | A lost peer dialed again; a node that leaves says so | needed | 7.2 | ✅ |
| | L23 | A peer that moves: told of by the server, its dead link replaced | needed | 12.1 | ✅ |
| | L24 | Servers that know each other, and tell their peers of the others | needed | 12.2 | ✅ |
| | L25 | A key's servers chosen alike of many known: rendezvous hashing | needed | 12.3 | ✅ |
| | L27 | Several DHT keys, each announced, searched or both, set as a node runs | needed | 14.3b | ✅ |
| | L26 | A key watched: told as its registrations come and go | needed | 14.4 | ✅ |
| | L28 | A server known by its key, at several addresses | needed | 17.2 | ✅ |
| | L29 | A directory servers share: met under a key at any of them | needed | 17.3 | ✅ |
| | L30 | A server's load told; the one that carries chosen by both ends' round trips | needed | 17.5 | ✅ |
| 2 | L2 (a) | A live flow's start: the initial window | needed | 1.2 (long paths) | put off; eased by (b) |
| 3 | L15 | Fewer system calls per reactor turn | improves | 3.2 (CPU) | |
| 4 | L16 | ProbeRTT that does not starve a live flow | improves | 3.2 (`reorder`) | |
| 5 | L8 | `send_many` with a shared buffer | improves | stage 5 (SFU) | |
| 6 | L11 | One copy fewer on the send path | improves | with L8 | |
| 7 | L6 | FEC across messages | optional | 2.1 | if Opus FEC + RED fall short |
| 8 | L9 | Path MTU discovery | optional | 3.4, 4K | |
| 9 | L10 | A clock-sync service | not needed | stage 5 (playout) | libratcast does it on its media lane (5.2) |
| 10 | L7 | A delay-sensitive realtime mode | optional | — | mostly done with L2 (c) |
| 11 | L12 | Live outcomes and ranks in the C ABI | optional | other bindings | when one needs them |
| 12 | L13 | Fewer ACKs for live data | optional | feedback on a narrow uplink | tried: needs receive timestamps |
| 13 | L14 | A faster ChaCha20-Poly1305 | optional | — | ~0.5% of a core at 8 Mbit/s |
| 14 | L17 | A finer timer on Windows | optional | 4.3 | tried: no gain measured |

Where it stands after L1, L2 (c) and L3: the steady state holds — one-way delay + ~18 ms on a
clean path, 59–60 fps under 1–5% loss, bursts, jitter and reordering, and BBR's estimate follows
a jittery path as it does a clean one, so rate control (1.1) ramps and holds there too. What
every viewer still meets is the first second, which ratcast has taken as far as it can (1.2: the
joining keyframe arrives late instead of being sent again, 1.45 → 1.2 s at 200 ms RTT): the
keyframe behind a 4-packet initial window and the frames behind it shed by Startup's floor rate
— 0.6 s to the first picture at 100 ms RTT, 1.2 s at 200 ms, and a stall of up to 0.4 s after
it. That is L2 (a, b), put off with stage 1 closed (joining faster is not urgent). L4, for
stage 2's audio, is done: live messages leave by rank, then deadline.

**L1 — Reordering is not loss for live data.** ✅ RACK's reordering adaptation was off while a
live message was outstanding, so with live video always outstanding every reordered packet was a
loss, sent twice and reported to BBR, which cut its estimate below the stream: 2% of packets
arriving 25 ms early read as 15–25% loss (26 fps, seconds of stalls); per-packet jitter, which
reorders everything, played nothing. Now live data waits out a path's learnt reordering like bulk
does, the window may grow up to a probe timeout rather than a round trip (jitter larger than the
round trip itself), and FEC sizes its repairs knowing a loss is found that much later. Found on
the way: a packet number was sent in one byte, so one overtaken by more than 127 others (a
keyframe's burst past one held back) was read 256 off — lost under Noise, and in plaintext taken
for a later packet whose data then never came; now never under two bytes. Left, neither blocking
(`docs/bench.md`): per-packet jitter several times the base round trip (netem's `reorder`) —
BBR's window, built on a minimum round trip of a few ms, cannot hold a keyframe (done in L2 (c));
and 4K60 at
80% of a link that reorders a few packets in a hundred, 1–3% of frames late, since a real loss
now waits out the window too — rate control's headroom (1.1) covers it.

**L2 — A live flow's start.** Three parts:
- (c) ✅ *BBR on a jittery path.* Startup's exit on a lifted round trip fired on ±10 ms of
  jitter and left the estimate where the first keyframe left it: 2.7 s to the first picture at a
  fixed bitrate, 1–2 Mbit/s for the whole run with rate control. Now a standing queue in Startup,
  or a burst that queued in a probe, is checked by padding up to the pacing rate before it is
  believed; the window is sized over the round trip the path shows at load (Little's law), not
  over one lucky minimum; a probe ends only on a burst later than twice the path's own ack
  lateness; random loss on a path that holds packets back is no longer read as a full queue; a
  late packet behind many gaps is taken in rather than dropped as a duplicate. netem: `jitter`,
  `reorder` and `reorder-2` at 59–60 fps and 5.3–5.7 Mbit/s (1.1's notes).
- (a) *Needed by 1.2 on long paths.* The initial window of 4 packets paces a fresh connection at
  4 packets per round trip × 2.77: a keyframe leaves slower than its lifetime from ~100 ms RTT
  up (32 frames expire at 200 ms before the first picture), and a live flow that then falls
  silent grows the rate once per keyframe request rather than once per round trip. 10 packets
  (RFC 9002) gets a keyframe through at 50 ms RTT; longer paths need the first keyframe to be
  smaller (rate control starting low, ✅) or to be allowed to arrive late (1.2 ✅, with L3) — and
  then it still takes ~3 round trips through the window: 1.2 s to the first picture at 200 ms
  RTT, where the target is ~0.95 s.
- (b) *Needed by 3.2, and by 1.2 on long paths.* Shedding by the pacing rate drops the frames
  behind a keyframe while that rate is still Startup's floor (~0.5 Mbit/s at 200 ms RTT): with
  the joining keyframe let arrive late (1.2), up to 8 frames behind it are shed, and the keyframe
  that has to follow is a 0.4 s stall after the first picture. A TS feed, at its full rate from
  the first packet, meets it from a 50 ms round trip: `LiveSender::shed` gives up a message when
  `now + one_way + rate.time_for(ahead + owed) > deadline` by Startup's rate (2.2 Mbit/s at
  50 ms, 1.1 at 100 ms, doubling each round), and 99 frames go at 50 ms, 456 at 100 ms — all
  of them before the earliest deadline, and the backlog would have drained in time
  (`docs/bench.md`, "Why ratcast loses on joining"). ✅ Not shedding in Startup was no way out:
  in virtual time it saved the 50 ms path and lost more on longer ones (100 ms 6.4% → 7.9%,
  200 ms 20% → 54%) — a feed faster than Startup's climb builds a backlog that shedding is what
  clears. What does is a start at the feed's own rate: until the controller has a verdict on
  the path (BBR's Startup while it has measured less than the feed, Reno's first slow start)
  its pacing rate is no lower than what live data is offered at — `udp::OfferedRate`, over the
  last second, sampled by the connection and passed in `CongestionController::on_live_offered`
  — and its window lets that through (`cc::live_floor_window()`, twice what the rate holds over
  the round trip). The floor is the feed's own load, never more; a quarter over drained the
  first round trip's backlog sooner but made a third more frames late with seven connections
  starting on one uplink. The shedding itself is unchanged. Virtual time, a feed of 8 Mbit/s
  with 2% loss: 50 ms 1.5% → 0, 100 ms 6.4% → 0.1%, 200 ms 20% → 3% (its lifetime of 200 ms
  leaves no time to repair). `bench_path --realtime` over 8 seeds: better or level nearly
  everywhere — fixed-rate video on the far path 2.6–6.7% of frames late → 0.5–2.3%, 200 ms with
  1% loss 3.7% → 1.0%, the bulk-flow rows 22% → 16% and 30% → 25%, seven peers joining 3 s apart
  4.8% → 3.4%; worse by a few tenths: seven peers starting together on a 20 Mbit uplink (3.3% →
  3.6%) and some columns of video near a 1–2 Mbit link's rate. It also brings the joining
  keyframe sooner (L2 (a)): ratcast's video at `rtt-100` shows its first picture in 364 ms where
  stage 2 took 638.

The start's expired frames were also a false rate cut at the start of nearly every netem run,
which 1.1 no longer takes them for. A joining scenario in `bench_path` to measure (a) and (b) on,
in virtual time, when they are taken up.

**L3 — Per-live-message delivered / expired feedback.** ✅ *Needed by 1.2.* A sender learns that a
keyframe expired at once, not from the receiver's next request a `keyframe_retry` later, and a
joining viewer can be caught up instead of asked again. `SendOptions::tag`; the sender hears
`PeerNetwork::on_live_outcome(type, (peer, tag, delivered))` the moment the message is settled —
acknowledged (or FEC-complete) on UDP, sealed onto the stream on TCP, or given up on, shed
included — recorded by `LiveSender` / `SendQueue` and passed up from the transport's reactor
entry points, never from inside `send()`. Tested from `LiveSender` and `SendQueue` up to two
nodes over either transport.

**L18 — What was said on a link that lost a cross-connect race.** ✅ *Needed by 10.2.* Two
nodes dialing each other at once (peer exchange's introductions, two members finding each
other through the DHT) each keep the link the smaller id dialed. One end has by then fired
"connected" on the other link and said on it what it says once — a session's announcements and
subscriptions, a peer-exchange request — and that link is closed with whatever had not yet
arrived, with no event to say so: a member heard by two of three, a mesh that did not close.
librats' own identify was already sent again on the survivor. Now `PeerNetwork::on_peer_rerouted`
fires when a connected peer's traffic moves to another link, and those who said something on
connect say it again (`MediaSession::on_peer_rerouted`: announcements and subscriptions, both
harmless twice; `PeerExchange`: its request). A node test greets on connect across five racing
rounds: without the event one end goes ungreeted in every run.

**L19 — Peer exchange that closes a small mesh.** ✅ *Needed by 10.2.* `PeerExchange` was
pull-only: a peer asks the one it connects to whom it has. A peer that node cannot name — not yet
identified, or not listening — never hears of the asker, and two joining through one node at
once can each ask before the other is named. `introduce_requesters` has the node name the asker
to those its answer left out (those it named dial the asker themselves; telling them too would
only race two links). An ordinary response, no wire change; off by default.

**L20 — A send ceiling for a peer.** ✅ *Needed by 5.1.* Copies of a stream to several peers
all go through the sender's uplink, and each connection is paced by its own controller at what
its path would take — the whole uplink, each — so a frame's copies, leaving together, overfill it
for a moment every frame, and whatever else goes through it (the sender's voice) waits in the
network's queue, where librats' ranks cannot reach. `PeerNetwork::set_send_ceiling(peer, bps)`
paces a peer's connection no faster than that, whatever its controller says: the application,
which knows the uplink (ratcast's `SharedUplink`), gives each path its part, and the frames wait
in librats' own queue, sound first. Kept by `Node` for the peer across a change of link,
forgotten when it disconnects; UDP only (TCP leaves pacing to the kernel). While the ceiling is
what holds data back, `Recovery` marks the rate samples app-limited (the controller must not
take the ceiling for the path: it climbs back at once when lifted), holds an empty pipe to it
too (on a LAN, whose acks come back within a packet's time, the pipe empties after every packet,
and "an empty pipe is never paced" let a 2 Mbit/s ceiling send 2.9), and BBR pads nothing under
it. Tested in virtual time (20 Mbit/s path held to 5, the estimate kept, the rate back on lifting)
and between two nodes (set before the peer connects, lifted while it is connected).

**L21 — Two behind NATs that meet in the DHT.** *Needed by calls over the internet (6, 10).*
A `rats://PEER-ID` link meets in the DHT: the host announces itself under its id, whoever
dials it announces itself there too, and each dials what it finds. Behind two NATs neither dial
gets in — a NAT drops what comes in unless something went out to that peer first — unless they
overlap, and each address was dialed once, ever (three Initials over 3.5 s); `HolePunch` needs a
peer both are connected to, which two strangers do not have.
- (a) ✅ A peer found again and not connected is punched (`DialProfile::punch()`, eight
  Initials 200 ms apart over the shared socket) each time it is found, no oftener than every 5 s,
  for two minutes after it was first found (`DhtDiscovery::Redials`): both sides keep dialing
  more often than a NAT's mapping lives, so the second's dial lands in the way the first's
  opened. The port announced is the router's for ours once UPnP or NAT-PMP maps it
  (`PortMappingService` tells `PortMapped`); ratcast's calls that use the DHT ask for one. This
  gets through NATs that keep the listen port as it is and map it alike for every peer.
- (b) ✅ The external port of the shared datagram socket, by STUN from that socket, announced
  over IPv4 in place of the listen port (the router's port still first): a NAT that maps it to
  another port (most carrier-grade NATs) is dialed where its mapping is. `NatStatus` learns it
  only from peers already connected; the mux now hands a datagram of another protocol (no
  fixed bit) to a handler and sends one, and `ReflexiveProbe` matches STUN's answer by its
  transaction id. Asked again every 20 s, which also keeps the mapping alive while no peer
  does; a second server asked once, and a NAT that maps the socket anew for it (symmetric) is
  told in the log — only (c) reaches that one. The dev VM, behind two NATs: 87.110.133.5:7700,
  the port kept by both.
- (c) ✅ A node both reach (a public one: ratcast's `server`, 5.6): `Rendezvous`, a new
  subsystem (`MessageType::Rendezvous`). A serving node says Hello to each peer; a peer
  registers its keys (a SHA-256 of each: the server learns no link) with every server it
  knows — configured, dialed and kept, or any that says Hello — and the server tells it of the
  others under the key and them of it in the same moment, each at the endpoint its UDP packets
  come from (`PeerInfo::endpoint`, the NAT's mapping of the shared socket, which no STUN of one's
  own reaches for a NAT that maps per destination) and those it identified itself with. Both
  dial at once with the punch profile, timed by the server; one not connected 3 s on is handed
  to `Relay` — a circuit through the server, over which `HolePunch` tries for a direct link —
  rather than to a punch first, which took three six-second rounds to give up. `Relay` now says
  `Serving` to each peer, so clients probe it, and `HolePunch` sends its rendezvous through it,
  before the room's members. Measured behind NATs in namespaces (`bench/nat.py`,
  `docs/bench.md`, "Behind NATs"): two cone NATs meet straight, the first picture at 0.4 s; a
  symmetric one on either side is carried by the server, the first picture at 3.5–4.5 s, 30 fps.

**L22 — A lost peer dialed again; a node that leaves says so.** ✅ *Needed by 7.2.* A link
lost — its peer's network gone longer than the UDP idle timeout — was closed and nobody dialed
again; and a node stopping aborted its UDP connections, so its peers saw `PeerReset` for a
leaving as for a failure and could not tell the two apart. Now: a node stopping says an
orderly goodbye at once (its peers see `PeerClosed`); `ReconnectionService::Config::lost_for`
dials a peer lost (`lost()`: `IdleTimeout`, `PeerReset`) again at the addresses and endpoint it
was last seen at, until it is back over any route or the time is up (`on_given_up`), starting
over on `NetworkChanged`; `NodeConfig::udp_idle_timeout` (45 s by default, keep-alives four
times within it); `PathStats::heard_at` and `unanswered_since` (since when what the peer
answers has gone unanswered); the C ABI's `udp_idle_timeout_ms` and
`rats_enable_reconnect_lost()`.

**L23 — A peer that moves: told of by the server, its dead link replaced.** ✅ *Needed by
12.1.* A peer whose address changes (a VPN, another network, a NAT's new port) keeps a link to a
public node, which follows it there, but not one to a peer behind a NAT that lets in only what
comes from where it sent: that link stayed dead until the idle timeout. And a fresh link dialed
beside it lost to it in `PeerTable::add` and was closed, a circuit too (a direct link beats a
relayed one), while `Relay` refused a circuit to a peer connected at all. Now:
- `PeerNetwork::on_peer_moved` (fired by `Node::on_moved` for a peer's live link) and
  `PeerNetwork::answers()` (`PathStats::answers`: nothing sent gone unanswered for 1 s, or four
  round trips on a longer path; where there are no path samples, connected).
- `Rendezvous`: a server tells those registered under a moved peer's keys where it is now and
  it where they are (op Moved, as Peers; within the registration budget); a client dials a peer
  told of so whether connected or not, and hands one whose link still does not answer to the
  relay `punch_after_move` (1 s) on; a client whose link goes dead — a peer's or a server's —
  registers again at once (at most every 2 s), so a server hears from it if it is the one that
  moved. A punch after a move seldom gets through a Linux NAT: the moved side's packets on the
  old link make an inbound flow there, and this side's dial is given another port so as not to
  collide.
- `Relay` asks for, and the far end accepts, a circuit to a peer connected over a link that
  does not answer.
- `Node`: a duplicate `PeerTable::add` turns down is held 5 s as the peer's standby instead of
  closed; the live link unanswered for a second (looked at every 250 ms on its reactor) or
  dying (idle timeout, reset) hands over to it (`PeerTable::supersede`, `on_peer_rerouted`,
  identify) with no disconnect; an end whose link the other closed for a standby hears a reset
  and hands over too; of two standbys, `PeerTable::prevails` — the table's own rules — as at
  the other end; a peer that leaves takes its standby with it. `Node::standbys()`.

**L24 — Servers that know each other, and tell their peers of the others.** ✅ *Needed by
12.2.* A node knew a server only by being given it or by a member's naming it. Now:
- `Rendezvous`: servers connected to each other say Hello both ways (as before); a server tells
  each peer the others it is connected to — op Servers, `[count] × {ip, port}`, the first of
  each one's endpoints — as it says Hello, and again as it answers a registration when another
  has come since (not on every one); never the peer itself. A node hears it from a server alone
  (`on_servers()`) and keeps it as it likes: Rendezvous dials only `Config::servers`.
- `DhtDiscovery`: a peer found connected is, once its link goes, dialed as though found for the
  first time (`Redials::connected`) — before, one first found more than `redial_for` (2 min)
  ago was never dialed again, so two servers up for long that lost their link stayed apart.

**L25 — A key's servers chosen alike of many known: rendezvous hashing.** ✅ *Needed by 12.3.*
`Rendezvous::Config::candidates` (any number, names or addresses) and `choose` (2): the
worker, as it starts, resolves them and adds to the servers it dials and keeps the `choose` that
rank first for each key by SHA-256(the key's hash ‖ the server's IP) — `Rendezvous::choose()`,
the same ranking wherever the same servers are known, whatever the order; a server is one by its
IP, the first listed of two at one address; one also of `Config::servers` dialed once.
`Rendezvous::chosen()`. Two nodes whose lists differ in fewer than `choose` servers each both
choose the first of those both know. Unweighted: a weight a server says it can carry would
rank by `weight / −ln(hash)`, which with weights all alike is this ranking — so weights can come
later without moving any room.

**L27 — Several DHT keys, set as a node runs.** ✅ *Needed by 14.3b.* `DhtDiscovery`
announced and searched one hash, fixed at start; a home node meets under several, which
change as requests are made and answered. Done so: `Config::keys`, and `set_keys()` as it runs
(as `Rendezvous` has), each key announced (the node found under it, seeking nobody), searched
(the node finding who is there, not found there itself) or both; one DHT for them all, a key
new announced or searched at once, the rest on their rounds, one gone no longer announced (the
DHT forgets it in half an hour). And an announce is no longer lost to the bootstrap: a DHT that
knows no node yet is asked nothing (its lookup would end at once, with none, and the node go
unfound for the ten minutes to the next announce) — what is held back goes half a second on.
Tested: the hashes of the keys given and set; two nodes with no key alike meeting as soon as
one seeks what the other only announces; an announce that waits for the DHT to know a node.

**L26 — A key watched: told as its registrations come and go.** ✅ *Needed by 14.4.* A node
meets others under a key only by registering under it, and a server then introduces them: to
see a hundred friends online a device would register under a hundred keys and be connected to
every device of each. Wanted: `Rendezvous` asked to watch keys (a list, replaced whole), the
server telling the watcher as a node registers under one and as its registration ends —
the key and how many are there, no address, no introduction — and the watcher dialing only
whom it chooses (a friend rung, written to). Servers that know each other (L24) do not share
watches: the key's servers (L25) are the ones watched at. Bounded per peer; the DHT has
nothing alike, so presence without a server stays what dialing finds.
Done so: Watch (the whole list, at most 512 keys) answered by Watched (each key's count, the
watcher not counted), and Watched again to each watcher as a key's count changes — a peer
registers, is gone, or takes the key back: Unregister, which `set_keys()` now sends for a key
left out (a registration lasted till the link ended before). The watcher keeps each server's
counts and tells the most (`registered()`, `on_watched()`); a server lost counts no longer.
Bounds: watches per peer, watchers per key, watches in all, and a budget of its own per second
(the list told again at the next refresh if it changed, so one dropped is not lost); the
registrations' budget raised to 32 a second — a node's 16 keys at once, twice, as one that
becomes another person's registers and takes back all of them. Older servers ignore both new
ops. Tested: a watcher told as peers come and go and meeting none; a key taken back told and
no longer met under; a list replaced whole, the watcher not counted; a server lost; the bounds;
malformed watches; a watch past the budget told again.

**L28 — A server known by its key, at several addresses.** ✅ *Needed by 17.2.* `Rendezvous` took
a server for an address, and one at two addresses for two. Done so: `Config::network`, each a peer
id and its addresses, dialed in turn; the first `nearest` to connect kept, the rest closed, all
dialed again as one is lost; `set_network()` and `set_servers()` as the node runs; `network()`
and `given()` say how each does. The list itself is the application's: librats carries nothing of
it (first planned otherwise). `PeerNetwork::disconnect()`.

**L29 — A directory servers share.** ✅ *Needed by 17.3.* What was registered at one server was
known there alone. Done so: `ServerDirectory`, what each server told and what each has yet to be
told, with no network in it; `Shared` between servers of a network, all of it as they connect
(records of before dropped at the last of it, not the first) and each change after, a pair that
changed while the link was full told once, as it then is; `Register`, `Watch` and a move answered
from all of it; `At`, which servers each peer told of is at, in an op of its own so that an older
client is answered as before; an unreached peer's server joined half way to its hand-over
(`Config::share_a_server`: at once). Bounded per server (`max_shared`).

**L30 — The relay that carries, chosen.** ✅ *Needed by 17.5.* Of relays that hold the target the
first to answer was opened through. Done so: `ProbeOk` says the relay's round trip to the target
and whether it is busy; the shortest whole way is taken, one with room before a busy one, and the
best is waited past only while another could still beat it; `max_carried_rate_bps` over all a
node carries, `also_carried` counting the application's own share of it. Left: servers answering
STUN on their own port, which would spare asking another's.

**L13 — Fewer ACKs for live data.** *Optional; tried, put off.* An ACK every second packet
(RFC 9000) is ~440 a second for an 8 Mbit/s feed in full frames — 0.22 Mbit/s back (2.7% of the
feed) where SRT sends 0.05 (an ACK every 10 ms). Tried as QUIC's ACK_FREQUENCY (a frame, wire
v7): the sender asks for every max(2, window / 4) packets of live data, the receiver still
acknowledging at once a packet out of order and the third past a gap, and BBR told how many
come together so it does not read them as a path that holds acknowledgements back. It does not
pay, because those acknowledgements are BBR's sensor: it reads the queue off them ack by ack
(Startup ends on six groups of them rising in a row; a probe on one lifted past its bar), with
allowances tuned to an ACK every second packet (`kAckedTogether`). Allowed in Startup, video's
Startup never ended; kept out of it, a constant-rate feed on a path it never fills — the TS feed
on every netem path but the capped ones — stays in Startup for good and gains nothing; between
probes, even with at most four packets to an ACK, `bench_path` lost ground where live video
needs the controller most: beside a bulk flow 12.2 → 20.5% of frames late, a link dropping to
3 Mbit/s froze for 2.3 s instead of 0.6. Fewer ACKs without a blinder controller means
receive timestamps (WebRTC's transport-wide feedback, QUIC's receive-timestamp drafts): the
receiver says when each packet arrived, in batches, and the controller reads the queue off that
instead of off when acknowledgements come back — a rework of BBR's queue signals, for when the
viewers' uplinks ask for it. The attempt, should it be wanted: `docs/bench.md`, "Fewer ACKs,
tried".

**L15 — Fewer system calls per reactor turn.** *Improves 3.2.* At 886 packets a second the
reactor makes system calls of its own each turn beyond the data's: it empties its wake-up socket
with a `recv` every turn whether or not the poller reported it (all ~830 a second fail at the
viewer), follows every `recvmmsg` that found datagrams with one that finds none, and `post()`
sends a wake-up byte for every task though one may already be pending (~650 a second at a
sender, one per frame). Drain only when the poller reported the socket (a byte written after
the wait is still there for the next one), stop reading when a batch comes back short, and
signal only when no wake-up is pending.

**L16 — ProbeRTT that does not starve a live flow.** *Improves 3.2.* On a path that delays every
packet on its own (netem's `reorder`: N(25 ms, 10 ms) each way) BBR's minimum round trip is an
outlier — 3 ms where the round trip is ~50 — so an app-limited sender never sees it again
within an eighth, never skips ProbeRTT, and enters it every 5–8 s with a window of half a BDP
at that minimum: 6.4 KB where an 8 Mbit/s feed keeps ~50 KB in flight. 32–72 frames are shed an
episode (in virtual time, three seeds; on netem one burst of 36–45 in each 15 s run, 0.35% of
the feed), once followed by the estimate falling to 1.1 Mbit/s. Either a ProbeRTT window no
smaller than the live floor (`cc::live_floor_window()`, as Startup's since L2 (b)), or the skip
taken while samples stay within the path's own swing of the minimum. `docs/bench.md`, "Why
ratcast loses on `reorder`: ProbeRTT".

**L17 — A finer timer on Windows.** *Optional; tried, put off.* A wait on Windows ends on the
system timer's tick, 15.6 ms by default, so the reactor's timeouts — pacing, loss timers, a live
message's deadline — may come that late. Tried as `timeBeginPeriod(1)` while a reactor runs:
through netsim (4.3; medians of three, 1080p60 AV1 with a tone) `jitter`'s p50 went 104 → 100
ms and `loss-2`'s 127 → 113 ms, but `cap-6`'s 86 → 127 ms, and the whole test suite run side by
side missed more real-time marks with it than without. Back when a measurement shows a gain; a
high-resolution waitable timer posting to the IOCP is the other way to it.

**L14 — A faster ChaCha20-Poly1305.** *Optional.* The vendored portable code costs ~15
instructions a byte, a third of librats' user time — still ~0.5% of a core at 8 Mbit/s, so
nothing asks for it yet; a vectorised one when 4K or many viewers per sender do.

**L12 — Live outcomes and ranks in the C ABI** (`rats_send` with a tag and a rank, a
`rats_on_live_outcome`), for the bindings; nothing uses them yet.

**L4 — Priorities inside `Priority::Live`.** ✅ *Needed by 2.1.* Audio > keyframe / base layer >
deltas > enhancement layers. `SendOptions::rank` (0–3): a lower rank's live messages leave ahead
of a higher one's whatever their deadlines, nearest deadline first within a rank. On UDP
`LiveSender` keeps a deadline-ordered queue per rank (expiry takes the earliest front of any, and
shedding under overload counts what leaves ahead in that order); on TCP `SendQueue` has a live
lane per (type, rank), each rank a scheduling class between Interactive and Normal. ratcast:
sound 0, keyframes 1, other frames 2 (`LiveRank`). Before it, EDF alone sent sound sent after a
keyframe behind the whole keyframe whenever the sound's deadline was the later — the same
lifetime, or longer as `cinema` will give it.

**L5 — Absolute deadlines when forwarding,** so latency does not accumulate per hop. ✅ *Needed by
5.3.* A received live message's deadline, on the receiver's clock: `PeerNetwork::on_with_deadline`
registers a handler that is told it (`Frame::deadline`). Over UDP the LIVE frame already said how
long the message had left as each packet left; the receiver takes its first piece's arrival, less
`one_way()` (half the smoothed round trip, what the sender judges by), plus that. A relay sends on
with what is left. The epoch for a reliable message, and over TCP or a byte-stream relay, whose
framing does not carry it (a relay on one of those falls back to a lifetime of its own).

**L8 — `send_many` with a shared refcounted buffer** for fan-out. *Improves stage 5's SFU.*

**L11 — One copy fewer on the send path:** `Node::send` copies the payload (`to_bytes()`) before
`LiveSender` copies it again. Measured in 0.6: the reactor thread uses 0.8% of a core at
8 Mbit/s, so it matters only for fan-out (with L8).

**L6 — FEC across messages** for small Opus packets — or rely on Opus in-band FEC + RED (2.1
decides).

**L9 — Path MTU discovery** above the fixed 1220-byte packets.

**L10 — A clock-sync service** (stage 5's synchronized playout). *Not needed*: 5.2 measures a
viewer's clock against the sharer's capture clock with probes of its own on the media lane
(`PeerClock`), which librats' ping could not — it stamps the node's clock, not the one the
frames are captured on.

**L7 — A delay-sensitive realtime mode** for BBR (or a GCC-style controller). *Optional.* What
it was for — a window that holds a keyframe on a path whose round trips swing by several times
their minimum (netem's `reorder`) — came with L2 (c): `reorder` plays at 59 fps. Taken up again
only if a measured path, or calls (stage 2), ask for lower queueing delay than BBR keeps.

#pragma once

/**
 * @file call_controller.h
 * @brief A room as QML sees it: make one or join one, talk, share, watch.
 *
 *   Idle ── create() ───────────────▶ InRoom     (a room made once: alone until others join)
 *     ├──── enter() ────────────────▶ InRoom     (a group's: whoever is there)
 *     └──── join() ──▶ Joining ─────▶ InRoom     (once a member answers)
 *
 * and leave() goes back to Idle from anywhere. A room is a call where
 * everyone meets everyone, whoever they joined through (CallConfig::mesh).
 * Everyone talks from the start: the microphone, cleaned of the echo of all
 * the computer plays and of noise, goes as a voice (VoiceChannel). Muted, it
 * sends silence; deafened, nobody is heard and the microphone is silent too,
 * as in Discord — once the user allows the microphone where the system asks
 * (Android). Anyone may share a screen or a window — the desktop's dialog,
 * off the GUI thread — show another in its place as the share goes on, and
 * stop, and turn their camera on and off, while the room goes on. Whose share plays is chosen with
 * watch(); until anyone is chosen, the first one offered.
 *
 * Each side says who it is — the user's name, muted, deafened — and the others
 * are listed (`members`) by it, with who is speaking and whose camera and
 * share are on. Each member's camera goes to the view QML gives for it
 * (setCameraView()), the share watched to `video`, this side's own camera to
 * `preview` and its own share, made small to be seen in a corner (Preview), to
 * `sharePreview`. What is said in writing is `chat` (ChatModel): said with say(),
 * and what the others said, what was said before this side came among it.
 * Files go with what is said (attachFiles(), attachClipboard()): made ready
 * off the GUI thread — read through for their id, an image's small picture
 * made — and sent with the next message. Another's image comes by itself,
 * up to kFetchImagesUpTo; any other file as the user asks (fetchFile()), put
 * among the downloads.
 *
 * The microphone, the speaker and the camera are the system's defaults until
 * the user chooses others among those listed (listDevices()): kept from one
 * run to the next, and changed in a room at once — the speaker without a gap
 * in what plays (SwitchableOutput), the microphone and the camera sent anew.
 *
 * What went wrong, or ended without the user, is the notice: a share the
 * desktop could not make or that stopped, a link that is none, a camera
 * gone. The user calling off the desktop's dialog is no news.
 *
 * In a room, a CallMonitor reports on it every second: what each stream sent
 * and played does and how well, laid out for a panel, and the call's quality
 * with the reason; each part's spells of trouble in the log as they come and
 * go (QualityLog), the whole of it there every minute; and, if asked, on
 * standard output every so many seconds.
 *
 * Everything that is not about the UI — the sources, what is published and
 * how, playing, judging how it goes — is client's (Call, screen_share.h,
 * call_monitor.h); this keeps the state, runs the dialog off the GUI thread
 * and brings the call's events onto it. GUI thread only.
 */

#include <QtQml/qqmlregistration.h>
#include <QAbstractItemModel>
#include <QMap>
#include <QObject>
#include <QPointer>
#include <QSettings>
#include <QSize>
#include <QString>
#include <QStringList>
#include <QThreadPool>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#include "chat_model.h"
#include "choice_previews.h"
#include "members_model.h"
#include "people_controller.h"
#include "ratcast/client/call.h"
#include "ratcast/client/call_monitor.h"
#include "ratcast/client/camera.h"
#include "ratcast/client/preview.h"
#include "ratcast/client/quality_log.h"
#include "ratcast/client/screen_share.h"
#include "ratcast/client/voice.h"
#include "ratcast/engine/audio_device.h"
#include "ratcast/engine/camera_capture.h"
#include "ratcast/engine/in_call.h"
#include "ratcast/engine/screen_awake.h"
#include "ratcast/engine/switchable_output.h"
#include "video_view.h"

namespace ratcast::app {

/// Where the app keeps what lasts from one run to the next — the person's
/// key and what they know, the servers known, the home node's identity and
/// DHT contacts ("home": rooms' nodes keep nothing) — and its log: "ratcast"
/// in the user's local application data (%LOCALAPPDATA% on Windows,
/// ~/.local/share on Linux, ~/Library/Application Support on macOS).
QString data_folder();
/// The project's servers, one store for the whole app: the build's list, or a
/// newer one heard of since and kept in the data folder.
std::shared_ptr<ServerListStore> project_servers();
/// What rooms' nodes kept in the data folder `data` before they were of a
/// moment — the room made here its identity and DHT tables at the top, one
/// joined in "guest" — taken away, and the servers heard of before there was a
/// signed list; the person's and the home node's stay.
void forget_rooms_nodes(const QString& data);

class CallController : public QObject {
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(State state READ state NOTIFY stateChanged)
    /// Links to the room, for the user to send, as web links
    /// (https://ratcast.app/r/#…, to_web_link()): its secret for the
    /// internet — a group's room by the group's link — then the addresses of
    /// the networks this host is on. Any member's will do. join() takes them
    /// and rats:// links alike.
    Q_PROPERTY(QStringList invites READ invites NOTIFY invitesChanged)
    /// The rooms last left, the latest first: their link, `link` (a web
    /// link: the room's secret, or the member's it was joined by), the names
    /// of the others seen there, `names`, and when it was left, `left`. Kept
    /// from one run to the next; a room is kept if anyone else was in it, a
    /// group's never (the group is its way back).
    Q_PROPERTY(QVariantList recentRooms READ recentRooms NOTIFY recentRoomsChanged)
    /// The group whose room this is (its id in hex, as PeopleController's
    /// groups have it); "" for a room of nobody's.
    Q_PROPERTY(QString group READ group NOTIFY groupChanged)
    Q_PROPERTY(QString notice READ notice NOTIFY noticeChanged)
    /// What the others call this side: the user's login name until they say
    /// otherwise. Whitespace runs and control characters are not told, nor
    /// what is past Presence::kMaxNameSize bytes.
    Q_PROPERTY(QString name READ name WRITE setName NOTIFY nameChanged)
    /// A server of the user's own — HOST or HOST:PORT of a ratcast-server — "" for
    /// none, beside the project's: the environment's until the user says
    /// otherwise. Taken as a room is made or joined, and by the person's home
    /// node (PeopleController::server) as it is given.
    Q_PROPERTY(QString server READ server WRITE setServer NOTIFY serverChanged)
    /// The others in the room (MembersModel): peerId, peer (a short one),
    /// name, muted, deafened, speaking, camera, sharing.
    Q_PROPERTY(QAbstractItemModel* members READ members CONSTANT)
    /// The loudest a member can be heard (setVolume()).
    Q_PROPERTY(double maxVolume READ maxVolume CONSTANT)
    /// What is said in the room (ChatModel), from the start of this side's
    /// time in it.
    Q_PROPERTY(ratcast::app::ChatModel* chat READ chat CONSTANT)
    /// The files to go with the next message, in the order attached: maps of
    /// `key` (removeDraftFile()), `name`, `size` (as people read it),
    /// `image`, `url` (an image's, to show) and `ready` — read through.
    Q_PROPERTY(QVariantList draftFiles READ draftFiles NOTIFY draftFilesChanged)
    /// Every file of the draft read through: the message can go.
    Q_PROPERTY(bool draftReady READ draftReady NOTIFY draftFilesChanged)
    /// How many of the others' cameras are shown here: those on, or past
    /// kMostCameras, of the last to speak.
    Q_PROPERTY(int cameras READ cameras NOTIFY camerasChanged)
    /// The microphone silenced, as the user says; kept from one room to the
    /// next. Deafened silences it as well, whatever this says.
    Q_PROPERTY(bool muted READ muted WRITE setMuted NOTIFY mutedChanged)
    /// Nobody heard: the speaker plays silence.
    Q_PROPERTY(bool deafened READ deafened WRITE setDeafened NOTIFY deafenedChanged)
    /// How loud the sound of the share watched plays, beside the voices: from
    /// 0 through 1, as it comes, to maxVolume; whoever's it is.
    Q_PROPERTY(double shareVolume READ shareVolume WRITE setShareVolume NOTIFY shareVolumeChanged)
    /// This side's voice on the microphone.
    Q_PROPERTY(bool speaking READ speaking NOTIFY speakingChanged)
    /// The devices there are, as listDevices() last found them: lists of
    /// maps of `id` and `name`, and `missing` for the one chosen when it is
    /// not there now.
    Q_PROPERTY(QVariantList microphoneDevices READ microphoneDevices NOTIFY devicesChanged)
    Q_PROPERTY(QVariantList speakerDevices READ speakerDevices NOTIFY devicesChanged)
    Q_PROPERTY(QVariantList cameraDevices READ cameraDevices NOTIFY devicesChanged)
    /// The devices used, by id: "" for the system's default (the camera: the
    /// first there is). Kept from one run to the next; in a room, used at once.
    Q_PROPERTY(QString microphoneDevice READ microphoneDevice WRITE setMicrophoneDevice NOTIFY
                   microphoneDeviceChanged)
    Q_PROPERTY(
        QString speakerDevice READ speakerDevice WRITE setSpeakerDevice NOTIFY speakerDeviceChanged)
    Q_PROPERTY(
        QString cameraDevice READ cameraDevice WRITE setCameraDevice NOTIFY cameraDeviceChanged)
    /// This side's camera on: sent while in a room, and with the next one;
    /// kept from one room to the next. Off again if there is none.
    Q_PROPERTY(bool camera READ camera WRITE setCamera NOTIFY cameraChanged)
    /// This side's own camera best shown as a mirror shows one: all but one
    /// looking away from the user (a phone's back camera), as last opened.
    Q_PROPERTY(bool cameraMirrored READ cameraMirrored NOTIFY cameraMirroredChanged)
    /// This side sharing a screen or a window, or the desktop's dialog open
    /// to choose one.
    Q_PROPERTY(bool sharing READ sharing NOTIFY sharingChanged)
    Q_PROPERTY(bool choosing READ choosing NOTIFY choosingChanged)
    /// While choosing, where the desktop has no dialog of its own (X11) and on
    /// Windows, in place of it: the screens or the windows to choose among, a
    /// map each — name (a window's title), window, program (a window's), x, y,
    /// width, height, primary, pictured (what it shows can be seen:
    /// showChoice()) —, answered by chooseScreen(); empty otherwise.
    Q_PROPERTY(QVariantList screenChoices READ screenChoices NOTIFY screenChoicesChanged)
    /// How a share is sent: "auto" — at as many lines as the path and the
    /// computer carry, up to the screen's (SizeAdapter) —, "original" — the
    /// screen's —, or at no more than "1440", "1080" or "720" lines. Kept
    /// from one run to the next; while sharing, taken at once.
    Q_PROPERTY(QString shareSize READ shareSize WRITE setShareSize NOTIFY shareSizeChanged)
    /// The frames a second a share is sent at, at most: 60 or 30. Kept; taken
    /// by the next share.
    Q_PROPERTY(
        int shareFrameRate READ shareFrameRate WRITE setShareFrameRate NOTIFY shareFrameRateChanged)
    /// Whether a screen is shared without the system's border around it, and
    /// without its pointer: through DXGI in place of Windows.Graphics.Capture.
    /// Kept; taken by the next share of a screen, never a window's. Only
    /// where borderlessScreenAvailable.
    Q_PROPERTY(bool borderlessScreen READ borderlessScreen WRITE setBorderlessScreen NOTIFY
                   borderlessScreenChanged)
    /// Whether the system draws a border that can be left out so (Windows 10;
    /// Windows 11 draws none).
    Q_PROPERTY(bool borderlessScreenAvailable READ borderlessScreenAvailable NOTIFY
                   borderlessScreenAvailableChanged)
    /// Whether a window shared with its sound is heard alone: what its
    /// application plays, not all of them. Kept; taken by the next share, or
    /// the next window shown in its place. Only where windowSoundAvailable.
    Q_PROPERTY(bool onlyWindowSound READ onlyWindowSound WRITE setOnlyWindowSound NOTIFY
                   onlyWindowSoundChanged)
    /// Whether this system can tell a window's sound from the others'.
    Q_PROPERTY(
        bool windowSoundAvailable READ windowSoundAvailable NOTIFY windowSoundAvailableChanged)
    /// Whom a share is sent for: "each" — each viewer up to `shareSize`, no
    /// more than its screen shows, its computer decodes and its path
    /// carries, in layers —, "fitted" — one stream for everyone, up to
    /// `shareSize` but no more than the largest screen of them shows, held
    /// down by a computer too slow for it (ScreenShareConfig::fit_one_layer:
    /// one encoder) —, or "same" — one stream at `shareSize`, whatever their
    /// screens and computers (ScreenShareConfig::layers 1). Each in a codec
    /// its viewers decode. Kept; while sharing, taken at once.
    Q_PROPERTY(QString shareFor READ shareFor WRITE setShareFor NOTIFY shareForChanged)
    /// The id of the member whose share plays into `video`; "" for none.
    Q_PROPERTY(QString watching READ watching NOTIFY watchingChanged)
    /// That member as a row of `members` (a map of its roles); empty for none.
    Q_PROPERTY(QVariantMap watched READ watched NOTIFY watchedChanged)
    /// Where the share watched is drawn, and this side's own camera.
    Q_PROPERTY(ratcast::app::VideoView* video READ video WRITE setVideo NOTIFY videoChanged)
    Q_PROPERTY(ratcast::app::VideoView* preview READ preview WRITE setPreview NOTIFY previewChanged)
    /// Where this side's own share is seen while it shares; null: nowhere,
    /// and nothing is done for it (what the view shows stays: a preview
    /// paused).
    Q_PROPERTY(ratcast::app::VideoView* sharePreview READ sharePreview WRITE setSharePreview NOTIFY
                   sharePreviewChanged)
    /// The most of the screen's pixels it is seen on: its pictures are made
    /// to fit within them, to be drawn pixel for pixel. Not the view's own
    /// size, which may follow the picture's shape. Empty: as it was.
    Q_PROPERTY(QSize sharePreviewSize READ sharePreviewSize WRITE setSharePreviewSize NOTIFY
                   sharePreviewSizeChanged)
    /// The pictures a second it is seen at, at most; 0: all that are shared.
    Q_PROPERTY(int sharePreviewFrameRate READ sharePreviewFrameRate WRITE setSharePreviewFrameRate
                   NOTIFY sharePreviewFrameRateChanged)
    /// The call over the last second, as its monitor saw it: a section a part,
    /// the call first, each a map of `title`, `quality`, `reason` and `rows`
    /// (maps of `label` and `value`). Empty outside a room.
    Q_PROPERTY(QVariantList stats READ stats NOTIFY statsChanged)
    /// The call's quality — "good", "fair" or "poor" — and why it is not
    /// good; "" before the first report.
    Q_PROPERTY(QString quality READ quality NOTIFY statsChanged)
    Q_PROPERTY(QString qualityReason READ qualityReason NOTIFY statsChanged)
    /// Print the monitor's report on standard output every so many seconds
    /// while in a room; 0: never.
    Q_PROPERTY(int statsEvery READ statsEvery WRITE setStatsEvery NOTIFY statsEveryChanged)
    /// The people this side knows (PeopleController): its rooms certified as
    /// the person's, its members told apart by whose they are and asked to be
    /// friends, its name the person's. Null: a room of nobody's.
    Q_PROPERTY(
        ratcast::app::PeopleController* people READ people WRITE setPeople NOTIFY peopleChanged)
    /// What is being recorded (Call::record()): "video" — the pictures
    /// shared or watched, with the call's sound, into the user's videos
    /// (.mkv) —, "sound" — the call's sound alone, into their music (.opus)
    /// —, or "" for nothing. It stops as the room is left.
    Q_PROPERTY(QString recording READ recording NOTIFY recordingChanged)
    /// For how long, in seconds, and how much is written, a size to read.
    Q_PROPERTY(int recordingTime READ recordingTime NOTIFY recordingTimeChanged)
    Q_PROPERTY(QString recordingSize READ recordingSize NOTIFY recordingTimeChanged)
    /// The file of the last recording, once it stopped (its first, of a
    /// recording of pictures from more than one sender or codec); "" before.
    Q_PROPERTY(QString recorded READ recorded NOTIFY recordedChanged)

public:
    enum class State { Idle, Joining, InRoom };
    Q_ENUM(State)

    /// The loudest a member is heard: twice the amplitude, +6 dB.
    static constexpr double kMaxVolume = 2.0;
    /// The most of the others' cameras shown at once; past it, those of the
    /// last to speak (CallPlayback::most_cameras): a room of seven sees all.
    static constexpr size_t kMostCameras = 6;
    /// A member whose link stays silent this long is lost, and dialed again
    /// (CallConfig::lost_after): short of librats' 45 s, so that one whose
    /// link no way round brings back is looked for again soon, and long enough
    /// that a network gone for a few seconds is waited out.
    static constexpr std::chrono::seconds kLostAfter{15};
    /// How often how the call goes is written to the log while in a room: the
    /// monitor's report of the time since, a line a part.
    static constexpr std::chrono::seconds kLogStatsEvery{60};
    /// Another's image comes by itself up to this size; a larger one, as
    /// the user asks.
    static constexpr uint64_t kFetchImagesUpTo = 16 * 1024 * 1024;

    /// What the controller takes from the system; tests stand in for it.
    struct Environment {
        /// What every room starts from: where it listens, its protocol.
        CallConfig call = {};
        std::function<Result<ScreenShareSources>(const ScreenShareConfig&, std::stop_token)>
            open_share = {};
        /// Whether open_share can share what a window's application plays
        /// alone (ScreenShareConfig::only_window_sound).
        bool window_sound = false;
        /// Whether a screen shared has a border around it that open_share can
        /// leave out (ScreenShareConfig::desktop_duplication): Windows 10's.
        bool borderless_screen = false;
        /// Each opens the device of the id it is given — "" for the
        /// default — or, not there, the default.
        /// The speaker; null: nothing is played.
        std::function<std::unique_ptr<AudioOutput>(const std::string& device)> open_speaker = {};
        /// The microphone; null: this side is not heard.
        std::function<std::unique_ptr<AudioSource>(const std::string& device)> open_microphone = {};
        /// What the computer plays on the speaker of `device`, in its format:
        /// the echo the microphone is cleaned of, a shared film's too; null:
        /// the speaker's.
        std::function<std::unique_ptr<AudioSource>(const std::string& device)> open_system_sound =
            {};
        /// The camera; null: there is none.
        std::function<std::unique_ptr<VideoSource>(const std::string& device)> open_camera = {};
        /// The devices there are, for the user to choose from; null: none.
        std::function<std::vector<AudioDeviceInfo>()> list_microphones = {};
        std::function<std::vector<AudioDeviceInfo>()> list_speakers = {};
        std::function<std::vector<CameraInfo>()> list_cameras = {};
        /// How the voice is cleaned: its devices' formats and what is done.
        VoiceConfig voice = {};
        /// What the others call this side until the user says otherwise.
        QString name = {};
        /// The server rooms are met at until the user says otherwise.
        QString server = {};
        /// The screen kept on while a share is watched; null: left alone.
        std::function<std::unique_ptr<ScreenAwake>()> keep_screen_awake = {};
        /// The lines a share is shown at on this computer at most: its
        /// largest screen's shorter side, in pixels — what a sender sends it
        /// no more than (Presence::screen_lines). Asked as a room starts and
        /// as screens come and go; null: not said.
        std::function<uint32_t()> screen_lines = {};
        /// The system told of the call while in a room; null: not told.
        std::function<std::unique_ptr<InCall>()> enter_call = {};
        /// The user asked for leave to hear the microphone, where the system
        /// wants it asked, and the answer given to `allowed` on the GUI
        /// thread, at once or later; null: no leave is needed.
        std::function<void(std::function<void(bool allowed)>)> ask_microphone = {};
        /// The same for the camera, as it is turned on.
        std::function<void(std::function<void(bool allowed)>)> ask_camera = {};
        /// Where how each member is heard — how loud, muted here — and the
        /// devices chosen are kept from one run to the next; null: while the
        /// controller lives.
        std::function<std::unique_ptr<QSettings>()> settings = {};
        /// Where a file fetched that is no image is put, under its name or
        /// one not taken there; "": left where the call fetched it
        /// (`call.files_dir`, which each room begins without the last one's
        /// files, and where what is pasted is written).
        QString downloads = {};
        /// Where a recording goes: of the pictures with their sound, and of
        /// the sound alone; "": none is made.
        QString videos = {};
        QString music = {};

        /// This computer's: its desktop, its speaker, the user's data
        /// directory, settings and name, discoverable through the DHT, the
        /// build's server (RATCAST_DEFAULT_SERVER), kMostCameras, kLostAfter,
        /// the project's servers (project_servers()); the files of what is said
        /// fetched into the cache, and those that are no images put among the
        /// user's downloads.
        static Environment system();
    };

    explicit CallController(QObject* parent = nullptr);
    ~CallController() override;

    /// Before the first create() or join().
    void setEnvironment(Environment environment);

    /// Make a room, and be in it: others join by its invites. Made once: a
    /// secret of its own (RoomSecret::random()), the next room another.
    Q_INVOKABLE void create();
    /// Join the room at `link`; a group's link (https://ratcast.app/g/#…),
    /// the group joined (People::join_group()) and its room entered.
    Q_INVOKABLE void join(const QString& link);
    /// Whether `link` is a room's or a group's.
    Q_INVOKABLE bool isRoomLink(const QString& link) const;
    /// Whether `link` leads to the room this side is in (or is joining).
    Q_INVOKABLE bool isThisRoom(const QString& link) const;
    /// join(`link`), the room this side is in left first.
    Q_INVOKABLE void joinInstead(const QString& link);
    /// Be in the room of `group` (its id in hex), one of the person's — its
    /// main channel, a RoomSecret of the group's — with whoever is there:
    /// nobody, maybe, until others come. Its invite is the group's link. In
    /// another room, that one is left first.
    Q_INVOKABLE void enter(const QString& group);
    Q_INVOKABLE void leave();
    /// That room no longer among recentRooms.
    Q_INVOKABLE void forgetRoom(const QString& link);
    /// Ask the desktop for a screen (or a window) and share it, with the
    /// computer's sound if asked. In a room, while the dialog is not open.
    /// Sharing already, it is shown in place of what is, the share going on
    /// with its sound as it is, or with none as it had none — a window's own
    /// (onlyWindowSound) giving way to that of what is shown now.
    Q_INVOKABLE void share(bool window, bool sound);
    /// Stop sharing; or, while the desktop's dialog is open, call it off,
    /// a share going on as it was.
    Q_INVOKABLE void stopSharing();
    /// The one of screenChoices at `index` shared; -1 (or one not there):
    /// none, the choice called off as stopSharing() calls it off.
    Q_INVOKABLE void chooseScreen(int index);
    /// What the one of screenChoices at `index` shows, small and as it moves,
    /// into `view` until the choice is made; null: nowhere, for one no longer
    /// in sight — each shown costs a capture of it. Nothing comes of a window
    /// minimised until it is back, nor of one not `pictured`.
    Q_INVOKABLE void showChoice(int index, ratcast::app::VideoView* view);
    /// Watch the share of the member of `id`; "": none.
    Q_INVOKABLE void watch(const QString& id);
    /// How loud the member of `id` is heard on this side alone: from 0
    /// through 1, as they come, to kMaxVolume; kept for them, in this room
    /// and the next.
    Q_INVOKABLE void setVolume(const QString& id, double volume);
    /// The member of `id` not heard on this side at all, their volume kept.
    /// Both are kept for the person whose the member is, whichever of their
    /// devices or rooms, where it is known (Member::person).
    Q_INVOKABLE void setMutedHere(const QString& id, bool muted);
    /// Ask the member of `id` to be a friend, by the card its presence
    /// carries (Member::befriendable).
    Q_INVOKABLE void addFriend(const QString& id);
    /// Ring a friend (the key in hex) to this room, made first when there
    /// is none (People::ring()).
    Q_INVOKABLE void ring(const QString& person);
    /// Answer a friend's ring by joining its room, leaving this one first.
    Q_INVOKABLE void acceptRing(const QString& id);
    /// Draw the camera of the member of `id` into `view`; null: nowhere.
    Q_INVOKABLE void setCameraView(const QString& id, ratcast::app::VideoView* view);
    /// Say `text` to the room, its ends trimmed, its line breaks kept and
    /// any other control character dropped, with the files of the draft:
    /// false for nothing to say, for files not ready yet (draftReady), and,
    /// with a notice, for too much (ChatMessage::kMaxTextSize).
    Q_INVOKABLE bool say(const QString& text);
    /// The local files of `urls` to go with the next message, made ready
    /// meanwhile; a folder, or past ChatMessage::kMaxAttachments, with a
    /// notice.
    Q_INVOKABLE void attachFiles(const QList<QUrl>& urls);
    /// What the clipboard holds to go with the next message, if it is a
    /// file or an image (and no text): false, with nothing done, else.
    Q_INVOKABLE bool attachClipboard();
    /// A file of the draft taken off it.
    Q_INVOKABLE void removeDraftFile(int key);
    /// Fetch the file of `id` (hex) of what was said: of its sayer, or any
    /// member that has it.
    Q_INVOKABLE void fetchFile(const QString& id);
    Q_INVOKABLE void stopFetching(const QString& id);
    /// Open a file of what was said that is here, as the system does; show
    /// it in its folder.
    Q_INVOKABLE void openFile(const QString& id);
    Q_INVOKABLE void showFile(const QString& id);
    /// A copy of the file of `id` that is here put among the downloads: its
    /// path, or "" with a notice.
    Q_INVOKABLE QString saveFile(const QString& id);
    /// Put `text` on the clipboard: an invite, for the user to send.
    Q_INVOKABLE void copy(const QString& text);
    /// Look at what devices there are now, for the user to choose from.
    Q_INVOKABLE void listDevices();
    /// Record the room from now on: the pictures with the sound (`video`),
    /// or the sound alone. In a room, recording nothing yet; a notice if it
    /// cannot begin.
    Q_INVOKABLE void startRecording(bool video);
    Q_INVOKABLE void stopRecording();
    /// The folder of the last recording, in the file manager.
    Q_INVOKABLE void showRecorded();

    State state() const { return state_; }
    QStringList invites() const { return invites_; }
    QVariantList recentRooms() const { return recent_; }
    QString group() const { return group_; }
    QString notice() const { return notice_; }
    QString name() const { return name_; }
    void setName(const QString& name);
    QString server() const { return server_; }
    void setServer(const QString& server);
    MembersModel* members() { return &members_; }
    static double maxVolume() { return kMaxVolume; }
    ChatModel* chat() { return &chat_; }
    QVariantList draftFiles() const;
    bool draftReady() const;
    const MembersModel& memberList() const { return members_; }
    int cameras() const { return cameras_on_; }
    bool muted() const { return muted_; }
    void setMuted(bool muted);
    bool deafened() const { return deafened_; }
    void setDeafened(bool deafened);
    double shareVolume() const { return share_volume_; }
    void setShareVolume(double volume);
    bool speaking() const { return speaking_; }
    QVariantList microphoneDevices() const { return listed_[Microphone]; }
    QVariantList speakerDevices() const { return listed_[Speaker]; }
    QVariantList cameraDevices() const { return listed_[Camera]; }
    QString microphoneDevice() const { return chosen_[Microphone].id; }
    void setMicrophoneDevice(const QString& id) { choose(Microphone, id); }
    QString speakerDevice() const { return chosen_[Speaker].id; }
    void setSpeakerDevice(const QString& id) { choose(Speaker, id); }
    QString cameraDevice() const { return chosen_[Camera].id; }
    void setCameraDevice(const QString& id) { choose(Camera, id); }
    bool camera() const { return camera_; }
    void setCamera(bool on);
    bool cameraMirrored() const { return camera_mirrored_; }
    bool sharing() const { return sharing_; }
    bool choosing() const { return choosing_; }
    QVariantList screenChoices() const { return screen_choices_; }
    QString shareSize() const { return share_size_; }
    void setShareSize(const QString& size);
    int shareFrameRate() const { return share_frame_rate_; }
    void setShareFrameRate(int frames);
    bool borderlessScreen() const { return borderless_screen_; }
    void setBorderlessScreen(bool enabled);
    bool borderlessScreenAvailable() const { return environment_.borderless_screen; }
    bool onlyWindowSound() const { return only_window_sound_; }
    void setOnlyWindowSound(bool only);
    bool windowSoundAvailable() const { return environment_.window_sound; }
    QString shareFor() const { return share_for_; }
    void setShareFor(const QString& viewers);
    QString watching() const { return watching_; }
    QVariantMap watched() const { return watched_; }
    VideoView* video() const { return video_; }
    void setVideo(VideoView* video);
    VideoView* preview() const { return preview_; }
    void setPreview(VideoView* view);
    VideoView* sharePreview() const { return share_preview_view_; }
    void setSharePreview(VideoView* view);
    QSize sharePreviewSize() const { return share_preview_size_; }
    void setSharePreviewSize(QSize size);
    int sharePreviewFrameRate() const { return share_preview_frame_rate_; }
    void setSharePreviewFrameRate(int frames);
    QVariantList stats() const { return stats_; }
    QString quality() const { return quality_; }
    QString qualityReason() const { return quality_reason_; }
    int statsEvery() const { return stats_every_; }
    void setStatsEvery(int seconds);
    PeopleController* people() const { return people_; }
    void setPeople(PeopleController* people);
    QString recording() const { return recording_; }
    int recordingTime() const { return recording_time_; }
    QString recordingSize() const { return recording_size_; }
    QString recorded() const { return recorded_; }

Q_SIGNALS:
    void stateChanged();
    void invitesChanged();
    void groupChanged();
    void recentRoomsChanged();
    void noticeChanged();
    void nameChanged();
    void serverChanged();
    void camerasChanged();
    void mutedChanged();
    void deafenedChanged();
    void shareVolumeChanged();
    void speakingChanged();
    void devicesChanged();
    void microphoneDeviceChanged();
    void speakerDeviceChanged();
    void cameraDeviceChanged();
    void cameraChanged();
    void cameraMirroredChanged();
    void sharingChanged();
    void choosingChanged();
    void screenChoicesChanged();
    void shareSizeChanged();
    void shareFrameRateChanged();
    void borderlessScreenChanged();
    void borderlessScreenAvailableChanged();
    void onlyWindowSoundChanged();
    void windowSoundAvailableChanged();
    void shareForChanged();
    void watchingChanged();
    void watchedChanged();
    void videoChanged();
    void previewChanged();
    void sharePreviewChanged();
    void sharePreviewSizeChanged();
    void sharePreviewFrameRateChanged();
    void statsChanged();
    void statsEveryChanged();
    void peopleChanged();
    void draftFilesChanged();
    void recordingChanged();
    void recordingTimeChanged();
    void recordedChanged();

private:
    struct Pictures;
    struct Cameras;

    void set_state(State state);
    /// The people's home node told whether this side is in a room.
    void tell_in_room();
    /// In a group's room whose link was reset meanwhile: into its new one.
    void follow_group();
    void set_notice(QString notice);
    void set_sharing(bool sharing);
    void set_choosing(bool choosing);
    void set_screen_choices(QVariantList choices, std::shared_ptr<ChoicePreviews> previews = {});
    /// shareSize, shareFrameRate, shareFor and onlyWindowSound as the settings
    /// keep them.
    void load_share_settings();
    /// How the recording goes, each second: its time, its size, a failure.
    void update_recording();
    /// The recording stopped, the file kept as `recorded`; `notice` says
    /// why, if it was not the user.
    void finish_recording(QString notice = {});
    void set_watching(QString id);
    /// Start the call `config` says and be in `state`: talking, reporting.
    void start(CallConfig config, State state);
    /// The server named, into `config`; false, with a notice, if it is none.
    bool meet_at_server(CallConfig& config);
    /// The sources the desktop gave for the share asked in room `generation`
    /// — to show in place of the one shared, if `switching` — or why not.
    void share_opened(uint64_t generation, const ScreenShareConfig& config, bool switching,
                      Result<ScreenShareSources> sources);
    /// `pictures`, seen in `sharePreview` as they are shared.
    std::unique_ptr<VideoSource> previewed(std::unique_ptr<VideoSource> pictures);
    /// The share over: withdrawn, and no longer seen.
    void stop_share();
    /// A call's handlers, which bring its events onto the GUI thread for
    /// as long as it is the call of `generation`.
    CallHandlers handlers(uint64_t generation);
    /// Run `event` on the GUI thread if the call of `generation` is still on.
    void post(uint64_t generation, std::function<void()> event);
    /// This side's voice on the call just started, if there is a microphone
    /// and the user allows it, and its camera if on.
    void talk();
    /// The microphone, cleaned of the echo, sent as this side's voice; a
    /// notice if it cannot be.
    void start_microphone();
    /// The microphone and the speaker as muted and deafened say, and the
    /// others told.
    void apply_voice();
    /// The camera, sent and seen; off with `notice` if it cannot be.
    void start_camera();
    void open_camera();
    void camera_off(QString notice = {});
    /// Draw what `pictures` gets into `view` from now on, as `slot` keeps it.
    static bool attach(QPointer<VideoView>& slot, Pictures& pictures, VideoView* view);
    /// Say who this side is to the others, as it is now.
    void tell_presence();
    /// The others, and this side's own voice, as they are now: a few times a
    /// second, and as the call says something changed.
    void update_members();
    /// `watched` anew, from the row of the member watched.
    void update_watched();
    /// The devices the user chooses among.
    enum Device { Microphone, Speaker, Camera, kDevices };
    /// One chosen: its id, and its name as it was listed then, to show
    /// while it is not there.
    struct Chosen {
        QString id;
        QString name;
    };
    /// What the settings keep.
    void load_devices();
    /// The id of the device chosen, "" for the default: what the
    /// environment opens.
    std::string chosen_id(Device device) const;
    /// `device` as `id` from now on: kept, saved, and used at once.
    void choose(Device device, const QString& id);
    /// The speaker of the room switched to the one chosen, and the echo
    /// heard from it.
    void switch_speaker();
    /// How a member is heard on this side, as the user set it.
    struct Hearing {
        double volume = 1.0;
        bool muted = false;
        friend bool operator==(const Hearing&, const Hearing&) = default;
    };
    /// What the settings keep, and the call told it.
    void load_hearing();
    /// The rooms last left, as the settings keep them; kept anew.
    void load_recent();
    void save_recent();
    /// The room being left among recentRooms, first, if anyone else was seen.
    void remember_room();
    /// `id` heard so from now on: kept, saved, the call told.
    void hear(const QString& id, Hearing hearing);
    void tell_hearing(const QString& id, const Hearing& hearing);
    /// What how `peer` is heard is kept under: their person's key where it is
    /// known, else the peer's.
    QString hearing_key(const PeerId& peer) const;
    void update_levels();
    /// Report on the call just started, every second and, if asked, on
    /// standard output.
    void start_monitoring();
    void stop_monitoring();
    void update_stats();
    void print_stats();
    void log_stats();
    /// Poor as a warning, the rest as information.
    static void log_quality(const std::vector<QualityEvent>& events);
    /// Back to Idle; `notice` says why, if it was not the user.
    void end(QString notice = {});

    /// A file of the draft: being read through, or ready.
    struct DraftFile {
        int key = 0;
        QString path;
        std::optional<SharedFile> file;  ///< ready
        std::shared_ptr<std::atomic<bool>> stop = std::make_shared<std::atomic<bool>>(false);
    };
    /// The file at `path` on the draft, read through off the GUI thread.
    void prepare(const QString& path);
    void prepared(int key, Result<SharedFile> file);
    void clear_draft();
    /// The files of a message new here as they are: here already, or an
    /// image coming by itself.
    void follow_files(const ChatMessage& message);
    void fetched(const FileId& id, Result<std::string> path);
    /// A file of what was said, here: its path; "" for none.
    QString here(const QString& id) const;
    /// The folder the call fetches into, left as a new room finds it: the
    /// last one's files gone.
    void clear_files();

    Environment environment_;
    State state_ = State::Idle;
    QStringList invites_;
    QString group_;                ///< the group whose room this is, in hex
    QString group_link_;           ///< its link, the room's first invite
    std::optional<RatsUrl> room_;  ///< where this room is met
    QString room_link_;            ///< its own link, to come back by; "" for a group's
    QStringList seen_;             ///< the names of the others seen in it
    bool met_ = false;             ///< anyone else seen in it, named or not
    QVariantList recent_;
    QString notice_;
    QString name_;
    QString server_;
    MembersModel members_;
    ChatModel chat_;
    std::vector<DraftFile> draft_;
    int draft_key_ = 0;
    /// Reads the draft's files through; waited for as the controller goes.
    QThreadPool files_pool_;
    QMap<QString, Hearing> hearing_;          ///< the members not heard as they come, by id
    std::map<PeerId, Hearing> told_hearing_;  ///< what the call was told of each peer
    QPointer<PeopleController> people_;
    std::array<QVariantList, kDevices> listed_;
    std::array<Chosen, kDevices> chosen_;
    int cameras_on_ = 0;
    bool muted_ = false;
    bool deafened_ = false;
    double share_volume_ = 1.0;
    bool speaking_ = false;
    bool heard_ = false;  ///< the microphone allowed in this room
    bool camera_ = false;
    int camera_turn_ = 0;  ///< which turning on an answer to ask_camera is for
    bool camera_mirrored_ = true;
    bool sharing_ = false;
    bool choosing_ = false;
    QVariantList screen_choices_;
    std::shared_ptr<ChoicePreviews> choice_previews_;  ///< what they show
    QString watching_;
    QVariantMap watched_;
    QTimer levels_;
    QTimer reporting_;
    QTimer printing_;
    QTimer logging_;
    QTimer recording_timer_;
    QString recording_;       ///< "video", "sound" or ""
    QString recording_path_;  ///< its first file
    int recording_time_ = 0;
    QString recording_size_;
    QString recorded_;
    QVariantList stats_;
    QString quality_;
    QString quality_reason_;
    QString share_size_ = QStringLiteral("auto");
    int share_frame_rate_ = 60;
    QString share_for_ = QStringLiteral("each");
    bool borderless_screen_ = false;
    bool only_window_sound_ = false;
    bool share_sound_ = false;       ///< the share going on was asked with sound
    bool share_sound_only_ = false;  ///< and that is its window's alone
    int stats_every_ = 0;
    unsigned printed_seconds_ = 0;  ///< into the call, as printed
    QPointer<VideoView> video_;
    QPointer<VideoView> preview_;
    QPointer<VideoView> share_preview_view_;
    QSize share_preview_size_{int(PreviewConfig{}.max_width), int(PreviewConfig{}.max_height)};
    int share_preview_frame_rate_ = int(PreviewConfig{}.frame_rate);
    /// Where the share watched goes, and this side's camera: each its view.
    std::shared_ptr<Pictures> pictures_;
    std::shared_ptr<Pictures> preview_pictures_;
    /// Where each member's camera goes, asked by the call's threads.
    std::shared_ptr<Cameras> cameras_;
    QMap<QString, QPointer<VideoView>> camera_views_;  ///< by member id

    /// Counts rooms begun: events and dialogs of an earlier one are dropped.
    uint64_t generation_ = 0;
    /// The user's answer among the screens, which the dialog's thread waits
    /// for: none yet, or the index chosen (none: called off).
    struct ScreenAnswer {
        std::mutex mutex;
        std::condition_variable_any answered;
        std::optional<std::optional<size_t>> answer;
    };
    std::shared_ptr<ScreenAnswer> screen_answer_;  ///< the last share's
    std::jthread dialog_;                          ///< the desktop's, or ours
    std::unique_ptr<InCall> in_call_;              ///< while in a room
    std::unique_ptr<VoiceChannel> voice_;
    std::unique_ptr<ScreenAwake> awake_;         ///< while a share is watched
    std::shared_ptr<Preview> share_preview_;     ///< while sharing; its pictures hold it too
    std::unique_ptr<SwitchableOutput> speaker_;  ///< the voice channel's, of the device chosen
    std::unique_ptr<Call> call_;                 ///< after the speaker: it plays into it
    /// After the call, which they watch: the panel's, standard output's and
    /// the log's.
    std::unique_ptr<CallMonitor> monitor_;
    std::unique_ptr<CallMonitor> printer_;
    std::unique_ptr<CallMonitor> logger_;
    QualityLog quality_log_;  ///< fed the panel's reports
};

}  // namespace ratcast::app

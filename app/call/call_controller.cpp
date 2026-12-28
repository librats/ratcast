#include "call_controller.h"

#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QMetaObject>
#include <QMimeData>
#include <QScreen>
#include <QStandardPaths>
#include <QVariantMap>
#ifdef Q_OS_ANDROID
#include <QPermissions>
#endif

#include <algorithm>
#include <array>
#include <cstdio>
#include <filesystem>
#include <iterator>
#include <map>
#include <mutex>
#include <string>
#include <tuple>
#include <utility>

#include "attachments.h"
#include "ratcast/log.h"

namespace ratcast::app {
namespace {

QString describe(Errc error) { return QString::fromLatin1(to_string(error)); }

QString id_of(const PeerId& peer) { return QString::fromStdString(peer.to_hex()); }

const QString kShareSize = QStringLiteral("share/size");
const QString kShareFrameRate = QStringLiteral("share/frameRate");
const QString kShareFor = QStringLiteral("share/for");
const QString kBorderlessScreen = QStringLiteral("share/borderlessScreen");
const QString kOnlyWindowSound = QStringLiteral("share/onlyWindowSound");
const QStringList kShareSizes = {QStringLiteral("auto"), QStringLiteral("original"),
                                 QStringLiteral("1440"), QStringLiteral("1080"),
                                 QStringLiteral("720")};
const QList<int> kShareFrameRates = {60, 30};
const QStringList kShareFors = {QStringLiteral("each"), QStringLiteral("fitted"),
                                QStringLiteral("same")};

/// A shareFor as ScreenShareConfig has it: the most layers — as many as the
/// viewers need, or one for all — and whether one is planned for them.
std::pair<size_t, bool> layers_of(const QString& viewers) {
    if (viewers == QStringLiteral("fitted")) return {1, true};
    if (viewers == QStringLiteral("same")) return {1, false};
    return {ScreenShareConfig{}.layers, false};
}

/// A shareSize as ScreenShareConfig has it: the most lines, and whether fewer
/// as the path and the computer need.
std::pair<uint32_t, bool> lines_of(const QString& size) {
    if (size == QStringLiteral("auto")) return {0, true};
    if (size == QStringLiteral("original")) return {0, false};
    return {size.toUInt(), false};
}

/// A device chosen as the log names it: by its name, or the system's default.
std::string device_named(const QString& id, const QString& name) {
    if (id.isEmpty()) return "the default";
    return '"' + (name.isEmpty() ? id : name).toStdString() + '"';
}

/// `name` as a presence may carry it: whitespace runs made one space, control
/// characters dropped, and cut to whole characters within kMaxNameSize bytes.
std::string presence_name(const QString& name) {
    QString kept;
    for (const QChar c : name.simplified()) {
        if (c.category() != QChar::Other_Control) kept += c;
    }
    while (kept.toUtf8().size() > qsizetype(Presence::kMaxNameSize)) {
        kept.chop(kept.back().isLowSurrogate() ? 2 : 1);  // a whole pair, never half
    }
    return kept.toStdString();
}

/// `text` as a message may carry it: line breaks as "\n", other control
/// characters dropped, the ends trimmed.
std::string chat_text(QString text) {
    text.replace(QStringLiteral("\r\n"), QStringLiteral("\n"));
    text.replace(u'\r', u'\n');
    QString kept;
    for (const QChar c : std::as_const(text)) {
        if (c == u'\n' || c == u'\t' || c.category() != QChar::Other_Control) kept += c;
    }
    return kept.trimmed().toStdString();
}

/// The login name of the user running this.
QString user_name() {
    QString name = qEnvironmentVariable("USER");
    if (name.isEmpty()) name = qEnvironmentVariable("USERNAME");  // Windows
    return name;
}

/// What was listed; nothing if it could not be.
template <typename Info>
std::vector<Info> or_none(Result<std::vector<Info>> listed) {
    return listed ? std::move(*listed) : std::vector<Info>{};
}

/// A report's sections as QML reads them.
QVariantList to_variant(const std::vector<ReportSection>& sections) {
    QVariantList list;
    for (const ReportSection& section : sections) {
        QVariantList rows;
        for (const auto& [label, value] : section.rows) {
            rows.push_back(QVariantMap{{QStringLiteral("label"), QString::fromStdString(label)},
                                       {QStringLiteral("value"), QString::fromStdString(value)}});
        }
        list.push_back(QVariantMap{
            {QStringLiteral("title"), QString::fromStdString(section.title)},
            {QStringLiteral("quality"), QString::fromLatin1(to_string(section.verdict.quality))},
            {QStringLiteral("reason"), QString::fromStdString(section.verdict.reason)},
            {QStringLiteral("rows"), rows},
        });
    }
    return list;
}

}  // namespace

/// Where pictures go: whichever view is set, from a player's or a source's
/// thread.
struct CallController::Pictures {
    std::mutex mutex;
    VideoView::Sink sink;

    void set(VideoView::Sink to) {
        std::lock_guard lock(mutex);
        sink = std::move(to);
    }
    void operator()(VideoFrame picture) {
        std::lock_guard lock(mutex);
        if (sink) sink(std::move(picture));
    }
};

/// Where each member's camera goes, by member id: asked by a camera's player
/// as it starts, set by QML as it shows one, whichever comes first.
struct CallController::Cameras {
    std::mutex mutex;
    std::map<QString, std::shared_ptr<Pictures>> by_member;

    std::shared_ptr<Pictures> of(const QString& id) {
        std::lock_guard lock(mutex);
        std::shared_ptr<Pictures>& pictures = by_member[id];
        if (!pictures) pictures = std::make_shared<Pictures>();
        return pictures;
    }
    void clear() {
        std::lock_guard lock(mutex);
        by_member.clear();
    }
};

QString data_folder() {
#ifdef Q_OS_ANDROID
    // The application's own storage: the shared one (Generic) asks the user.
    return QStandardPaths::writableLocation(QStandardPaths::AppDataLocation);
#else
    return QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation) +
           QStringLiteral("/ratcast");
#endif
}

std::shared_ptr<ServerListStore> project_servers() {
    static const auto store = std::make_shared<ServerListStore>(ServerListStore::built_in(
        std::filesystem::path(data_folder().toStdString()) / ServerListStore::kFile));
    return store;
}

void forget_rooms_nodes(const QString& data) {
    const std::filesystem::path folder(data.toStdString());
    std::error_code ignored;
    for (const char* file : {"identity.key", "dht_routing.json", "dht_routing_v6.json", "servers"})
        std::filesystem::remove(folder / file, ignored);
    std::filesystem::remove_all(folder / "guest", ignored);
}

CallController::Environment CallController::Environment::system() {
    Environment environment;
    environment.name = user_name();
    environment.server = QStringLiteral(RATCAST_DEFAULT_SERVER);
    environment.call.discoverable = true;
    environment.call.playback.most_cameras = kMostCameras;
    // Pictures in GPU memory where the views draw them there; read into
    // memory in the decoder's thread where they would not.
    environment.call.playback.video.gpu = VideoView::drawsGpuPictures();
    environment.call.lost_after = kLostAfter;
    environment.call.project_servers = project_servers();
    environment.open_share = [](const ScreenShareConfig& config, std::stop_token cancel) {
        return open_screen_share(config, std::move(cancel));
    };
#ifdef Q_OS_WIN
    environment.window_sound = true;
#endif
    environment.borderless_screen = screen_capture_bordered();
    environment.screen_lines = [] {
        uint32_t lines = 0;
        for (const QScreen* screen : QGuiApplication::screens()) {
            const QSize size = screen->size() * screen->devicePixelRatio();
            lines = std::max(lines, uint32_t(std::max(0, std::min(size.width(), size.height()))));
        }
        return lines;
    };
    environment.open_speaker = [format = environment.voice.speaker](const std::string& device) {
        Result<std::unique_ptr<AudioOutput>> speaker =
            open_audio_output({.format = format, .device = device, .call = true});
        return speaker ? std::move(*speaker) : nullptr;
    };
    environment.open_microphone = [format =
                                       environment.voice.microphone](const std::string& device) {
        Result<std::unique_ptr<AudioSource>> microphone =
            open_audio_capture({.format = format, .device = device, .call = true});
        return microphone ? std::move(*microphone) : nullptr;
    };
    environment.open_camera = [](const std::string& device) -> std::unique_ptr<VideoSource> {
        CameraOptions options = call_camera_options();
        options.id = device;
        Result<std::unique_ptr<VideoSource>> camera = ratcast::open_camera(options);
        return camera ? std::move(*camera) : nullptr;
    };
    environment.open_system_sound = [format =
                                         environment.voice.speaker](const std::string& device) {
        Result<std::unique_ptr<AudioSource>> sound = open_audio_capture(
            {.format = format, .source = AudioCaptureSource::SystemSound, .device = device});
        return sound ? std::move(*sound) : nullptr;
    };
    // None listed is no reason to say so: the defaults are there all the same.
    environment.list_microphones = [] { return or_none(list_audio_inputs()); };
    environment.list_speakers = [] { return or_none(list_audio_outputs()); };
    environment.list_cameras = [] { return or_none(ratcast::list_cameras()); };
    environment.keep_screen_awake = [] { return ratcast::keep_screen_awake("Watching a share"); };
    environment.enter_call = [] { return ratcast::enter_call(); };
#ifdef Q_OS_ANDROID
    // Asked of the user here; desktops ask as the microphone opens, or not.
    environment.ask_microphone = [](std::function<void(bool)> allowed) {
        const QMicrophonePermission microphone;
        if (qApp->checkPermission(microphone) == Qt::PermissionStatus::Granted) {
            allowed(true);
            return;
        }
        qApp->requestPermission(microphone, qApp,
                                [allowed = std::move(allowed)](const QPermission& answer) {
                                    allowed(answer.status() == Qt::PermissionStatus::Granted);
                                });
    };
    environment.ask_camera = [](std::function<void(bool)> allowed) {
        const QCameraPermission camera;
        if (qApp->checkPermission(camera) == Qt::PermissionStatus::Granted) {
            allowed(true);
            return;
        }
        qApp->requestPermission(camera, qApp,
                                [allowed = std::move(allowed)](const QPermission& answer) {
                                    allowed(answer.status() == Qt::PermissionStatus::Granted);
                                });
    };
#endif
    environment.settings = [] { return std::make_unique<QSettings>(); };
    environment.call.files_dir =
        (QStandardPaths::writableLocation(QStandardPaths::CacheLocation) + QStringLiteral("/chat"))
            .toStdString();
    environment.downloads = QStandardPaths::writableLocation(QStandardPaths::DownloadLocation);
    environment.videos = QStandardPaths::writableLocation(QStandardPaths::MoviesLocation);
    environment.music = QStandardPaths::writableLocation(QStandardPaths::MusicLocation);
    return environment;
}

CallController::CallController(QObject* parent)
    : QObject(parent),
      environment_(Environment::system()),
      name_(environment_.name),
      server_(environment_.server),
      pictures_(std::make_shared<Pictures>()),
      preview_pictures_(std::make_shared<Pictures>()),
      cameras_(std::make_shared<Cameras>()) {
    levels_.setInterval(100);
    connect(&levels_, &QTimer::timeout, this, [this] {
        update_levels();
        update_members();
    });
    reporting_.setInterval(1000);
    connect(&reporting_, &QTimer::timeout, this, &CallController::update_stats);
    connect(&printing_, &QTimer::timeout, this, &CallController::print_stats);
    logging_.setInterval(std::chrono::milliseconds(kLogStatsEvery));
    connect(&logging_, &QTimer::timeout, this, &CallController::log_stats);
    recording_timer_.setInterval(1000);
    connect(&recording_timer_, &QTimer::timeout, this, &CallController::update_recording);
    load_hearing();
    load_devices();
    load_recent();
    load_share_settings();
    // A screen come or gone: the lines a share is shown at told the room.
    if (auto* gui = qobject_cast<QGuiApplication*>(QCoreApplication::instance())) {
        const auto screens_changed = [this] {
            if (call_ && environment_.screen_lines)
                call_->set_screen_lines(environment_.screen_lines());
        };
        connect(gui, &QGuiApplication::screenAdded, this, screens_changed);
        connect(gui, &QGuiApplication::screenRemoved, this, screens_changed);
    }
}

CallController::~CallController() {
    for (const DraftFile& file : draft_) *file.stop = true;
    files_pool_.waitForDone();
    // Closed in a room: the way back kept all the same.
    if (call_) remember_room();
    ++generation_;
    dialog_.request_stop();
    if (dialog_.joinable()) dialog_.join();
    monitor_.reset();
    printer_.reset();
    logger_.reset();
    call_.reset();
    speaker_.reset();
    voice_.reset();
}

void CallController::setEnvironment(Environment environment) {
    environment_ = std::move(environment);
    setName(environment_.name);
    setServer(environment_.server);
    load_hearing();
    load_devices();
    load_recent();
    load_share_settings();
    Q_EMIT windowSoundAvailableChanged();
    Q_EMIT borderlessScreenAvailableChanged();
}

bool CallController::attach(QPointer<VideoView>& slot, Pictures& pictures, VideoView* view) {
    if (view == slot) return false;
    slot = view;
    pictures.set(view ? view->sink() : VideoView::Sink{});
    return true;
}

void CallController::setVideo(VideoView* video) {
    if (attach(video_, *pictures_, video)) Q_EMIT videoChanged();
}

void CallController::setPreview(VideoView* view) {
    if (attach(preview_, *preview_pictures_, view)) Q_EMIT previewChanged();
}

void CallController::setSharePreview(VideoView* view) {
    if (view == share_preview_view_) return;
    share_preview_view_ = view;
    // None: nothing taken or made small for it.
    if (share_preview_) share_preview_->set_sink(view ? view->sink() : VideoView::Sink{});
    Q_EMIT sharePreviewChanged();
}

void CallController::setSharePreviewSize(QSize size) {
    if (size.isEmpty() || size == share_preview_size_) return;
    share_preview_size_ = size;
    if (share_preview_) share_preview_->set_size(uint32_t(size.width()), uint32_t(size.height()));
    Q_EMIT sharePreviewSizeChanged();
}

void CallController::setSharePreviewFrameRate(int frames) {
    frames = std::max(frames, 0);
    if (frames == share_preview_frame_rate_) return;
    share_preview_frame_rate_ = frames;
    if (share_preview_) share_preview_->set_frame_rate(uint32_t(frames));
    Q_EMIT sharePreviewFrameRateChanged();
}

void CallController::setCameraView(const QString& id, VideoView* view) {
    QPointer<VideoView>& slot = camera_views_[id];
    attach(slot, *cameras_->of(id), view);
    if (!view) camera_views_.remove(id);
}

// ── In and out of a room ────────────────────────────────────────────────────

void CallController::setServer(const QString& server) {
    if (server == server_) return;
    server_ = server;
    if (people_) people_->setServer(server_);
    Q_EMIT serverChanged();
}

bool CallController::meet_at_server(CallConfig& config) {
    const std::string server = server_.trimmed().toStdString();
    if (server.empty()) return true;
    const std::optional<librats::HostAddress> parsed = parse_server(server);
    if (!parsed) {
        set_notice(tr("'%1' is no server: HOST or HOST:PORT, please.").arg(server_.trimmed()));
        return false;
    }
    if (std::ranges::find(config.servers, *parsed) == config.servers.end())
        config.servers.push_back(*parsed);
    return true;
}

void CallController::create() {
    if (state_ != State::Idle) return;
    CallConfig config = environment_.call;
    // Made once: a secret of its own, met under by whoever is given it — the
    // next room another, this one's link no way into it.
    config.discoverable = false;
    config.dial = RoomSecret::random();
    if (!meet_at_server(config)) return;
    LOG_INFO("app", "making a room");
    start(std::move(config), State::InRoom);
}

void CallController::join(const QString& link) {
    if (state_ != State::Idle) return;
    const std::string text = link.trimmed().toStdString();
    if (parse_group_link(text)) {
        if (!people_ || !people_->people()) {
            set_notice(tr("Groups are not reachable: the network did not start."));
            return;
        }
        const Result<Group> joined = people_->people()->join_group(text);
        if (joined) enter(QString::fromStdString(joined->id.to_hex()));
        return;
    }
    const std::optional<RatsLink> url = parse_rats_link(text);
    if (!url) {
        set_notice(tr("That is not a link to a room."));
        return;
    }
    LOG_INFO("app", "joining " << to_string(*url));
    CallConfig config = environment_.call;
    config.discoverable = false;
    config.dial = url->url;
    // The room's servers first: they are what its invites name on.
    config.servers = url->via;
    if (!meet_at_server(config)) return;
    start(std::move(config), State::Joining);
}

void CallController::enter(const QString& group) {
    if (!people_ || !people_->people()) return;
    if (state_ != State::Idle && group == group_) return;  // there already
    const std::optional<GroupId> id = GroupId::from_hex(group.toStdString());
    const std::optional<Group> found = id ? people_->people()->group(*id) : std::nullopt;
    if (!found) {
        set_notice(tr("That group is not one of yours."));
        return;
    }
    if (state_ != State::Idle) end();
    LOG_INFO("app", "into the room of group " << id->tag());
    // A room like any other, its secret the group's.
    CallConfig config = environment_.call;
    config.discoverable = false;
    config.dial = found->room;
    if (!meet_at_server(config)) return;
    group_ = group;
    group_link_ = QString::fromStdString(found->link);
    Q_EMIT groupChanged();
    start(std::move(config), State::InRoom);
}

bool CallController::isRoomLink(const QString& link) const {
    const std::string text = link.trimmed().toStdString();
    return parse_group_link(text).has_value() || parse_rats_link(text).has_value();
}

bool CallController::isThisRoom(const QString& link) const {
    if (state_ == State::Idle) return false;
    const std::string text = link.trimmed().toStdString();
    if (const std::optional<GroupLink> group = parse_group_link(text))
        return QString::fromStdString(group->group.to_hex()) == group_;
    const std::optional<RatsLink> url = parse_rats_link(text);
    if (!url) return false;
    if (room_ && *room_ == url->url) return true;
    // Its other ways in: by address, on a network with no server.
    return std::ranges::any_of(invites_, [&](const QString& invite) {
        const std::optional<RatsLink> ours = parse_rats_link(invite.toStdString());
        return ours && ours->url == url->url;
    });
}

void CallController::joinInstead(const QString& link) {
    if (!isRoomLink(link)) return;
    if (state_ != State::Idle) end();
    join(link);
}

void CallController::start(CallConfig config, State state) {
    room_ = config.dial;
    // The way back, kept as it is left: the room's own link — its secret, or
    // the member's dialed, with the servers it is met at; a group's never.
    room_link_ = room_ && group_link_.isEmpty()
                     ? QString::fromStdString(to_web_link(RatsLink{*room_, config.servers}))
                     : QString();
    set_notice({});
    chat_.clear();
    clear_files();
    told_hearing_.clear();
    // The room's node is one of a moment: a new peer id each room and nothing
    // kept, so that no room is tied to another by it. Its DHT starts from the
    // contacts of the home node's, which runs all along. Certified as the
    // person's: those in it know whose it is by its card.
    config.data_dir.clear();
    if (people_ && people_->people()) {
        config.dht_seed_dir = people_->people()->home_dir();
        config.identity = [people = people_->people()](const PeerId& node) {
            return people->card(node);
        };
    }
    const uint64_t generation = ++generation_;
    // Told first: the call's sound goes where the call is routed.
    in_call_ = environment_.enter_call ? environment_.enter_call() : nullptr;
    heard_ = false;
    voice_ = std::make_unique<VoiceChannel>(environment_.voice);
    std::unique_ptr<AudioOutput> device =
        environment_.open_speaker ? environment_.open_speaker(chosen_id(Speaker)) : nullptr;
    speaker_ =
        device ? std::make_unique<SwitchableOutput>(voice_->speaker(std::move(device))) : nullptr;
    apply_voice();

    config.mesh = true;  // whoever joins meets everyone
    config.playback.pictures = [pictures = pictures_](VideoFrame picture) {
        (*pictures)(std::move(picture));
    };
    config.playback.cameras = [cameras = cameras_](const PeerId& peer) -> VideoPlayer::Sink {
        return [pictures = cameras->of(id_of(peer))](VideoFrame picture) {
            (*pictures)(std::move(picture));
        };
    };
    config.playback.sound = speaker_.get();
    config.playback.screen_lines = environment_.screen_lines ? environment_.screen_lines() : 0;
    Result<std::unique_ptr<Call>> started = Call::start(std::move(config), handlers(generation));
    if (!started) {
        end(tr("The call cannot start (%1).").arg(describe(started.error())));
        return;
    }
    call_ = std::move(*started);
    if (people_ && people_->people())
        chat_.know(call_->id(), QString::fromStdString(people_->people()->person().tag()));
    const auto named = [this](Device device) {
        return device_named(chosen_[device].id, chosen_[device].name);
    };
    LOG_INFO("app", "microphone " << named(Microphone) << ", speaker " << named(Speaker)
                                  << ", camera " << named(Camera));
    for (auto it = hearing_.cbegin(); it != hearing_.cend(); ++it)
        tell_hearing(it.key(), it.value());
    call_->set_share_volume(float(share_volume_));
    // As web links: clickable wherever they are sent (rats_url.h). A
    // group's room is given as the group: its link in place of the room's.
    if (!group_link_.isEmpty()) invites_.push_back(group_link_);
    for (const std::string& invite : call_->invites()) {
        const std::optional<RatsLink> link = parse_rats_link(invite);
        if (!group_link_.isEmpty() && link && std::holds_alternative<RoomSecret>(link->url))
            continue;
        invites_.push_back(QString::fromStdString(link ? to_web_link(*link) : invite));
    }
    Q_EMIT invitesChanged();
    set_state(state);
    tell_presence();
    start_monitoring();
    talk();
}

void CallController::leave() { end(); }

// ── The rooms left ──────────────────────────────────────────────────────────
//
// Kept in the settings as the array rooms/recent: link, names, left (ISO 8601,
// UTC).

namespace {

constexpr int kMostRecent = 3;
const QString kRecentArray = QStringLiteral("rooms/recent");
const QString kLink = QStringLiteral("link");
const QString kNames = QStringLiteral("names");
const QString kLeft = QStringLiteral("left");

/// The room a link leads to, to tell two links of one apart from others'.
std::optional<RatsUrl> room_of(const QString& link) {
    const std::optional<RatsLink> parsed = parse_rats_link(link.toStdString());
    if (!parsed) return std::nullopt;
    return parsed->url;
}

}  // namespace

void CallController::load_recent() {
    recent_.clear();
    if (environment_.settings) {
        const std::unique_ptr<QSettings> settings = environment_.settings();
        const int size = settings->beginReadArray(kRecentArray);
        for (int i = 0; i < size && recent_.size() < kMostRecent; ++i) {
            settings->setArrayIndex(i);
            const QString link = settings->value(kLink).toString();
            const QDateTime left =
                QDateTime::fromString(settings->value(kLeft).toString(), Qt::ISODate);
            if (!room_of(link) || !left.isValid()) continue;
            recent_.push_back(QVariantMap{
                {kLink, link}, {kNames, settings->value(kNames).toStringList()}, {kLeft, left}});
        }
        settings->endArray();
    }
    Q_EMIT recentRoomsChanged();
}

void CallController::save_recent() {
    Q_EMIT recentRoomsChanged();
    if (!environment_.settings) return;
    const std::unique_ptr<QSettings> settings = environment_.settings();
    settings->remove(kRecentArray);
    if (recent_.isEmpty()) return;
    settings->beginWriteArray(kRecentArray, int(recent_.size()));
    for (int i = 0; i < recent_.size(); ++i) {
        const QVariantMap room = recent_[i].toMap();
        settings->setArrayIndex(i);
        settings->setValue(kLink, room.value(kLink));
        settings->setValue(kNames, room.value(kNames));
        settings->setValue(kLeft, room.value(kLeft).toDateTime().toUTC().toString(Qt::ISODate));
    }
    settings->endArray();
}

void CallController::remember_room() {
    const QString link = std::exchange(room_link_, {});
    const QStringList names = std::exchange(seen_, {});
    const bool met = std::exchange(met_, false);
    if (link.isEmpty() || !met) return;
    const std::optional<RatsUrl> room = room_of(link);
    recent_.removeIf([&](const QVariant& kept) {
        return room_of(kept.toMap().value(kLink).toString()) == room;
    });
    recent_.prepend(
        QVariantMap{{kLink, link}, {kNames, names}, {kLeft, QDateTime::currentDateTimeUtc()}});
    while (recent_.size() > kMostRecent) recent_.removeLast();
    save_recent();
}

void CallController::forgetRoom(const QString& link) {
    const std::optional<RatsUrl> room = room_of(link);
    if (!room || recent_.removeIf([&](const QVariant& kept) {
            return room_of(kept.toMap().value(kLink).toString()) == room;
        }) == 0) {
        return;
    }
    save_recent();
}

void CallController::ring(const QString& person) {
    if (!people_ || !people_->ready()) return;
    if (state_ == State::Idle) create();
    if (state_ != State::InRoom || invites_.isEmpty()) return;
    // The first invite: by peer id, for the internet.
    if (!people_->ring(person, invites_.front())) set_notice(tr("That friend cannot be rung yet."));
}

void CallController::acceptRing(const QString& id) {
    if (!people_) return;
    const QString room = people_->answerRing(id, true);
    if (!room.isEmpty()) joinInstead(room);
}

void CallController::end(QString notice) {
    if (call_) LOG_INFO("app", "leaving the room");
    finish_recording();
    remember_room();
    // A friend rung to the room it leaves stops ringing.
    if (people_ && people_->ringing().size() > 0) people_->hangUp();
    ++generation_;
    dialog_.request_stop();
    if (dialog_.joinable()) dialog_.join();
    levels_.stop();
    stop_monitoring();
    call_.reset();
    speaker_.reset();
    voice_.reset();
    in_call_.reset();
    heard_ = false;
    cameras_->clear();
    for (const QPointer<VideoView>& view : std::as_const(camera_views_)) {
        if (view) view->clear();
    }
    if (video_) video_->clear();
    if (preview_) preview_->clear();
    if (share_preview_view_) share_preview_view_->clear();
    share_preview_.reset();
    clear_draft();
    update_levels();
    update_members();
    set_choosing(false);
    set_sharing(false);
    set_watching({});
    if (!invites_.isEmpty()) {
        invites_.clear();
        Q_EMIT invitesChanged();
    }
    group_link_.clear();
    room_.reset();
    if (!group_.isEmpty()) {
        group_.clear();
        Q_EMIT groupChanged();
    }
    set_notice(std::move(notice));
    set_state(State::Idle);
}

// ── Talking ─────────────────────────────────────────────────────────────────

void CallController::talk() {
    levels_.start();
    const auto heard = [this] {
        heard_ = true;
        start_microphone();
    };
    if (!environment_.ask_microphone) {
        if (camera_) start_camera();
        heard();
        return;
    }
    environment_.ask_microphone([self = QPointer(this), generation = generation_,
                                 heard](bool allowed) {
        if (!self || self->generation_ != generation) return;
        // The camera's leave asked for after: Android asks one at a time.
        if (self->camera_) self->start_camera();
        if (!allowed) {
            self->set_notice(tr("The microphone is not allowed: the others will not hear you."));
            return;
        }
        // Heard with the app in the background as well, from now on.
        if (self->in_call_) self->in_call_->update();
        heard();
    });
}

void CallController::start_microphone() {
    if (!heard_) return;
    std::unique_ptr<AudioSource> device = environment_.open_microphone
                                              ? environment_.open_microphone(chosen_id(Microphone))
                                              : nullptr;
    // Not heard is no reason to leave: said, and the room goes on.
    if (!device) {
        set_notice(tr("There is no microphone: the others will not hear you."));
        return;
    }
    std::unique_ptr<AudioSource> echo = environment_.open_system_sound
                                            ? environment_.open_system_sound(chosen_id(Speaker))
                                            : nullptr;
    if (Result<AudioPublisher*> published =
            publish_voice(*call_, voice_->microphone(std::move(device), std::move(echo)));
        !published) {
        set_notice(tr("The microphone cannot be used (%1).").arg(describe(published.error())));
    }
}

void CallController::setMuted(bool muted) {
    if (muted == muted_) return;
    muted_ = muted;
    Q_EMIT mutedChanged();
    apply_voice();
}

void CallController::setDeafened(bool deafened) {
    if (deafened == deafened_) return;
    deafened_ = deafened;
    Q_EMIT deafenedChanged();
    apply_voice();
}

void CallController::setShareVolume(double volume) {
    volume = volume > 0.0 ? std::min(volume, kMaxVolume) : 0.0;  // NaN: 0
    if (volume == share_volume_) return;
    share_volume_ = volume;
    Q_EMIT shareVolumeChanged();
    if (call_) call_->set_share_volume(float(volume));
}

void CallController::apply_voice() {
    if (voice_) {
        voice_->set_muted(muted_ || deafened_);
        voice_->set_deafened(deafened_);
    }
    update_levels();
    tell_presence();
}

void CallController::setName(const QString& name) {
    if (name == name_) return;
    name_ = name;
    Q_EMIT nameChanged();
    tell_presence();
}

void CallController::tell_presence() {
    if (!call_) return;
    // Valid by construction: presence_name() keeps only what may be told.
    (void)call_->set_presence(
        {.name = presence_name(name_), .muted = muted_ || deafened_, .deafened = deafened_});
}

void CallController::update_levels() {
    const bool speaking = voice_ && voice_->speaking();
    if (speaking == speaking_) return;
    speaking_ = speaking;
    Q_EMIT speakingChanged();
}

void CallController::update_members() {
    std::vector<Member> members;
    if (call_) {
        const std::vector<PeerId> speaking = call_->speaking();
        const std::vector<PeerId> shown = call_->cameras();
        const std::vector<OfferedStream> offered = call_->session().offered();
        const auto offers = [&](const PeerId& peer, bool camera) {
            return std::ranges::any_of(offered, [&](const OfferedStream& stream) {
                return stream.peer == peer && stream.description.kind() == MediaKind::Video &&
                       (stream.description.label == kCameraLabel) == camera;
            });
        };
        // The members lost are listed too, while they are dialed again.
        std::vector<PeerId> peers = call_->peers();
        std::ranges::copy(call_->away(), std::back_inserter(peers));
        std::sort(peers.begin(), peers.end());
        // Whose each is, and whether a friend or asked to be.
        People* people = people_ ? people_->people() : nullptr;
        std::optional<PersonId> self;
        std::vector<PersonId> asked;
        if (people) {
            self = people->person();
            for (const FriendRequest& request : people->requests())
                if (!request.incoming) asked.push_back(request.person);
        }
        for (const PeerId& peer : peers) {
            const Presence presence = call_->presence(peer).value_or(Presence{});
            const std::optional<IdentityCard> card = call_->identity(peer);
            const QString key = hearing_key(peer);
            const Hearing hearing = hearing_.value(key);
            // How a person is heard follows them to whichever device they are on.
            if (const auto told = told_hearing_.find(peer);
                told == told_hearing_.end() || told->second != hearing) {
                call_->set_volume(peer, hearing.muted ? 0.0f : float(hearing.volume));
                told_hearing_[peer] = hearing;
            }
            QString person;
            QString tag;
            bool is_friend = false;
            bool befriendable = false;
            if (card) {
                const PersonId& whose = card->certificate.person;
                person = QString::fromStdString(whose.to_hex());
                tag = QString::fromStdString(whose.tag());
                // What it says is shown as whose it is, after it goes too.
                chat_.know(peer, tag);
                if (people && whose != self) {
                    is_friend = people->is_friend(whose);
                    const bool has_secret =
                        std::ranges::any_of(card->request_secret, [](uint8_t b) { return b != 0; });
                    befriendable =
                        !is_friend && has_secret && std::ranges::find(asked, whose) == asked.end();
                }
            }
            met_ = true;
            if (!presence.name.empty()) {
                const QString name = QString::fromStdString(presence.name);
                if (!seen_.contains(name)) seen_.push_back(name);
            }
            members.push_back({
                .id = id_of(peer),
                .peer = QString::fromStdString(peer.short_hex()),
                .name = QString::fromStdString(presence.name),
                .muted = presence.muted,
                .deafened = presence.deafened,
                .recording = presence.recording,
                .speaking = std::ranges::find(speaking, peer) != speaking.end(),
                .camera = offers(peer, true),
                .camera_shown = std::ranges::find(shown, peer) != shown.end(),
                .sharing = offers(peer, false),
                .reconnecting = call_->interrupted(peer),
                .volume = hearing.volume,
                .muted_here = hearing.muted,
                .person = person,
                .tag = tag,
                .is_friend = is_friend,
                .befriendable = befriendable,
            });
        }
    }
    const int cameras = int(std::ranges::count_if(members, &Member::camera_shown));
    members_.set(std::move(members));
    update_watched();
    if (cameras == cameras_on_) return;
    cameras_on_ = cameras;
    Q_EMIT camerasChanged();
}

// ── Sharing and watching ────────────────────────────────────────────────────

void CallController::share(bool window, bool sound) {
    if (state_ != State::InRoom || choosing_) return;
    set_notice({});
    // Sharing, another in place of what is shared: the sound shared goes on,
    // none opened beside it — unless it is one window's alone, or is to be.
    const bool switching = sharing_;
    ScreenShareConfig config;
    config.window = window;
    config.desktop_duplication = !window && borderless_screen_ && environment_.borderless_screen;
    config.only_window_sound = window && only_window_sound_ && environment_.window_sound;
    config.sound =
        switching ? share_sound_ && (share_sound_only_ || config.only_window_sound) : sound;
    std::tie(config.max_lines, config.adapt_size) = lines_of(share_size_);
    config.video.frame_rate_num = uint32_t(share_frame_rate_);
    std::tie(config.layers, config.fit_one_layer) = layers_of(share_for_);
#ifdef Q_OS_ANDROID
    // What the applications play is heard only with the microphone's leave:
    // without it, the screen alone.
    if (qApp->checkPermission(QMicrophonePermission{}) != Qt::PermissionStatus::Granted)
        config.sound = false;
#endif
    // No data_dir: the desktop asks every time, as a room's member chooses
    // anew what to show. A choice kept would stand for the dialog for good.
    // Where the desktop has no dialog (X11), and on Windows, whose own mixes
    // screens and windows, the screens or the windows are offered here
    // (screenChoices) and the dialog's thread waits for the answer.
    auto answer = std::make_shared<ScreenAnswer>();
    screen_answer_ = answer;
    config.choose = [this, generation = generation_, answer](
                        const std::vector<ScreenChoice>& choices,
                        std::stop_token cancel) -> std::optional<size_t> {
        QVariantList offered;
        std::vector<ChoicePreviews::Open> shown;
        for (const ScreenChoice& choice : choices) {
            shown.push_back(choice.preview);
            offered.push_back(QVariantMap{
                {QStringLiteral("name"), QString::fromStdString(choice.name)},
                {QStringLiteral("window"), choice.window},
                {QStringLiteral("program"), QString::fromStdString(choice.program)},
                {QStringLiteral("x"), choice.x},
                {QStringLiteral("y"), choice.y},
                {QStringLiteral("width"), choice.width},
                {QStringLiteral("height"), choice.height},
                {QStringLiteral("primary"), choice.primary},
                {QStringLiteral("pictured"), bool(choice.preview)},
            });
        }
        const auto previews = std::make_shared<ChoicePreviews>(std::move(shown));
        QMetaObject::invokeMethod(
            this,
            [this, generation, offered, answer, previews] {
                if (generation != generation_ || !choosing_) return;
                std::unique_lock lock(answer->mutex);
                if (answer->answer) return;  // called off meanwhile
                lock.unlock();
                set_screen_choices(offered, previews);
            },
            Qt::QueuedConnection);
        std::unique_lock lock(answer->mutex);
        answer->answered.wait(lock, cancel, [&] { return answer->answer.has_value(); });
        const std::optional<size_t> chosen = answer->answer.value_or(std::nullopt);
        lock.unlock();
        previews->close();  // here, not on the GUI thread: it waits for them
        return chosen;
    };
    set_choosing(true);
    // The desktop's dialog waits on the user: off the GUI thread. The last
    // one has said its say: assigning joins it.
    dialog_ = std::jthread([this, generation = generation_, config, switching,
                            open = environment_.open_share](std::stop_token cancel) {
        auto sources = std::make_shared<Result<ScreenShareSources>>(open(config, cancel));
        QMetaObject::invokeMethod(
            this,
            [this, generation, config, switching, sources] {
                share_opened(generation, config, switching, std::move(*sources));
            },
            Qt::QueuedConnection);
    });
}

void CallController::share_opened(uint64_t generation, const ScreenShareConfig& config,
                                  bool switching, Result<ScreenShareSources> sources) {
    if (generation != generation_) return;  // left meanwhile
    set_choosing(false);
    if (!sources) {
        if (sources.error() != Errc::Cancelled) {
            set_notice(tr("The screen cannot be shared (%1).").arg(describe(sources.error())));
        }
        return;
    }
    // A switch whose share ended meanwhile (stopped, or its window closed)
    // has nothing to switch: the user shares again if they want to.
    if (switching && !sharing_) return;
    sources->pictures = previewed(std::move(sources->pictures));
    const bool unheard = config.sound && config.only_window_sound && !sources->sound;
    const Result<void> shared = switching
                                    ? switch_screen_share(*call_, std::move(*sources), config)
                                    : publish_screen_share(*call_, std::move(*sources), config);
    if (!shared) {
        set_notice(tr("The screen cannot be shared (%1).").arg(describe(shared.error())));
        if (!sharing_) share_preview_.reset();
        return;
    }
    if (!switching) share_sound_ = config.sound;
    if (!switching || config.sound) share_sound_only_ = config.sound && config.only_window_sound;
    if (unheard)
        set_notice(tr("This window's sound cannot be told from the rest: shared without."));
    set_sharing(true);
}

std::unique_ptr<VideoSource> CallController::previewed(std::unique_ptr<VideoSource> pictures) {
    if (!share_preview_) {
        share_preview_ = std::make_shared<Preview>(
            PreviewConfig{.max_width = uint32_t(share_preview_size_.width()),
                          .max_height = uint32_t(share_preview_size_.height()),
                          .frame_rate = uint32_t(share_preview_frame_rate_)});
        if (share_preview_view_) share_preview_->set_sink(share_preview_view_->sink());
    }
    return with_preview(std::move(pictures), [preview = share_preview_](const VideoFrame& picture) {
        preview->take(picture);
    });
}

void CallController::stop_share() {
    unpublish_screen_share(*call_);
    share_preview_.reset();
    if (share_preview_view_) share_preview_view_->clear();
    set_sharing(false);
}

// ── How a share is sent ─────────────────────────────────────────────────────
//
// Kept in the settings as share/size, share/frameRate, share/for and
// share/onlyWindowSound and share/borderlessScreen.

void CallController::load_share_settings() {
    QString size = QStringLiteral("auto");
    int frames = 60;
    QString viewers = QStringLiteral("each");
    bool borderless = false;
    bool only_window_sound = false;
    if (environment_.settings) {
        const std::unique_ptr<QSettings> settings = environment_.settings();
        size = settings->value(kShareSize, size).toString();
        frames = settings->value(kShareFrameRate, frames).toInt();
        viewers = settings->value(kShareFor, viewers).toString();
        borderless = settings->value(kBorderlessScreen, false).toBool();
        only_window_sound = settings->value(kOnlyWindowSound, only_window_sound).toBool();
    }
    if (borderless != borderless_screen_) {
        borderless_screen_ = borderless;
        Q_EMIT borderlessScreenChanged();
    }
    if (only_window_sound != only_window_sound_) {
        only_window_sound_ = only_window_sound;
        Q_EMIT onlyWindowSoundChanged();
    }
    if (!kShareFors.contains(viewers)) viewers = QStringLiteral("each");
    if (viewers != share_for_) {
        share_for_ = viewers;
        Q_EMIT shareForChanged();
    }
    if (!kShareSizes.contains(size)) size = QStringLiteral("auto");
    if (!kShareFrameRates.contains(frames)) frames = 60;
    if (size != share_size_) {
        share_size_ = size;
        Q_EMIT shareSizeChanged();
    }
    if (frames != share_frame_rate_) {
        share_frame_rate_ = frames;
        Q_EMIT shareFrameRateChanged();
    }
}

void CallController::setShareSize(const QString& size) {
    if (size == share_size_ || !kShareSizes.contains(size)) return;
    share_size_ = size;
    LOG_INFO("app", "a share sent at " << size.toStdString());
    if (environment_.settings) environment_.settings()->setValue(kShareSize, size);
    Q_EMIT shareSizeChanged();
    if (sharing_ && call_) {
        const auto [lines, adapt] = lines_of(size);
        (void)set_screen_share_size(*call_, lines, adapt);
    }
}

void CallController::setShareFor(const QString& viewers) {
    if (viewers == share_for_ || !kShareFors.contains(viewers)) return;
    share_for_ = viewers;
    LOG_INFO("app", "a share sent for " << viewers.toStdString());
    if (environment_.settings) environment_.settings()->setValue(kShareFor, viewers);
    Q_EMIT shareForChanged();
    if (sharing_ && call_) {
        const auto [layers, fit] = layers_of(viewers);
        (void)set_screen_share_layers(*call_, layers, fit);
    }
}

void CallController::setShareFrameRate(int frames) {
    if (frames == share_frame_rate_ || !kShareFrameRates.contains(frames)) return;
    share_frame_rate_ = frames;
    if (environment_.settings) environment_.settings()->setValue(kShareFrameRate, frames);
    Q_EMIT shareFrameRateChanged();
}

void CallController::setBorderlessScreen(bool enabled) {
    if (enabled == borderless_screen_) return;
    borderless_screen_ = enabled;
    if (environment_.settings) environment_.settings()->setValue(kBorderlessScreen, enabled);
    Q_EMIT borderlessScreenChanged();
}

void CallController::setOnlyWindowSound(bool only) {
    if (only == only_window_sound_) return;
    only_window_sound_ = only;
    if (environment_.settings) environment_.settings()->setValue(kOnlyWindowSound, only);
    Q_EMIT onlyWindowSoundChanged();
}

void CallController::chooseScreen(int index) {
    if (!choosing_ || !screen_answer_) return;
    {
        std::lock_guard lock(screen_answer_->mutex);
        if (screen_answer_->answer) return;  // answered already
        screen_answer_->answer = index >= 0 && index < screen_choices_.size()
                                     ? std::optional<size_t>(size_t(index))
                                     : std::nullopt;
    }
    screen_answer_->answered.notify_all();
    set_screen_choices({});
}

void CallController::showChoice(int index, VideoView* view) {
    if (!choice_previews_ || index < 0) return;
    choice_previews_->show(size_t(index), view ? view->sink() : VideoView::Sink{});
}

void CallController::stopSharing() {
    if (choosing_) {
        chooseScreen(-1);        // ours, if it is the one asking
        dialog_.request_stop();  // its answer, Cancelled, ends it
        return;
    }
    if (sharing_) stop_share();
}

void CallController::watch(const QString& id) {
    if (!call_) return;
    if (id.isEmpty()) {
        call_->watch(std::nullopt);
        return;
    }
    if (const std::optional<PeerId> peer = PeerId::from_hex(id.toStdString())) call_->watch(*peer);
}

// ── How each member is heard ────────────────────────────────────────────────
//
// Kept in the settings as hearing/<id>/volume and hearing/<id>/muted, for
// the members not heard as they come.

QString CallController::hearing_key(const PeerId& peer) const {
    if (call_) {
        if (const std::optional<IdentityCard> card = call_->identity(peer))
            return QString::fromStdString(card->certificate.person.to_hex());
    }
    return id_of(peer);
}

void CallController::setVolume(const QString& id, double volume) {
    const std::optional<PeerId> peer = PeerId::from_hex(id.toStdString());
    const QString key = peer ? hearing_key(*peer) : id;
    Hearing hearing = hearing_.value(key);
    hearing.volume = volume > 0.0 ? std::min(volume, kMaxVolume) : 0.0;  // NaN: 0
    hear(key, hearing);
}

void CallController::setMutedHere(const QString& id, bool muted) {
    const std::optional<PeerId> peer = PeerId::from_hex(id.toStdString());
    const QString key = peer ? hearing_key(*peer) : id;
    Hearing hearing = hearing_.value(key);
    hearing.muted = muted;
    hear(key, hearing);
}

void CallController::addFriend(const QString& id) {
    const std::optional<PeerId> peer = PeerId::from_hex(id.toStdString());
    if (!call_ || !peer || !people_ || !people_->people()) return;
    const std::optional<IdentityCard> card = call_->identity(*peer);
    if (!card) return;
    const Presence presence = call_->presence(*peer).value_or(Presence{});
    LOG_INFO("app", "asking " << card->certificate.person.tag() << " to be a friend");
    people_->add(*card, presence.name);
    update_members();
}

void CallController::setPeople(PeopleController* people) {
    if (people == people_) return;
    if (people_) disconnect(people_, nullptr, this, nullptr);
    people_ = people;
    if (people_) {
        // The person's name, the same on each of their devices.
        const auto follow = [this] {
            if (people_ && people_->ready()) setName(people_->name());
            tell_in_room();  // a home node started since
            update_members();
            follow_group();
        };
        connect(people_, &PeopleController::changed, this, follow);
        connect(people_, &PeopleController::ringNotice, this,
                [this](const QString& notice) { set_notice(notice); });
        follow();
        people_->setServer(server_);
    }
    Q_EMIT peopleChanged();
}

void CallController::load_hearing() {
    hearing_.clear();
    if (!environment_.settings) return;
    const std::unique_ptr<QSettings> settings = environment_.settings();
    settings->beginGroup(QStringLiteral("hearing"));
    for (const QString& id : settings->childGroups()) {
        if (!PeerId::from_hex(id.toStdString())) continue;
        const double volume = settings->value(id + QStringLiteral("/volume"), 1.0).toDouble();
        hearing_[id] = {.volume = volume > 0.0 ? std::min(volume, kMaxVolume) : 0.0,
                        .muted = settings->value(id + QStringLiteral("/muted")).toBool()};
    }
}

void CallController::hear(const QString& id, Hearing hearing) {
    const std::optional<PeerId> peer = PeerId::from_hex(id.toStdString());
    if (!peer || hearing == hearing_.value(id)) return;
    const bool as_they_come = hearing == Hearing{};
    if (as_they_come) {
        hearing_.remove(id);
    } else {
        hearing_[id] = hearing;
    }
    if (environment_.settings) {
        const std::unique_ptr<QSettings> settings = environment_.settings();
        const QString group = QStringLiteral("hearing/") + id;
        if (as_they_come) {
            settings->remove(group);
        } else {
            settings->setValue(group + QStringLiteral("/volume"), hearing.volume);
            settings->setValue(group + QStringLiteral("/muted"), hearing.muted);
        }
    }
    tell_hearing(id, hearing);
    update_members();
}

void CallController::tell_hearing(const QString& id, const Hearing& hearing) {
    const std::optional<PeerId> peer = PeerId::from_hex(id.toStdString());
    if (call_ && peer) call_->set_volume(*peer, hearing.muted ? 0.0f : float(hearing.volume));
    // A person's: told to each of their members (update_members()).
}

// ── The devices ─────────────────────────────────────────────────────────────
//
// Kept in the settings as devices/<device>/id and devices/<device>/name, for
// those not the default.

namespace {

/// Where the settings keep the choice of each device.
QString device_group(int device) {
    static constexpr std::array kGroups{"devices/microphone", "devices/speaker", "devices/camera"};
    return QString::fromLatin1(kGroups[size_t(device)]);
}

/// A camera as the user is told of it.
QString shown_name(const CameraInfo& camera) { return QString::fromStdString(camera.name); }

/// A sound device: by what it is where the system says that, a phone's having
/// no names of their own.
QString shown_name(const AudioDeviceInfo& device) {
    const QString name = QString::fromStdString(device.name);
    const QString kind = [&] {
        switch (device.kind) {
            case AudioDeviceKind::Loudspeaker: return CallController::tr("Loudspeaker");
            case AudioDeviceKind::Earpiece: return CallController::tr("Earpiece");
            case AudioDeviceKind::Wired: return CallController::tr("Wired headset");
            case AudioDeviceKind::Usb: return CallController::tr("USB headset");
            case AudioDeviceKind::Bluetooth: return CallController::tr("Bluetooth headset");
            case AudioDeviceKind::Unknown: break;
        }
        return QString();
    }();
    if (kind.isEmpty()) return name;
    return name.isEmpty() ? kind : QStringLiteral("%1 (%2)").arg(kind, name);
}

/// `devices` as QML lists them.
template <typename Info>
QVariantList to_variant(const std::vector<Info>& devices) {
    QVariantList list;
    for (const Info& device : devices) {
        list.push_back(QVariantMap{{QStringLiteral("id"), QString::fromStdString(device.id)},
                                   {QStringLiteral("name"), shown_name(device)}});
    }
    return list;
}

}  // namespace

std::string CallController::chosen_id(Device device) const {
    return chosen_[device].id.toStdString();
}

void CallController::listDevices() {
    const auto listed = [](const auto& list) { return list ? to_variant(list()) : QVariantList{}; };
    listed_ = {listed(environment_.list_microphones), listed(environment_.list_speakers),
               listed(environment_.list_cameras)};
    // The one chosen, while it is not there: shown all the same, as it was.
    for (int device = 0; device < kDevices; ++device) {
        const Chosen& chosen = chosen_[device];
        QVariantList& list = listed_[device];
        if (chosen.id.isEmpty() || std::ranges::any_of(list, [&](const QVariant& listed) {
                return listed.toMap().value(QStringLiteral("id")) == chosen.id;
            })) {
            continue;
        }
        list.push_back(QVariantMap{{QStringLiteral("id"), chosen.id},
                                   {QStringLiteral("name"), chosen.name},
                                   {QStringLiteral("missing"), true}});
    }
    Q_EMIT devicesChanged();
}

void CallController::load_devices() {
    chosen_ = {};
    if (environment_.settings) {
        const std::unique_ptr<QSettings> settings = environment_.settings();
        for (int device = 0; device < kDevices; ++device) {
            const QString group = device_group(device);
            chosen_[device] = {settings->value(group + QStringLiteral("/id")).toString(),
                               settings->value(group + QStringLiteral("/name")).toString()};
        }
    }
    Q_EMIT microphoneDeviceChanged();
    Q_EMIT speakerDeviceChanged();
    Q_EMIT cameraDeviceChanged();
}

void CallController::choose(Device device, const QString& id) {
    if (id == chosen_[device].id) return;
    QString name;
    for (const QVariant& listed : std::as_const(listed_[device])) {
        const QVariantMap map = listed.toMap();
        if (map.value(QStringLiteral("id")) == id)
            name = map.value(QStringLiteral("name")).toString();
    }
    chosen_[device] = {id, name.isEmpty() ? id : name};
    LOG_INFO("app", device_group(device).toStdString()
                        << " chosen: " << device_named(id, chosen_[device].name));
    if (environment_.settings) {
        const std::unique_ptr<QSettings> settings = environment_.settings();
        const QString group = device_group(device);
        if (id.isEmpty()) {
            settings->remove(group);
        } else {
            settings->setValue(group + QStringLiteral("/id"), id);
            settings->setValue(group + QStringLiteral("/name"), chosen_[device].name);
        }
    }
    switch (device) {
        case Microphone:
            Q_EMIT microphoneDeviceChanged();
            // Sent anew from the one chosen; the others hear a moment's gap.
            if (call_) {
                call_->unpublish(kVoiceStream);
                start_microphone();
            }
            break;
        case Speaker:
            Q_EMIT speakerDeviceChanged();
            if (call_) switch_speaker();
            break;
        case Camera:
            Q_EMIT cameraDeviceChanged();
            if (call_ && camera_) {
                call_->unpublish(kCameraStream);
                start_camera();
            }
            break;
        case kDevices: break;
    }
}

void CallController::switch_speaker() {
    std::unique_ptr<AudioOutput> device =
        environment_.open_speaker ? environment_.open_speaker(chosen_id(Speaker)) : nullptr;
    if (!device || !speaker_) {
        set_notice(tr("That speaker cannot be used."));
        return;
    }
    if (Result<void> switched = speaker_->switch_to(voice_->speaker(std::move(device)));
        !switched) {
        set_notice(tr("That speaker cannot be used (%1).").arg(describe(switched.error())));
        return;
    }
    // The echo the microphone is cleaned of is what this one plays now.
    if (environment_.open_system_sound) {
        call_->unpublish(kVoiceStream);
        start_microphone();
    }
}

// ── The camera ──────────────────────────────────────────────────────────────

void CallController::setCamera(bool on) {
    if (on == camera_) return;
    if (!on) {
        camera_off();
        return;
    }
    camera_ = true;
    Q_EMIT cameraChanged();
    if (call_) start_camera();
}

void CallController::start_camera() {
    if (!environment_.ask_camera) {
        open_camera();
        return;
    }
    environment_.ask_camera([self = QPointer(this), turn = ++camera_turn_](bool allowed) {
        // Turned off, or on again, or the room left, since: not this answer's.
        if (!self || self->camera_turn_ != turn || !self->camera_ || !self->call_) return;
        if (!allowed) {
            self->camera_off(tr("The camera is not allowed."));
            return;
        }
        // Seen with the app in the background as well, from now on.
        if (self->in_call_) self->in_call_->update();
        self->open_camera();
    });
}

void CallController::open_camera() {
    // The one opened: the one chosen, or the first there is.
    if (environment_.list_cameras) {
        const std::vector<CameraInfo> cameras = environment_.list_cameras();
        const std::string chosen = chosen_id(Camera);
        const auto found = std::ranges::find(cameras, chosen, &CameraInfo::id);
        const auto opened = found != cameras.end() ? found : cameras.begin();
        const bool mirrored = opened == cameras.end() || opened->facing != CameraFacing::Back;
        if (mirrored != camera_mirrored_) {
            camera_mirrored_ = mirrored;
            Q_EMIT cameraMirroredChanged();
        }
    }
    std::unique_ptr<VideoSource> device =
        environment_.open_camera ? environment_.open_camera(chosen_id(Camera)) : nullptr;
    if (!device) {
        camera_off(tr("There is no camera."));
        return;
    }
    std::unique_ptr<VideoSource> seen = with_preview(
        std::move(device),
        [pictures = preview_pictures_](const VideoFrame& picture) { (*pictures)(picture); });
    if (Result<VideoPublisher*> published = publish_camera(*call_, std::move(seen)); !published) {
        camera_off(tr("The camera cannot be used (%1).").arg(describe(published.error())));
    }
}

void CallController::camera_off(QString notice) {
    ++camera_turn_;
    if (call_) call_->unpublish(kCameraStream);
    if (preview_) preview_->clear();
    if (!notice.isEmpty()) set_notice(std::move(notice));
    if (!camera_) return;
    camera_ = false;
    Q_EMIT cameraChanged();
}

// ── How it goes ─────────────────────────────────────────────────────────────

void CallController::setStatsEvery(int seconds) {
    seconds = std::max(seconds, 0);
    if (seconds == stats_every_) return;
    stats_every_ = seconds;
    Q_EMIT statsEveryChanged();
    if (!call_) return;
    printer_.reset();
    printing_.stop();
    if (seconds == 0) return;
    printer_ = std::make_unique<CallMonitor>(*call_);
    printing_.start(seconds * 1000);
}

void CallController::start_monitoring() {
    monitor_ = std::make_unique<CallMonitor>(*call_);
    reporting_.start();
    printed_seconds_ = 0;
    logger_ = std::make_unique<CallMonitor>(*call_);
    logging_.start();
    if (stats_every_ > 0) {
        printer_ = std::make_unique<CallMonitor>(*call_);
        printing_.start(stats_every_ * 1000);
    }
}

void CallController::stop_monitoring() {
    if (monitor_) log_quality(quality_log_.finish());
    reporting_.stop();
    printing_.stop();
    logging_.stop();
    monitor_.reset();
    printer_.reset();
    logger_.reset();
    if (stats_.isEmpty() && quality_.isEmpty()) return;
    stats_.clear();
    quality_.clear();
    quality_reason_.clear();
    Q_EMIT statsChanged();
}

void CallController::update_stats() {
    if (!monitor_) return;
    const CallReport report = monitor_->report();
    log_quality(quality_log_.update(report));
    stats_ = to_variant(report_sections(report));
    quality_ = QString::fromLatin1(to_string(report.verdict.quality));
    quality_reason_ = QString::fromStdString(report.verdict.reason);
    Q_EMIT statsChanged();
}

void CallController::print_stats() {
    if (!printer_) return;
    printed_seconds_ += unsigned(stats_every_);
    std::fputs(report_text(printer_->report(), printed_seconds_).c_str(), stdout);
    std::fflush(stdout);
}

void CallController::log_quality(const std::vector<QualityEvent>& events) {
    for (const QualityEvent& event : events) {
        if (event.quality == Quality::Poor) {
            LOG_WARN("quality", event.text);
        } else {
            LOG_INFO("quality", event.text);
        }
    }
}

void CallController::log_stats() {
    if (!logger_) return;
    for (const std::string& line : report_lines(logger_->report())) LOG_INFO("stats", line);
}

// ── What is said ────────────────────────────────────────────────────────────

bool CallController::say(const QString& text) {
    if (!call_) return false;
    std::string words = chat_text(text);
    if (words.empty() && draft_.empty()) return false;
    if (!draftReady()) return false;
    if (words.size() > ChatMessage::kMaxTextSize) {
        set_notice(tr("That is too long to send: say it in a few messages."));
        return false;
    }
    std::vector<SharedFile> files;
    for (const DraftFile& file : draft_) files.push_back(*file.file);
    const Result<ChatMessage> said = call_->say(std::move(words), files);
    if (!said) {
        set_notice(tr("That cannot be sent (%1).").arg(describe(said.error())));
        return false;
    }
    for (const SharedFile& file : files) {
        chat_.set_file(file.attachment.id, {.status = ChatModel::FileState::Status::Here,
                                            .path = QString::fromStdString(file.path)});
    }
    chat_.add(*said, /*mine=*/true);
    clear_draft();
    return true;
}

// ── The files of what is said ───────────────────────────────────────────────

QVariantList CallController::draftFiles() const {
    QVariantList list;
    for (const DraftFile& draft : draft_) {
        const bool image = draft.file && draft.file->attachment.image();
        list << QVariantMap{
            {"key", draft.key},
            {"name", QFileInfo(draft.path).fileName()},
            {"size", draft.file ? size_text(draft.file->attachment.size) : QString()},
            {"image", image},
            {"url", image ? QUrl::fromLocalFile(draft.path).toString() : QString()},
            {"ready", draft.file.has_value()},
        };
    }
    return list;
}

bool CallController::draftReady() const {
    return std::ranges::all_of(draft_, [](const DraftFile& file) { return file.file.has_value(); });
}

void CallController::attachFiles(const QList<QUrl>& urls) {
    for (const QUrl& url : urls) {
        const QString path = url.toLocalFile();
        if (path.isEmpty()) continue;
        if (QFileInfo(path).isDir()) {
            set_notice(tr("A folder cannot be sent: only files."));
            continue;
        }
        prepare(path);
    }
}

bool CallController::attachClipboard() {
    const QMimeData* clipboard = QGuiApplication::clipboard()->mimeData();
    if (!clipboard) return false;
    // Files copied where the system keeps them.
    if (clipboard->hasUrls()) {
        QList<QUrl> files;
        for (const QUrl& url : clipboard->urls())
            if (url.isLocalFile()) files << url;
        if (!files.isEmpty()) {
            attachFiles(files);
            return true;
        }
    }
    // An image, but not a document's words that come with a picture of
    // themselves: those are pasted as words.
    if (!clipboard->hasImage() || (clipboard->hasText() && !clipboard->text().trimmed().isEmpty()))
        return false;
    const QImage image = qvariant_cast<QImage>(clipboard->imageData());
    const QString folder = QString::fromStdString(environment_.call.files_dir);
    const QString path = save_pasted(
        image, (folder.isEmpty() ? QDir::tempPath() : folder) + QStringLiteral("/pasted"));
    if (path.isEmpty()) {
        set_notice(tr("The image cannot be pasted."));
        return true;
    }
    prepare(path);
    return true;
}

void CallController::removeDraftFile(int key) {
    const auto it = std::ranges::find(draft_, key, &DraftFile::key);
    if (it == draft_.end()) return;
    *it->stop = true;
    draft_.erase(it);
    Q_EMIT draftFilesChanged();
}

void CallController::prepare(const QString& path) {
    if (draft_.size() >= ChatMessage::kMaxAttachments) {
        set_notice(
            tr("At most %1 files go with one message.").arg(int(ChatMessage::kMaxAttachments)));
        return;
    }
    DraftFile& draft = draft_.emplace_back();
    draft.key = ++draft_key_;
    draft.path = path;
    files_pool_.start([this, key = draft.key, path, stop = draft.stop] {
        Result<SharedFile> file = share_file(path, stop.get());
        if (*stop) return;
        QMetaObject::invokeMethod(
            this, [this, key, file = std::move(file)] { prepared(key, file); },
            Qt::QueuedConnection);
    });
    Q_EMIT draftFilesChanged();
}

void CallController::prepared(int key, Result<SharedFile> file) {
    const auto it = std::ranges::find(draft_, key, &DraftFile::key);
    if (it == draft_.end()) return;  // taken off meanwhile
    if (!file) {
        set_notice(tr("'%1' cannot be sent (%2).")
                       .arg(QFileInfo(it->path).fileName(), describe(file.error())));
        draft_.erase(it);
    } else if (std::ranges::any_of(draft_, [&](const DraftFile& other) {
                   return other.file && other.file->attachment.id == file->attachment.id;
               })) {
        draft_.erase(it);  // the same file twice: once
    } else {
        it->file = std::move(*file);
    }
    Q_EMIT draftFilesChanged();
}

void CallController::clear_draft() {
    if (draft_.empty()) return;
    for (const DraftFile& file : draft_) *file.stop = true;
    draft_.clear();
    Q_EMIT draftFilesChanged();
}

void CallController::follow_files(const ChatMessage& message) {
    for (const ChatAttachment& file : message.attachments) {
        if (chat_.file(file.id).status != ChatModel::FileState::Status::None) continue;
        if (const std::optional<std::string> path = call_->file(file.id)) {
            chat_.set_file(file.id, {.status = ChatModel::FileState::Status::Here,
                                     .path = QString::fromStdString(*path)});
        } else if (file.image() && file.size <= kFetchImagesUpTo) {
            fetchFile(QString::fromStdString(to_hex(file.id)));
        }
    }
}

void CallController::fetchFile(const QString& id) {
    const std::optional<FileId> file = file_id_of_hex(id.toStdString());
    if (!call_ || !file) return;
    const std::optional<std::pair<ChatAttachment, PeerId>> said = chat_.attachment(*file);
    if (!said) return;
    using Status = ChatModel::FileState::Status;
    const Status status = chat_.file(*file).status;
    if (status == Status::Fetching || status == Status::Here) return;
    chat_.set_file(*file, {.status = Status::Fetching});
    if (const Result<void> asked = call_->fetch_file(said->first, said->second); !asked)
        chat_.set_file(*file, {.status = Status::Failed});
}

void CallController::stopFetching(const QString& id) {
    const std::optional<FileId> file = file_id_of_hex(id.toStdString());
    if (call_ && file) call_->stop_fetching(*file);
}

void CallController::fetched(const FileId& id, Result<std::string> path) {
    using Status = ChatModel::FileState::Status;
    if (!path) {
        chat_.set_file(id, {.status = path.error() == Errc::Cancelled     ? Status::None
                                      : path.error() == Errc::Unavailable ? Status::Unavailable
                                                                          : Status::Failed});
        return;
    }
    QString at = QDir::cleanPath(QDir::fromNativeSeparators(QString::fromStdString(*path)));
    // A file that is no image is the user's: among the downloads, there to
    // stay once the room is left.
    const std::optional<std::pair<ChatAttachment, PeerId>> said = chat_.attachment(id);
    if (said && !said->first.image() && !environment_.downloads.isEmpty() &&
        QDir().mkpath(environment_.downloads)) {
        const QString put = free_path(environment_.downloads, QFileInfo(at).fileName());
        if (QFile::rename(at, put) || (QFile::copy(at, put) && QFile::remove(at))) {
            at = put;
            call_->keep_file(id, at.toStdString());
        }
    }
    chat_.set_file(id, {.status = Status::Here, .path = at});
}

QString CallController::here(const QString& id) const {
    const std::optional<FileId> file = file_id_of_hex(id.toStdString());
    if (!file) return {};
    const ChatModel::FileState state = chat_.file(*file);
    if (state.status != ChatModel::FileState::Status::Here || !QFileInfo::exists(state.path))
        return {};
    return state.path;
}

void CallController::startRecording(bool video) {
    if (!call_ || !recording_.isEmpty()) return;
    const QString folder = video ? environment_.videos : environment_.music;
    if (folder.isEmpty() || !QDir().mkpath(folder)) {
        set_notice(tr("There is no folder to keep a recording in."));
        return;
    }
    const QString name =
        QStringLiteral("ratcast %1.%2")
            .arg(QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH-mm-ss")),
                 video ? QStringLiteral("mkv") : QStringLiteral("opus"));
    const QString path = free_path(folder, name);
    if (Result<void> started =
            call_->record({.kind = video ? RecordingKind::Video : RecordingKind::Sound,
                           .path = path.toStdString()});
        !started) {
        set_notice(tr("The recording cannot begin: %1 cannot be written.")
                       .arg(QDir::toNativeSeparators(path)));
        return;
    }
    LOG_INFO("app", "recording " << (video ? "the room" : "the room's sound") << " into "
                                 << path.toStdString());
    recording_ = video ? QStringLiteral("video") : QStringLiteral("sound");
    recording_path_ = path;
    recording_time_ = 0;
    recording_size_.clear();
    recording_timer_.start();
    Q_EMIT recordingChanged();
    Q_EMIT recordingTimeChanged();
}

void CallController::stopRecording() { finish_recording(); }

void CallController::showRecorded() {
    if (!recorded_.isEmpty()) {
        QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(recorded_).path()));
    }
}

void CallController::update_recording() {
    const std::optional<RecorderStats> stats = call_ ? call_->recording() : std::nullopt;
    if (!stats) return;
    if (stats->failed) {
        finish_recording(tr("The recording stopped: %1 cannot be written any more.")
                             .arg(QDir::toNativeSeparators(QString::fromStdString(stats->path))));
        return;
    }
    recording_time_ =
        int(std::chrono::duration_cast<std::chrono::seconds>(stats->recorded).count());
    recording_size_ = size_text(stats->bytes);
    Q_EMIT recordingTimeChanged();
}

void CallController::finish_recording(QString notice) {
    if (recording_.isEmpty()) return;
    recording_timer_.stop();
    const Result<void> stopped = call_ ? call_->stop_recording() : Result<void>{};
    if (!stopped && notice.isEmpty()) {
        notice = tr("The recording stopped: %1 cannot be written any more.")
                     .arg(QDir::toNativeSeparators(recording_path_));
    }
    recording_.clear();
    recording_time_ = 0;
    recording_size_.clear();
    if (!notice.isEmpty()) set_notice(std::move(notice));
    // A recording of pictures that never had any made no file.
    if (QFileInfo::exists(recording_path_)) {
        recorded_ = recording_path_;
        Q_EMIT recordedChanged();
    }
    Q_EMIT recordingChanged();
    Q_EMIT recordingTimeChanged();
}

void CallController::openFile(const QString& id) {
    const QString path = here(id);
    if (!path.isEmpty()) QDesktopServices::openUrl(QUrl::fromLocalFile(path));
}

void CallController::showFile(const QString& id) {
    const QString path = here(id);
    if (!path.isEmpty()) QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(path).path()));
}

QString CallController::saveFile(const QString& id) {
    const QString path = here(id);
    if (path.isEmpty() || environment_.downloads.isEmpty()) return {};
    const QString put = QDir().mkpath(environment_.downloads)
                            ? free_path(environment_.downloads, QFileInfo(path).fileName())
                            : QString();
    if (put.isEmpty() || !QFile::copy(path, put)) {
        set_notice(tr("The file cannot be saved among the downloads."));
        return {};
    }
    return put;
}

void CallController::clear_files() {
    const QString folder = QString::fromStdString(environment_.call.files_dir);
    if (folder.isEmpty()) return;
    // Only what the app and the call put there: a folder of each file's id,
    // what came part way, what was pasted.
    const QDir dir(folder);
    for (const QFileInfo& entry :
         dir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot | QDir::Hidden)) {
        const QString name = entry.fileName();
        if (name == QStringLiteral(".partial") || name == QStringLiteral("pasted") ||
            file_id_of_hex(name.toStdString())) {
            QDir(entry.absoluteFilePath()).removeRecursively();
        }
    }
}

void CallController::copy(const QString& text) { QGuiApplication::clipboard()->setText(text); }

// ── The call's events ───────────────────────────────────────────────────────

CallHandlers CallController::handlers(uint64_t generation) {
    return CallHandlers{
        .joined =
            [this, generation](const PeerId&) {
                post(generation, [this] {
                    if (state_ == State::Joining) {
                        LOG_INFO("app", "in the room");
                        set_state(State::InRoom);
                    }
                    update_members();
                });
            },
        .left = [this,
                 generation](const PeerId&) { post(generation, [this] { update_members(); }); },
        .lost = [this,
                 generation](const PeerId&) { post(generation, [this] { update_members(); }); },
        .playing =
            [this, generation](const PeerId& peer, const StreamDescription& stream,
                               Result<void> outcome) {
                if (stream.kind() != MediaKind::Video && outcome) return;
                const QString label = QString::fromStdString(stream.label);
                const bool share = stream.label != kCameraLabel;
                post(generation, [this, id = id_of(peer), outcome, label, share] {
                    update_members();
                    if (!outcome) {
                        set_notice(tr("'%1' cannot be played (%2).")
                                       .arg(label, describe(outcome.error())));
                        return;
                    }
                    if (share) set_watching(id);
                });
            },
        .ended =
            [this, generation](const PeerId& peer, const StreamDescription& stream) {
                if (stream.kind() != MediaKind::Video) return;
                const bool share = stream.label != kCameraLabel;
                post(generation, [this, id = id_of(peer), share] {
                    update_members();
                    if (!share) {
                        if (const QPointer<VideoView> view = camera_views_.value(id)) view->clear();
                        return;
                    }
                    if (id != watching_) return;
                    if (video_) video_->clear();
                    set_watching({});
                });
            },
        .presence = [this, generation](
                        const PeerId&,
                        const Presence&) { post(generation, [this] { update_members(); }); },
        .said =
            [this, generation](const ChatMessage& message) {
                // This side's own too, said before it came back.
                post(generation, [this, message] {
                    chat_.add(message, message.author == call_->id());
                    follow_files(message);
                });
            },
        .file_progress =
            [this, generation](const FileId& id, uint64_t received, uint64_t) {
                post(generation, [this, id, received] {
                    chat_.set_file(id, {.status = ChatModel::FileState::Status::Fetching,
                                        .received = received});
                });
            },
        .file_fetched =
            [this, generation](const FileId& id, Result<std::string> path) {
                post(generation, [this, id, path] { fetched(id, path); });
            },
        .source_ended =
            [this, generation](StreamId stream, Result<void> outcome) {
                post(generation, [this, stream, outcome] {
                    if (stream == kCameraStream) {
                        camera_off(
                            outcome ? tr("The camera went.")
                                    : tr("The camera failed (%1).").arg(describe(outcome.error())));
                        return;
                    }
                    if (stream != kScreenStream && stream != kScreenSoundStream) return;
                    if (!sharing_) return;
                    // Either half gone is the share over: the desktop stopped it.
                    stop_share();
                    set_notice(outcome ? tr("Sharing stopped.")
                                       : tr("Sharing failed (%1).").arg(describe(outcome.error())));
                });
            },
    };
}

void CallController::post(uint64_t generation, std::function<void()> event) {
    QMetaObject::invokeMethod(
        this,
        [this, generation, event = std::move(event)] {
            if (generation == generation_) event();
        },
        Qt::QueuedConnection);
}

// ── State ───────────────────────────────────────────────────────────────────

void CallController::set_state(State state) {
    if (state == state_) return;
    state_ = state;
    tell_in_room();
    Q_EMIT stateChanged();
}

void CallController::tell_in_room() {
    // Friends see it (People::set_in_room()), while it is, and a group's
    // members met there catch each other up; those outside see who is there,
    // and who shares.
    if (!people_ || !people_->people()) return;
    const std::optional<GroupId> group = GroupId::from_hex(group_.toStdString());
    people_->people()->set_in_room(state_ == State::InRoom, group);
    people_->people()->set_sharing(sharing_);
}

void CallController::follow_group() {
    if (state_ != State::InRoom || group_.isEmpty() || !people_ || !people_->people()) return;
    const std::optional<GroupId> id = GroupId::from_hex(group_.toStdString());
    const std::optional<Group> found = id ? people_->people()->group(*id) : std::nullopt;
    if (!found || QString::fromStdString(found->link) == group_link_) return;
    LOG_INFO("app", "group " << id->tag() << "'s link was reset: into its new room");
    const QString group = group_;
    end();
    enter(group);
}

void CallController::set_notice(QString notice) {
    if (notice == notice_) return;
    // What the user is told went wrong, as they were told it.
    if (!notice.isEmpty()) LOG_WARN("app", notice.toStdString());
    notice_ = std::move(notice);
    Q_EMIT noticeChanged();
}

void CallController::set_sharing(bool sharing) {
    if (sharing == sharing_) return;
    sharing_ = sharing;
    tell_in_room();
    Q_EMIT sharingChanged();
}

void CallController::set_choosing(bool choosing) {
    if (!choosing) set_screen_choices({});
    if (choosing == choosing_) return;
    choosing_ = choosing;
    Q_EMIT choosingChanged();
}

void CallController::set_screen_choices(QVariantList choices,
                                        std::shared_ptr<ChoicePreviews> previews) {
    if (choices.isEmpty() && screen_choices_.isEmpty()) return;
    choice_previews_ = std::move(previews);
    screen_choices_ = std::move(choices);
    Q_EMIT screenChoicesChanged();
}

void CallController::set_watching(QString id) {
    if (id == watching_) return;
    watching_ = std::move(id);
    // Nobody touches anything while a film plays: the screen kept on.
    if (watching_.isEmpty()) {
        awake_.reset();
    } else if (!awake_ && environment_.keep_screen_awake) {
        awake_ = environment_.keep_screen_awake();
    }
    Q_EMIT watchingChanged();
    update_watched();
}

void CallController::update_watched() {
    QVariantMap watched;
    const std::vector<Member>& rows = members_.members();
    const auto it = std::ranges::find(rows, watching_, &Member::id);
    if (!watching_.isEmpty() && it != rows.end()) watched = members_.get(int(it - rows.begin()));
    if (watched == watched_) return;
    watched_ = std::move(watched);
    Q_EMIT watchedChanged();
}

}  // namespace ratcast::app

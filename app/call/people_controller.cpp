#include "people_controller.h"

#include <QClipboard>
#include <QFile>
#include <QGuiApplication>
#include <QSettings>
#include <QSysInfo>

#include <algorithm>
#include <utility>

#include "call_controller.h"
#include "ratcast/client/rats_url.h"
#include "ratcast/log.h"

namespace ratcast::app {
namespace {

QString user_name() {
    QString name = qEnvironmentVariable("USER");
    if (name.isEmpty()) name = qEnvironmentVariable("USERNAME");  // Windows
    return name;
}

std::optional<PersonId> person_of(const QString& hex) {
    return PersonId::from_hex(hex.toStdString());
}

QString hex_of(const PersonId& person) { return QString::fromStdString(person.to_hex()); }

std::optional<GroupId> group_of(const QString& hex) { return GroupId::from_hex(hex.toStdString()); }

}  // namespace

PeopleController::Environment PeopleController::Environment::system() {
    Environment environment;
    const std::string data = data_folder().toStdString();
    environment.people.data_dir = data;
    environment.people.project_servers = project_servers();
    environment.people.device_name = QSysInfo::machineHostName().toStdString();
    // The name the window kept before people were known (CallController's).
    environment.name = QSettings().value(QStringLiteral("name"), user_name()).toString();
    return environment;
}

PeopleController::PeopleController(QObject* parent)
    : QObject(parent), environment_(Environment::system()) {
    server_typed_.setSingleShot(true);
    server_typed_.setInterval(kServerTyped);
    connect(&server_typed_, &QTimer::timeout, this, [this] {
        if (people_) people_->set_servers(own_servers());
        look_at_servers();
    });
    look_.setInterval(kLookAtServers);
    connect(&look_, &QTimer::timeout, this, &PeopleController::look_at_servers);
}

void PeopleController::setServer(const QString& server) {
    if (server == server_) return;
    server_ = server;
    server_typed_.start();
}

std::vector<librats::HostAddress> PeopleController::own_servers() const {
    std::vector<librats::HostAddress> servers = environment_.people.servers;
    if (std::optional<librats::HostAddress> at = parse_server(server_.trimmed().toStdString()))
        if (std::ranges::find(servers, *at) == servers.end()) servers.push_back(std::move(*at));
    return servers;
}

void PeopleController::look_at_servers() {
    QVariantList servers;
    bool reached = false;
    int number = 0;  // of the project's, in the order they come
    if (people_) {
        for (const ServerSeen& seen : people_->servers()) {
            const bool at = seen.state == ServerSeen::State::At;
            reached = reached || at;
            servers.push_back(QVariantMap{
                {QStringLiteral("name"), seen.own ? QString::fromStdString(seen.name)
                                                  : QStringLiteral("Ratcast %1").arg(++number)},
                {QStringLiteral("region"), QString::fromStdString(seen.region)},
                {QStringLiteral("connected"), at},
                {QStringLiteral("silent"), seen.state == ServerSeen::State::Silent},
                {QStringLiteral("own"), seen.own},
            });
        }
    }
    if (servers == servers_ && reached == at_server_) return;
    servers_ = std::move(servers);
    at_server_ = reached;
    Q_EMIT serversChanged();
}

PeopleController::~PeopleController() {
    ++generation_;
    people_.reset();
}

void PeopleController::setEnvironment(Environment environment) {
    environment_ = std::move(environment);
    start();
}

void PeopleController::componentComplete() {
    if (!people_) start();
}

void PeopleController::start() {
    const uint64_t generation = ++generation_;
    people_.reset();
    PeopleConfig config = environment_.people;
    config.servers = own_servers();
    config.name = environment_.name.toStdString();
    PeopleHandlers handlers{
        .changed = [this, generation] { post(generation, [this] { Q_EMIT changed(); }); },
        .device_asks =
            [this, generation](const std::string& device) {
                post(generation, [this, device = QString::fromStdString(device)] {
                    device_asking_ = device.isEmpty() ? tr("A device") : device;
                    Q_EMIT deviceChanged();
                });
            },
        .joined =
            [this, generation](bool joined) {
                post(generation, [this, joined] {
                    joining_ = false;
                    Q_EMIT deviceChanged();
                    set_notice(joined ? tr("This device is %1 now.").arg(name())
                                      : tr("The other device said no."));
                    Q_EMIT this->joined(joined);
                });
            },
        .rung = [this,
                 generation](const Ring&) { post(generation, [this] { Q_EMIT ringsChanged(); }); },
        .ring_ended =
            [this, generation](const Ring& ring, RingEnd end) {
                post(generation, [this, end, incoming = ring.incoming,
                                  name = QString::fromStdString(ring.name)] {
                    Q_EMIT ringsChanged();
                    const QString who = name.isEmpty() ? tr("Someone") : name;
                    if (!incoming && end == RingEnd::Declined) {
                        Q_EMIT ringNotice(tr("%1 declined the call.").arg(who));
                    } else if (!incoming && end == RingEnd::Missed) {
                        Q_EMIT ringNotice(tr("%1 did not answer.").arg(who));
                    } else if (incoming && (end == RingEnd::Missed || end == RingEnd::Cancelled)) {
                        Q_EMIT ringNotice(tr("You missed a call from %1.").arg(who));
                    }
                });
            },
        .shares =
            [this, generation](const Group& group, const Group::Here& who) {
                post(generation,
                     [this, id = QString::fromStdString(group.id.to_hex()),
                      group = QString::fromStdString(group.name),
                      name = QString::fromStdString(who.name)] { Q_EMIT shares(id, group, name); });
            },
        .friend_news =
            [this, generation](const PersonId& person, const std::string& name, FriendNews news) {
                post(generation, [this, news, id = QString::fromStdString(person.to_hex()),
                                  name = QString::fromStdString(name)] {
                    const QString who = name.isEmpty() ? tr("Someone") : name;
                    switch (news) {
                        case FriendNews::Asks:
                            Q_EMIT friendNews(tr("%1 asks to be your friend.").arg(who), id);
                            break;
                        case FriendNews::Accepted:
                            Q_EMIT friendNews(tr("%1 is your friend now.").arg(who), {});
                            break;
                        case FriendNews::Declined:
                            Q_EMIT friendNews(tr("%1 declined your friend request.").arg(who), {});
                            break;
                    }
                });
            },
    };
    Result<std::unique_ptr<People>> started = People::start(std::move(config), std::move(handlers));
    if (!started) {
        LOG_ERROR("app", "people not started: " << to_string(started.error()));
        set_notice(started.error() == Errc::Malformed
                       ? tr("Your key in the data folder could not be read.")
                       : tr("Friends are not reachable: the network did not start."));
    } else {
        people_ = std::move(*started);
        look_.start();
    }
    look_at_servers();
    Q_EMIT changed();
    Q_EMIT deviceChanged();
    Q_EMIT ringsChanged();
}

void PeopleController::post(uint64_t generation, std::function<void()> task) {
    QMetaObject::invokeMethod(
        this,
        [this, generation, task = std::move(task)] {
            if (generation == generation_) task();
        },
        Qt::QueuedConnection);
}

void PeopleController::set_notice(const QString& notice) {
    if (notice == notice_) return;
    notice_ = notice;
    Q_EMIT noticeChanged();
}

QString PeopleController::name() const {
    return people_ ? QString::fromStdString(people_->name()) : environment_.name;
}

void PeopleController::setName(const QString& name) {
    if (name == this->name()) return;
    environment_.name = name;
    if (people_) people_->set_name(name.toStdString());
    Q_EMIT changed();
}

QString PeopleController::tag() const {
    return people_ ? QString::fromStdString(people_->person().tag()) : QString();
}

QString PeopleController::person() const { return people_ ? hex_of(people_->person()) : QString(); }

QString PeopleController::link() const {
    return people_ ? QString::fromStdString(people_->link()) : QString();
}

QVariantList PeopleController::friends() const {
    QVariantList list;
    if (!people_) return list;
    std::vector<Friend> friends = people_->friends();
    // Those in a room first, then those online, each by name (as given).
    std::ranges::stable_sort(friends, [](const Friend& a, const Friend& b) {
        const auto rank = [](const Friend& f) { return f.in_room ? 0 : f.online ? 1 : 2; };
        return rank(a) < rank(b);
    });
    for (const Friend& f : friends) {
        list.push_back(QVariantMap{
            {QStringLiteral("person"), hex_of(f.person)},
            {QStringLiteral("name"), QString::fromStdString(f.name)},
            {QStringLiteral("tag"), QString::fromStdString(f.person.tag())},
            {QStringLiteral("online"), f.online},
            {QStringLiteral("inRoom"), f.in_room},
        });
    }
    return list;
}

QVariantList PeopleController::requests() const {
    QVariantList list;
    if (!people_) return list;
    for (const FriendRequest& r : people_->requests()) {
        list.push_back(QVariantMap{
            {QStringLiteral("person"), hex_of(r.person)},
            {QStringLiteral("name"), QString::fromStdString(r.name)},
            {QStringLiteral("tag"), QString::fromStdString(r.person.tag())},
            {QStringLiteral("incoming"), r.incoming},
            {QStringLiteral("declined"), r.declined},
            {QStringLiteral("delivered"), r.delivered},
        });
    }
    return list;
}

namespace {

QString ring_id(const Ring& ring) {
    return QString::fromLatin1(
        QByteArray(reinterpret_cast<const char*>(ring.id.data()), qsizetype(ring.id.size()))
            .toHex());
}

std::optional<std::array<uint8_t, 16>> ring_id_of(const QString& hex) {
    const QByteArray bytes = QByteArray::fromHex(hex.toLatin1());
    std::array<uint8_t, 16> id{};
    if (bytes.size() != qsizetype(id.size())) return std::nullopt;
    std::copy(bytes.begin(), bytes.end(), id.begin());
    return id;
}

QVariantMap ring_map(const Ring& ring) {
    return QVariantMap{
        {QStringLiteral("id"), ring_id(ring)},
        {QStringLiteral("person"), hex_of(ring.person)},
        {QStringLiteral("name"), QString::fromStdString(ring.name)},
        {QStringLiteral("tag"), QString::fromStdString(ring.person.tag())},
        {QStringLiteral("room"), QString::fromStdString(ring.room)},
        {QStringLiteral("group"), QString::fromStdString(ring.group)},
    };
}

}  // namespace

QVariantList PeopleController::rings() const {
    QVariantList list;
    if (!people_) return list;
    for (const Ring& ring : people_->rings()) list.push_back(ring_map(ring));
    return list;
}

QVariantMap PeopleController::ringing() const {
    if (!people_) return {};
    const std::optional<Ring> ring = people_->ringing();
    return ring ? ring_map(*ring) : QVariantMap{};
}

bool PeopleController::ring(const QString& person, const QString& room) {
    const std::optional<PersonId> id = person_of(person);
    if (!people_ || !id) return false;
    const bool rung = bool(people_->ring(*id, room.toStdString()));
    Q_EMIT ringsChanged();
    return rung;
}

void PeopleController::hangUp() {
    if (!people_) return;
    people_->hang_up();
    Q_EMIT ringsChanged();
}

QString PeopleController::answerRing(const QString& id, bool accept) {
    const std::optional<std::array<uint8_t, 16>> ring = ring_id_of(id);
    if (!people_ || !ring) return {};
    QString room;
    for (const Ring& r : people_->rings())
        if (r.id == *ring) room = QString::fromStdString(r.room);
    people_->answer(*ring, accept);
    Q_EMIT ringsChanged();
    return accept ? room : QString();
}

QVariantList PeopleController::groups() const {
    QVariantList list;
    if (!people_) return list;
    for (const Group& g : people_->groups()) {
        QVariantList here;
        for (const Group::Here& who : g.here) {
            here.push_back(QVariantMap{
                {QStringLiteral("person"), hex_of(who.person)},
                {QStringLiteral("name"), QString::fromStdString(who.name)},
                {QStringLiteral("tag"), QString::fromStdString(who.person.tag())},
                {QStringLiteral("sharing"), who.sharing},
            });
        }
        list.push_back(QVariantMap{
            {QStringLiteral("id"), QString::fromStdString(g.id.to_hex())},
            {QStringLiteral("name"), QString::fromStdString(g.name)},
            {QStringLiteral("tag"), QString::fromStdString(g.id.tag())},
            {QStringLiteral("link"), QString::fromStdString(g.link)},
            {QStringLiteral("made"), g.made},
            {QStringLiteral("present"), int(g.present)},
            {QStringLiteral("here"), here},
        });
    }
    return list;
}

bool PeopleController::isGroupLink(const QString& link) {
    return parse_group_link(link.trimmed().toStdString()).has_value();
}

QString PeopleController::makeGroup(const QString& name) {
    if (!people_) return {};
    const Result<Group> made = people_->make_group(name.toStdString());
    if (!made) {
        set_notice(tr("A group needs a name."));
        return {};
    }
    set_notice({});
    return QString::fromStdString(made->id.to_hex());
}

void PeopleController::renameGroup(const QString& id, const QString& name) {
    const std::optional<GroupId> group = group_of(id);
    if (!people_ || !group) return;
    if (!people_->rename_group(*group, name.toStdString())) set_notice(tr("A group needs a name."));
}

void PeopleController::leaveGroup(const QString& id) {
    if (const std::optional<GroupId> group = group_of(id); group && people_)
        people_->leave_group(*group);
}

void PeopleController::resetGroupLink(const QString& id) {
    if (const std::optional<GroupId> group = group_of(id); group && people_) {
        if (people_->reset_group_link(*group)) {
            set_notice(
                tr("The group has a new link: the old one lets nobody in, and its members are "
                   "given the new one."));
        }
    }
}

int PeopleController::asking() const {
    if (!people_) return 0;
    int count = 0;
    for (const FriendRequest& r : people_->requests()) count += r.incoming ? 1 : 0;
    return count;
}

bool PeopleController::isPersonLink(const QString& link) {
    return parse_person_link(link.trimmed().toStdString()).has_value();
}

bool PeopleController::isDeviceLink(const QString& link) {
    const std::optional<PersonLink> parsed = parse_person_link(link.trimmed().toStdString());
    return parsed && parsed->kind == PersonLink::Kind::Device;
}

bool PeopleController::add(const QString& link) {
    if (!people_) return false;
    const std::string text = link.trimmed().toStdString();
    const std::optional<PersonLink> parsed = parse_person_link(text);
    if (!parsed || parsed->kind != PersonLink::Kind::Friend) {
        set_notice(tr("That is not a link to a person."));
        return false;
    }
    if (parsed->person == people_->person()) {
        set_notice(tr("That is your own link."));
        return false;
    }
    if (people_->is_friend(parsed->person)) {
        set_notice(tr("You are friends already."));
        return false;
    }
    if (!people_->add(text)) return false;
    tell_asked(parsed->person);
    return true;
}

void PeopleController::add(const IdentityCard& card, const std::string& name) {
    if (people_ && people_->add(card, name)) tell_asked(card.certificate.person);
}

void PeopleController::tell_asked(const PersonId& person) {
    QString notice = tr("Asked. They become your friend once they accept.");
    for (const Friend& known : people_->friends()) {
        if (known.person != person) continue;
        notice = tr("%1 is your friend now.")
                     .arg(known.name.empty() ? tr("Someone") : QString::fromStdString(known.name));
    }
    set_notice(notice);
    Q_EMIT friendNews(notice, {});
}

void PeopleController::accept(const QString& person) {
    if (const std::optional<PersonId> id = person_of(person); id && people_) people_->accept(*id);
}

void PeopleController::decline(const QString& person) {
    if (const std::optional<PersonId> id = person_of(person); id && people_) people_->decline(*id);
}

void PeopleController::remove(const QString& person) {
    if (const std::optional<PersonId> id = person_of(person); id && people_) people_->remove(*id);
}

void PeopleController::resetLink() {
    if (!people_) return;
    people_->reset_link();
    set_notice(tr("Your link is new: the old one no longer works."));
}

void PeopleController::copy(const QString& text) { QGuiApplication::clipboard()->setText(text); }

void PeopleController::makeDeviceLink() {
    if (!people_) return;
    device_link_ = QString::fromStdString(people_->device_link());
    device_asking_.clear();
    Q_EMIT deviceChanged();
}

void PeopleController::cancelDeviceLink() {
    if (!people_) return;
    people_->cancel_device_link();
    device_link_.clear();
    device_asking_.clear();
    Q_EMIT deviceChanged();
}

void PeopleController::allowDevice(bool allowed) {
    if (!people_) return;
    people_->allow_device(allowed);
    device_link_.clear();
    device_asking_.clear();
    Q_EMIT deviceChanged();
    if (allowed) set_notice(tr("The device is you now."));
}

bool PeopleController::joinAsDevice(const QString& link) {
    if (!people_) return false;
    const std::string text = link.trimmed().toStdString();
    const std::optional<PersonLink> parsed = parse_person_link(text);
    if (!parsed || parsed->kind != PersonLink::Kind::Device) {
        set_notice(tr("That is not a link to add a device."));
        return false;
    }
    if (parsed->person == people_->person()) {
        set_notice(tr("That link is this device's own."));
        return false;
    }
    if (!people_->join_as_device(text)) return false;
    joining_ = true;
    Q_EMIT deviceChanged();
    set_notice(tr("Waiting for the other device to say yes…"));
    return true;
}

bool PeopleController::saveBackup(const QUrl& file) {
    if (!people_) return false;
    QFile out(file.isLocalFile() ? file.toLocalFile() : file.toString());
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        set_notice(tr("The backup could not be written there."));
        return false;
    }
    out.write(QByteArray::fromStdString(people_->backup()));
    out.close();
    set_notice(tr("Backed up. Keep the file to yourself: it is you."));
    return true;
}

bool PeopleController::restoreBackup(const QUrl& file) {
    if (!people_) return false;
    QFile in(file.isLocalFile() ? file.toLocalFile() : file.toString());
    if (!in.open(QIODevice::ReadOnly)) {
        set_notice(tr("The backup could not be read."));
        return false;
    }
    const QByteArray text = in.read(1 << 20);
    if (!people_->restore(text.toStdString())) {
        set_notice(tr("That file is no backup of ratcast's."));
        return false;
    }
    set_notice(tr("Restored: this device is %1 again.").arg(name()));
    return true;
}

}  // namespace ratcast::app

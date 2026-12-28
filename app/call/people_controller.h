#pragma once

/**
 * @file people_controller.h
 * @brief The people one knows, as QML sees them: People (people.h) on the
 * GUI thread.
 *
 * It starts the home node as the window is made (componentComplete()) and
 * keeps it for as long as the app runs: friends asked by link or from a
 * room, the requests both ways, the groups (a CallController enters their
 * rooms), this device made another's person's or
 * another device made this person's, the person's key backed up. People's
 * events are brought onto the GUI thread. A CallController given it
 * (CallController::people) certifies its rooms as this person's.
 */

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QQmlParserStatus>
#include <QString>
#include <QTimer>
#include <QUrl>
#include <QVariantList>
#include <QVariantMap>

#include <chrono>
#include <cstdint>
#include <memory>
#include <vector>

#include "ratcast/client/people.h"

namespace ratcast::app {

class PeopleController : public QObject, public QQmlParserStatus {
    Q_OBJECT
    Q_INTERFACES(QQmlParserStatus)
    QML_ELEMENT
    /// The home node is up: what follows is there.
    Q_PROPERTY(bool ready READ ready NOTIFY changed)
    /// What friends call this person — the same on each of their devices.
    Q_PROPERTY(QString name READ name WRITE setName NOTIFY changed)
    /// Four characters of the person's key: what tells two of a name apart.
    Q_PROPERTY(QString tag READ tag NOTIFY changed)
    /// The person's key in hex, as members are told apart by (Member::person).
    Q_PROPERTY(QString person READ person NOTIFY changed)
    /// The person's link, the website's: to send to whoever is to ask.
    Q_PROPERTY(QString link READ link NOTIFY changed)
    /// Friends, those in a room first, then those online, each by name: a
    /// map of person (the key in hex), name, tag, online, inRoom.
    Q_PROPERTY(QVariantList friends READ friends NOTIFY changed)
    /// Groups, by name: a map of id (hex), name ("" until a member met
    /// says), tag, link, made (here: renamed here), present (how many are in
    /// its room now), here (who of them told so, by name: a map of person,
    /// name, tag, sharing each).
    Q_PROPERTY(QVariantList groups READ groups NOTIFY changed)
    /// Requests, the newest first: person, name, tag, incoming, declined.
    Q_PROPERTY(QVariantList requests READ requests NOTIFY changed)
    /// How many incoming requests wait for an answer.
    Q_PROPERTY(int asking READ asking NOTIFY changed)
    /// A device link made here, while it lasts; "" for none.
    Q_PROPERTY(QString deviceLink READ deviceLink NOTIFY deviceChanged)
    /// The device that asks to become this person, by name; "" for none.
    Q_PROPERTY(QString deviceAsking READ deviceAsking NOTIFY deviceChanged)
    /// Joining as another's device: waiting for their answer.
    Q_PROPERTY(bool joining READ joining NOTIFY deviceChanged)
    /// What went wrong, or what came of what was asked; "" for nothing.
    Q_PROPERTY(QString notice READ notice NOTIFY noticeChanged)
    /// Friends ringing, unanswered: each a map of id, person, name, tag, room,
    /// group (the group's name, to a group's room; else "").
    Q_PROPERTY(QVariantList rings READ rings NOTIFY ringsChanged)
    /// The friend this device rings, as one of those; empty for none.
    Q_PROPERTY(QVariantMap ringing READ ringing NOTIFY ringsChanged)
    /// The servers friends are met at, the user's own first: each a map of
    /// name (the address of one of the user's own; "Ratcast 1" and on for the
    /// project's, as listed: their addresses say nothing to a reader), region
    /// ("" for one of the user's own), connected, silent (dialed, and does not
    /// answer), own. Neither connected nor silent: in reserve.
    Q_PROPERTY(QVariantList servers READ servers NOTIFY serversChanged)
    /// Whether any is connected: without one, who is online is not known, and a
    /// friend is rung through the DHT.
    Q_PROPERTY(bool atServer READ atServer NOTIFY serversChanged)

public:
    struct Environment {
        PeopleConfig people = {};
        /// What this person is called until the user says otherwise.
        QString name = {};

        /// This computer's: the user's data directory and name, the build's
        /// servers and those kept there, the host's name for the device's.
        static Environment system();
    };

    explicit PeopleController(QObject* parent = nullptr);
    ~PeopleController() override;

    /// Before componentComplete(), or in its place (tests): the home node
    /// started with it.
    void setEnvironment(Environment environment);
    void start();

    void classBegin() override {}
    void componentComplete() override;

    bool ready() const { return people_ != nullptr; }
    QString name() const;
    void setName(const QString& name);
    QString tag() const;
    QString person() const;
    QString link() const;
    QVariantList friends() const;
    QVariantList requests() const;
    QVariantList groups() const;
    int asking() const;
    QString deviceLink() const { return device_link_; }
    QString deviceAsking() const { return device_asking_; }
    bool joining() const { return joining_; }
    QString notice() const { return notice_; }
    QVariantList rings() const;
    QVariantMap ringing() const;
    QVariantList servers() const { return servers_; }
    bool atServer() const { return at_server_; }
    /// The user's own server (CallController::server), met at as well once it
    /// has not changed for kServerTyped: it is typed a letter at a time.
    void setServer(const QString& server);
    static constexpr std::chrono::milliseconds kServerTyped{1000};
    static constexpr std::chrono::milliseconds kLookAtServers{2000};

    /// Ring `person` (the key in hex), a friend, to the room at `room`;
    /// whether it rings (CallController::ring() makes the room).
    Q_INVOKABLE bool ring(const QString& person, const QString& room);
    Q_INVOKABLE void hangUp();
    /// Answer a friend's ring: accepted, the room's link to join (else "").
    Q_INVOKABLE QString answerRing(const QString& id, bool accept);

    /// A link the system or the user gave: whether it is a person's (a
    /// friend's or a device's) rather than a room's.
    Q_INVOKABLE static bool isPersonLink(const QString& link);
    Q_INVOKABLE static bool isDeviceLink(const QString& link);
    Q_INVOKABLE static bool isGroupLink(const QString& link);

    /// A new group of this person's named `name`: its id, to enter its room
    /// by (CallController::enter()); "" with a notice.
    Q_INVOKABLE QString makeGroup(const QString& name);
    Q_INVOKABLE void renameGroup(const QString& id, const QString& name);
    Q_INVOKABLE void leaveGroup(const QString& id);
    /// A new link for a group made here: the old one lets nobody in, its
    /// members are given the new one.
    Q_INVOKABLE void resetGroupLink(const QString& id);

    /// Ask to be a friend by `link`; whether it was taken (else a notice).
    Q_INVOKABLE bool add(const QString& link);
    /// Ask whoever `card` is, met in a room and called `name` there.
    void add(const IdentityCard& card, const std::string& name);
    Q_INVOKABLE void accept(const QString& person);
    Q_INVOKABLE void decline(const QString& person);
    Q_INVOKABLE void remove(const QString& person);
    Q_INVOKABLE void resetLink();
    Q_INVOKABLE void copy(const QString& text);

    /// A device link for another device to become this person by.
    Q_INVOKABLE void makeDeviceLink();
    Q_INVOKABLE void cancelDeviceLink();
    Q_INVOKABLE void allowDevice(bool allowed);
    /// Become the person whose device link this is; whether it was taken.
    Q_INVOKABLE bool joinAsDevice(const QString& link);

    /// The person's key and what they know, written to `file`; read back
    /// from one. Whether it went (else a notice).
    Q_INVOKABLE bool saveBackup(const QUrl& file);
    Q_INVOKABLE bool restoreBackup(const QUrl& file);

    /// The home node, for a CallController; null before ready.
    People* people() const { return people_.get(); }

Q_SIGNALS:
    void changed();
    void deviceChanged();
    void noticeChanged();
    /// This device became another's person's (true), or was refused.
    void joined(bool joined);
    void ringsChanged();
    void serversChanged();
    /// What came of a ring, for the user to be told: declined, unanswered,
    /// missed here (CallController shows it).
    void ringNotice(const QString& notice);
    /// Someone is sharing in a group's room this device is not in: `group`
    /// its id, to enter it by.
    void shares(const QString& group, const QString& groupName, const QString& name);
    /// Something about being friends the user is to see wherever they are, a
    /// room or full screen: someone asks (`asking`, their key in hex, to
    /// answer from the notice), answered, or this side's asking went.
    void friendNews(const QString& notice, const QString& asking);

private:
    void set_notice(const QString& notice);
    /// The environment's, and the user's own if what is typed is one.
    std::vector<librats::HostAddress> own_servers() const;
    void look_at_servers();
    /// Tell the user what came of this side's asking `person`: asked, or
    /// friends at once, as they had asked first.
    void tell_asked(const PersonId& person);
    /// Run `task` on the GUI thread, unless the home node it came from is gone.
    void post(uint64_t generation, std::function<void()> task);

    Environment environment_;
    std::unique_ptr<People> people_;
    uint64_t generation_ = 0;
    QString device_link_;
    QString device_asking_;
    bool joining_ = false;
    QString notice_;
    QString server_;
    QVariantList servers_;
    bool at_server_ = false;
    QTimer server_typed_;  ///< since the user's own server changed
    QTimer look_;
};

}  // namespace ratcast::app

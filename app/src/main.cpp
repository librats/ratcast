#include "call_controller.h"
#include "install.h"
#include "language.h"
#include "links.h"
#include "ratcast/client/log_file.h"
#include "ratcast/log.h"
#include "ratcast/version.h"
#include "system_log.h"

#include <QtQml/qqmlextensionplugin.h>
#include <QColor>
#include <QCommandLineParser>
#include <QDateTime>
#include <QDir>
#include <QGuiApplication>
#include <QIcon>
#include <QPalette>
#include <QQmlApplicationEngine>
#include <QQuickWindow>
#include <QString>
#include <QSvgRenderer>
#include <QSysInfo>
#include <QUrl>
#include <QVariant>

#ifdef Q_OS_ANDROID
#include <QJniEnvironment>
#include <QJniObject>
#include <QStyleHints>

#include "ratcast/engine/android.h"
#endif

#include <clocale>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

// Our QML modules, linked in statically.
Q_IMPORT_QML_PLUGIN(Ratcast_VideoPlugin)
Q_IMPORT_QML_PLUGIN(Ratcast_CallPlugin)
Q_IMPORT_QML_PLUGIN(Ratcast_UpdatePlugin)
Q_IMPORT_QML_PLUGIN(Ratcast_LanguagePlugin)

namespace {

/// Qt's messages, QML's warnings among them, logged with the rest: in the log
/// file too.
void log_qt_message(QtMsgType type, const QMessageLogContext& context, const QString& text) {
    // Qt's own category (qt.qpa.…, qml) before the text: ratcast's are fixed
    // as it is built.
    const bool named = context.category && std::strcmp(context.category, "default") != 0;
    const std::string line =
        (named ? std::string(context.category) + ": " : std::string()) + text.toStdString();
    switch (type) {
        case QtDebugMsg: LOG_DEBUG("qt", line); break;
        case QtInfoMsg: LOG_INFO("qt", line); break;
        case QtWarningMsg: LOG_WARN("qt", line); break;
        default: LOG_ERROR("qt", line); break;  // critical and fatal
    }
}

/// What the window asks of Android's activity; elsewhere nothing. Its
/// toBackground(): the app sent behind as Home sends it (a window cannot be
/// minimized there), the room going on. Its share full screen (or a camera's
/// wider than high): turned on its side, either way up, as a film is watched;
/// back as it was after.
class Activity final : public QObject {
    Q_OBJECT

public:
    explicit Activity(QObject* window) : window_(window) {}

public Q_SLOTS:
    void to_background() {
#ifdef Q_OS_ANDROID
        QJniObject activity = QNativeInterface::QAndroidApplication::context();
        if (activity.isValid()) activity.callMethod<jboolean>("moveTaskToBack", jboolean(true));
#endif
    }

    void on_its_side_changed() {
#ifdef Q_OS_ANDROID
        // ActivityInfo's SCREEN_ORIENTATION_SENSOR_LANDSCAPE, _UNSPECIFIED.
        const jint orientation = window_->property("onItsSide").toBool() ? 6 : -1;
        QJniObject activity = QNativeInterface::QAndroidApplication::context();
        if (activity.isValid()) activity.callMethod<void>("setRequestedOrientation", orientation);
#endif
    }

private:
    QObject* window_;
};

/// Tells the window Qt quits (its `quitting`) before Qt closes it, for its
/// closing to go along rather than keep the room on — in the tray, or behind
/// as Back sends it: Qt quits only once every window has closed. Android's
/// activity gone (the app swiped out of the recent ones while a room keeps
/// the process) quits so, its thread waiting for main() to end; the window
/// kept, the app's screen stays blank until it is killed.
class QuitTeller final : public QObject {
public:
    explicit QuitTeller(QObject* window) : window_(window) {}

protected:
    bool eventFilter(QObject* watched, QEvent* event) override {
        if (event->type() == QEvent::Quit) window_->setProperty("quitting", true);
        return QObject::eventFilter(watched, event);
    }

private:
    QObject* window_;
};

}  // namespace

int main(int argc, char* argv[]) {
    // What Qt itself makes of "import QtQuick.Controls" — every ToolTip —
    // drawn in the style of the rest of the window.
    if (!qEnvironmentVariableIsSet("QT_QUICK_CONTROLS_STYLE"))
        qputenv("QT_QUICK_CONTROLS_STYLE", "Material");
    QGuiApplication app(argc, argv);
#ifdef Q_OS_ANDROID
    // What the engine reaches only through Java (the screen kept on).
    ratcast::android::attach(QJniEnvironment::javaVM(),
                             QNativeInterface::QAndroidApplication::context().object());
    // The window is dark whatever the system's mode, and so the system bars'
    // icons are light over it: Qt would follow a light system's, dark.
    QGuiApplication::styleHints()->setColorScheme(Qt::ColorScheme::Dark);
#endif
    ratcast::app::LinkOpener links;
    // Qt takes the user's locale on Unix; numbers written and read below Qt —
    // the call's stats, codecs' options — keep the C one, as Qt advises.
    std::setlocale(LC_NUMERIC, "C");
    QGuiApplication::setApplicationName(QStringLiteral("ratcast"));
    QGuiApplication::setOrganizationName(QStringLiteral("ratcast"));
    QGuiApplication::setApplicationVersion(QString::fromLatin1(ratcast::version()));
    // Wayland finds the window's icon by its desktop entry; Windows' is the
    // executable's own (ratcast.rc.in), macOS's Dock the bundle's (ratcast.icns).
    QGuiApplication::setDesktopFileName(QStringLiteral("ratcast"));
#ifndef Q_OS_WIN
    QGuiApplication::setWindowIcon(QIcon(QStringLiteral(":/ratcast/ratcast.png")));
#endif
    // Links in rich text (the chat's) are drawn in the palette's colour as
    // they are read: one the dark window shows.
    QPalette palette = QGuiApplication::palette();
    palette.setColor(QPalette::Link, QColor(0x81, 0xd4, 0xfa));  // Material Light Blue 200
    QGuiApplication::setPalette(palette);
    // The buttons' icons are SVG, drawn by Qt SVG's image plugin. Used here,
    // the library is linked for real (a linker drops one nothing uses), and so
    // each deploy tool — windeployqt, macdeployqt, androiddeployqt, linuxdeploy
    // — brings it and its plugin along.
    static_cast<void>(QSvgRenderer::staticMetaObject.className());

    QCommandLineParser options;
    options.setApplicationDescription(
        QStringLiteral("Rooms to talk, share a screen and watch one in."));
    options.addHelpOption();
    options.addVersionOption();
    const QCommandLineOption stats(
        QStringLiteral("stats"),
        QStringLiteral("In a call, print how it goes on standard output every two seconds."));
    const QCommandLineOption stats_every(
        QStringLiteral("stats-every"),
        QStringLiteral("In a call, print how it goes every <seconds> instead."),
        QStringLiteral("seconds"));
    options.addOptions({stats, stats_every});
    options.addPositionalArgument(QStringLiteral("link"),
                                  QStringLiteral("A link to a room, to join at once."),
                                  QStringLiteral("[link]"));
    options.process(app);
    const QString link = options.positionalArguments().value(0);

    // One app to a data folder: started beside it, this process hands it the
    // link and ends, before touching what that one is using — the update, the
    // log, the files of the folder.
    const QString data = ratcast::app::data_folder();
    ratcast::app::SingleInstance instance(data);
    if (instance.handed_over(link)) return EXIT_SUCCESS;

    // An update an earlier run downloaded, put in place before anything else
    // is loaded: the new version then starts in this one's place.
    if (ratcast::app::update::start_updated()) return EXIT_SUCCESS;

    // From here this is the app; a start while the window is made waits for
    // it. As it quits the name is let go, for an update's restart.
    instance.listen(&links);
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &instance,
                     &ratcast::app::SingleInstance::stop);

    ratcast::app::forget_rooms_nodes(data);
    ratcast::log_to_console(degitx::log::Level::info);
    const ratcast::LogFile log(
        {.path = QDir(data).filePath(QStringLiteral("ratcast.log")).toStdString()});
    qInstallMessageHandler(log_qt_message);
    LOG_INFO("app", "ratcast " << ratcast::version() << ", librats " << ratcast::librats_version()
                               << ", Qt " << qVersion() << ", "
                               << QSysInfo::prettyProductName().toStdString() << " "
                               << QSysInfo::currentCpuArchitecture().toStdString());
    // The times logged are this computer's own: told against UTC, so that two
    // members' logs line up.
    const int offset = QDateTime::currentDateTime().offsetFromUtc() / 60;
    LOG_INFO("app",
             "times are UTC" << QString::asprintf("%c%02d:%02d", offset < 0 ? '-' : '+',
                                                  std::abs(offset) / 60, std::abs(offset) % 60)
                                    .toStdString());
    ratcast::app::log_system();

    ratcast::app::register_link_scheme();
    int every = options.isSet(stats) ? 2 : 0;
    if (options.isSet(stats_every)) {
        bool number = false;
        every = options.value(stats_every).toInt(&number);
        if (!number || every <= 0) {
            std::fputs("ratcast: --stats-every wants a number of seconds\n", stderr);
            return EXIT_FAILURE;
        }
    }

    QQmlApplicationEngine engine;
    // The language kept, or the system's: in place before the window is made.
    ratcast::app::Language language(&engine);
    LOG_INFO("app", "language " << language.current().toStdString()
                                << (language.chosen().isEmpty() ? ", the system's" : ", chosen"));
    engine.setInitialProperties({
        {QStringLiteral("ratcastVersion"), QString::fromLatin1(ratcast::version())},
        {QStringLiteral("libratsVersion"), QString::fromLatin1(ratcast::librats_version())},
        {QStringLiteral("link"), link},
        {QStringLiteral("statsEvery"), every},
        {QStringLiteral("dataFolder"), QUrl::fromLocalFile(data)},
        {QStringLiteral("systemInfo"),
         QStringLiteral("Qt %1 · %2 · %3")
             .arg(QString::fromLatin1(qVersion()), QSysInfo::prettyProductName(),
                  QSysInfo::currentCpuArchitecture())},
    });

    QObject::connect(
        &engine, &QQmlApplicationEngine::objectCreationFailed, &app,
        [] { QCoreApplication::exit(EXIT_FAILURE); }, Qt::QueuedConnection);
    engine.loadFromModule("Ratcast", "Main");
    if (engine.rootObjects().isEmpty()) return QGuiApplication::exec();
    QObject* window = engine.rootObjects().constFirst();
    if (auto* quick = qobject_cast<QQuickWindow*>(window)) ratcast::app::log_graphics(*quick);
    links.show_to(window);
    QuitTeller quit_teller(window);
    app.installEventFilter(&quit_teller);
    Activity activity(window);
    QObject::connect(window, SIGNAL(toBackground()), &activity, SLOT(to_background()));
    QObject::connect(window, SIGNAL(onItsSideChanged()), &activity, SLOT(on_its_side_changed()));

    return QGuiApplication::exec();
}

#include "main.moc"

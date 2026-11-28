#include "system_log.h"

#include "librats/util/logger.h"
#include "ratcast/client/system_info.h"

#include <rhi/qrhi.h>
#include <QGuiApplication>
#include <QQuickWindow>
#include <QScreen>
#include <QString>
#include <QSysInfo>

#include <cmath>

namespace ratcast::app {
namespace {

const char* device_type(QRhiDriverInfo::DeviceType type) {
    switch (type) {
        case QRhiDriverInfo::IntegratedDevice: return "integrated";
        case QRhiDriverInfo::DiscreteDevice: return "discrete";
        case QRhiDriverInfo::ExternalDevice: return "external";
        case QRhiDriverInfo::VirtualDevice: return "virtual";
        case QRhiDriverInfo::CpuDevice: return "software";
        case QRhiDriverInfo::UnknownDevice: break;
    }
    return "of a kind not known";
}

}  // namespace

void log_system() {
    LOG_INFO("app", "system: " << QSysInfo::kernelType().toStdString() << " "
                               << QSysInfo::kernelVersion().toStdString());
    for (const std::string& line : describe_system()) LOG_INFO("app", line);

    std::string windows = "windows through " + QGuiApplication::platformName().toStdString();
#ifdef Q_OS_LINUX
    // Wayland's or X11's, and whose: what screen capture and the portal are.
    const QString session = qEnvironmentVariable("XDG_SESSION_TYPE");
    const QString desktop = qEnvironmentVariable("XDG_CURRENT_DESKTOP");
    if (!session.isEmpty()) windows += ", a " + session.toStdString() + " session";
    if (!desktop.isEmpty()) windows += " of " + desktop.toStdString();
#endif
    LOG_INFO("app", windows);

    const QScreen* primary = QGuiApplication::primaryScreen();
    int number = 0;
    for (const QScreen* screen : QGuiApplication::screens()) {
        const QSize size = screen->size();
        const double scale = screen->devicePixelRatio();
        const std::string name = screen->name().toStdString();
        LOG_INFO("app", "screen " << ++number << (name.empty() ? "" : " " + name) << ": "
                                  << std::lround(size.width() * scale) << "x"
                                  << std::lround(size.height() * scale) << " at scale " << scale
                                  << ", " << std::lround(screen->refreshRate()) << " Hz"
                                  << (screen == primary ? ", the primary" : ""));
    }
}

void log_graphics(QQuickWindow& window) {
    const auto log = [&window] {
        const QRhi* rhi = window.rhi();
        if (!rhi) return;
        const QRhiDriverInfo driver = rhi->driverInfo();
        LOG_INFO("app", "window drawn with "
                            << rhi->backendName() << " on " << driver.deviceName.toStdString()
                            << " (" << device_type(driver.deviceType) << ", vendor 0x" << std::hex
                            << driver.vendorId << ", device 0x" << driver.deviceId << ")");
    };
    // On the render thread, as the scene graph starts: QRhi is the renderer's.
    QObject::connect(&window, &QQuickWindow::sceneGraphInitialized, &window, log,
                     Qt::DirectConnection);
    if (window.rhi()) log();  // started already
}

}  // namespace ratcast::app

#pragma once

/**
 * @file history.h
 * @brief What each release changed, as GitHub's releases say: the notes
 * release.yml writes from the commits (.github/scripts/release-notes.py), or
 * whatever they were edited into there since.
 *
 * Asked for with load(), and never by itself; what came before stays while it
 * is asked for again, and when that fails. Any build has it, whether it
 * updates itself or not. GUI thread only.
 */

#include <QtQml/qqmlregistration.h>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QUrl>
#include <QVariantList>
#include <QVersionNumber>

class QNetworkAccessManager;
class QNetworkReply;

namespace ratcast::app {

class ReleaseHistory : public QObject {
    Q_OBJECT
    QML_ELEMENT
    /// The releases that say something, the newest first, each with its
    /// `version`, `date`, `notes` (Markdown) and `page`, and whether it is
    /// this version (`current`) or a newer one (`newer`).
    Q_PROPERTY(QVariantList releases READ releases NOTIFY releasesChanged)
    Q_PROPERTY(bool loading READ loading NOTIFY loadingChanged)
    /// Why the last load() failed; "" when it did not.
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)

public:
    explicit ReleaseHistory(QObject* parent = nullptr);
    /// The releases at `url` (GitHub's API), `current` being this version.
    ReleaseHistory(QUrl url, QVersionNumber current, QObject* parent = nullptr);
    ~ReleaseHistory() override;

    /// Ask for the releases, unless they are being asked for.
    Q_INVOKABLE void load();

    QVariantList releases() const { return releases_; }
    bool loading() const { return !reply_.isNull(); }
    QString error() const { return error_; }

Q_SIGNALS:
    void releasesChanged();
    void loadingChanged();
    void errorChanged();

private:
    void loaded();
    void setError(const QString& error);

    const QUrl url_;
    const QVersionNumber current_;
    QNetworkAccessManager* const network_;
    QPointer<QNetworkReply> reply_;
    QVariantList releases_;
    QString error_;
};

}  // namespace ratcast::app

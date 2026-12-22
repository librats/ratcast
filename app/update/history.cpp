#include "history.h"

#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QVariantMap>

#include <optional>
#include <utility>
#include <vector>

#include "install.h"
#include "ratcast/version.h"
#include "release.h"
#include "request.h"

namespace ratcast::app {

ReleaseHistory::ReleaseHistory(QObject* parent)
    : ReleaseHistory(QUrl(QStringLiteral("https://api.github.com/repos/" RATCAST_UPDATE_REPOSITORY
                                         "/releases?per_page=50")),
                     QVersionNumber::fromString(QString::fromLatin1(ratcast::version())), parent) {}

ReleaseHistory::ReleaseHistory(QUrl url, QVersionNumber current, QObject* parent)
    : QObject(parent),
      url_(std::move(url)),
      current_(std::move(current)),
      network_(new QNetworkAccessManager(this)) {}

ReleaseHistory::~ReleaseHistory() {
    if (reply_) {
        reply_->disconnect(this);
        reply_->abort();
    }
}

void ReleaseHistory::load() {
    if (loading()) return;
    setError({});
    reply_ = network_->get(update::api_request(url_));
    connect(reply_, &QNetworkReply::finished, this, &ReleaseHistory::loaded);
    Q_EMIT loadingChanged();
}

void ReleaseHistory::loaded() {
    QNetworkReply* const reply = std::exchange(reply_, nullptr).data();
    reply->deleteLater();
    std::optional<std::vector<update::Notes>> read;
    if (reply->error() == QNetworkReply::NoError) read = update::parse_notes(reply->readAll());
    if (read) {
        releases_.clear();
        for (const update::Notes& notes : *read) {
            releases_.append(QVariantMap{
                {QStringLiteral("version"), notes.version.toString()},
                {QStringLiteral("date"), notes.published},
                {QStringLiteral("notes"), notes.text},
                {QStringLiteral("page"), notes.page},
                {QStringLiteral("current"), notes.version == current_},
                {QStringLiteral("newer"), notes.version > current_},
            });
        }
        Q_EMIT releasesChanged();
    } else {
        const QString why = reply->error() == QNetworkReply::NoError
                                ? tr("GitHub's answer could not be read")
                                : reply->errorString();
        qCWarning(update_log) << "the releases' notes:" << why;
        setError(tr("Could not load the release notes: %1").arg(why));
    }
    Q_EMIT loadingChanged();
}

void ReleaseHistory::setError(const QString& error) {
    if (error_ == error) return;
    error_ = error;
    Q_EMIT errorChanged();
}

}  // namespace ratcast::app

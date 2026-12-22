#include "request.h"

#include <QString>

#include "ratcast/version.h"

namespace ratcast::app::update {

namespace {
constexpr int kApiTimeoutMs = 30'000;
}  // namespace

QNetworkRequest request_to(const QUrl& url, int timeout_ms) {
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader,
                      QStringLiteral("ratcast/%1").arg(QString::fromLatin1(ratcast::version())));
    request.setTransferTimeout(timeout_ms);
    return request;
}

QNetworkRequest api_request(const QUrl& url) {
    QNetworkRequest request = request_to(url, kApiTimeoutMs);
    request.setRawHeader("Accept", "application/vnd.github+json");
    request.setRawHeader("X-GitHub-Api-Version", "2022-11-28");
    return request;
}

}  // namespace ratcast::app::update

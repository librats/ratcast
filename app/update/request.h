#pragma once

/**
 * @file request.h
 * @brief The requests the updater and the history make of GitHub.
 */

#include <QNetworkRequest>
#include <QUrl>

namespace ratcast::app::update {

/// `url` asked for as this ratcast, given up once nothing has moved for
/// `timeout_ms`.
QNetworkRequest request_to(const QUrl& url, int timeout_ms);

/// The same of GitHub's API.
QNetworkRequest api_request(const QUrl& url);

}  // namespace ratcast::app::update

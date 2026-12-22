#pragma once

/**
 * @file release.h
 * @brief A GitHub release as the updater reads it: its version and the one
 * package in it for this system; and what the releases say they changed.
 *
 * The packages are named as .github/workflows/release.yml names them:
 * `ratcast-<version>-windows-x64.zip`, `ratcast-<version>-linux-x86_64.AppImage`,
 * `ratcast-<version>-macos-arm64.zip` (the DMG beside it is for people, as is
 * Windows' `-windows-x64-setup.exe`), each
 * beside a `-symbols` archive that is never the one. Android's APK,
 * `ratcast-<version>-android-arm64.apk`, has no updater: Android installs a
 * newer one over it.
 */

#include <QByteArray>
#include <QDateTime>
#include <QString>
#include <QStringView>
#include <QUrl>
#include <QVersionNumber>

#include <cstdint>
#include <optional>
#include <vector>

namespace ratcast::app::update {

struct Release {
    QVersionNumber version;
    /// Its page, for the user who updates by hand.
    QUrl page;
    /// The package: its file name, where it is, how large, and its SHA-256
    /// (empty when GitHub does not say).
    QString asset;
    QUrl url;
    int64_t size = 0;
    QByteArray sha256;
};

/// The release `json` describes (GitHub's `releases/latest`), with its package
/// whose name ends in `suffix`; none for a draft or a prerelease, a tag that
/// is no version, or a release with no such package.
std::optional<Release> parse_release(const QByteArray& json, QStringView suffix);

/// What a release says it changed.
struct Notes {
    QVersionNumber version;
    QDateTime published;
    /// Markdown, without GitHub's link to the full list of commits.
    QString text;
    QUrl page;
};

/// Those `json` lists (GitHub's `releases`), the newest version first: no
/// draft or prerelease, nor one that says nothing. None if it is no list.
std::optional<std::vector<Notes>> parse_notes(const QByteArray& json);

}  // namespace ratcast::app::update

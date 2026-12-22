#include "release.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

#include <algorithm>
#include <utility>

namespace ratcast::app::update {

namespace {

/// The version of a release for everybody; null for a draft, a prerelease or
/// a tag that is none.
QVersionNumber version_of(const QJsonObject& release) {
    if (release.value(u"draft").toBool() || release.value(u"prerelease").toBool()) return {};
    // "v0.2.0": the whole tag a version, nothing after it.
    QString tag = release.value(u"tag_name").toString();
    if (tag.startsWith(u'v')) tag.remove(0, 1);
    qsizetype parsed = 0;
    const QVersionNumber version = QVersionNumber::fromString(tag, &parsed);
    return parsed == tag.size() ? version : QVersionNumber();
}

}  // namespace

std::optional<Release> parse_release(const QByteArray& json, QStringView suffix) {
    const QJsonObject release = QJsonDocument::fromJson(json).object();
    Release out;
    out.version = version_of(release);
    if (out.version.isNull()) return std::nullopt;
    out.page = QUrl(release.value(u"html_url").toString());

    for (const QJsonValue& entry : release.value(u"assets").toArray()) {
        const QJsonObject asset = entry.toObject();
        const QString name = asset.value(u"name").toString();
        if (!name.startsWith(u"ratcast-") || !name.endsWith(suffix)) continue;
        out.asset = name;
        out.url = QUrl(asset.value(u"browser_download_url").toString());
        out.size = asset.value(u"size").toInteger();
        // "sha256:<hex>"
        const QString digest = asset.value(u"digest").toString();
        if (digest.startsWith(u"sha256:")) {
            out.sha256 = QByteArray::fromHex(digest.mid(7).toLatin1());
        }
        if (!out.url.isValid() || out.url.scheme() != u"https") return std::nullopt;
        return out;
    }
    return std::nullopt;
}

std::optional<std::vector<Notes>> parse_notes(const QByteArray& json) {
    const QJsonDocument document = QJsonDocument::fromJson(json);
    if (!document.isArray()) return std::nullopt;
    static const QRegularExpression full_changelog(QStringLiteral(R"(^\*\*Full Changelog\*\*:.*$)"),
                                                   QRegularExpression::MultilineOption);

    std::vector<Notes> out;
    for (const QJsonValue& entry : document.array()) {
        const QJsonObject release = entry.toObject();
        Notes notes;
        notes.version = version_of(release);
        notes.text = release.value(u"body").toString().remove(full_changelog).trimmed();
        if (notes.version.isNull() || notes.text.isEmpty()) continue;
        notes.published =
            QDateTime::fromString(release.value(u"published_at").toString(), Qt::ISODate);
        notes.page = QUrl(release.value(u"html_url").toString());
        out.push_back(std::move(notes));
    }
    std::ranges::stable_sort(out, std::ranges::greater(), &Notes::version);
    return out;
}

}  // namespace ratcast::app::update

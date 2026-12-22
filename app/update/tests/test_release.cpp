// A GitHub release as the updater reads it: the version from its tag, the one
// package for this system (never the symbols beside it), its SHA-256; nothing
// from a prerelease, a draft, or a tag that is no version. And what a list of
// them says each changed.

#include "release.h"

#include <gtest/gtest.h>
#include <QTimeZone>

using namespace ratcast::app::update;

namespace {

constexpr char16_t kSuffix[] = u"-windows-x64.zip";

QByteArray release_json(const char* tag, bool prerelease = false, bool digest = true) {
    QByteArray json = R"({
        "tag_name": ")";
    json += tag;
    json += R"(",
        "html_url": "https://github.com/librats/ratcast/releases/tag/v0.2.0",
        "draft": false,
        "prerelease": )";
    json += prerelease ? "true" : "false";
    json += R"(,
        "assets": [
            {"name": "ratcast-0.2.0-windows-x64-symbols.zip", "size": 10,
             "browser_download_url": "https://github.com/x/symbols.zip"},
            {"name": "ratcast-0.2.0-linux-x86_64.AppImage", "size": 20,
             "browser_download_url": "https://github.com/x/ratcast.AppImage"},
            {"name": "ratcast-0.2.0-windows-x64.zip", "size": 30,
             "browser_download_url": "https://github.com/x/ratcast.zip")";
    if (digest) json += R"(, "digest": "sha256:00ff10")";
    json += "}]}";
    return json;
}

}  // namespace

TEST(ReleaseTest, ThePackageForThisSystemAndItsVersion) {
    const std::optional<Release> release =
        parse_release(release_json("v0.2.0"), u"-windows-x64.zip");
    ASSERT_TRUE(release);
    EXPECT_EQ(release->version, QVersionNumber(0, 2, 0));
    EXPECT_EQ(release->asset, "ratcast-0.2.0-windows-x64.zip");
    EXPECT_EQ(release->url, QUrl("https://github.com/x/ratcast.zip"));
    EXPECT_EQ(release->size, 30);
    EXPECT_EQ(release->sha256, QByteArray::fromHex("00ff10"));
    EXPECT_EQ(release->page, QUrl("https://github.com/librats/ratcast/releases/tag/v0.2.0"));

    const std::optional<Release> appimage =
        parse_release(release_json("v0.2.0"), u"-linux-x86_64.AppImage");
    ASSERT_TRUE(appimage);
    EXPECT_EQ(appimage->size, 20);
}

TEST(ReleaseTest, NoDigestIsNoHash) {
    const std::optional<Release> release =
        parse_release(release_json("v0.2.0", false, false), u"-windows-x64.zip");
    ASSERT_TRUE(release);
    EXPECT_TRUE(release->sha256.isEmpty());
}

TEST(ReleaseTest, NothingFromAPrereleaseOrATagThatIsNoVersion) {
    EXPECT_FALSE(parse_release(release_json("v0.2.0-rc1", true), kSuffix));
    EXPECT_FALSE(parse_release(release_json("v0.2.0-rc1"), kSuffix));
    EXPECT_FALSE(parse_release(release_json("nightly"), kSuffix));
    EXPECT_FALSE(parse_release("not json", kSuffix));
    EXPECT_FALSE(parse_release(R"({"tag_name": "v0.2.0", "draft": true, "assets": []})", kSuffix));
}

TEST(ReleaseTest, NothingWithoutThePackage) {
    EXPECT_FALSE(parse_release(release_json("v0.2.0"), u"-macos-arm64.zip"));
}

TEST(ReleaseTest, WhatEachReleaseChangedNewestFirst) {
    const auto notes = parse_notes(R"([
        {"tag_name": "v1.0.9", "published_at": "2026-11-01T10:00:00Z",
         "html_url": "https://github.com/x/v1.0.9",
         "body": "### Fixed\r\n\r\n- A thing\r\n\r\n**Full Changelog**: https://github.com/x"},
        {"tag_name": "v1.0.10", "published_at": "2026-11-02T10:00:00Z", "body": "- Another"},
        {"tag_name": "v1.0.11-rc1", "prerelease": true, "body": "- Not for everybody"},
        {"tag_name": "v1.0.12", "draft": true, "body": "- Not out"},
        {"tag_name": "v1.0.8", "body": "**Full Changelog**: https://github.com/x"},
        {"tag_name": "v1.0.7", "body": null}
    ])");
    ASSERT_TRUE(notes);
    ASSERT_EQ(notes->size(), 2u);
    EXPECT_EQ(notes->at(0).version, QVersionNumber(1, 0, 10));
    EXPECT_EQ(notes->at(0).text, "- Another");
    EXPECT_EQ(notes->at(1).version, QVersionNumber(1, 0, 9));
    EXPECT_EQ(notes->at(1).text, "### Fixed\r\n\r\n- A thing");
    EXPECT_EQ(notes->at(1).page, QUrl("https://github.com/x/v1.0.9"));
    EXPECT_EQ(notes->at(1).published, QDateTime(QDate(2026, 11, 1), QTime(10, 0), QTimeZone::UTC));
}

TEST(ReleaseTest, NoReleasesAreNoNotesAndNoListIsNone) {
    ASSERT_TRUE(parse_notes("[]"));
    EXPECT_TRUE(parse_notes("[]")->empty());
    EXPECT_FALSE(parse_notes(R"({"message": "API rate limit exceeded"})"));
    EXPECT_FALSE(parse_notes("not json"));
}

// The releases' notes as the window gets them, from a file in GitHub's place:
// this version marked among them, and what was read kept when it cannot be
// read again.

#include "history.h"

#include <gtest/gtest.h>
#include <QCoreApplication>
#include <QEventLoop>
#include <QFile>
#include <QTemporaryDir>
#include <QTimer>

using ratcast::app::ReleaseHistory;

namespace {

void load(ReleaseHistory& history) {
    QEventLoop loop;
    QObject::connect(&history, &ReleaseHistory::loadingChanged, &loop, [&] {
        if (!history.loading()) loop.quit();
    });
    QTimer::singleShot(10'000, &loop, &QEventLoop::quit);
    history.load();
    if (history.loading()) loop.exec();
    ASSERT_FALSE(history.loading());
}

void write(const QString& path, const QByteArray& bytes) {
    QFile file(path);
    ASSERT_TRUE(file.open(QIODevice::WriteOnly | QIODevice::Truncate));
    file.write(bytes);
}

}  // namespace

TEST(HistoryTest, ThisVersionMarkedAndWhatWasReadKept) {
    int argc = 1;
    char name[] = "update_tests";
    char* argv[] = {name, nullptr};
    const QCoreApplication application(argc, argv);

    const QTemporaryDir folder;
    const QString path = folder.filePath("releases.json");
    write(path, R"([{"tag_name": "v1.2.0", "body": "- New"},
                    {"tag_name": "v1.1.0", "body": "- This"},
                    {"tag_name": "v1.0.0", "body": "- Old"}])");

    ReleaseHistory history(QUrl::fromLocalFile(path), QVersionNumber(1, 1, 0));
    load(history);
    EXPECT_EQ(history.error(), "");
    ASSERT_EQ(history.releases().size(), 3);
    const auto said = [&](int release, const char* what) {
        return history.releases().at(release).toMap().value(what);
    };
    EXPECT_EQ(said(0, "version").toString(), "1.2.0");
    EXPECT_EQ(said(0, "notes").toString(), "- New");
    EXPECT_TRUE(said(0, "newer").toBool());
    EXPECT_FALSE(said(0, "current").toBool());
    EXPECT_TRUE(said(1, "current").toBool());
    EXPECT_FALSE(said(1, "newer").toBool());
    EXPECT_FALSE(said(2, "current").toBool());
    EXPECT_FALSE(said(2, "newer").toBool());

    write(path, R"({"message": "API rate limit exceeded"})");
    load(history);
    EXPECT_NE(history.error(), "");
    EXPECT_EQ(history.releases().size(), 3);

    ASSERT_TRUE(QFile::remove(path));
    load(history);
    EXPECT_NE(history.error(), "");
    EXPECT_EQ(history.releases().size(), 3);

    write(path, "[]");
    load(history);
    EXPECT_EQ(history.error(), "");
    EXPECT_TRUE(history.releases().isEmpty());
}

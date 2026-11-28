// The quality log over made-up reports: which spells of trouble it tells of,
// when, and what it adds up as each ends.

#include "ratcast/client/quality_log.h"

#include <gtest/gtest.h>

#include <chrono>

using namespace ratcast;
using namespace std::chrono_literals;

namespace {

const PeerId kAnn = PeerId::from_hex(std::string(64, 'a')).value();

/// A second of a call with one path, `quality` for `reason`.
CallReport path_second(Quality quality = Quality::Good, const char* reason = "",
                       uint64_t expired = 0, Duration rtt = 20ms) {
    CallReport report;
    report.interval = 1s;
    report.cpu = 42;
    PathReport path;
    path.peer = kAnn;
    path.rtt = rtt;
    path.expired = expired;
    path.verdict.at_least(quality, reason);
    report.paths.push_back(path);
    return report;
}

const std::string kPath = "path to " + kAnn.short_hex();

bool has(const std::string& text, std::string_view part) {
    return text.find(part) != std::string::npos;
}

}  // namespace

TEST(QualityLog, AGoodCallSaysNothing) {
    QualityLog log;
    for (int i = 0; i < 10; ++i) EXPECT_TRUE(log.update(path_second()).empty());
    EXPECT_TRUE(log.finish().empty());
}

TEST(QualityLog, PoorIsToldAtOnceAndItsEndWithWhatItAddedUp) {
    QualityLog log;
    std::vector<QualityEvent> events =
        log.update(path_second(Quality::Poor, "frames expired", 9, 180ms));
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events[0].quality, Quality::Poor);
    EXPECT_EQ(events[0].text.rfind(kPath + " poor: frames expired | path ", 0), 0u)
        << events[0].text;
    EXPECT_TRUE(has(events[0].text, "| cpu 42%")) << events[0].text;

    // The same again is the same spell.
    EXPECT_TRUE(log.update(path_second(Quality::Poor, "frames expired", 12, 120ms)).empty());
    EXPECT_TRUE(log.update(path_second()).empty());
    EXPECT_TRUE(log.update(path_second()).empty());
    events = log.update(path_second());
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events[0].quality, Quality::Good);
    EXPECT_EQ(events[0].text, kPath +
                                  " good again: 2.0 s of trouble, worst poor: frames expired; "
                                  "expired 21, rtt up to 180 ms")
        << events[0].text;

    // Over: the next is a spell of its own.
    EXPECT_EQ(log.update(path_second(Quality::Poor, "frames expired", 1)).size(), 1u);
}

TEST(QualityLog, FairForAMomentIsNoSpell) {
    QualityLog log;
    for (int round = 0; round < 3; ++round) {
        EXPECT_TRUE(log.update(path_second(Quality::Fair, "a queue builds up")).empty());
        for (int i = 0; i < 3; ++i) EXPECT_TRUE(log.update(path_second()).empty());
    }
    EXPECT_TRUE(log.finish().empty());
}

TEST(QualityLog, FairThatLastsIsToldAndWhatComesWorseOrNew) {
    QualityLog log;
    EXPECT_TRUE(log.update(path_second(Quality::Fair, "a queue builds up")).empty());
    EXPECT_TRUE(log.update(path_second()).empty());  // good between: the same spell
    EXPECT_TRUE(log.update(path_second(Quality::Fair, "a queue builds up")).empty());
    std::vector<QualityEvent> events = log.update(path_second(Quality::Fair, "a queue builds up"));
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events[0].quality, Quality::Fair);
    EXPECT_EQ(events[0].text.rfind(kPath + " fair for 4.0 s: a queue builds up | ", 0), 0u)
        << events[0].text;

    // Another reason, as bad as the worst so far: told.
    events = log.update(path_second(Quality::Fair, "the path loses packets"));
    ASSERT_EQ(events.size(), 1u);
    EXPECT_TRUE(has(events[0].text, "fair: the path loses packets")) << events[0].text;

    events = log.update(path_second(Quality::Poor, "frames expired", 3));
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events[0].quality, Quality::Poor);
    EXPECT_TRUE(has(events[0].text, "poor: frames expired")) << events[0].text;

    // Under the worst, or told already: nothing.
    EXPECT_TRUE(log.update(path_second(Quality::Fair, "a new fair reason")).empty());
    EXPECT_TRUE(log.update(path_second(Quality::Poor, "frames expired", 2)).empty());
    events = log.update(path_second(Quality::Poor, "another poor reason"));
    ASSERT_EQ(events.size(), 1u);
    EXPECT_TRUE(has(events[0].text, "poor: another poor reason")) << events[0].text;
}

TEST(QualityLog, GoodShorterThanItsTimeKeepsOneSpell) {
    QualityLog log;
    EXPECT_EQ(log.update(path_second(Quality::Poor, "frames expired", 1)).size(), 1u);
    EXPECT_TRUE(log.update(path_second()).empty());
    EXPECT_TRUE(log.update(path_second()).empty());
    EXPECT_TRUE(log.update(path_second(Quality::Poor, "frames expired", 1)).empty());
    for (int i = 0; i < 2; ++i) EXPECT_TRUE(log.update(path_second()).empty());
    const std::vector<QualityEvent> events = log.update(path_second());
    ASSERT_EQ(events.size(), 1u);
    EXPECT_TRUE(has(events[0].text, "good again: 4.0 s of trouble")) << events[0].text;
    EXPECT_TRUE(has(events[0].text, "expired 2")) << events[0].text;
}

TEST(QualityLog, APartGoneEndsItsSpell) {
    QualityLog log;
    log.update(path_second(Quality::Poor, "frames expired", 5));
    CallReport without;
    without.interval = 1s;
    const std::vector<QualityEvent> events = log.update(without);
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events[0].quality, Quality::Good);
    EXPECT_EQ(events[0].text.rfind(kPath + " gone: 1.0 s of trouble, worst poor", 0), 0u)
        << events[0].text;
    EXPECT_TRUE(log.finish().empty());
}

TEST(QualityLog, TheCallEndingEndsEverySpellTold) {
    QualityLog log;
    log.update(path_second(Quality::Poor, "frames expired", 5));
    std::vector<QualityEvent> events = log.finish();
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events[0].text.rfind(kPath + " as the call ends: 1.0 s of trouble", 0), 0u)
        << events[0].text;

    // Not yet told: nothing to end.
    log.update(path_second(Quality::Fair, "a queue builds up"));
    EXPECT_TRUE(log.finish().empty());
}

TEST(QualityLog, EachPartIsItsOwn) {
    CallReport report;
    report.interval = 1s;
    SentStreamReport sent;
    sent.stream = 1;
    sent.label = "screen";
    sent.verdict.at_least(Quality::Poor, "frames dropped: the path is full");
    sent.dropped = 4;
    report.sent.push_back(sent);
    ReceivedVideoReport video;
    video.peer = kAnn;
    video.verdict.at_least(Quality::Poor, "frames lost");
    video.lost = 3;
    report.video = video;

    QualityLog log;
    std::vector<QualityEvent> events = log.update(report);
    ASSERT_EQ(events.size(), 2u);
    EXPECT_EQ(events[0].text.rfind("sent screen 1 poor: frames dropped", 0), 0u) << events[0].text;
    EXPECT_EQ(events[1].text.rfind("pictures of " + kAnn.short_hex() + " poor: frames lost", 0), 0u)
        << events[1].text;

    // The pictures well again; what is sent still not.
    report.video->verdict = {};
    report.video->lost = 0;
    for (int i = 0; i < 2; ++i) EXPECT_TRUE(log.update(report).empty());
    events = log.update(report);
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events[0].text, "pictures of " + kAnn.short_hex() +
                                  " good again: 1.0 s of trouble, worst poor: frames lost; lost 3");
    events = log.finish();
    ASSERT_EQ(events.size(), 1u);
    EXPECT_TRUE(has(events[0].text, "sent screen 1 as the call ends: 4.0 s of trouble"))
        << events[0].text;
    EXPECT_TRUE(has(events[0].text, "dropped 16")) << events[0].text;
}

TEST(QualityLog, TheSoundsAimIsToldAsItMovesFar) {
    const auto second = [](Duration target) {
        CallReport report;
        report.interval = 1s;
        ReceivedSoundReport voice;
        voice.peer = kAnn;
        voice.target = target;
        report.voices.push_back(voice);
        return report;
    };
    const std::string voice = "voice of " + kAnn.short_hex();

    QualityLog log;
    EXPECT_TRUE(log.update(second(40ms)).empty());  // where it starts
    EXPECT_TRUE(log.update(second(80ms)).empty());  // 40 ms: not far
    std::vector<QualityEvent> events = log.update(second(160ms));
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events[0].quality, Quality::Fair);
    EXPECT_EQ(events[0].text.rfind(voice + ": delay aimed at 160 ms, up from 40 | voice ", 0), 0u)
        << events[0].text;

    EXPECT_TRUE(log.update(second(100ms)).empty());  // 60 ms of 160: not half
    events = log.update(second(60ms));
    ASSERT_EQ(events.size(), 1u);
    EXPECT_EQ(events[0].quality, Quality::Good);
    EXPECT_TRUE(has(events[0].text, ": delay aimed at 60 ms, down from 160 | ")) << events[0].text;

    // Gone and back: where it starts again.
    CallReport without;
    without.interval = 1s;
    EXPECT_TRUE(log.update(without).empty());
    EXPECT_TRUE(log.update(second(200ms)).empty());
    EXPECT_TRUE(log.update(second(260ms)).empty());  // 60 ms, but not half again
}

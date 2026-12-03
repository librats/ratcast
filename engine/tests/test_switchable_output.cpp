// SwitchableOutput over outputs the test pulls by hand: what is played goes
// on to the device switched to, the one before stopped; a switch while
// stopped waits for the start; a device of another format, or none, leaves
// the one before playing; and a device that will not start, or ends, is
// stood in for and tried again till it plays — nobody above told.

#include "ratcast/engine/switchable_output.h"

#include <gtest/gtest.h>

#include <algorithm>
#include <chrono>
#include <functional>
#include <memory>
#include <thread>
#include <vector>

#include "hand_output.h"

using namespace ratcast;
using ratcast::test::HandOutput;

namespace {

/// `device`, lent: the test keeps it, to pull and look at after the switch
/// has let go of it.
class Lent final : public AudioOutput {
public:
    explicit Lent(HandOutput& device) : device_(device) {}
    const AudioFormat& format() const noexcept override { return device_.format(); }
    Result<void> start(Pull pull, EndHandler ended) override {
        return device_.start(std::move(pull), std::move(ended));
    }
    void stop() override { device_.stop(); }

private:
    HandOutput& device_;
};

std::unique_ptr<AudioOutput> lend(HandOutput& device) { return std::make_unique<Lent>(device); }

AudioOutput::Pull constant(float value) {
    return [value](std::span<float> out, Timestamp) { std::ranges::fill(out, value); };
}

bool all(const std::vector<float>& samples, float value) {
    return !samples.empty() && std::ranges::all_of(samples, [&](float s) { return s == value; });
}

/// Whether `holds` comes true within a while: the retrying is a thread's.
bool eventually(const std::function<bool()>& holds) {
    const auto give_up = std::chrono::steady_clock::now() + std::chrono::seconds(5);
    while (!holds()) {
        if (std::chrono::steady_clock::now() > give_up) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return true;
}

/// Tried again at once, near enough; standing in by `stand_in`.
SwitchableOutputConfig quick(HandOutput& stand_in) {
    return {.retry = std::chrono::milliseconds(1), .stand_in = lend(stand_in)};
}

}  // namespace

TEST(SwitchableOutput, WhatPlaysGoesOnToTheDeviceSwitchedTo) {
    HandOutput headset;
    HandOutput speakers;
    SwitchableOutput output(lend(headset));
    EXPECT_EQ(output.format(), headset.format());

    ASSERT_TRUE(output.start(constant(0.5f), {}));
    EXPECT_TRUE(all(headset.pull(), 0.5f));

    ASSERT_TRUE(output.switch_to(lend(speakers)));
    EXPECT_FALSE(headset.running()) << "one device pulls at a time";
    EXPECT_TRUE(all(speakers.pull(), 0.5f));

    output.stop();
    EXPECT_FALSE(speakers.running());
}

TEST(SwitchableOutput, ASwitchWhileStoppedWaitsForTheStart) {
    HandOutput headset;
    HandOutput speakers;
    SwitchableOutput output(lend(headset));
    ASSERT_TRUE(output.switch_to(lend(speakers)));
    EXPECT_FALSE(speakers.running());

    ASSERT_TRUE(output.start(constant(0.25f), {}));
    EXPECT_EQ(headset.starts, 0);
    EXPECT_TRUE(all(speakers.pull(), 0.25f));
    EXPECT_FALSE(output.start(constant(0.25f), {})) << "started already";
    output.stop();
    ASSERT_TRUE(output.start(constant(0.25f), {})) << "and again";
    EXPECT_EQ(speakers.starts, 2);
}

TEST(SwitchableOutput, ADeviceOfAnotherFormatOrNoneLeavesTheOneBeforePlaying) {
    HandOutput headset;
    HandOutput mono(AudioFormat{48'000, 1});
    SwitchableOutput output(lend(headset));
    ASSERT_TRUE(output.start(constant(0.5f), {}));

    EXPECT_EQ(output.switch_to(lend(mono)).error(), Errc::InvalidArgument);
    EXPECT_EQ(mono.starts, 0);
    EXPECT_EQ(output.switch_to(nullptr).error(), Errc::InvalidArgument);
    EXPECT_TRUE(all(headset.pull(), 0.5f)) << "still playing where it was";
    EXPECT_TRUE(output.on_device());
}

TEST(SwitchableOutput, ADeviceThatWillNotStartIsStoodInForTillItDoes) {
    HandOutput headset;
    HandOutput nowhere;
    headset.refuse = true;  // busy, as a Bluetooth headset changing modes
    SwitchableOutput output(lend(headset), quick(nowhere));

    ASSERT_TRUE(output.start(constant(0.5f), {})) << "plays all the same";
    EXPECT_FALSE(output.on_device());
    EXPECT_TRUE(eventually([&] { return all(nowhere.pull(), 0.5f); }))
        << "the sound pulled as if heard";
    ASSERT_TRUE(eventually([&] {
        return headset.starts.load() == 0 && nowhere.starts.load() >= 2;
    })) << "the headset tried again, the stand-in taking it up after each";

    headset.refuse = false;
    ASSERT_TRUE(eventually([&] { return output.on_device(); }));
    EXPECT_EQ(headset.starts, 1);
    EXPECT_FALSE(nowhere.running()) << "one pulls at a time";
    EXPECT_TRUE(all(headset.pull(), 0.5f));
    output.stop();
    EXPECT_FALSE(headset.running());
}

TEST(SwitchableOutput, ADeviceSwitchedToThatWillNotStartIsTriedTillItDoes) {
    HandOutput speakers;
    HandOutput headset;
    HandOutput nowhere;
    SwitchableOutput output(lend(speakers), quick(nowhere));
    ASSERT_TRUE(output.start(constant(0.5f), {}));

    headset.refuse = true;
    ASSERT_TRUE(output.switch_to(lend(headset))) << "switched, and tried again";
    EXPECT_FALSE(speakers.running()) << "the one before let go of";
    EXPECT_TRUE(eventually([&] { return all(nowhere.pull(), 0.5f); }));

    headset.refuse = false;
    ASSERT_TRUE(eventually([&] { return output.on_device(); }));
    EXPECT_TRUE(all(headset.pull(), 0.5f));
    EXPECT_EQ(speakers.starts, 1) << "never back on the speakers";
}

TEST(SwitchableOutput, ADeviceThatEndsIsStartedAgainAndTheEndNotPassedOn) {
    HandOutput headset;
    HandOutput nowhere;
    SwitchableOutput output(lend(headset), quick(nowhere));
    int ends = 0;
    ASSERT_TRUE(output.start(constant(0.5f), [&](Result<void>) { ++ends; }));

    headset.refuse = true;
    headset.end();  // gone for a while
    ASSERT_TRUE(eventually([&] { return nowhere.running(); }));
    EXPECT_FALSE(output.on_device());

    headset.refuse = false;
    ASSERT_TRUE(eventually([&] { return output.on_device(); }));
    EXPECT_EQ(headset.starts, 2);
    EXPECT_TRUE(all(headset.pull(), 0.5f));
    EXPECT_EQ(ends, 0) << "those who play into it never see it end";
}

TEST(SwitchableOutput, StoppedItTriesNoMore) {
    HandOutput headset;
    HandOutput nowhere;
    headset.refuse = true;
    SwitchableOutput output(lend(headset), quick(nowhere));
    ASSERT_TRUE(output.start(constant(0.5f), {}));
    ASSERT_TRUE(eventually([&] { return nowhere.starts.load() >= 2; }));

    output.stop();
    EXPECT_FALSE(nowhere.running());
    const int tries = nowhere.starts;
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    EXPECT_EQ(nowhere.starts, tries);

    headset.refuse = false;
    ASSERT_TRUE(output.start(constant(0.25f), {})) << "and starts again";
    EXPECT_TRUE(output.on_device());
    EXPECT_TRUE(all(headset.pull(), 0.25f));
}

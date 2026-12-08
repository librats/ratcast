#include "common/arguments.h"

#include <gtest/gtest.h>

#include <chrono>
#include <vector>

#include "common/tool.h"

using namespace ratcast;
using namespace ratcast::tools;

namespace {

Arguments parse(std::vector<const char*> argv) {
    argv.insert(argv.begin(), "tool");
    return Arguments(static_cast<int>(argv.size()), argv.data());
}

}  // namespace

TEST(Arguments, ValuesFlagsAndNumbers) {
    Arguments args = parse({"--source", "file", "--file=/tmp/a b.mkv", "--once", "--fps", "30"});
    EXPECT_EQ(args.text("source"), "file");
    EXPECT_EQ(args.text("file"), "/tmp/a b.mkv");
    EXPECT_TRUE(args.flag("once"));
    EXPECT_FALSE(args.flag("headless"));
    EXPECT_EQ(args.number("fps", 1, 240), 30u);
    EXPECT_EQ(args.text("missing"), std::nullopt);
    EXPECT_TRUE(args.errors().empty());
}

TEST(Arguments, EveryMistakeIsReported) {
    Arguments args =
        parse({"stray", "--fps", "1000", "--port", "x1", "--typo", "--once", "now", "--codec"});
    EXPECT_EQ(args.number("fps", 1, 240), std::nullopt);     // out of range
    EXPECT_EQ(args.number("port", 0, 65535), std::nullopt);  // not a number
    EXPECT_TRUE(args.flag("once"));                          // "now" is no value of it
    EXPECT_EQ(args.text("codec"), std::nullopt);             // no value
    // stray and now (never asked for), fps, port, typo (never asked for), codec
    EXPECT_EQ(args.errors().size(), 6u);
}

TEST(Arguments, ArgumentsWithoutANameAnywhere) {
    Arguments args = parse({"--headless", "rats://host:7700", "--duration", "5", "extra"});
    EXPECT_TRUE(args.flag("headless"));
    EXPECT_EQ(args.number("duration", 1, 10), 5u);
    EXPECT_EQ(args.positional(), (std::vector<std::string>{"extra", "rats://host:7700"}));
    EXPECT_TRUE(args.errors().empty());
}

TEST(Tool, ParsesSizesAndCodecs) {
    EXPECT_EQ(parse_size("1920x1080"), (std::pair<uint32_t, uint32_t>{1920, 1080}));
    EXPECT_EQ(parse_size("1920"), std::nullopt);
    EXPECT_EQ(parse_size("0x10"), std::nullopt);
    EXPECT_EQ(parse_codec("hevc"), Codec::H265);
    EXPECT_EQ(parse_codec("vp9"), std::nullopt);
}

TEST(Tool, ParsesWhatAViewerSaysItDecodes) {
    const std::optional<std::vector<VideoDecoding>> said = parse_decodes("av1:hw,h264:sw:300,hevc");
    ASSERT_TRUE(said);
    EXPECT_EQ(*said,
              (std::vector<VideoDecoding>{
                  {Codec::AV1, true, 0}, {Codec::H264, false, 300}, {Codec::H265, true, 0}}));
    // Software at no speed said: as fast as this computer is guessed to be.
    const std::optional<std::vector<VideoDecoding>> guessed = parse_decodes("av1:sw");
    ASSERT_TRUE(guessed);
    EXPECT_FALSE(guessed->front().hardware);
    EXPECT_GT(guessed->front().mpixels, 0u);

    EXPECT_EQ(parse_decodes(""), std::nullopt);
    EXPECT_EQ(parse_decodes("vp9"), std::nullopt);
    EXPECT_EQ(parse_decodes("av1:gpu"), std::nullopt);
    EXPECT_EQ(parse_decodes("av1:hw:300"), std::nullopt) << "a speed is software's";
    EXPECT_EQ(parse_decodes("av1:sw:0"), std::nullopt);
    EXPECT_EQ(parse_decodes("av1,av1:sw"), std::nullopt) << "a codec said twice";
}

TEST(Tool, WallClockIsTheTimeOfDay) {
    const auto system =
        std::chrono::duration_cast<Duration>(std::chrono::system_clock::now().time_since_epoch());
    const Duration wall = WallClock::instance().now().time_since_epoch();
    EXPECT_LT(std::chrono::abs(wall - system), std::chrono::seconds(1));
}

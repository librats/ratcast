// What a presence may say: a name of valid UTF-8, without control characters,
// not too long; the video codecs it decodes, each once.

#include "ratcast/session/presence.h"

#include <gtest/gtest.h>

using namespace ratcast;

namespace {

bool valid_name(std::string name) { return is_valid(Presence{std::move(name)}); }

}  // namespace

TEST(Presence, ANameIsAnyTextOfAnyScript) {
    EXPECT_TRUE(valid_name(""));
    EXPECT_TRUE(valid_name("Bob"));
    EXPECT_TRUE(valid_name("Анна-Мария"));
    EXPECT_TRUE(valid_name("李明 🎮"));
    EXPECT_TRUE(valid_name(std::string(Presence::kMaxNameSize, 'x')));
    // 32 characters of four bytes each fill it.
    std::string emoji;
    for (int i = 0; i < 32; ++i) emoji += "🎮";
    EXPECT_TRUE(valid_name(emoji));
}

TEST(Presence, WhatItDecodesIsVideoCodecsEachOnce) {
    EXPECT_TRUE(is_valid(Presence{"", false, false, {{Codec::AV1}, {Codec::H265}, {Codec::H264}}}));
    EXPECT_FALSE(is_valid(Presence{"", false, false, {{Codec::Opus}}}));
    EXPECT_FALSE(is_valid(Presence{"", false, false, {{Codec::H264, true}, {Codec::H264}}}));
    Presence many;
    for (size_t i = 0; i <= Presence::kMaxDecodes; ++i) many.decodes.push_back({Codec::AV1});
    EXPECT_FALSE(is_valid(many));
}

TEST(Presence, ItsScreenIsNoLargerThanAPicture) {
    EXPECT_TRUE(is_valid(Presence{.screen_lines = 2160}));
    EXPECT_TRUE(is_valid(Presence{.screen_lines = Presence::kMaxScreenLines}));
    EXPECT_FALSE(is_valid(Presence{.screen_lines = Presence::kMaxScreenLines + 1}));
}

TEST(Presence, SaysWhatItSaidOfACodec) {
    const Presence laptop{.decodes = {{Codec::AV1, false, 300}, {Codec::H264, true, 0}}};
    ASSERT_NE(laptop.decoding(Codec::H264), nullptr);
    EXPECT_TRUE(laptop.decoding(Codec::H264)->hardware);
    EXPECT_EQ(laptop.decoding(Codec::AV1)->mpixels, 300u);
    EXPECT_EQ(laptop.decoding(Codec::H265), nullptr);
}

TEST(Presence, ANameIsNotTooLong) {
    EXPECT_FALSE(valid_name(std::string(Presence::kMaxNameSize + 1, 'x')));
}

TEST(Presence, ANameIsValidUtf8) {
    EXPECT_FALSE(valid_name("\xFF"));              // no lead byte
    EXPECT_FALSE(valid_name("a\xD0"));             // cut short
    EXPECT_FALSE(valid_name("\xD0\x41"));          // not a continuation
    EXPECT_FALSE(valid_name("\xC0\xAF"));          // overlong '/'
    EXPECT_FALSE(valid_name("\xED\xA0\x80"));      // a surrogate
    EXPECT_FALSE(valid_name("\xF4\x90\x80\x80"));  // past U+10FFFF
}

TEST(Presence, ANameHasNoControlCharacters) {
    EXPECT_FALSE(valid_name("a\nb"));
    EXPECT_FALSE(valid_name("a\x7F"));
    EXPECT_FALSE(valid_name("a\xC2\x85"));  // U+0085, a C1 control
    EXPECT_FALSE(valid_name(std::string("a\0b", 3)));
}

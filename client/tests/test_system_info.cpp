// What the machine and the engine say of themselves, for the start of a log.

#include "ratcast/client/system_info.h"

#include <gtest/gtest.h>

using namespace ratcast;

TEST(SystemInfo, TheMachineHasThreadsAndMemory) {
    const SystemInfo info = system_info();
    EXPECT_GT(info.threads, 0u);
    EXPECT_GT(info.memory, 0u);
}

TEST(SystemInfo, TheLinesSayTheMachineTheLibrariesAndTheCodecs) {
    const std::vector<std::string> lines = describe_system();
    ASSERT_EQ(lines.size(), 4u);
    EXPECT_EQ(lines[0].rfind("machine: ", 0), 0u) << lines[0];
    EXPECT_NE(lines[0].find(" threads"), std::string::npos) << lines[0];
    EXPECT_EQ(lines[1].rfind("libraries: ", 0), 0u) << lines[1];
    EXPECT_NE(lines[1].find("FFmpeg"), std::string::npos) << lines[1];  // or "no FFmpeg"
    EXPECT_NE(lines[1].find("libopus"), std::string::npos) << lines[1];
    EXPECT_EQ(lines[2].rfind("video encoders: AV1", 0), 0u) << lines[2];
    EXPECT_NE(lines[2].find("; H.265"), std::string::npos) << lines[2];
    EXPECT_NE(lines[2].find("; H.264"), std::string::npos) << lines[2];
    EXPECT_EQ(lines[3].rfind("decodes as it comes: ", 0), 0u) << lines[3];
}

#include <gtest/gtest.h>
#include "common/Config.h"

TEST(ConfigTest, DefaultValues) {
    Config cfg;
    EXPECT_EQ(cfg.output_mode, OutputMode::INDEPENDENT);
    EXPECT_EQ(cfg.fps, 30);
    EXPECT_EQ(cfg.encode_bitrate, 4000000);
}

TEST(ConfigTest, ParseCommandLine) {
    Config cfg;
    const char *argv[] = {
        "deep_stream",
        "--input", "rtsp://test/stream1",
        "--input", "rtsp://test/stream2",
        "--output-mode", "merge",
        "--fps", "60",
        "--bitrate", "5000000",
        "--enable-tracking",
        "--count-classes", "0,2"
    };
    int argc = sizeof(argv) / sizeof(argv[0]);

    bool result = cfg.parse(argc, (char **)argv);
    EXPECT_TRUE(result);
    EXPECT_EQ(cfg.input_urls.size(), 2);
    EXPECT_EQ(cfg.input_urls[0], "rtsp://test/stream1");
    EXPECT_EQ(cfg.input_urls[1], "rtsp://test/stream2");
    EXPECT_EQ(cfg.output_mode, OutputMode::MERGE);
    EXPECT_EQ(cfg.fps, 60);
    EXPECT_EQ(cfg.encode_bitrate, 5000000);
    EXPECT_TRUE(cfg.enable_tracking);
    EXPECT_EQ(cfg.count_classes.size(), 2);
    EXPECT_EQ(cfg.count_classes[0], 0);
    EXPECT_EQ(cfg.count_classes[1], 2);
}

TEST(ConfigTest, ParseMissingValue) {
    Config cfg;
    const char *argv[] = {
        "deep_stream",
        "--input"
    };
    int argc = sizeof(argv) / sizeof(argv[0]);

    testing::internal::CaptureStderr();
    bool result = cfg.parse(argc, (char **)argv);
    std::string err = testing::internal::GetCapturedStderr();
    
    EXPECT_FALSE(result);
    EXPECT_NE(err.find("Missing value for --input"), std::string::npos);
}

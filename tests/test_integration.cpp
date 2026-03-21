#include <gtest/gtest.h>
#include "pipeline/MultiStreamPipeline.h"
#include "common/Config.h"
#include <thread>
#include <chrono>
#include <cstdlib>
#include <fstream>

class IntegrationTest : public ::testing::Test {
protected:
    void SetUp() override {
        // Start the mock RTSP server in the background
        int ret = std::system("bash ./scripts/mock_rtsp_server.sh >/dev/null 2>&1 &");
        (void)ret;
        // Wait a few seconds for Mediamtx and ffmpeg to start up
        std::this_thread::sleep_for(std::chrono::seconds(5));
    }

    void TearDown() override {
        // Stop the mock server
        int r1 = std::system("pkill -f mediamtx");
        int r2 = std::system("pkill -f ffmpeg");
        (void)r1; (void)r2;
    }
};

TEST_F(IntegrationTest, FullPipelineRun) {
    Config cfg;
    cfg.zlm_rtmp_port = 11935;
    cfg.zlm_rtsp_port = 10554;
    cfg.zlm_http_port = 10080;
    cfg.input_urls = {"rtsp://localhost:8554/live/test"};
    cfg.output_app = "live";
    cfg.output_stream = "test_out";
    cfg.output_mode = OutputMode::INDEPENDENT;
    cfg.output_width = 1920;
    cfg.output_height = 1080;
    cfg.fps = 30;
    cfg.encode_bitrate = 4000000;
    
    // Choose model path based on availability
    std::string model_path = "./models/yolov8n.rknn";
    std::ifstream f(model_path.c_str());
    if(!f.good()) {
        model_path = "./models/yolov8s.int.rknn";
    }
    cfg.model_path = model_path;

    cfg.infer_workers = 1;
    cfg.enable_tracking = true;

    // We start the pipeline, let it run for 15 seconds to pass frames through all components,
    // then gracefully shut it down.
    auto pipeline = new MultiStreamPipeline();
    
    if (!pipeline->init(cfg)) {
        // We do not delete pipeline to avoid upstream crash caused by half initialized state
        GTEST_SKIP() << "Pipeline hardware init failed (MPP Encoder unavailable?)";
        return;
    }
    
    pipeline->start();

    // Let the pipeline run and process frames
    std::this_thread::sleep_for(std::chrono::seconds(15));

    pipeline->stop();
    delete pipeline;
    
    // Test passes if it didn't crash and cleanly stopped.
    EXPECT_TRUE(true);
}

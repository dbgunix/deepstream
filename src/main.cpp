#include "common/Config.h"
#include "common/Logger.h"
#include "pipeline/MultiStreamPipeline.h"
#include "rknn/YoloPostprocess.h"

#include <csignal>
#include <atomic>
#include <thread>
#include <chrono>
#include <cstdio>
#include <cstring>

#include <rknn_api.h>
#include <rga/im2d.h>
#include <rockchip/rk_mpi.h>

static constexpr const char *TAG = "Main";

static std::atomic<bool> g_quit{false};

static void signal_handler(int sig) {
    LOG_INFO(TAG, "Received signal %d, shutting down...", sig);
    g_quit.store(true);
}

// 输出所有相关组件及驱动的版本信息
static void print_version_info(const char* model_path) {
    printf("===================================================\n");
    printf(" Deep Stream Application\n");
    printf(" App Version: v1.0.0\n");
    printf("===================================================\n");
    
    // RGA Version
    printf("[RGA] Version: %s\n", querystring(RGA_VERSION));
    
    // MPP Version
    MppCtx ctx;
    MppApi *mpi;
    if (mpp_create(&ctx, &mpi) == MPP_OK) {
        printf("[MPP] API Version initialized successfully\n");
        mpp_destroy(ctx);
    } else {
        printf("[MPP] API Initialization failed\n");
    }
    
    // ZLMediaKit Version
    printf("[ZLMediaKit] Embedded version\n");
    
    // RKNN Version
    if (model_path && strlen(model_path) > 0) {
        printf("[RKNN] Querying version using model %s ...\n", model_path);
        rknn_context rk_ctx = 0;
        int ret = rknn_init(&rk_ctx, (void *)model_path, 0, 0, nullptr);
        if (ret == RKNN_SUCC) {
            rknn_sdk_version rknn_ver;
            if (rknn_query(rk_ctx, RKNN_QUERY_SDK_VERSION, &rknn_ver, sizeof(rknn_ver)) == RKNN_SUCC) {
                printf("[RKNN] API Version: %s\n", rknn_ver.api_version);
                printf("[RKNN] Driver Version: %s\n", rknn_ver.drv_version);
            }
            rknn_destroy(rk_ctx);
        } else {
            printf("[RKNN] Failed to load model out of initialization, code: %d; (is the model path correct?)\n", ret);
        }
    } else {
         printf("[RKNN] Model path not provided. Cannot query RKNN version (RKNN requires a valid model to show version).\n");
    }
    printf("===================================================\n");
}

int main(int argc, char **argv) {
    signal(SIGINT,  signal_handler);
    signal(SIGTERM, signal_handler);
    signal(SIGPIPE, SIG_IGN);

    // 提前检查 --version 选项
    bool show_version = false;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--version") == 0 || strcmp(argv[i], "-v") == 0) {
            show_version = true;
            break;
        }
    }

    Config cfg;
    
    // 如果是请求显示版本，手动提取 --model 参数，避免触发 cfg.parse 的必需参数检查报错
    if (show_version) {
        for (int i = 1; i < argc; ++i) {
            if (strcmp(argv[i], "--model") == 0 && i + 1 < argc) {
                cfg.model_path = argv[i+1];
                break;
            }
        }
        print_version_info(cfg.model_path.c_str());
        return 0;
    }

    if (!cfg.parse(argc, argv)) return 1;

    g_log_level = static_cast<LogLevel>(cfg.log_level);
    
    // 正常启动时输出版本及设备信息
    print_version_info(cfg.model_path.c_str());

    if (!cfg.labels_path.empty()) {
        YoloPostprocess::load_labels(cfg.labels_path);
    }

    cfg.dump();

    MultiStreamPipeline pipeline;
    if (!pipeline.init(cfg)) {
        LOG_ERROR(TAG, "Pipeline init failed");
        return 2;
    }

    // MultiStreamPipeline 内部管理 stats 线程（受 --stats-interval 控制）
    pipeline.start();
    LOG_INFO(TAG, "Pipeline running. Press Ctrl+C to stop.");

    while (!g_quit.load()) {
        std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }

    LOG_INFO(TAG, "Stopping pipeline...");
    pipeline.stop();

    LOG_INFO(TAG, "Exit.");
    return 0;
}

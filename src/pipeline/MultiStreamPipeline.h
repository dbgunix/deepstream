#pragma once

#include "../common/Config.h"
#include "../common/Types.h"
#include "../pipeline/StreamChannel.h"
#include "../pipeline/InferWorkerPool.h"
#include "../pipeline/OutputManager.h"
#include "../pipeline/LatestResultCache.h"

#include <vector>
#include <memory>
#include <atomic>
#include <thread>
#include <chrono>

/**
 * 多路流水线
 *
 *   RTSP1 → StreamChannel[0] ─┐
 *   RTSP2 → StreamChannel[1] ─┼→ InferWorkerPool ──→ OutputManager
 *   ...                        │   (P 个 Worker)       ↗ MERGE/INDEPENDENT
 *   RTSPN → StreamChannel[N-1]─┘
 *
 * 线程分布：
 *   - 每个 StreamChannel : 1 个 decode_thread
 *   - InferWorkerPool    : P 个 infer_thread
 *   - OutputManager MERGE: 1 个 merge_thread
 *   - OutputManager INDEP: N 个 encode_thread
 *   - MultiStreamPipeline: 1 个 stats_thread（每 stats_interval_sec 秒打印一次性能报告）
 */
class MultiStreamPipeline {
public:
    MultiStreamPipeline();
    ~MultiStreamPipeline();

    MultiStreamPipeline(const MultiStreamPipeline &) = delete;
    MultiStreamPipeline &operator=(const MultiStreamPipeline &) = delete;

    bool init(const Config &cfg);
    void start();
    void stop();

    // 立即打印一次完整的统计摘要（stop() 时自动调用）
    void print_stats_summary() const;

private:
    // ── 核心管线组件 ──────────────────────────────────────────────────────────
    Config    cfg_;
    int       num_channels_{0};

    std::vector<std::unique_ptr<StreamChannel>> channels_;
    std::shared_ptr<LatestResultCache>          result_cache_;
    InferWorkerPool                             infer_pool_;
    OutputManager                               output_mgr_;

    // ── Stats 线程 ────────────────────────────────────────────────────────────
    std::thread         stats_thread_;
    std::atomic<bool>   running_{false};
    std::chrono::steady_clock::time_point start_time_;

    // 上一个统计窗口的基准值（用于计算 delta）
    struct PrevSnapshot {
        // 每个通道的拉流帧 / 解码帧 / 丢帧
        std::vector<uint64_t> ch_pull;
        std::vector<uint64_t> ch_decode;
        std::vector<uint64_t> ch_drop_decode;
        // 推理 worker
        std::vector<uint64_t> worker_infer;
        std::vector<uint64_t> worker_skip;
        // 输出（INDEPENDENT：每路；MERGE：单路）
        std::vector<uint64_t> out_push;
        std::vector<uint64_t> out_bytes;
        uint64_t infer_dropped{0};
        std::chrono::steady_clock::time_point ts;

        // 流量计数上周期快照（用于计算穿越 delta）
        // prev_flow[channel_idx][line_idx][class_id] = {in_total, out_total}
        std::vector<FlowStats> flow;
    };
    PrevSnapshot prev_;

    void stats_thread_fn();
    void report_window(double elapsed_sec);

    // 将当前窗口所有 stats 序列化为 JSON 并写文件
    // all_* 参数均为 report_window() 中已计算好的中间值
    struct WindowData;  // forward decl（定义在 .cpp）
    void write_json_file(const WindowData &d) const;

    // 格式化辅助
    static std::string fmt_uptime(uint64_t seconds);
    static std::string fmt_rate(double fps);
    static std::string fmt_bps(double bps);
    static std::string fmt_core_mask(int mask);
};

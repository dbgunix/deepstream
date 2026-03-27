#pragma once

#include "../common/Types.h"
#include "../common/Config.h"
#include "../common/StatsCollector.h"
#include "../common/SharedQueue.h"
#include "../pipeline/LatestResultCache.h"
#include "../rga/RgaPreprocess.h"
#include "../rknn/RknnInfer.h"

#include <vector>
#include <thread>
#include <atomic>
#include <functional>
#include <memory>

/**
 * 推理工作线程池
 *
 * P 个 InferWorker，每个 Worker 有独立的 RknnInfer + RgaPreprocess 实例，
 * 共享一个输入队列（SharedQueue<DecodedFramePtr>）。
 *
 * NPU core_mask 自动分配策略：
 *   P=1 : RKNN_NPU_CORE_0_1_2 (7)   — 三核联合，单任务峰值性能
 *   P=2 : Worker0=CORE_0_1(3), Worker1=CORE_2(4)
 *   P=3 : Worker[i]=CORE_i (1/2/4)
 *   P≥4 : 全部 RKNN_NPU_CORE_AUTO(0)，由驱动调度
 */
class InferWorkerPool {
public:
    InferWorkerPool();
    ~InferWorkerPool();

    InferWorkerPool(const InferWorkerPool &) = delete;
    InferWorkerPool &operator=(const InferWorkerPool &) = delete;

    bool init(const Config &cfg,
              std::shared_ptr<LatestResultCache> result_cache,
              std::function<void(InferResultPtr)> on_result);

    void start();
    void stop();

    /**
     * 向推理队列提交帧。
     * - 如果成功，返回 {} (nullptr equivalent)。
     * - 如果因为队列满被拒绝，返回原始的 frame，供调用者 Bypass 走非推理输出路径。
     */
    DecodedFramePtr submit(DecodedFramePtr frame);

    // ── 状态查询（可跨线程安全读取）──────────────────────────────────────────
    int      num_workers()     const { return static_cast<int>(workers_.size()); }
    uint64_t total_inferred()  const;
    uint64_t total_skipped()   const;
    uint64_t total_dropped()   const { return dropped_infer_.load(std::memory_order_relaxed); }
    size_t   queue_size()      const { return infer_queue_.size(); }
    size_t   queue_max_size()  const { return infer_queue_.max_size(); }

    // ── stats 线程快照接口 ────────────────────────────────────────────────────

    // 每个 Worker 的性能快照（LatencyTracker 会被重置）
    struct WorkerSnap {
        int      idx{0};
        int      core_mask{0};
        uint64_t infer_count_cumul{0};  // 累计推理帧数（stats 线程算 delta）
        uint64_t skip_count_cumul{0};   // 累计跳帧数（stats 线程算 delta）
        LatencyTracker::Snapshot rga;   // RGA 预处理：NV12→RGB888 letterbox 缩放
        LatencyTracker::Snapshot npu;   // NPU 推理：inputs_set + rknn_run + outputs_get
        LatencyTracker::Snapshot post;  // CPU 后处理：特征图解码 + NMS + 坐标还原
    };

    // 拍所有 worker 快照并重置延迟追踪器（每 stats 周期调用一次）
    std::vector<WorkerSnap> snapshot_workers();

private:
    static int calc_core_mask(int num_workers, int worker_idx);

    struct Worker {
        RknnInfer     infer;
        RgaPreprocess preprocess;
        std::thread   thread;
        int           core_mask{0};

        // 帧计数：只由本 Worker 线程写，stats 线程只读 → 使用 atomic 保证可见性
        std::atomic<uint64_t> infer_count{0};
        std::atomic<uint64_t> skip_count{0};

        // RGA 阶段延迟追踪（在 worker_thread_fn 中直接计时）
        // NPU + 后处理延迟追踪由 RknnInfer 内部完成（infer.snapshot_npu/post_latency()）
        LatencyTracker rga_latency;
    };

    void worker_thread_fn(int worker_idx);

    Config cfg_;
    std::vector<std::unique_ptr<Worker>> workers_;
    SharedQueue<DecodedFramePtr>         infer_queue_;

    std::shared_ptr<LatestResultCache>   result_cache_;
    std::function<void(InferResultPtr)>  on_result_;

    std::atomic<uint64_t> dropped_infer_{0};  // 推理队列因满而丢弃的帧数
    std::atomic<bool>     running_{false};
};

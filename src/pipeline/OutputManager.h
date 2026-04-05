#pragma once

#include "../common/Types.h"
#include "../common/Config.h"
#include "../common/StatsCollector.h"
#include "../common/SharedQueue.h"
#include "../pipeline/FrameCompositor.h"
#include "../pipeline/LatestResultCache.h"
#include "../mpp/MppEncoder.h"
#include "../zlm/ZlmPusher.h"
#include "../rga/RgaOsd.h"
#include "../tracking/ByteTracker.h"
#include "../tracking/FlowCounter.h"

#include <vector>
#include <thread>
#include <atomic>
#include <memory>
#include <mutex>
#include <map>
#include <deque>

/**
 * 输出管理器
 *
 * MERGE 模式：FrameCompositor 合成 → MppEncoder → ZlmPusher（单路）
 * INDEPENDENT 模式：N × (RgaOsd + MppEncoder + ZlmPusher)（每路独立）
 */
class OutputManager {
public:
    OutputManager();
    ~OutputManager();

    OutputManager(const OutputManager &) = delete;
    OutputManager &operator=(const OutputManager &) = delete;

    bool init(const Config &cfg,
              int num_channels,
              std::shared_ptr<LatestResultCache> result_cache);

    void start();
    void stop();
    void on_infer_result(InferResultPtr result);

    // ── stats 线程快照接口 ────────────────────────────────────────────────────

    OutputMode output_mode() const { return mode_; }
    uint64_t   total_pushed() const { return push_total_.load(std::memory_order_relaxed); }

    // INDEPENDENT 模式：每路输出通道的快照
    struct ChannelOutSnap {
        int      ch_id{0};
        uint64_t push_frames_cumul{0}; // 累计推流帧（stats 线程算 delta）
        uint64_t push_bytes_cumul{0};  // 累计推流字节（用于 delta 码率计算）
        uint64_t dropped_cumul{0};     // 累计编码丢帧
        size_t   queue_depth{0};
        size_t   queue_max{0};
        LatencyTracker::Snapshot enc;  // 本周期编码延迟（已重置）
        LatencyTracker::Snapshot trk;  // 本周期跟踪延迟（已重置）
        LatencyTracker::Snapshot e2e;  // 本周期全链路延迟（decode_done → push，已重置）
        int      current_occupancy{0}; 
        int      peak_occupancy{0};    
    };
    std::vector<ChannelOutSnap> snapshot_channel_outputs();

    // 获取各通道流量计数快照（仅 INDEPENDENT 模式 + 启用跟踪时有效）
    std::vector<FlowStats> snapshot_flow_stats() const;

    // MERGE 模式：整体输出 + 各输入通道的 E2E 快照
    struct MergeOutSnap {
        uint64_t push_frames_cumul{0};
        uint64_t push_bytes_cumul{0};
        LatencyTracker::Snapshot enc;               // 合成帧的编码延迟（已重置）
        std::vector<LatencyTracker::Snapshot> ch_e2e; // 每个输入通道的全链路延迟（已重置）
    };
    MergeOutSnap snapshot_merge_output();

private:
    // ── MERGE 模式 ────────────────────────────────────────────────────────────
    void merge_thread_fn();

    FrameCompositor composer_;
    MppEncoder      merge_encoder_;
    ZlmPusher       merge_pusher_;
    std::thread     merge_thread_;

    LatencyTracker            merge_encode_latency_;
    std::atomic<uint64_t>     merge_push_bytes_{0};
    // 每路输入通道的全链路延迟（decode_done_us → merge push 完成）
    std::vector<std::unique_ptr<LatencyTracker>> merge_ch_e2e_;

    // ── INDEPENDENT 模式 ──────────────────────────────────────────────────────
    void encode_thread_fn(int channel_id);

    struct ChannelOutput {
        explicit ChannelOutput(size_t queue_size = 8) : encode_queue(queue_size) {}

        RgaOsd     osd;
        MppEncoder encoder;
        ZlmPusher  pusher;
        SharedQueue<InferResultPtr> encode_queue;
        std::thread encode_thread;
        ChannelStats stats;
        LatencyTracker encode_latency;
        LatencyTracker track_latency;

        // ── 跟踪 & 计数（可选）────────────────────────────────────────────────
        std::unique_ptr<ByteTracker>  tracker;   // nullptr = 未启用
        std::unique_ptr<FlowCounter>  counter;   // nullptr = 无计数线
        int frame_id_seq{0};                     // 本通道帧序号（推理/预测共用）
        int no_detect_streak{0};                 // 连续推理无检测帧数（用于 predict_only 宽限期）

        // ── 方向平滑（EMA + 迟滞）─────────────────────────────────────────
        struct TrackDirState {
            float vy_ema{0.f};
            int   direction{0};
        };
        std::unordered_map<int, TrackDirState> track_dir;

        // 最新流量计数快照（供 stats 线程读取）
        mutable std::mutex flow_mu;
        FlowStats flow_snap;

        // ── fps 自动检测（从 PTS 间隔推算实际帧率）───────────────────────────
        int      actual_fps{0};         // 检测到的实际帧率（0=未检测）
        bool     fps_detected{false};
        uint32_t prev_detect_pts{0};
        int      detect_frame_count{0};
        int      detect_valid_count{0};
        uint64_t detect_pts_sum{0};

        // ── PTS 平滑 ─────────────────────────────────────────────────────────
        uint64_t last_raw_pts{0};
        uint64_t last_out_pts{0};
        int64_t  pts_offset{0};

        // ── 序列重排 ─────────────────────────────────────────────────────────
        uint64_t next_seq{0};
        std::mutex reorder_mu;
        std::map<uint64_t, InferResultPtr> reorder_map;
        std::deque<DmaBuf*> osd_history;         // 延迟释放显存队列（解决硬件读写竞争）

        // 方案 C 人数统计（原子变量）
        std::atomic<int> current_detect_count{0};
        std::atomic<int> window_peak_detect_count{0};
    };
    std::vector<std::unique_ptr<ChannelOutput>> channels_;

    // ── 公共 ──────────────────────────────────────────────────────────────────
    Config     cfg_;
    OutputMode mode_{OutputMode::INDEPENDENT};
    int        num_channels_{0};

    std::shared_ptr<LatestResultCache> result_cache_;
    std::atomic<bool>     running_{false};
    std::atomic<uint64_t> push_total_{0};
};


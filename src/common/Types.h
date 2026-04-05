#pragma once

#include "StatsCollector.h"

#include <cstdint>
#include <cstddef>
#include <memory>
#include <vector>
#include <string>
#include <atomic>
#include <functional>

// ─────────────────────────────────────────────────────────────────────────────
// H.264 NALU 数据包（ZLMediaKit 拉流回调产生）
// ─────────────────────────────────────────────────────────────────────────────
struct NaluPacket {
    std::vector<uint8_t> data;
    uint32_t dts{0};
    uint32_t pts{0};
    bool is_key_frame{false};
    int  channel_id{0}; // 所属输入流编号（0-based）

    NaluPacket() = default;
    NaluPacket(const void *buf, size_t len, uint32_t dts, uint32_t pts,
               bool key, int ch = 0)
        : data(static_cast<const uint8_t *>(buf),
               static_cast<const uint8_t *>(buf) + len),
          dts(dts), pts(pts), is_key_frame(key), channel_id(ch) {}
};

// ─────────────────────────────────────────────────────────────────────────────
// MPP 解码输出帧（持有 DMA-BUF fd，NV12 格式）
//
// ！对齐字段说明：
//   hor_stride / ver_stride 由 MPP 的 mpp_frame_get_hor/ver_stride() 返回，
//   已按硬件要求对齐（典型值：1920->1920, 1088->1088）。
//   传递给 wrapbuffer_fd 时必须使用这两个字段，不能用 width/height。
//
// ！生命周期：
//   mpp_frame 保持原始 MppFrame 对象存活（从而使 DMA-BUF fd 有效）。
//   cleanup 在 shared_ptr 析构时回调，执行 mpp_frame_deinit。
// ─────────────────────────────────────────────────────────────────────────────
struct DecodedFrame {
    int      dma_fd{-1};           // DMA-BUF 文件描述符（有效期由 mpp_frame 保证）
    void    *mpp_frame{nullptr};   // 原始 MppFrame 指针（保持 DMA-BUF 有效）
    int      width{0};             // 实际图像宽度（像素）
    int      height{0};            // 实际图像高度（像素）
    int      hor_stride{0};        // Buffer 水平步长（像素，16 对齐）
    int      ver_stride{0};        // Buffer 垂直步长（行，16 对齐）
    void    *virt_addr{nullptr};   // 映射后的虚拟地址（仅限 CPU 绘图使用）
    uint32_t pts{0};
    uint64_t seq{0};               // 该通道内递增帧序号（用于跳帧决策）
    int      channel_id{0};        // 所属输入流编号（0-based）

    // E2E 延迟基准时间戳：MPP decoder_.recv() 返回此帧的时刻（μs）
    // 在 StreamChannel::decode_thread_fn() 中写入，沿 shared_ptr 一路传到推流端
    uint64_t decode_done_us{0};

    // 析构时调用，负责 mpp_frame_deinit（避免在 Types.h 中包含 MPP 头文件）
    std::function<void()> cleanup;

    DecodedFrame() = default;
    DecodedFrame(const DecodedFrame &) = delete;
    DecodedFrame &operator=(const DecodedFrame &) = delete;

    ~DecodedFrame() {
        if (cleanup) cleanup();
    }
};
using DecodedFramePtr = std::shared_ptr<DecodedFrame>;

// ─────────────────────────────────────────────────────────────────────────────
// YOLO 检测结果（单个目标）
// ─────────────────────────────────────────────────────────────────────────────
struct DetectBox {
    float x1{0}, y1{0}, x2{0}, y2{0}; // 绝对坐标（原始帧分辨率空间）
    float score{0};
    int   class_id{0};
    std::string label;
};

// ─────────────────────────────────────────────────────────────────────────────
// 推理完成后传递给编码/合成线程的数据包
// ─────────────────────────────────────────────────────────────────────────────
struct InferResult {
    DecodedFramePtr        frame;          // 原始解码帧（DMA-BUF NV12）
    std::vector<DetectBox> detections;     // YOLO 检测结果（已 NMS）
    uint64_t               seq{0};
    uint32_t               pts{0};
    int                    channel_id{0};  // 来源通道号
    bool                   has_detections{false};
    bool                   is_dropped{false}; // 是否因队列满被丢弃（用于顺序重排逻辑）
    bool                   was_inferred{false}; // NPU 是否实际执行了推理（区分跳帧与空结果）
};
using InferResultPtr = std::shared_ptr<InferResult>;

// ─────────────────────────────────────────────────────────────────────────────
// MPP 编码输出（H.264 码流数据）
// ─────────────────────────────────────────────────────────────────────────────
struct EncodedPacket {
    std::vector<uint8_t> data;
    uint32_t dts{0};
    uint32_t pts{0};
    bool is_key_frame{false};
};
using EncodedPacketPtr = std::shared_ptr<EncodedPacket>;

// ─────────────────────────────────────────────────────────────────────────────
// 跟踪目标（ByteTrack 输出，供 OSD 渲染使用）
// ─────────────────────────────────────────────────────────────────────────────
struct TrackedObject {
    int   track_id{0};          // 轨迹唯一 ID
    int   label{-1};            // 类别 ID
    float x1{0}, y1{0};        // tlbr 坐标（原始帧分辨率空间）
    float x2{0}, y2{0};
    float score{0.f};
    int   tracklet_len{0};      // 轨迹长度（帧数），用于过滤短轨迹
    int   direction{0};         // 移动方向：1=IN(靠近), -1=OUT(远离), 0=未知
};

// ─────────────────────────────────────────────────────────────────────────────
// 流量计数快照（每条计数线的统计，供 stats 输出使用）
// ─────────────────────────────────────────────────────────────────────────────
struct FlowLineCount {
    std::string line_name;
    int         total_in{0};
    int         total_out{0};
    // label → {in, out}
    std::vector<std::pair<int, std::pair<int,int>>> by_class;
};

struct FlowRegionCount {
    std::string region_name;
    int         total_in{0};
    int         total_out{0};
    int         current_inside{0};
    std::vector<std::pair<int, std::pair<int,int>>> by_class;
};

struct FlowStats {
    int channel_id{0};
    std::vector<FlowLineCount> lines;
    std::vector<FlowRegionCount> regions;
    int active_tracks{0};
};

// ─────────────────────────────────────────────────────────────────────────────
// 统计信息（每条通道独立一份，用于监控和日志）
//
// 计数器均使用 atomic，不同线程可同时写入：
//   pull_frames    — ZLM IO 线程写
//   decode_frames  — decode 线程写
//   push_frames    — encode 线程写
//   dropped_*      — 各对应生产者线程写
//
// LatencyTracker 成员由各自的热路径线程写入，stats 线程定期快照+重置。
// ─────────────────────────────────────────────────────────────────────────────
struct ChannelStats {
    // ── 帧计数（累积，不重置）────────────────────────────────────────────────
    std::atomic<uint64_t> pull_frames{0};    // 拉流收到的 NALU 数
    std::atomic<uint64_t> decode_frames{0};  // 解码成功帧数
    std::atomic<uint64_t> push_frames{0};    // 推流帧数
    std::atomic<uint64_t> push_bytes{0};     // 推流字节数（用于码率计算）
    std::atomic<uint64_t> dropped_decode{0}; // 解码 NALU 队列丢帧
    std::atomic<uint64_t> dropped_encode{0}; // 编码队列丢帧（INDEPENDENT 模式）

    // ── 阶段延迟追踪（每 stats 周期快照+重置）────────────────────────────────
    LatencyTracker decode_latency;  // MPP 解码耗时：send NALU → recv 返回帧
    LatencyTracker encode_latency;  // MPP 编码耗时：encoder.encode() 耗时

    // E2E 全链路延迟：从 MPP 解码完成 → 编码包推出（含队列等待 + 推理 + 编码）
    // INDEPENDENT 模式：在 encode_thread_fn push 后记录
    // MERGE 模式       ：在 merge_thread_fn push 后，对每个参与合成的通道记录
    LatencyTracker e2e_latency;
};


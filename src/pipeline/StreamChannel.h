#pragma once

#include "../common/Types.h"
#include "../common/Config.h"
#include "../common/RingBuffer.h"
#include "../mpp/MppDecoder.h"
#include "../zlm/ZlmPuller.h"

#include <thread>
#include <atomic>
#include <functional>
#include <memory>

/**
 * 单路输入流通道（每路 RTSP 输入对应一个 StreamChannel 实例）
 *
 * 封装：
 *   ZlmPuller（RTSP 拉流） →
 *   decode_queue（NALU 环形缓冲） →
 *   MppDecoder（硬件解码） →
 *   on_frame 回调（输出 DecodedFramePtr 给 InferWorkerPool）
 *
 * 线程模型：
 *   - ZlmPuller 在 ZLM 内部 IO 线程调用 on_nalu 回调（生产者）
 *   - decode_thread_ 是本 Channel 的消费者，将帧送入共享推理队列
 */
class StreamChannel {
public:
    explicit StreamChannel(int channel_id);
    ~StreamChannel();

    StreamChannel(const StreamChannel &) = delete;
    StreamChannel &operator=(const StreamChannel &) = delete;

    /**
     * 初始化通道
     * @param cfg      全局配置
     * @param url      本路的 RTSP 地址
     * @param on_frame 解码成功后的回调（在 decode_thread_ 中调用）
     */
    bool init(const Config &cfg,
              const std::string &url,
              std::function<void(DecodedFramePtr)> on_frame);

    void start();
    void stop();

    int      channel_id()     const { return channel_id_; }
    uint64_t decoded_frames() const { return decoder_.decoded_frames(); }
    uint64_t pull_frames()    const { return stats_.pull_frames.load(); }
    uint64_t dropped_decode() const { return stats_.dropped_decode.load(); }

    // NALU 队列当前深度（供 stats 线程读取背压状态）
    size_t   nalu_queue_size() const { return decode_queue_.size(); }
    size_t   nalu_queue_max()  const { return decode_queue_.max_size(); }

    // 拍快照并重置解码延迟追踪器（每 stats 周期由 stats 线程调用一次）
    LatencyTracker::Snapshot snapshot_decode_latency() {
        return stats_.decode_latency.snapshot_and_reset();
    }

private:
    void decode_thread_fn();
    void drain_decoded_frames(uint64_t t_ref = 0);
    void on_nalu(NaluPacket pkt);
    void on_pull_status(bool ok, const std::string &msg);

    int  channel_id_{0};

    ZlmPuller  puller_;
    MppDecoder decoder_;

    // NALU 环形缓冲（ZlmPuller 写入，decode_thread 读取）
    // 容量为编译期常量（RingBuffer 模板参数必须是 constexpr），不可运行时调节
    // 若需要修改，直接改 kNaluQueueCapacity 并重新编译
    static constexpr size_t kNaluQueueCapacity = 16;
    RingBuffer<NaluPacket, kNaluQueueCapacity> decode_queue_;

    std::function<void(DecodedFramePtr)> on_frame_;

    std::thread       decode_thread_;
    std::atomic<bool> running_{false};

    ChannelStats stats_;
};


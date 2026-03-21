#include "StreamChannel.h"
#include "../common/Logger.h"
#include "../common/StatsCollector.h"

static constexpr const char *TAG = "StreamChannel";

StreamChannel::StreamChannel(int channel_id)
    : channel_id_(channel_id) {}

StreamChannel::~StreamChannel() {
    stop();
}

bool StreamChannel::init(const Config &cfg,
                          const std::string &url,
                          std::function<void(DecodedFramePtr)> on_frame) {
    on_frame_ = std::move(on_frame);

    decoder_.set_channel_id(channel_id_);
    if (!decoder_.init(cfg)) {
        LOG_ERROR(TAG, "ch%d: MppDecoder init failed", channel_id_);
        return false;
    }

    puller_.set_on_nalu([this](NaluPacket pkt) { on_nalu(std::move(pkt)); });
    puller_.set_on_status([this](bool ok, const std::string &msg) {
        on_pull_status(ok, msg);
    });

    // 临时修改 cfg 的 input_url 无法直接做（ZlmPuller.start 读取 cfg.input_url）
    // 需要 ZlmPuller 支持直接传 url，此处使用 start_with_url 扩展接口
    // 见 ZlmPuller.h/.cpp 的改动（以 url 参数覆盖 cfg.input_url）
    if (!puller_.start(cfg, url)) {
        LOG_ERROR(TAG, "ch%d: ZlmPuller start failed for %s", channel_id_, url.c_str());
        return false;
    }

    LOG_INFO(TAG, "ch%d initialized: %s", channel_id_, url.c_str());
    return true;
}

void StreamChannel::start() {
    running_.store(true);
    decode_thread_ = std::thread(&StreamChannel::decode_thread_fn, this);
    LOG_INFO(TAG, "ch%d decode thread started", channel_id_);
}

void StreamChannel::stop() {
    running_.store(false);
    decode_queue_.notify_stop();

    puller_.stop();

    if (decode_thread_.joinable()) {
        decode_thread_.join();
    }
    LOG_INFO(TAG, "ch%d stopped. pulled=%llu decoded=%llu dropped=%llu",
             channel_id_,
             static_cast<unsigned long long>(stats_.pull_frames.load()),
             static_cast<unsigned long long>(decoder_.decoded_frames()),
             static_cast<unsigned long long>(stats_.dropped_decode.load()));
}

// ─────────────────────────────────────────────────────────────────────────────
// ZLMediaKit 回调（ZLM IO 线程）
// ─────────────────────────────────────────────────────────────────────────────

void StreamChannel::on_nalu(NaluPacket pkt) {
    pkt.channel_id = channel_id_;
    stats_.pull_frames.fetch_add(1, std::memory_order_relaxed);

    bool ok = decode_queue_.push_or_drop(std::move(pkt));
    if (!ok) {
        uint64_t tot = stats_.dropped_decode.fetch_add(1, std::memory_order_relaxed) + 1;
        LOG_DEBUG(TAG, "ch%d NALU dropped: decode_queue full (depth=%zu/cap=%zu total_drop=%llu)",
                  channel_id_,
                  decode_queue_.size(), decode_queue_.max_size(),
                  static_cast<unsigned long long>(tot));
    }
}

void StreamChannel::on_pull_status(bool ok, const std::string &msg) {
    if (ok)
        LOG_INFO(TAG,  "ch%d connected", channel_id_);
    else
        LOG_WARN(TAG, "ch%d disconnected: %s", channel_id_, msg.c_str());
}

// ─────────────────────────────────────────────────────────────────────────────
// 解码线程：送入 NALU → 接收解码帧 → 回调给 InferWorkerPool
// ─────────────────────────────────────────────────────────────────────────────

void StreamChannel::decode_thread_fn() {
    LOG_INFO(TAG, "ch%d decode thread running", channel_id_);

    while (running_.load()) {
        auto pkt_opt = decode_queue_.pop_wait(100 /*ms*/);
        if (!pkt_opt) continue;

        // 记录送入 MPP 的时间，用于计算 send→recv 延迟
        // MPP 存在流水线延迟，此时间包含驱动调度 + 解码硬件耗时的代理指标
        const uint64_t t_send = now_us();

        if (!decoder_.send(*pkt_opt)) continue;

        // MPP 解码有流水线延迟，需循环接收直到没有输出帧
        while (running_.load()) {
            DecodedFramePtr frame = decoder_.recv();
            if (!frame) break;

            // E2E 基准时间戳：此帧从 MPP 出来的精确时刻，后续所有阶段用它计算全链路延迟
            const uint64_t t_now = now_us();
            frame->decode_done_us = t_now;

            // 解码阶段延迟（send → recv，含 MPP 驱动调度和流水线）
            stats_.decode_latency.record(t_now - t_send);
            stats_.decode_frames.fetch_add(1, std::memory_order_relaxed);

            if (on_frame_) {
                on_frame_(std::move(frame));
            }
        }
    }

    LOG_INFO(TAG, "ch%d decode thread exited", channel_id_);
}

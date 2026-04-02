#include "StreamChannel.h"
#include "../common/Logger.h"
#include "../common/StatsCollector.h"
#include <unistd.h>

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

    bool is_key = pkt.is_key_frame;
    bool ok = decode_queue_.push_or_drop(std::move(pkt));
    if (!ok) {
        uint64_t tot = stats_.dropped_decode.fetch_add(1, std::memory_order_relaxed) + 1;
        LOG_WARN(TAG, "ch%d NALU dropped: decode_queue full (%zu/%zu) total_drop=%llu key=%d",
                 channel_id_,
                 decode_queue_.size(), decode_queue_.max_size(),
                 static_cast<unsigned long long>(tot), is_key ? 1 : 0);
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
//
// 核心设计：drain-before-send 模式
//   每次 send 之前先调 recv() 把 MPP 已解码的帧全部取出，
//   防止 MPP 输出缓冲积压 → 解码器停滞 → 输入缓冲满 → BUFFER_FULL。
//   pop_wait 超时设置为 10ms（而非 100ms），确保空闲时也能频繁 drain。
// ─────────────────────────────────────────────────────────────────────────────

void StreamChannel::decode_thread_fn() {
    LOG_INFO(TAG, "ch%d decode thread running", channel_id_);

    uint64_t t_last_send = now_us();

    while (running_.load()) {
        // ① 每轮先把 MPP 已解码的帧全部取出（核心：不让输出帧积压）
        drain_decoded_frames(t_last_send);

        // ② 短超时取 NALU，保证即使没有新包也能快速回到 ① drain
        auto pkt_opt = decode_queue_.pop_wait(10 /*ms*/);
        if (!pkt_opt) continue;

        t_last_send = now_us();

        // ③ 尝试 send，BufferFull 时 drain + 短等待 + 重试
        bool sent = false;
        constexpr int kMaxRetries = 200; // 200 * (drain + 1ms) ≈ 200ms 上限

        for (int retry = 0; retry < kMaxRetries && running_.load(); ++retry) {
            auto result = decoder_.send(*pkt_opt);
            if (result == MppSendResult::Ok) {
                sent = true;
                break;
            }
            if (result == MppSendResult::Error) break;

            // BufferFull: 先 drain 输出以释放 MPP 缓冲，再短暂让出 CPU
            drain_decoded_frames(t_last_send);
            usleep(1000);
        }

        if (!sent) {
            stats_.dropped_decode.fetch_add(1, std::memory_order_relaxed);
            LOG_WARN(TAG, "ch%d NALU send failed after retries: key=%d pts=%u size=%zu",
                     channel_id_, pkt_opt->is_key_frame ? 1 : 0,
                     pkt_opt->pts, pkt_opt->data.size());
        }

        // ④ send 后立即 drain（刚送入的包可能瞬间解码完毕）
        drain_decoded_frames(t_last_send);
    }

    LOG_INFO(TAG, "ch%d decode thread exited", channel_id_);
}

void StreamChannel::drain_decoded_frames(uint64_t t_ref) {
    while (running_.load()) {
        DecodedFramePtr frame = decoder_.recv();
        if (!frame) break;

        const uint64_t t_now = now_us();
        frame->decode_done_us = t_now;

        if (t_ref > 0)
            stats_.decode_latency.record(t_now - t_ref);
        stats_.decode_frames.fetch_add(1, std::memory_order_relaxed);

        if (on_frame_) on_frame_(std::move(frame));
    }
}


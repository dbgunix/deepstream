#include "InferWorkerPool.h"
#include "../common/Logger.h"
#include "../common/StatsCollector.h"

#include <rknn_api.h>

static constexpr const char *TAG = "InferWorkerPool";

InferWorkerPool::InferWorkerPool() = default;

InferWorkerPool::~InferWorkerPool() {
    stop();
}

// ─────────────────────────────────────────────────────────────────────────────
// NPU core_mask 分配策略
// ─────────────────────────────────────────────────────────────────────────────

int InferWorkerPool::calc_core_mask(int num_workers, int worker_idx) {
    if (num_workers == 1) {
        return RKNN_NPU_CORE_0_1_2; // 单路最高性能
    }
    if (num_workers == 2) {
        // 0+1 核一队，2 核一队
        return (worker_idx == 0) ? RKNN_NPU_CORE_0_1 : RKNN_NPU_CORE_2;
    }
    // 3路及以上：强制 1:1 核心绑定，避免 AUTO 模式下的 context switch 争抢
    static const int masks[3] = {
        RKNN_NPU_CORE_0,
        RKNN_NPU_CORE_1,
        RKNN_NPU_CORE_2
    };
    return masks[worker_idx % 3];
}

bool InferWorkerPool::init(const Config &cfg,
                            std::shared_ptr<LatestResultCache> result_cache,
                            std::function<void(InferResultPtr)> on_result) {
    cfg_          = cfg;
    result_cache_ = std::move(result_cache);
    on_result_    = std::move(on_result);

    int P = cfg.infer_workers;
    infer_queue_.reset_capacity(static_cast<size_t>(std::max(P * 4, cfg.infer_queue_size)));

    workers_.reserve(P);
    for (int i = 0; i < P; ++i) {
        auto w = std::make_unique<Worker>();
        int core_mask = calc_core_mask(P, i);
        w->core_mask  = core_mask;

        if (!w->infer.init(cfg, core_mask)) {
            LOG_ERROR(TAG, "Worker[%d] RknnInfer init failed (core_mask=0x%x)",
                      i, core_mask);
            return false;
        }
        if (!w->preprocess.init(cfg)) {
            LOG_ERROR(TAG, "Worker[%d] RgaPreprocess init failed", i);
            return false;
        }

        if (cfg.zero_copy_infer) {
            std::vector<DmaBuf*> bufs;
            w->preprocess.enumerate_pool_bufs([&](DmaBuf *b) { bufs.push_back(b); });
            if (!w->infer.register_input_bufs(bufs)) {
                LOG_WARN(TAG, "Worker[%d] zero-copy register failed, fallback CPU copy", i);
            } else {
                LOG_INFO(TAG, "Worker[%d] zero-copy enabled (%zu bufs)", i, bufs.size());
            }
        }

        workers_.push_back(std::move(w));
        LOG_INFO(TAG, "Worker[%d] ready, NPU core_mask=0x%x", i, core_mask);
    }

    LOG_INFO(TAG, "InferWorkerPool: %d workers, queue_max=%zu", P, infer_queue_.max_size());
    return true;
}

void InferWorkerPool::start() {
    running_.store(true);
    for (int i = 0; i < static_cast<int>(workers_.size()); ++i) {
        workers_[i]->thread = std::thread(&InferWorkerPool::worker_thread_fn, this, i);
    }
    LOG_INFO(TAG, "%d inference threads started", static_cast<int>(workers_.size()));
}

void InferWorkerPool::stop() {
    running_.store(false);
    infer_queue_.notify_stop();
    for (auto &w : workers_) {
        if (w->thread.joinable()) w->thread.join();
    }
    LOG_INFO(TAG, "InferWorkerPool stopped (total_inferred=%llu dropped=%llu)",
             static_cast<unsigned long long>(total_inferred()),
             static_cast<unsigned long long>(dropped_infer_.load()));
}

DecodedFramePtr InferWorkerPool::submit(DecodedFramePtr frame) {
    if (!frame) return nullptr;
    const int ch_id = frame->channel_id;
    
    // 改用 try_push：如果满了，它会把 frame 还给我们
    auto rejected = infer_queue_.try_push(std::move(frame));
    if (rejected.has_value()) {
        uint64_t tot = dropped_infer_.fetch_add(1, std::memory_order_relaxed) + 1;
        if (tot % 1000 == 1) {
            LOG_DEBUG(TAG, "ch%d bypass inference: infer_queue full (depth=%zu/cap=%zu total_skipped=%llu)", 
                      ch_id, infer_queue_.size(), infer_queue_.max_size(), 
                      (unsigned long long)tot);
        }
        return std::move(rejected.value());
    }
    return nullptr;
}

uint64_t InferWorkerPool::total_inferred() const {
    uint64_t sum = 0;
    for (const auto &w : workers_) sum += w->infer_count.load(std::memory_order_relaxed);
    return sum;
}

uint64_t InferWorkerPool::total_skipped() const {
    uint64_t sum = 0;
    for (const auto &w : workers_) sum += w->skip_count.load(std::memory_order_relaxed);
    return sum;
}

std::vector<InferWorkerPool::WorkerSnap> InferWorkerPool::snapshot_workers() {
    std::vector<WorkerSnap> snaps;
    snaps.reserve(workers_.size());
    for (int i = 0; i < static_cast<int>(workers_.size()); ++i) {
        auto &w = *workers_[i];
        WorkerSnap s;
        s.idx               = i;
        s.core_mask         = w.core_mask;
        s.infer_count_cumul = w.infer_count.load(std::memory_order_relaxed);
        s.skip_count_cumul  = w.skip_count.load(std::memory_order_relaxed);
        s.rga               = w.rga_latency.snapshot_and_reset();
        // npu/post 延迟由 RknnInfer 内部追踪，通过其快照接口读取
        s.npu               = w.infer.snapshot_npu_latency();
        s.post              = w.infer.snapshot_post_latency();
        snaps.push_back(s);
    }
    return snaps;
}

// ─────────────────────────────────────────────────────────────────────────────
// Worker 线程主循环
// ─────────────────────────────────────────────────────────────────────────────

void InferWorkerPool::worker_thread_fn(int worker_idx) {
    auto &w = *workers_[worker_idx];
    LOG_INFO(TAG, "Worker[%d] thread running (core_mask=0x%x)", worker_idx, w.core_mask);

    while (running_.load()) {
        auto frame_opt = infer_queue_.pop_wait(100 /*ms*/);
        if (!frame_opt) continue;

        DecodedFramePtr frame = std::move(*frame_opt);
        int ch = frame->channel_id;

        auto result = std::make_shared<InferResult>();
        result->frame      = frame;
        result->seq        = frame->seq;
        result->pts        = frame->pts;
        result->channel_id = ch;

        bool do_infer = (cfg_.infer_interval <= 1)
                        || (frame->seq % static_cast<uint64_t>(cfg_.infer_interval) == 0);

        if (do_infer) {
            // ── RGA 预处理（计时）────────────────────────────────────────────
            LetterboxParams lb;
            const uint64_t t_rga0 = now_us();
            DmaBuf *rgb_buf = w.preprocess.process(frame, &lb);
            w.rga_latency.record(now_us() - t_rga0);

            if (rgb_buf) {
                // ── RKNN 推理（RknnInfer 内部自动分段计时：npu + post）────────
                std::vector<DetectBox> boxes;
                bool ok = w.infer.infer(rgb_buf, lb, frame->width, frame->height, boxes);

                if (ok) {
                    w.infer_count.fetch_add(1, std::memory_order_relaxed);
                    result->was_inferred = true;

                    // ── 类别过滤（在存入 Cache 和回调前完成，避免 Data Race）────────
                    if (!cfg_.count_classes.empty() && !boxes.empty()) {
                        std::vector<DetectBox> filtered;
                        filtered.reserve(boxes.size());
                        for (const auto &b : boxes) {
                            bool found = false;
                            for (int c : cfg_.count_classes) {
                                if (b.class_id == c) { found = true; break; }
                            }
                            if (found) filtered.push_back(b);
                        }
                        boxes = std::move(filtered);
                    }

                    if (!boxes.empty()) {
                        result->detections     = std::move(boxes);
                        result->has_detections = true;
                        LOG_DEBUG(TAG, "ch%d frame %llu: found %zu detections", 
                                  ch, (unsigned long long)frame->seq, result->detections.size());
                    }
                }
                w.preprocess.release(rgb_buf);
            }

            if (result->has_detections && result_cache_) {
                result_cache_->update(ch, result);
            }
        } else {
            w.skip_count.fetch_add(1, std::memory_order_relaxed);
            if (result_cache_) {
                auto last = result_cache_->get(ch);
                if (last && !last->detections.empty()) {
                    result->detections     = last->detections;
                    result->has_detections = true;
                }
            }
        }

        if (on_result_) {
            on_result_(std::move(result));
        }
    }

    LOG_INFO(TAG, "Worker[%d] exited (inferred=%llu skipped=%llu)",
             worker_idx,
             static_cast<unsigned long long>(w.infer_count.load()),
             static_cast<unsigned long long>(w.skip_count.load()));
}

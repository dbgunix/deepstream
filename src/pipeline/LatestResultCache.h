#pragma once

#include "../common/Types.h"
#include <array>
#include <mutex>
#include <memory>

/**
 * 多路最新推理结果缓存
 *
 * 每个 channel 独立保存最近一次 InferResult，
 * FrameCompositor 和 OutputManager 用于跳帧时复用检测结果。
 *
 * 线程安全：每槽一把 mutex，避免全局锁争用。
 */
static constexpr int kMaxChannels = 16;

class LatestResultCache {
public:
    explicit LatestResultCache(int num_channels)
        : num_channels_(num_channels) {}

    // 推理线程更新（每次推理完成后调用）
    void update(int channel_id, InferResultPtr result) {
        if (channel_id < 0 || channel_id >= kMaxChannels) return;
        std::lock_guard<std::mutex> lk(mu_[channel_id]);
        cache_[channel_id] = std::move(result);
    }

    // 查询最近结果（可能返回 nullptr）
    InferResultPtr get(int channel_id) const {
        if (channel_id < 0 || channel_id >= kMaxChannels) return nullptr;
        std::lock_guard<std::mutex> lk(mu_[channel_id]);
        return cache_[channel_id];
    }

    int num_channels() const { return num_channels_; }

private:
    int num_channels_{0};
    std::array<InferResultPtr, kMaxChannels> cache_{};
    mutable std::array<std::mutex, kMaxChannels> mu_;
};

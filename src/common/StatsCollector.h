#pragma once

#include <atomic>
#include <chrono>
#include <cstdint>
#include <limits>
#include <sstream>
#include <iomanip>
#include <string>
#include <array>

// ── 当前单调时钟微秒时间戳（用于热路径打点）──────────────────────────────────
inline uint64_t now_us() noexcept {
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch()
        ).count()
    );
}

// ── 无锁延迟追踪器 ────────────────────────────────────────────────────────────
//
// 设计目标：
//   - 热路径（decode/infer/encode 线程）调用 record()，开销 <200ns
//   - stats 线程每 N 秒调用 snapshot_and_reset()，原子性地读取并清零所有计数
//   - 使用 relaxed 内存序：stats 本身允许轻微数据滞后，不影响业务正确性
//
// 直方图桶边界（μs）：<1ms  <5ms  <10ms  <20ms  <50ms  <100ms  >=100ms
// ─────────────────────────────────────────────────────────────────────────────
struct LatencyTracker {
    static constexpr int kBuckets = 7;
    // 边界上限（单位 μs），最后一个桶用 UINT64_MAX 作哨兵
    static constexpr uint64_t kBounds[kBuckets] = {
        1'000, 5'000, 10'000, 20'000, 50'000, 100'000,
        std::numeric_limits<uint64_t>::max()
    };
    static constexpr const char* kBucketLabels[kBuckets] = {
        "<1ms", "<5ms", "<10ms", "<20ms", "<50ms", "<100ms", ">=100ms"
    };

    std::atomic<uint64_t> cnt   {0};
    std::atomic<uint64_t> sum_us{0};
    std::atomic<uint64_t> min_us{std::numeric_limits<uint64_t>::max()};
    std::atomic<uint64_t> max_us{0};
    std::atomic<uint64_t> hist[kBuckets]{};

    // 记录一次延迟样本（μs），在热路径中调用
    void record(uint64_t lat_us) noexcept {
        cnt.fetch_add(1, std::memory_order_relaxed);
        sum_us.fetch_add(lat_us, std::memory_order_relaxed);

        uint64_t old = min_us.load(std::memory_order_relaxed);
        while (lat_us < old &&
               !min_us.compare_exchange_weak(old, lat_us, std::memory_order_relaxed)) {}

        old = max_us.load(std::memory_order_relaxed);
        while (lat_us > old &&
               !max_us.compare_exchange_weak(old, lat_us, std::memory_order_relaxed)) {}

        for (int i = 0; i < kBuckets; ++i) {
            if (lat_us < kBounds[i]) {
                hist[i].fetch_add(1, std::memory_order_relaxed);
                break;
            }
        }
    }

    // 快照结构（可复制，用于 stats 线程打印）
    struct Snapshot {
        static constexpr int kN = 7; // 与外层 kBuckets 保持一致

        uint64_t cnt   {0};
        double   avg_ms{0.0};
        double   min_ms{0.0};
        double   max_ms{0.0};
        uint64_t h[kN]{};

        bool valid() const { return cnt > 0; }

        // "avg=5.21ms  min=2.10ms  max=11.30ms"
        std::string summary() const {
            if (!valid()) return "no_data";
            std::ostringstream o;
            o << std::fixed << std::setprecision(2)
              << "avg=" << avg_ms << "ms"
              << "  min=" << min_ms << "ms"
              << "  max=" << max_ms << "ms";
            return o.str();
        }

        // " [<5ms:80% <10ms:18% >=100ms:2%]"（只打印非零桶，带百分比）
        std::string hist_str() const {
            if (!valid()) return "";
            static const char* L[kN] =
                {"<1ms","<5ms","<10ms","<20ms","<50ms","<100ms",">=100ms"};
            std::ostringstream o;
            o << " [";
            bool first = true;
            for (int i = 0; i < kN; ++i) {
                if (h[i] == 0) continue;
                if (!first) o << ' ';
                double pct = 100.0 * h[i] / cnt;
                o << L[i] << ':';
                o << std::fixed << std::setprecision(0) << pct << '%';
                first = false;
            }
            o << ']';
            return o.str();
        }

        // 完整单行描述
        std::string full() const {
            return valid() ? (summary() + hist_str()) : "no_data";
        }
    };

    // 拍快照并原子重置（每个统计周期由 stats 线程调用一次）
    Snapshot snapshot_and_reset() noexcept {
        static_assert(kBuckets == Snapshot::kN, "bucket count mismatch");
        Snapshot s;
        s.cnt = cnt.exchange(0, std::memory_order_relaxed);
        uint64_t sum = sum_us.exchange(0, std::memory_order_relaxed);
        uint64_t mn  = min_us.exchange(
            std::numeric_limits<uint64_t>::max(), std::memory_order_relaxed);
        uint64_t mx  = max_us.exchange(0, std::memory_order_relaxed);
        for (int i = 0; i < kBuckets; ++i)
            s.h[i] = hist[i].exchange(0, std::memory_order_relaxed);

        s.avg_ms = (s.cnt > 0) ? (sum / 1000.0 / s.cnt) : 0.0;
        s.min_ms = (mn != std::numeric_limits<uint64_t>::max()) ? mn / 1000.0 : 0.0;
        s.max_ms = mx / 1000.0;
        return s;
    }
};

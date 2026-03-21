#pragma once

#include <atomic>
#include <array>
#include <optional>
#include <condition_variable>
#include <mutex>
#include <chrono>
#include <cassert>

/**
 * 固定容量的单生产者-单消费者无锁环形队列（SPSC Lock-Free Ring Buffer）
 *
 * 设计要点：
 *  - Capacity 必须为 2 的幂，用位与替代取模运算
 *  - head_（消费者更新）和 tail_（生产者更新）各占一条 Cache Line，避免 False Sharing
 *  - push_or_drop：满队列时丢弃最旧帧（保证实时性，不阻塞生产者）
 *  - pop_wait：消费者阻塞等待，避免 CPU 空转
 *
 * 对于多生产者或多消费者场景，外部加锁后使用即可。
 */
template <typename T, size_t Capacity>
class RingBuffer {
    static_assert((Capacity & (Capacity - 1)) == 0,
                  "Capacity must be a power of 2");
    static constexpr size_t MASK = Capacity - 1;

public:
    RingBuffer() : head_(0), tail_(0) {}

    // ── 生产者接口 ─────────────────────────────────────────────────────────

    /**
     * 尝试入队。队列满时丢弃最旧的头部元素后再入队（实时优先策略）。
     * @return true 表示直接入队；false 表示丢弃了一帧后才入队
     */
    bool push_or_drop(T &&item) {
        const size_t tail = tail_.load(std::memory_order_relaxed);
        const size_t head = head_.load(std::memory_order_acquire);
        bool dropped = false;

        if (tail - head >= Capacity) {
            // 队列已满：丢弃最旧的头部帧
            head_.fetch_add(1, std::memory_order_release);
            dropped = true;
        }

        buf_[tail & MASK] = std::move(item);
        tail_.fetch_add(1, std::memory_order_release);

        cv_.notify_one();
        return !dropped;
    }

    bool push_or_drop(const T &item) {
        T copy = item;
        return push_or_drop(std::move(copy));
    }

    // ── 消费者接口 ─────────────────────────────────────────────────────────

    /**
     * 非阻塞尝试出队。
     * @return std::nullopt 表示队列为空
     */
    std::optional<T> try_pop() {
        const size_t head = head_.load(std::memory_order_relaxed);
        if (head == tail_.load(std::memory_order_acquire))
            return std::nullopt;

        T item = std::move(buf_[head & MASK]);
        head_.fetch_add(1, std::memory_order_release);
        return item;
    }

    /**
     * 阻塞出队，等待超时时返回 std::nullopt。
     * @param timeout_ms 超时毫秒数（0 = 无限等待）
     */
    std::optional<T> pop_wait(uint32_t timeout_ms = 0) {
        std::unique_lock<std::mutex> lk(mu_);
        auto pred = [this] {
            return head_.load(std::memory_order_relaxed)
                   != tail_.load(std::memory_order_acquire)
                   || stop_;
        };

        if (timeout_ms > 0) {
            if (!cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms), pred))
                return std::nullopt;
        } else {
            cv_.wait(lk, pred);
        }

        if (stop_ && head_.load(std::memory_order_relaxed)
                      == tail_.load(std::memory_order_acquire))
            return std::nullopt;

        const size_t head = head_.load(std::memory_order_relaxed);
        T item = std::move(buf_[head & MASK]);
        head_.fetch_add(1, std::memory_order_release);
        return item;
    }

    // ── 状态查询 ───────────────────────────────────────────────────────────

    size_t size() const {
        return tail_.load(std::memory_order_acquire)
               - head_.load(std::memory_order_acquire);
    }

    bool   empty()    const { return size() == 0; }
    bool   full()     const { return size() >= Capacity; }
    size_t max_size() const { return Capacity; }

    // 通知所有等待中的消费者退出（用于程序关闭）
    void notify_stop() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            stop_ = true;
        }
        cv_.notify_all();
    }

private:
    alignas(64) std::atomic<size_t> head_;
    alignas(64) std::atomic<size_t> tail_;

    std::array<T, Capacity> buf_;

    std::mutex              mu_;
    std::condition_variable cv_;
    bool                    stop_{false};
};

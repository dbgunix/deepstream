#pragma once

#include <array>
#include <optional>
#include <condition_variable>
#include <mutex>
#include <chrono>

/**
 * 固定容量的环形队列（互斥锁保护，生产者-消费者安全）
 *
 * 设计要点：
 *  - Capacity 必须为 2 的幂，用位与替代取模运算
 *  - push_or_drop：满队列时丢弃最旧帧（保证实时性，不阻塞生产者）
 *  - pop_wait：消费者阻塞等待，避免 CPU 空转
 *  - push/pop 共享同一把 mutex，保证 buf_ 访问不存在数据竞争
 */
template <typename T, size_t Capacity>
class RingBuffer {
    static_assert((Capacity & (Capacity - 1)) == 0,
                  "Capacity must be a power of 2");
    static constexpr size_t MASK = Capacity - 1;

public:
    RingBuffer() = default;

    // ── 生产者接口 ─────────────────────────────────────────────────────────

    /**
     * 尝试入队。队列满时丢弃最旧的头部元素后再入队（实时优先策略）。
     * @return true 表示直接入队；false 表示丢弃了一帧后才入队
     */
    bool push_or_drop(T &&item) {
        bool dropped = false;
        {
            std::lock_guard<std::mutex> lk(mu_);
            if (count_ >= Capacity) {
                head_ = (head_ + 1) & MASK;
                count_--;
                dropped = true;
            }
            buf_[tail_] = std::move(item);
            tail_ = (tail_ + 1) & MASK;
            count_++;
        }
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
        std::lock_guard<std::mutex> lk(mu_);
        if (count_ == 0) return std::nullopt;
        T item = std::move(buf_[head_]);
        head_ = (head_ + 1) & MASK;
        count_--;
        return item;
    }

    /**
     * 阻塞出队，等待超时时返回 std::nullopt。
     * @param timeout_ms 超时毫秒数（0 = 无限等待）
     */
    std::optional<T> pop_wait(uint32_t timeout_ms = 0) {
        std::unique_lock<std::mutex> lk(mu_);
        auto pred = [this] { return count_ > 0 || stop_; };

        if (timeout_ms > 0) {
            if (!cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms), pred))
                return std::nullopt;
        } else {
            cv_.wait(lk, pred);
        }

        if (stop_ && count_ == 0) return std::nullopt;

        T item = std::move(buf_[head_]);
        head_ = (head_ + 1) & MASK;
        count_--;
        return item;
    }

    // ── 状态查询 ───────────────────────────────────────────────────────────

    size_t size() const {
        std::lock_guard<std::mutex> lk(mu_);
        return count_;
    }

    bool   empty()    const { return size() == 0; }
    bool   full()     const { return size() >= Capacity; }
    size_t max_size() const { return Capacity; }

    void notify_stop() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            stop_ = true;
        }
        cv_.notify_all();
    }

private:
    std::array<T, Capacity> buf_;
    size_t head_{0};
    size_t tail_{0};
    size_t count_{0};

    mutable std::mutex      mu_;
    std::condition_variable cv_;
    bool                    stop_{false};
};


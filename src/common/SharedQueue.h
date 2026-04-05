#pragma once

#include <queue>
#include <mutex>
#include <condition_variable>
#include <optional>
#include <chrono>

/**
 * 多生产者-多消费者线程安全队列
 *
 * 用于 InferWorkerPool 的共享输入队列：
 *   - 多路 StreamChannel（多生产者）推入 DecodedFramePtr
 *   - 多个 InferWorker（多消费者）竞争取帧
 *
 * 与 SPSC RingBuffer 不同，此处用 mutex 保护，
 * 因为推理是瓶颈，入队/出队频率远低于解码，mutex 争用可以接受。
 */
template <typename T>
class SharedQueue {
public:
    explicit SharedQueue(size_t max_size = 64) : max_size_(max_size) {}

    // 入队（满时丢弃最旧帧，返回 false 表示发生了丢弃）
    bool push_or_drop(T item) {
        std::lock_guard<std::mutex> lk(mu_);
        if (stop_) return false;
        bool dropped = false;
        if (q_.size() >= max_size_) {
            q_.pop(); // 丢弃最旧帧
            dropped = true;
        }
        q_.push(std::move(item));
        cv_.notify_one();
        return !dropped;
    }

    /**
     * 尝试入队（不阻塞，不丢弃）。
     * - 如果队列已满，返回原始 item（包装在 optional 中）。
     * - 如果成功，返回 std::nullopt (empty optional)。
     */
    std::optional<T> try_push(T item) {
        std::lock_guard<std::mutex> lk(mu_);
        if (stop_ || q_.size() >= max_size_) {
            return std::move(item); 
        }
        q_.push(std::move(item));
        cv_.notify_one();
        return std::nullopt;
    }

    // 阻塞出队（timeout_ms=0 无限等待）
    std::optional<T> pop_wait(uint32_t timeout_ms = 0) {
        std::unique_lock<std::mutex> lk(mu_);
        auto pred = [this] { return !q_.empty() || stop_; };

        if (timeout_ms > 0) {
            if (!cv_.wait_for(lk, std::chrono::milliseconds(timeout_ms), pred))
                return std::nullopt;
        } else {
            cv_.wait(lk, pred);
        }

        if (stop_ && q_.empty()) return std::nullopt;

        T item = std::move(q_.front());
        q_.pop();
        return item;
    }

    // 通知所有等待线程退出
    void notify_stop() {
        {
            std::lock_guard<std::mutex> lk(mu_);
            stop_ = true;
        }
        cv_.notify_all();
    }

    void reset_capacity(size_t max_size) {
        std::lock_guard<std::mutex> lk(mu_);
        max_size_ = max_size;
    }

    // 丢弃队列中所有积压帧（用于初始化完成后清空启动期间堆积的旧帧）
    size_t drain() {
        std::lock_guard<std::mutex> lk(mu_);
        size_t n = q_.size();
        while (!q_.empty()) q_.pop();
        return n;
    }

    size_t size() const {
        std::lock_guard<std::mutex> lk(mu_);
        return q_.size();
    }

    size_t max_size() const { return max_size_; }

    bool empty() const {
        std::lock_guard<std::mutex> lk(mu_);
        return q_.empty();
    }

private:
    size_t     max_size_;
    std::queue<T>           q_;
    mutable std::mutex      mu_;
    std::condition_variable cv_;
    bool                    stop_{false};
};

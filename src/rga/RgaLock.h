#pragma once
// RgaLock.h —— 全局 RGA 串行化锁
//
// 1. 使用全局 std::mutex 强制所有 RGA 提交串行化。
// 2. 彻底解决 4 路高并发下的 librga fence 状态冲突（aquire_fence -1）。
// 3. 虽然 RGA 变串行，但单次 3ms 的耗时远小于 40ms 推理周期，不会成为瓶颈。

#include <mutex>

namespace RgaLock {

inline std::mutex &get_mutex() {
    static std::mutex m;
    return m;
}

struct Guard {
    std::lock_guard<std::mutex> lk;
    Guard() : lk(get_mutex()) {}
};

} // namespace RgaLock

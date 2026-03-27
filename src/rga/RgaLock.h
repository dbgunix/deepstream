#pragma once
// RgaLock.h —— 全局 RGA 提交串行化锁
//
// 背景：
//   RK3588 RGA3 驱动在多线程高并发提交时偶发 "Failed to call RockChipRga interface"，
//   错误特征为 acquire_fence[-1(0xffffffff)]，说明驱动内部 fence 状态异常。
//   无论信号量限制并发数为几，在特定 kernel/librga 版本下仍会触发。
//
// 解决策略：
//   全局 mutex 将所有 improcess/imcopy 调用完全串行化。
//   RGA 单次耗时约 3ms，NPU 推理约 40-60ms，串行化对总吞吐影响极小。
//
// 用法：
//   {
//       RgaLock::Guard g;   // 构造时 lock，析构时 unlock（RAII）
//       improcess(...);
//   }

#include <mutex>

namespace RgaLock {

inline std::mutex &get_mutex() {
    static std::mutex m;
    return m;
}

struct Guard {
    std::unique_lock<std::mutex> lk;
    Guard() : lk(get_mutex()) {}
};

} // namespace RgaLock

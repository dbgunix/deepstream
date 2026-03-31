#pragma once

#include "../common/Types.h"
#include "../common/Config.h"
#include "../common/StatsCollector.h"
#include "../common/AlignUtils.h"
#include "../pipeline/DmaBufPool.h"

#include <rknn_api.h>
#include <vector>

/**
 * RKNN NPU 推理模块
 *
 * ！ 多实例 NPU 核心分配策略（通过 init 的 core_mask 参数指定）：
 *   P=1 worker : RKNN_NPU_CORE_0_1_2 (7)  → 三核联合，单任务最高吞吐
 *   P=2 workers: 各分配 CORE_0_1(3), CORE_2(4)
 *   P=3 workers: 各分配 CORE_0(1), CORE_1(2), CORE_2(4)
 *   P≥4 workers: 全部 RKNN_NPU_CORE_AUTO(0)，驱动自动调度
 *
 * ！ 输入：RGB888 DMA-BUF（640×640，由 RgaPreprocess 提供）
 *          当前使用 virt_addr CPU 路径（pass_through=0），兼容所有模型
 */
class RknnInfer {
public:
    RknnInfer();
    ~RknnInfer();

    RknnInfer(const RknnInfer &) = delete;
    RknnInfer &operator=(const RknnInfer &) = delete;

    /**
     * 初始化推理模块
     * @param cfg        配置（模型路径、阈值等）
     * @param core_mask  NPU 核心掩码（rknn_core_mask 枚举值，-1 表示使用 cfg.npu_core）
     *                   InferWorkerPool 会根据 worker 数量自动计算此值
     */
    bool init(const Config &cfg, int core_mask = -1);
    void destroy();

    /**
     * 零拷贝注册（方案B）：将 RgaPreprocess pool 中所有 DmaBuf 的 fd 注册为
     * RKNN 输入内存，之后 infer() 自动切换为 rknn_set_io_mem 路径。
     *
     * 必须在 init() 之后、第一次 infer() 之前调用。
     * 若 RKNN Runtime 版本不支持（< 1.4.0），返回 false 并自动 fallback。
     *
     * @param bufs  来自 RgaPreprocess::enumerate_pool_bufs() 收集的 DmaBuf 列表
     */
    bool register_input_bufs(const std::vector<DmaBuf*> &bufs);

    /**
     * 执行推理
     * @param rgb_buf  RGB888 DMA-BUF（来自 RgaPreprocess）
     * @param lb       Letterbox 参数（用于坐标还原）
     * @param results  输出检测结果（已经过 NMS 和坐标还原）
     * @param src_w    原始帧宽（用于坐标还原）
     * @param src_h    原始帧高
     */
    bool infer(const DmaBuf *rgb_buf,
               const LetterboxParams &lb,
               int src_w, int src_h,
               std::vector<DetectBox> &results);

    int      input_width()  const { return input_w_; }
    int      input_height() const { return input_h_; }
    int      num_outputs()  const { return n_outputs_; }
    uint64_t infer_count()  const { return infer_count_; }

    // stats 线程快照接口：分别获取纯 NPU 时间和 CPU 后处理时间
    // （重置追踪器，每 stats 周期调用一次）
    LatencyTracker::Snapshot snapshot_npu_latency()  { return npu_latency_.snapshot_and_reset(); }
    LatencyTracker::Snapshot snapshot_post_latency() { return post_latency_.snapshot_and_reset(); }

private:
    bool load_model(const std::string &path);
    bool query_io_info();

    rknn_context ctx_{0};
    int          input_w_{640};
    int          input_h_{640};
    int          n_inputs_{0};
    int          n_outputs_{0};
    float        conf_thresh_{0.45f};
    float        nms_thresh_{0.45f};

    rknn_input_output_num         io_num_{};
    std::vector<rknn_tensor_attr> input_attrs_;
    std::vector<rknn_tensor_attr> output_attrs_;

    // 零拷贝状态（方案B：rknn_create_mem 固定 tensor 内存 + memcpy）
    // 原理：由 rknn 分配对齐好的 tensor 内存，注册一次，每次 infer 只需 memcpy
    // 避免跨分配器 DMA-BUF FD 注册（MPP DmaBuf → RKNN）的 size 对齐不一致问题
    rknn_tensor_mem *input_tensor_mem_{nullptr};  // rknn 分配的固定输入张量内存
    bool use_zero_copy_{false};

    // 延迟追踪：分阶段计时（stats 线程定期快照）
    // npu_latency_  = rknn_inputs_set/set_io_mem + rknn_run + rknn_outputs_get
    // post_latency_ = YoloPostprocess::decode（特征图解码 + NMS）+
    //                 YoloPostprocess::restore_coords（坐标还原）
    LatencyTracker npu_latency_;
    LatencyTracker post_latency_;

    uint64_t infer_count_{0};
    bool     inited_{false};
};

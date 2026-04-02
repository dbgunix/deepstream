#pragma once

#include "STrack.h"
#include "../common/Types.h"

#include <vector>
#include <memory>

/**
 * ByteTrack 多目标跟踪器（"Port + Fix" 方案）
 *
 * 参数来源：22年稳定版，并添加多类支持
 *   track_thresh  — 新轨迹初始化分数门限（默认 0.5）
 *   high_thresh   — 第一轮高分检测门限（默认 0.6）
 *   match_thresh  — 第一轮 IoU 相似度门限（默认 0.8）
 *   max_time_lost — fps * track_buffer / 30 帧后删除丢失轨迹
 *
 * 内部固定参数（ByteTrack 论文原始值，通常无需修改）：
 *   kSecondMatchThresh = 0.5  — 第二轮（低分检测）IoU 门限
 *   kUnconfirmedMatchThresh = 0.7 — 未确认轨迹关联 IoU 门限
 *
 * 线程安全：每个 ByteTracker 实例只在单一线程中使用
 */
class ByteTracker {
public:
    explicit ByteTracker(int   fps          = 30,
                         int   track_buffer = 30,
                         float track_thresh = 0.5f,
                         float high_thresh  = 0.6f,
                         float match_thresh = 0.8f);

    // fps 变更后更新丢失轨迹存活时长
    void reconfigure_fps(int new_fps);

    /**
     * 主更新函数：输入本帧检测结果，返回当前所有激活轨迹。
     *
     * @param detections  YOLO 输出（DetectBox 列表，任意类别混合）
     * @param frame_id    帧序号（由调用方维护，每帧+1）
     * @return 当前激活轨迹列表（包含 track_id、label、tlwh 等）
     */
    std::vector<STrack> update(const std::vector<DetectBox> &detections,
                                int frame_id);

    /**
     * 跳帧模式：本帧无推理结果，仅用 Kalman 预测保持轨迹平滑。
     */
    void predict_only();

    // 当前帧 ID（外部可查询）
    int frame_id() const { return frame_id_; }

    // 获取当前所有激活轨迹（不更新状态，用于 OSD 渲染）
    const std::vector<STrack *> &active_tracks() const { return output_stracks_; }

private:
    // ── 可配置参数（通过构造函数传入）────────────────────────────────────────
    float track_thresh_;
    float high_thresh_;
    float match_thresh_;

    // ── 内部固定参数（论文原始值，constexpr 避免魔数）────────────────────────
    static constexpr float kSecondMatchThresh    = 0.5f; // 第二轮低分检测 IoU 门限
    static constexpr float kUnconfirmedMatchThresh = 0.7f; // 未确认轨迹关联 IoU 门限
    static constexpr int   kMaxRemovedTracks     = 500;  // removed 列表最大长度
    static constexpr int   kRemovedPruneCount    = 100;  // 超限时修剪掉的条数
    int   max_time_lost_;  // = fps * track_buffer / 30
    int   track_buffer_;
    int   frame_id_;

    byte_kalman::KalmanFilter kf_;  // 共享的（无状态）KF 参数对象

    // ── 轨迹池 ────────────────────────────────────────────────────────────────
    std::vector<std::unique_ptr<STrack>> tracked_stracks_;   // 激活轨迹
    std::vector<std::unique_ptr<STrack>> lost_stracks_;      // 丢失轨迹
    std::vector<std::unique_ptr<STrack>> removed_stracks_;   // 已删除（暂存）

    // update() 返回的指针缓存（指向 tracked_stracks_ 中的对象）
    std::vector<STrack *> output_stracks_;

    // ── 内部工具 ──────────────────────────────────────────────────────────────

    // 计算两个轨迹（或检测）的 IoU
    static float iou(const float a_tlbr[4], const float b_tlbr[4]);

    // 构建 N×M IoU 距离矩阵（值 = 1 - IoU）
    static void iou_distance(const std::vector<STrack *> &a,
                              const std::vector<STrack *> &b,
                              std::vector<std::vector<float>> &dist);

    // LAPJV 线性分配（方阵补 LARGE，过门限视为未匹配）
    static void linear_assignment(
        int na, int nb,
        const std::vector<std::vector<float>> &cost,
        float thresh,
        std::vector<std::pair<int, int>> &matches,
        std::vector<int> &unmatched_a,
        std::vector<int> &unmatched_b);

    // 将 DetectBox 转为 STrack 指针（临时检测轨迹）
    static std::vector<std::unique_ptr<STrack>> dets_to_stracks(
        const std::vector<DetectBox> &dets);

    // 合并两个轨迹列表（按 track_id 去重，保留状态更好的）
    static void joint_stracks(std::vector<STrack *> &a,
                               const std::vector<STrack *> &b,
                               std::vector<STrack *> &out);

    // 从 a 中移除 b 中存在的轨迹（按 track_id 匹配）
    static void sub_stracks(std::vector<STrack *> &a,
                             const std::vector<STrack *> &b,
                             std::vector<STrack *> &out);

    // 辅助：从 unique_ptr 容器构建裸指针向量
    template<typename Container>
    static std::vector<STrack *> raw_ptrs(const Container &v) {
        std::vector<STrack *> res;
        res.reserve(v.size());
        for (const auto &p : v) res.push_back(p.get());
        return res;
    }
};


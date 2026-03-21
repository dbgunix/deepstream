#pragma once

#include "KalmanFilter.h"
#include <vector>
#include <atomic>

enum class TrackState : uint8_t {
    New      = 0,
    Tracked  = 1,
    Lost     = 2,
    Removed  = 3,
};

/**
 * 单条轨迹（ByteTrack 内部使用）
 *
 * tlwh 格式：[top-left-x, top-left-y, width, height]
 * xyah 格式（Kalman 内部）：[cx, cy, ar=w/h, h]
 *
 * KalmanFilter 是无状态辅助对象（仅含 2 个常量参数），在 activate 时复制一份。
 */
class STrack {
public:
    STrack(float tlwh[4], float score, int label = -1);
    ~STrack() = default;

    // ── 状态机操作 ────────────────────────────────────────────────────────────
    void activate(const byte_kalman::KalmanFilter &kf, int frame_id);
    void re_activate(const STrack &new_track, int frame_id, bool new_id = false);
    void update(const STrack &new_track, int frame_id);
    void mark_lost()    { state = TrackState::Lost;    }
    void mark_removed() { state = TrackState::Removed; }

    // ── 多轨迹 Kalman 预测（批量，使用各自存储的 kf）─────────────────────────
    static void multi_predict(std::vector<STrack *> &tracks);

    // ── 坐标格式转换 ──────────────────────────────────────────────────────────
    static void tlwh_to_xyah(const float tlwh[4], float xyah[4]);
    void update_pos();

    // ── 公开字段 ──────────────────────────────────────────────────────────────
    int        track_id    {0};
    TrackState state       {TrackState::New};
    bool       is_activated{false};
    int        frame_id    {0};
    int        start_frame {0};
    int        tracklet_len{0};
    float      score       {0.f};
    int        label       {-1};  // 目标类别 ID（-1=未知）

    float tlwh[4]{};              // [x, y, w, h]（当前帧）
    float tlbr[4]{};              // [x1, y1, x2, y2]

    byte_kalman::KalmanFilter::State kf_state{};

    int end_frame() const { return frame_id; }
    static int next_id();

private:
    float _tlwh_init[4]{};
    byte_kalman::KalmanFilter kf_;     // 每条轨迹持有一份（无状态，极轻量）

    static std::atomic<int> _id_cnt;
};

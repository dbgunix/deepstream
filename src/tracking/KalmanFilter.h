#pragma once

namespace byte_kalman {

/**
 * 8 维恒速卡尔曼滤波器（无 Eigen 依赖，纯 C++ 固定数组实现）
 *
 * 状态向量：[cx, cy, ar, h, vx, vy, vr, vh]
 *   cx,cy  — 目标中心坐标
 *   ar     — 宽高比 (width/height)
 *   h      — 目标高度（像素）
 *   vx..vh — 对应速度
 *
 * 观测向量：[cx, cy, ar, h]
 *
 * 运动模型：F = [ I4 | I4 ]  (dt=1)
 *               [ 0  | I4 ]
 *
 * 观测矩阵：H = [ I4 | 0 ]
 */
class KalmanFilter {
public:
    struct State {
        float mean[8];
        float cov[8][8];
    };

    KalmanFilter();

    // 用第一帧观测初始化状态
    State initiate(const float meas[4]) const;

    // 预测步（常速模型）
    void predict(State &s) const;

    // 更新步（融合观测）
    void update(State &s, const float meas[4]) const;

    // 计算 Mahalanobis 距离（用于门控）
    float gating_distance(const State &s, const float meas[4]) const;

    // 4 自由度 χ² 95% 门限（≈ 9.49）
    static constexpr float CHI2_4DF_95 = 9.4877f;

private:
    float _std_w_pos;   // = 1/20
    float _std_w_vel;   // = 1/160

    // 将状态投影到观测空间
    void project(const float mean[8], const float cov[8][8],
                 float out_mean[4], float out_cov[4][4]) const;

    // 4×4 矩阵求逆（Gauss-Jordan，原地修改 A，写入 inv）
    static void invert4(float A[4][4], float inv[4][4]);
};

} // namespace byte_kalman

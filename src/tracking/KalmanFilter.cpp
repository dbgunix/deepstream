#include "KalmanFilter.h"
#include <cmath>
#include <cstring>
#include <algorithm>

namespace byte_kalman {

KalmanFilter::KalmanFilter()
    : _std_w_pos(1.f / 20.f), _std_w_vel(1.f / 160.f) {}

// ─────────────────────────────────────────────────────────────────────────────
// 内部工具：4×4 矩阵 Gauss-Jordan 求逆（inplace，A 会被覆盖）
// ─────────────────────────────────────────────────────────────────────────────
void KalmanFilter::invert4(float A[4][4], float inv[4][4]) {
    // 增广矩阵 [A | I]
    float M[4][8];
    for (int i = 0; i < 4; i++) {
        for (int j = 0; j < 4; j++) M[i][j]   = A[i][j];
        for (int j = 0; j < 4; j++) M[i][j+4] = (i == j) ? 1.f : 0.f;
    }
    for (int col = 0; col < 4; col++) {
        // 选主元（部分列主元）
        int pivot = col;
        for (int row = col + 1; row < 4; row++)
            if (fabsf(M[row][col]) > fabsf(M[pivot][col])) pivot = row;
        if (pivot != col)
            for (int j = 0; j < 8; j++) std::swap(M[col][j], M[pivot][j]);

        float inv_diag = 1.f / M[col][col];
        for (int j = 0; j < 8; j++) M[col][j] *= inv_diag;

        for (int row = 0; row < 4; row++) {
            if (row == col) continue;
            float f = M[row][col];
            for (int j = 0; j < 8; j++) M[row][j] -= f * M[col][j];
        }
    }
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            inv[i][j] = M[i][j + 4];
}

// ─────────────────────────────────────────────────────────────────────────────
// 状态投影到观测空间（H = [I4 | 0]）
//   out_mean = H * mean = mean[0..3]
//   out_cov  = H * cov * H^T + R = cov[0..3][0..3] + R
// ─────────────────────────────────────────────────────────────────────────────
void KalmanFilter::project(const float mean[8], const float cov[8][8],
                            float out_mean[4], float out_cov[4][4]) const {
    float h = mean[3];
    // R 对角：[std_pos*h, std_pos*h, 1e-1, std_pos*h]²
    const float std_meas[4] = {
        _std_w_pos * h, _std_w_pos * h, 1e-1f, _std_w_pos * h
    };

    for (int i = 0; i < 4; i++) out_mean[i] = mean[i];
    for (int i = 0; i < 4; i++)
        for (int j = 0; j < 4; j++)
            out_cov[i][j] = cov[i][j];
    for (int i = 0; i < 4; i++)
        out_cov[i][i] += std_meas[i] * std_meas[i];
}

// ─────────────────────────────────────────────────────────────────────────────
// 初始化：由第一次观测建立状态
// ─────────────────────────────────────────────────────────────────────────────
KalmanFilter::State KalmanFilter::initiate(const float meas[4]) const {
    State s{};
    // mean: [cx, cy, ar, h, 0, 0, 0, 0]
    for (int i = 0; i < 4; i++) s.mean[i]   = meas[i];
    for (int i = 4; i < 8; i++) s.mean[i]   = 0.f;

    float h = meas[3];
    // 初始协方差对角
    const float std_pos[4] = {
        2.f * _std_w_pos * h, 2.f * _std_w_pos * h, 1e-2f, 2.f * _std_w_pos * h
    };
    const float std_vel[4] = {
        10.f * _std_w_vel * h, 10.f * _std_w_vel * h, 1e-5f, 10.f * _std_w_vel * h
    };
    memset(s.cov, 0, sizeof(s.cov));
    for (int i = 0; i < 4; i++) s.cov[i][i]     = std_pos[i] * std_pos[i];
    for (int i = 0; i < 4; i++) s.cov[i+4][i+4] = std_vel[i] * std_vel[i];
    return s;
}

// ─────────────────────────────────────────────────────────────────────────────
// 预测步：mean = F*mean，cov = F*cov*F^T + Q
//
// F = [I4 | I4]  → F*x: top 4 = x[0:4]+x[4:8], bottom 4 = x[4:8]
//     [0  | I4]
//
// F*P*F^T：利用块结构两步完成，避免通用 8×8 矩阵乘法
// ─────────────────────────────────────────────────────────────────────────────
void KalmanFilter::predict(State &s) const {
    float h = s.mean[3];

    // 过程噪声 Q（对角）
    const float std_pos[4] = {
        _std_w_pos * h, _std_w_pos * h, 1e-2f, _std_w_pos * h
    };
    const float std_vel[4] = {
        _std_w_vel * h, _std_w_vel * h, 1e-5f, _std_w_vel * h
    };
    float Q[8];
    for (int i = 0; i < 4; i++) Q[i]   = std_pos[i] * std_pos[i];
    for (int i = 0; i < 4; i++) Q[i+4] = std_vel[i] * std_vel[i];

    // mean 更新：top 4 += bottom 4
    for (int i = 0; i < 4; i++) s.mean[i] += s.mean[i + 4];

    // cov 更新：F*cov*F^T + Q
    // Step 1: tmp = F * cov
    float tmp[8][8];
    for (int j = 0; j < 8; j++) {
        for (int i = 0; i < 4; i++) tmp[i][j] = s.cov[i][j] + s.cov[i+4][j];
        for (int i = 4; i < 8; i++) tmp[i][j] = s.cov[i][j];
    }
    // Step 2: new_cov = tmp * F^T  (F^T=[I4|0; I4|I4])
    for (int i = 0; i < 8; i++) {
        for (int j = 0; j < 4; j++) s.cov[i][j] = tmp[i][j] + tmp[i][j+4];
        for (int j = 4; j < 8; j++) s.cov[i][j] = tmp[i][j];
    }
    // Step 3: 加 Q（对角）
    for (int i = 0; i < 8; i++) s.cov[i][i] += Q[i];
}

// ─────────────────────────────────────────────────────────────────────────────
// 更新步（Kalman 融合观测）
//   K = P * H^T * S^{-1}，其中 S = H*P*H^T + R
//   mean_new = mean + K*(z - H*mean)
//   cov_new  = cov - K*H*cov
// ─────────────────────────────────────────────────────────────────────────────
void KalmanFilter::update(State &s, const float meas[4]) const {
    float proj_mean[4], S[4][4];
    project(s.mean, s.cov, proj_mean, S);

    // S^{-1}
    float S_inv[4][4];
    invert4(S, S_inv);

    // K = cov[:, 0:4] * S_inv  (8×4 = 8×4 · 4×4)
    float K[8][4];
    for (int i = 0; i < 8; i++)
        for (int j = 0; j < 4; j++) {
            float v = 0.f;
            for (int k = 0; k < 4; k++) v += s.cov[i][k] * S_inv[k][j];
            K[i][j] = v;
        }

    // mean += K * (z - proj_mean)
    for (int i = 0; i < 8; i++) {
        float d = 0.f;
        for (int j = 0; j < 4; j++) d += K[i][j] * (meas[j] - proj_mean[j]);
        s.mean[i] += d;
    }

    // cov -= K * H * cov = K * cov[0:4, :]
    float KHcov[8][8];
    for (int i = 0; i < 8; i++)
        for (int j = 0; j < 8; j++) {
            float v = 0.f;
            for (int k = 0; k < 4; k++) v += K[i][k] * s.cov[k][j];
            KHcov[i][j] = v;
        }
    for (int i = 0; i < 8; i++)
        for (int j = 0; j < 8; j++)
            s.cov[i][j] -= KHcov[i][j];
}

// ─────────────────────────────────────────────────────────────────────────────
// Mahalanobis 距离（门控用）：d^T * S^{-1} * d
// ─────────────────────────────────────────────────────────────────────────────
float KalmanFilter::gating_distance(const State &s, const float meas[4]) const {
    float proj_mean[4], S[4][4];
    project(s.mean, s.cov, proj_mean, S);

    float S_inv[4][4];
    invert4(S, S_inv);

    float d[4];
    for (int i = 0; i < 4; i++) d[i] = meas[i] - proj_mean[i];

    float dist = 0.f;
    for (int i = 0; i < 4; i++) {
        float t = 0.f;
        for (int j = 0; j < 4; j++) t += S_inv[i][j] * d[j];
        dist += d[i] * t;
    }
    return dist;
}

} // namespace byte_kalman

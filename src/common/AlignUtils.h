#pragma once

#include <cstddef>
#include <cstdint>

// ─────────────────────────────────────────────────────────────────────────────
// RGA3 / MPP 内存对齐工具函数
//
// RK3588 上 RGA3 硬件约束（通过 im2d.h 的 wrapbuffer_fd 接口）：
//   - YUV420SP (NV12)：wstride 必须是 2 的倍数，建议对齐到 16
//   - RGB888    ：wstride 必须是 4 的倍数，建议对齐到 16
//   - im_rect 的 x/y/w/h：对于 NV12 操作，坐标必须是偶数（UV 2x 下采样约束）
//
// wrapbuffer_fd(fd, width, height, wstride, hstride, format) 参数含义：
//   - width / height  ：实际图像内容尺寸（可视分辨率）
//   - wstride         ：Buffer 分配时的宽度步长（像素数，≥ width）
//   - hstride         ：Buffer 分配时的高度步长（行数，≥ height）
//     → NV12 的 UV 平面起始地址 = base + wstride * hstride
//
// Buffer 字节数（必须与分配时完全一致）：
//   - NV12   : wstride * hstride * 3 / 2
//   - RGB888 : wstride * hstride * 3
//   - RGBA   : wstride * hstride * 4
// ─────────────────────────────────────────────────────────────────────────────

// 向上取整到最近的 align 倍数（align 必须是 2 的幂）
inline int align_up(int v, int align) {
    return (v + align - 1) & ~(align - 1);
}

// 向下取整到最近的 align 倍数（align 必须是 2 的幂）
inline int align_down(int v, int align) {
    return v & ~(align - 1);
}

// ── RGA 对齐 ──────────────────────────────────────────────────────────────────

// 计算 RGA wstride（水平方向步长，单位：像素），对齐到 16
// 对于 NV12/RGB888 均以 16 像素对齐，满足 RGA3 最严格要求
inline int rga_hor_stride(int width) {
    return align_up(width, 16);
}

// 计算 RGA hstride（垂直方向步长，单位：行），对齐到 16
// 对 NV12 很重要：UV 平面 = base + hstride * wstride
inline int rga_ver_stride(int height) {
    return align_up(height, 16);
}

// 计算 Buffer 字节数（使用对齐后的步长！不能用 width/height 计算）
//
// 注意：用数值判断而非 RK_FORMAT_* 符号，避免在 AlignUtils.h 中强依赖 RGA 头文件。
// 调用方可以直接传 RK_FORMAT_* 枚举值（它们是 uint32_t），数值对应关系：
//   RK_FORMAT_RGBA_8888    = 0
//   RK_FORMAT_BGRA_8888    = 1
//   RK_FORMAT_RGB_888      = 2
//   RK_FORMAT_BGR_888      = 3
//   RK_FORMAT_YCbCr_420_SP = 0x10  (NV12)
//   RK_FORMAT_YCrCb_420_SP = 0x11  (NV21)
inline size_t rga_buf_size(int hor_stride, int ver_stride, uint32_t rga_format) {
    switch (rga_format) {
        case 0x10u: // NV12
        case 0x11u: // NV21
            return static_cast<size_t>(hor_stride) * static_cast<size_t>(ver_stride) * 3 / 2;
        case 0x02u: // RGB_888
        case 0x03u: // BGR_888
            return static_cast<size_t>(hor_stride) * static_cast<size_t>(ver_stride) * 3;
        case 0x00u: // RGBA_8888
        case 0x01u: // BGRA_8888
        default:
            return static_cast<size_t>(hor_stride) * static_cast<size_t>(ver_stride) * 4;
    }
}

// ── Letterbox 坐标对齐（NV12 输出时，坐标需为偶数）─────────────────────────

struct LetterboxParams {
    float scale{1.0f};
    int   pad_x{0};   // 水平方向 padding（像素，已对齐）
    int   pad_y{0};   // 垂直方向 padding（像素，已对齐）
    int   scaled_w{0}; // 缩放后内容区宽（已对齐到偶数）
    int   scaled_h{0}; // 缩放后内容区高（已对齐到偶数）
};

// 计算 Letterbox 参数，坐标向下对齐到 2（NV12 UV 2x 下采样约束）
inline LetterboxParams calc_letterbox(int src_w, int src_h,
                                       int dst_w, int dst_h) {
    LetterboxParams p;
    float sw = static_cast<float>(dst_w) / src_w;
    float sh = static_cast<float>(dst_h) / src_h;
    p.scale    = (sw < sh) ? sw : sh;

    // 先计算理想值，再向下对齐到 2（保守：缩小不越界）
    p.scaled_w = align_down(static_cast<int>(src_w * p.scale), 2);
    p.scaled_h = align_down(static_cast<int>(src_h * p.scale), 2);

    // padding：向下对齐到 2，确保内容区在偶数坐标开始
    p.pad_x = align_down((dst_w - p.scaled_w) / 2, 2);
    p.pad_y = align_down((dst_h - p.scaled_h) / 2, 2);

    return p;
}

// ── MPP 对齐 ──────────────────────────────────────────────────────────────────

// MPP H.264 编码器 prep_cfg 要求的步长对齐
// H.264 Baseline/Main/High：宏块大小 16x16，步长对齐到 16
inline int mpp_enc_hor_stride(int width)  { return align_up(width,  16); }
inline int mpp_enc_ver_stride(int height) { return align_up(height, 16); }

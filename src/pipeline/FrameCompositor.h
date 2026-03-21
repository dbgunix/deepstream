#pragma once

#include "../common/Types.h"
#include "../common/Config.h"
#include "../common/AlignUtils.h"
#include "../pipeline/DmaBufPool.h"
#include "../rga/RgaOsd.h"

#include <vector>
#include <cstdint>

/**
 * 多路帧合成器（仅 MERGE 模式使用）
 *
 * 将 N 路最新 InferResult 用 RGA 硬件拼贴到一块 NV12 画布上，
 * 输出可直接送入 MppEncoder。
 *
 * ！ 关键对齐约束：
 *   1. 画布分辨率用 rga_hor/ver_stride() 对齐后分配 DMA-BUF
 *   2. 每个 Cell 的 x/y/w/h 必须对齐到偶数（NV12 UV 2x 下采样约束）
 *   3. RGA improcess 的 src_rect / dst_rect 坐标必须对齐到偶数
 *   4. 用 memset 而非 imfill 初始化画布（imfill 对 NV12 颜色值不直观）
 *
 * 画布布局（以 4 路 2x2 为例，输出 1920x1080）：
 *   +----------+----------+
 *   | ch0      | ch1      |
 *   +----------+----------+
 *   | ch2      | ch3      |
 *   +----------+----------+
 */
class FrameCompositor {
public:
    FrameCompositor();
    ~FrameCompositor();

    FrameCompositor(const FrameCompositor &) = delete;
    FrameCompositor &operator=(const FrameCompositor &) = delete;

    /**
     * 初始化合成器
     * @param cfg           全局配置（output_width/height, grid_cols）
     * @param num_channels  输入流数量
     */
    bool init(const Config &cfg, int num_channels);
    void destroy();

    /**
     * 合成一帧
     *
     * 将各通道最新帧（NV12）缩放拼贴到画布 DMA-BUF，同时叠加检测框。
     * 返回的 DmaBuf 来自内部池，需调用 release() 归还。
     *
     * @param results  各通道最新 InferResult（nullptr 表示该路暂无数据）
     * @return 合成好的画布 DMA-BUF（NV12），或 nullptr（池耗尽 / RGA 错误）
     */
    DmaBuf *compose(const std::vector<InferResultPtr> &results);
    void release(DmaBuf *buf);

    int canvas_width()      const { return canvas_w_; }
    int canvas_height()     const { return canvas_h_; }
    int canvas_hor_stride() const { return canvas_hs_; }
    int canvas_ver_stride() const { return canvas_vs_; }

private:
    // Cell 布局描述（已对齐到偶数）
    struct Cell {
        int x{0}, y{0};   // 在画布上的起始坐标（偶数对齐）
        int w{0}, h{0};   // 单元格宽高（偶数对齐）
    };

    void compute_layout(int num_channels, int cols,
                         int canvas_w, int canvas_h);

    // 将一个 InferResult 的帧缩放到指定 Cell，并叠加检测框
    bool blit_channel(DmaBuf *canvas, const InferResultPtr &result,
                       const Cell &cell);

    int        canvas_w_{0}, canvas_h_{0};
    int        canvas_hs_{0}, canvas_vs_{0}; // 已对齐步长
    int        num_channels_{0};
    std::vector<Cell> cells_;

    DmaBufPool pool_; // 画布 DMA-BUF 池（NV12）
    bool       inited_{false};
};

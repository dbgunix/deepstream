#include "FrameCompositor.h"
#include "../common/Logger.h"
#include "../common/AlignUtils.h"
#include "../rga/RgaLock.h"

#include <rga/rga.h>
#include <rga/im2d.h>
#include <rga/RgaUtils.h>

#include <cstring>
#include <algorithm>

static constexpr const char *TAG = "FrameCompositor";

FrameCompositor::FrameCompositor() = default;

FrameCompositor::~FrameCompositor() {
    destroy();
}

bool FrameCompositor::init(const Config &cfg, int num_channels) {
    num_channels_ = num_channels;
    canvas_w_  = cfg.output_width;
    canvas_h_  = cfg.output_height;
    // 画布步长对齐到 16（MPP 编码器 + RGA 双重要求）
    canvas_hs_ = rga_hor_stride(canvas_w_);
    canvas_vs_ = rga_ver_stride(canvas_h_);

    compute_layout(num_channels, cfg.grid_cols, canvas_w_, canvas_h_);

    // 预分配 4 个画布 DMA-BUF（NV12）
    // size = hor_stride * ver_stride * 3/2
    if (!pool_.init(4, canvas_w_, canvas_h_, RK_FORMAT_YCbCr_420_SP)) {
        LOG_ERROR(TAG, "Canvas DMA-BUF pool init failed");
        return false;
    }

    inited_ = true;
    LOG_INFO(TAG, "Compositor: %dx%d(stride=%dx%d) channels=%d cells=%d",
             canvas_w_, canvas_h_, canvas_hs_, canvas_vs_,
             num_channels_, static_cast<int>(cells_.size()));
    for (int i = 0; i < static_cast<int>(cells_.size()); ++i) {
        LOG_DEBUG(TAG, "  Cell[%d]: (%d,%d) %dx%d",
                  i, cells_[i].x, cells_[i].y, cells_[i].w, cells_[i].h);
    }
    return true;
}

void FrameCompositor::compute_layout(int num_channels, int cols,
                                      int canvas_w, int canvas_h) {
    if (cols < 1) cols = 1;
    int rows = (num_channels + cols - 1) / cols;

    // 单元格理想尺寸
    int ideal_cell_w = canvas_w / cols;
    int ideal_cell_h = canvas_h / rows;

    // 单元格尺寸向下对齐到 16（同时满足 RGA NV12 偶数约束和 MPP 宏块约束）
    int cell_w = align_down(ideal_cell_w, 16);
    int cell_h = align_down(ideal_cell_h, 16);
    if (cell_w < 16) cell_w = 16;
    if (cell_h < 16) cell_h = 16;

    cells_.resize(num_channels);
    for (int i = 0; i < num_channels; ++i) {
        int row = i / cols;
        int col = i % cols;
        cells_[i].x = align_down(col * cell_w, 2);
        cells_[i].y = align_down(row * cell_h, 2);
        cells_[i].w = cell_w;
        cells_[i].h = cell_h;
    }
}

void FrameCompositor::destroy() {
    pool_.destroy();
    cells_.clear();
    inited_ = false;
}

DmaBuf *FrameCompositor::compose(const std::vector<InferResultPtr> &results) {
    if (!inited_) return nullptr;

    DmaBuf *canvas = pool_.acquire();
    if (!canvas) {
        LOG_WARN(TAG, "Canvas pool exhausted");
        return nullptr;
    }

    // ── 初始化画布：Y=0x10（有限范围黑），UV=0x80（中性色度）────────────
    // ！不能用 imfill（NV12 颜色参数在不同驱动版本行为不统一），
    //   直接通过 virt_addr 写入，CPU 操作量极小（约 3MB / 帧，<1ms）
    if (canvas->virt_addr) {
        uint8_t *y_plane  = static_cast<uint8_t *>(canvas->virt_addr);
        uint8_t *uv_plane = y_plane + static_cast<size_t>(canvas_hs_) * canvas_vs_;
        memset(y_plane,  0x10, static_cast<size_t>(canvas_hs_) * canvas_vs_);
        memset(uv_plane, 0x80, static_cast<size_t>(canvas_hs_) * canvas_vs_ / 2);
    }

    // ── 将各路帧缩放拼贴到对应 Cell ─────────────────────────────────────
    int n = std::min(static_cast<int>(results.size()), num_channels_);
    for (int i = 0; i < n; ++i) {
        if (!results[i] || !results[i]->frame) continue;
        blit_channel(canvas, results[i], cells_[i]);
    }

    return canvas;
}

bool FrameCompositor::blit_channel(DmaBuf *canvas,
                                    const InferResultPtr &result,
                                    const Cell &cell) {
    const auto &frame = result->frame;
    if (!frame || frame->dma_fd < 0) return false;

    // ── 源：NV12 解码帧 ─────────────────────────────────────────────────
    // ！使用 frame->hor_stride / ver_stride（MPP 分配的实际步长）
    rga_buffer_t src = wrapbuffer_fd(
        frame->dma_fd,
        frame->width,      frame->height,
        frame->hor_stride, frame->ver_stride,
        RK_FORMAT_YCbCr_420_SP);

    // ── 目标：NV12 画布 ──────────────────────────────────────────────────
    // ！使用 canvas_hs_ / canvas_vs_（已 16 对齐）
    rga_buffer_t dst = wrapbuffer_fd(
        canvas->fd,
        canvas->width,  canvas->height,
        canvas_hs_,     canvas_vs_,
        RK_FORMAT_YCbCr_420_SP);

    // 源区域：完整帧
    im_rect src_rect = {0, 0, frame->width, frame->height};

    // 目标区域：Cell 在画布上的位置
    // ！坐标和尺寸已在 compute_layout 中对齐到偶数
    im_rect dst_rect = {cell.x, cell.y, cell.w, cell.h};

    IM_STATUS status = IM_STATUS_FAILED;
    {
        RgaLock::Guard rga_guard;
        status = improcess(src, dst, {}, src_rect, dst_rect, {}, IM_SYNC);
    }
    
    if (status != IM_STATUS_SUCCESS) {
        LOG_WARN(TAG, "improcess for ch%d failed: %s",
                 result->channel_id, imStrError(status));
        return false;
    }

    // ── 叠加检测框（直接在画布对应 Cell 区域绘制）──────────────────────
    // 检测框坐标在原始帧空间；需要平移到 Cell 在画布上的位置
    if (result->has_detections && !result->detections.empty()) {
        // 计算缩放比（帧 → Cell）
        float sx = static_cast<float>(cell.w) / frame->width;
        float sy = static_cast<float>(cell.h) / frame->height;

        // 将坐标从原始帧空间映射到画布空间
        std::vector<DetectBox> canvas_boxes = result->detections;
        for (auto &box : canvas_boxes) {
            box.x1 = cell.x + box.x1 * sx;
            box.y1 = cell.y + box.y1 * sy;
            box.x2 = cell.x + box.x2 * sx;
            box.y2 = cell.y + box.y2 * sy;
        }

        // 利用 RgaOsd 的 draw_rectangle（通过 OSD 实例的原地模式）
        // 构造一个临时 DecodedFrame 包装器，指向画布
        // 简化实现：直接调用 imrectangle
        for (const auto &box : canvas_boxes) {
            rga_buffer_t canvas_buf = wrapbuffer_fd(
                canvas->fd,
                canvas->width, canvas->height,
                canvas_hs_, canvas_vs_,
                RK_FORMAT_YCbCr_420_SP);

            int x1 = align_down(std::max(0, static_cast<int>(box.x1)), 2);
            int y1 = align_down(std::max(0, static_cast<int>(box.y1)), 2);
            int x2 = align_up(std::min(canvas->width  - 1, static_cast<int>(box.x2)), 2);
            int y2 = align_up(std::min(canvas->height - 1, static_cast<int>(box.y2)), 2);
            int bw = x2 - x1;
            int bh = y2 - y1;
            if (bw <= 4 || bh <= 4) continue;

            im_rect rect = {x1, y1, bw, bh};
            {
                RgaLock::Guard rga_guard;
                imrectangle(canvas_buf, rect, RgaOsd::class_color(box.class_id), 2);
            }
        }
    }

    return true;
}

void FrameCompositor::release(DmaBuf *buf) {
    pool_.release(buf);
}

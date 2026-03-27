#include "RgaPreprocess.h"
#include "../common/Logger.h"
#include "../common/AlignUtils.h"
#include "RgaLock.h"
#include <cstring>
#include <unistd.h>

#include <rga/rga.h>
#include <rga/im2d.h>
#include <rga/RgaUtils.h>

static constexpr const char *TAG = "RgaPreprocess";

RgaPreprocess::RgaPreprocess() = default;

RgaPreprocess::~RgaPreprocess() {
    destroy();
}

bool RgaPreprocess::init(const Config &cfg) {
    dst_w_ = cfg.model_input_w;
    dst_h_ = cfg.model_input_h;

    // 预分配 4 个 RGB888 输出 DMA-BUF（对齐后的 640x640x3）
    // 注意：pool.init 内部会自动计算对齐步长，DmaBuf::hor_stride 已是对齐值
    if (!pool_.init(4, dst_w_, dst_h_, RK_FORMAT_RGB_888)) {
        LOG_ERROR(TAG, "Failed to init RGB DMA-BUF pool");
        return false;
    }

    // 验证分配结果
    DmaBuf *test = pool_.acquire();
    if (!test) {
        LOG_ERROR(TAG, "Pool allocation verification failed");
        return false;
    }
    LOG_INFO(TAG, "RGB pool: %dx%d(stride=%dx%d) size=%zu",
             test->width, test->height,
             test->hor_stride, test->ver_stride,
             test->size);
    pool_.release(test);

    inited_ = true;
    return true;
}

void RgaPreprocess::destroy() {
    pool_.destroy();
    inited_ = false;
}

DmaBuf *RgaPreprocess::process(const DecodedFramePtr &frame,
                                LetterboxParams *out_lb) {
    if (!inited_ || !frame || frame->dma_fd < 0) return nullptr;

    DmaBuf *out = pool_.acquire();
    if (!out) {
        LOG_WARN(TAG, "RGB pool exhausted (inference too slow?)");
        return nullptr;
    }

    // ── 计算 Letterbox 参数（坐标对齐到 2，NV12->RGB888 时 RGB 无 UV 约束，
    //    但保持偶数有助于 RGA3 内部 SIMD 对齐，避免某些驱动版本的 bug）─────
    LetterboxParams lb = calc_letterbox(frame->width, frame->height,
                                         dst_w_, dst_h_);
    if (out_lb) *out_lb = lb;

    // ── 构建 RGA 源描述符（NV12 DMA-BUF）──────────────────────────────────
    rga_buffer_t src = wrapbuffer_fd(
        frame->dma_fd,
        frame->width,      frame->height,      // 实际内容尺寸
        RK_FORMAT_YCbCr_420_SP,                // NV12 format 必须放在第4个参数
        frame->hor_stride, frame->ver_stride   // Buffer 步长（MPP 已对齐）
    );

    // ── 构建 RGA 目标描述符（RGB888 DMA-BUF）──────────────────────────────
    rga_buffer_t dst = wrapbuffer_fd(
        out->fd,
        out->width,       out->height,      // 实际内容尺寸（= dst_w_, dst_h_）
        RK_FORMAT_RGB_888,                  // format 必须放在第4个参数
        out->hor_stride,  out->ver_stride   // Buffer 步长（已 16 对齐）
    );

    // ── Step 1：用黑色填充整个目标画布（Letterbox 边框）─────────────────
    // 因为这块板子的某些驱动版本不支持 RGB888 的 imfill 硬件加速，
    // 我们直接使用 CPU 对 DMA-BUF 虚拟内存写入 0 (由于 RGB888 的0即为黑，无需处理 UV)
    // 考虑到尺寸仅 640x640x3，耗时 <0.1ms，并且写覆盖缓存，不会产生瓶颈
    if (out->virt_addr) {
        memset(out->virt_addr, 0, out->size);
    }

    // ── Step 2：缩放 + 颜色空间转换（NV12→RGB888），写入 Letterbox 内容区
    // 全局 mutex 串行化所有 RGA 调用，彻底规避 RGA3 驱动并发 fence 异常。
    // 失败时最多重试 3 次（每次间隔 2ms），应对偶发的驱动状态抖动。
    im_rect src_rect = {0, 0, frame->width, frame->height};
    im_rect dst_rect = {lb.pad_x, lb.pad_y, lb.scaled_w, lb.scaled_h};

    IM_STATUS status = IM_STATUS_FAILED;
    for (int retry = 0; retry < 3; ++retry) {
        {
            RgaLock::Guard rga_guard;
            status = improcess(src, dst, {}, src_rect, dst_rect, {}, IM_SYNC);
        }
        if (status == IM_STATUS_SUCCESS) break;
        if (retry < 2) {
            LOG_WARN(TAG, "improcess NV12->RGB888 failed (attempt %d/3): %s, retrying...",
                     retry + 1, imStrError(status));
            usleep(2000); // 等 2ms 让驱动 fence 状态恢复
        }
    }
    if (status != IM_STATUS_SUCCESS) {
        LOG_WARN(TAG, "improcess NV12->RGB888 failed after 3 attempts: %s", imStrError(status));
        pool_.release(out);
        return nullptr;
    }


    return out;
}

void RgaPreprocess::release(DmaBuf *buf) {
    pool_.release(buf);
}

#pragma once

#include "../common/Types.h"
#include "../common/Config.h"
#include "../common/AlignUtils.h"
#include "../pipeline/DmaBufPool.h"

/**
 * RGA 硬件图像预处理模块（NV12 → RGB888 Letterbox 缩放）
 *
 * ！ 内存对齐关键点：
 *   1. 源描述符（wrapbuffer_fd src）必须使用 frame->hor_stride / ver_stride
 *      （MPP 报告的对齐值），而非 frame->width / height
 *   2. 目标描述符（wrapbuffer_fd dst）必须使用 pool 分配的 buf->hor_stride /
 *      ver_stride，而非 model_input_w / model_input_h
 *   3. Letterbox 坐标通过 calc_letterbox() 对齐到偶数
 */
class RgaPreprocess {
public:
    RgaPreprocess();
    ~RgaPreprocess();

    bool init(const Config &cfg);
    void destroy();

    /**
     * 将解码帧（NV12）预处理为 RGB888（YOLO 输入）
     * @param frame   MPP 解码帧
     * @param out_lb  [optional] 输出 Letterbox 参数（供坐标还原使用）
     * @return 来自内部池的 DmaBuf，使用后必须调用 release() 归还
     */
    DmaBuf *process(const DecodedFramePtr &frame,
                    LetterboxParams *out_lb = nullptr);

    void release(DmaBuf *buf);

    // 枚举内部 RGB pool 里的所有 DmaBuf（供 RknnInfer 零拷贝注册使用）
    // 必须在 init() 成功后调用
    void enumerate_pool_bufs(std::function<void(DmaBuf*)> fn) {
        pool_.enumerate(fn);
    }

private:
    int        dst_w_{0}, dst_h_{0};
    DmaBufPool pool_;
    bool       inited_{false};
};

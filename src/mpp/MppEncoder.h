#pragma once

#include "../common/Types.h"
#include "../common/Config.h"
#include <atomic>

#include <rockchip/rk_mpi.h>
#include <rockchip/mpp_buffer.h>
#include <rockchip/mpp_frame.h>
#include <rockchip/mpp_packet.h>

/**
 * MPP 硬件 H.264 编码器
 *
 * ！ 关键对齐要求：
 *   configure_prep 中 hor_stride / ver_stride 使用 mpp_enc_hor/ver_stride()
 *   计算的 16 对齐值，与解码器输出帧步长保持一致。
 *   如果输入 dma_fd 的帧步长与 prep_cfg 不匹配，编码器将产生花屏。
 */
class MppEncoder {
public:
    MppEncoder();
    ~MppEncoder();

    MppEncoder(const MppEncoder &) = delete;
    MppEncoder &operator=(const MppEncoder &) = delete;

    bool init(const Config &cfg);
    void destroy();

    /**
     * 编码一帧（零拷贝：直接使用 DMA-BUF fd）
     * @param dma_fd      NV12 帧的 DMA-BUF fd
     * @param width       实际图像宽度
     * @param height      实际图像高度
     * @param hor_stride  Buffer 水平步长（像素，16 对齐）
     * @param ver_stride  Buffer 垂直步长（行，16 对齐）
     * @param pts         显示时间戳
     */
    EncodedPacketPtr encode(int dma_fd, int width, int height,
                             int hor_stride, int ver_stride,
                             uint32_t pts);

    // 运行时重配 fps（更新码控 + SPS VUI timing），用于 fps 自动检测后修正
    bool reconfigure_fps(int new_fps);

    int  current_fps() const { return fps_; }
    uint64_t encoded_frames() const { return encode_count_.load(); }

private:
    bool configure_prep(const Config &cfg);
    bool configure_rc(const Config &cfg);

    MppCtx         ctx_{nullptr};
    MppApi        *mpi_{nullptr};
    MppBufferGroup out_buf_group_{nullptr};

    int width_{0};
    int height_{0};
    int fps_{30};
    int bitrate_{4000000};
    int gop_{60};
    int hor_stride_{0};
    int ver_stride_{0};

    std::atomic<uint64_t> encode_count_{0};
    bool inited_{false};
};


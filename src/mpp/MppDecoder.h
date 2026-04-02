#pragma once

#include "../common/Types.h"
#include "../common/Config.h"
#include <atomic>

#include <rockchip/rk_mpi.h>
#include <rockchip/mpp_buffer.h>
#include <rockchip/mpp_frame.h>
#include <rockchip/mpp_packet.h>

enum class MppSendResult { Ok, BufferFull, Error };

/**
 * MPP 硬件 H.264 解码器（每路输入流独立一个实例）
 *
 * 关键设计：
 *  - info_change 帧：记录新步长，调用 MPP_DEC_SET_INFO_CHANGE_READY 继续解码
 *  - DecodedFrame::hor_stride / ver_stride 直接来自 MPP，已硬件对齐，
 *    下游 RGA wrapbuffer_fd 必须直接使用这两个字段
 *  - DecodedFrame::cleanup 在析构时执行 mpp_frame_deinit，
 *    保证 DMA-BUF 生命周期安全（dma_fd 有效期 = DecodedFrame 存活期）
 */
class MppDecoder {
public:
    MppDecoder();
    ~MppDecoder();

    MppDecoder(const MppDecoder &) = delete;
    MppDecoder &operator=(const MppDecoder &) = delete;

    void set_channel_id(int id);

    bool init(const Config &cfg);
    void destroy();

    // 单次尝试送入 NALU。BufferFull 需调用方 drain recv() 后重试。
    MppSendResult send(const NaluPacket &pkt);

    // 尝试取出解码帧（非阻塞，无帧时返回 nullptr）
    DecodedFramePtr recv();

    uint64_t decoded_frames() const { return decode_count_.load(); }

private:
    MppCtx         ctx_{nullptr};
    MppApi        *mpi_{nullptr};
    MppBufferGroup buf_group_{nullptr};

    int  width_{0};
    int  height_{0};
    int  channel_id_{0};

    std::atomic<uint64_t> decode_count_{0};
    std::atomic<uint64_t> seq_{0};

    uint32_t last_out_pts_{0};  // PTS 单调性检测
    bool inited_{false};
};


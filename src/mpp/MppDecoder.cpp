#include "MppDecoder.h"
#include "../common/Logger.h"
#include <cstring>

static constexpr const char *TAG = "MppDecoder";

MppDecoder::MppDecoder() = default;

MppDecoder::~MppDecoder() {
    destroy();
}

bool MppDecoder::init(const Config &cfg) {
    width_  = cfg.output_width;
    height_ = cfg.output_height;

    MPP_RET ret = mpp_create(&ctx_, &mpi_);
    if (ret != MPP_OK) {
        LOG_ERROR(TAG, "mpp_create failed: %d", ret);
        return false;
    }

    // 快速解析模式（减少延迟）
    RK_U32 fast_mode = 1;
    mpi_->control(ctx_, MPP_DEC_SET_PARSER_FAST_MODE, &fast_mode);

    // H.264 解码器
    ret = mpp_init(ctx_, MPP_CTX_DEC, MPP_VIDEO_CodingAVC);
    if (ret != MPP_OK) {
        LOG_ERROR(TAG, "mpp_init failed: %d", ret);
        destroy();
        return false;
    }

    // 我们依赖 MPP 内部的自动 DRM 分配池，因为内部池也能提供可用于 RGA 的 DMA-BUF fd
    // 如果设置为 external group 但不填充 buffer，MPP 解码器会在 info_change 之后静默死锁/丢帧
    ret = mpp_buffer_group_get_internal(&buf_group_, MPP_BUFFER_TYPE_DRM);
    if (ret == MPP_OK) {
        // 限制 MPP 最多缓存 16 帧（超出则等待归还）
        mpp_buffer_group_limit_config(buf_group_, 0, 16);
        // 注：通常内部池不需要强制 SET_EXT_BUF_GROUP，但在最新包里，这里绑定一下 internal 组可以设定参数
    }

    inited_ = true;
    LOG_INFO(TAG, "H.264 decoder initialized (channel %d)", channel_id_);
    return true;
}

void MppDecoder::set_channel_id(int id) {
    channel_id_ = id;
}

void MppDecoder::destroy() {
    if (ctx_) {
        mpp_destroy(ctx_);
        ctx_ = nullptr;
        mpi_ = nullptr;
    }
    if (buf_group_) {
        mpp_buffer_group_put(buf_group_);
        buf_group_ = nullptr;
    }
    inited_ = false;
}

MppSendResult MppDecoder::send(const NaluPacket &pkt) {
    if (!inited_ || pkt.data.empty()) return MppSendResult::Error;

    MppPacket mpp_pkt = nullptr;
    mpp_packet_init(&mpp_pkt,
                    const_cast<uint8_t *>(pkt.data.data()),
                    pkt.data.size());
    mpp_packet_set_pts(mpp_pkt, pkt.pts);
    mpp_packet_set_dts(mpp_pkt, pkt.dts);

    MPP_RET ret = mpi_->decode_put_packet(ctx_, mpp_pkt);
    mpp_packet_deinit(&mpp_pkt);

    if (ret == MPP_OK) return MppSendResult::Ok;
    if (ret == MPP_ERR_BUFFER_FULL) return MppSendResult::BufferFull;

    LOG_WARN(TAG, "ch%d decode_put_packet error: %d (key=%d size=%zu)",
             channel_id_, ret, pkt.is_key_frame ? 1 : 0, pkt.data.size());
    return MppSendResult::Error;
}

DecodedFramePtr MppDecoder::recv() {
    if (!inited_) return nullptr;

    MppFrame mpp_frame = nullptr;
    MPP_RET ret = mpi_->decode_get_frame(ctx_, &mpp_frame);
    if (ret != MPP_OK || !mpp_frame) return nullptr;

    // ── 处理分辨率变化通知帧 ──────────────────────────────────────────────
    if (mpp_frame_get_info_change(mpp_frame)) {
        int new_w = mpp_frame_get_width(mpp_frame);
        int new_h = mpp_frame_get_height(mpp_frame);
        int new_hor = mpp_frame_get_hor_stride(mpp_frame);
        int new_ver = mpp_frame_get_ver_stride(mpp_frame);
        LOG_INFO(TAG, "ch%d info_change: %dx%d stride=%dx%d",
                 channel_id_, new_w, new_h, new_hor, new_ver);

        // 如果我们开启了内部缓冲区，更新其尺寸和限制
        if (buf_group_) {
            mpp_buffer_group_put(buf_group_);
            buf_group_ = nullptr;
        }
        mpp_buffer_group_get_internal(&buf_group_, MPP_BUFFER_TYPE_DRM);
        mpp_buffer_group_limit_config(buf_group_, 0, 24); // 给够缓存
        
        // 绑定给解码器并配置 INFO_CHANGE_READY
        mpi_->control(ctx_, MPP_DEC_SET_EXT_BUF_GROUP, buf_group_);
        mpi_->control(ctx_, MPP_DEC_SET_INFO_CHANGE_READY, nullptr);
        
        mpp_frame_deinit(&mpp_frame);
        return nullptr;
    }

    // 跳过 EOS 帧
    if (mpp_frame_get_eos(mpp_frame)) {
        mpp_frame_deinit(&mpp_frame);
        return nullptr;
    }

    // 获取 DMA-BUF（此 fd 在 mpp_frame 存活期间有效）
    MppBuffer mpp_buf = mpp_frame_get_buffer(mpp_frame);
    if (!mpp_buf) {
        mpp_frame_deinit(&mpp_frame);
        return nullptr;
    }

    auto frame = std::make_shared<DecodedFrame>();
    frame->dma_fd     = mpp_buffer_get_fd(mpp_buf);
    frame->mpp_frame  = mpp_frame;
    frame->width      = mpp_frame_get_width(mpp_frame);
    frame->height     = mpp_frame_get_height(mpp_frame);
    // ！ 必须使用 MPP 报告的实际步长（已硬件对齐），不能自己计算
    frame->hor_stride = mpp_frame_get_hor_stride(mpp_frame);
    frame->ver_stride = mpp_frame_get_ver_stride(mpp_frame);
    frame->virt_addr  = mpp_buffer_get_ptr(mpp_buf);
    frame->pts        = static_cast<uint32_t>(mpp_frame_get_pts(mpp_frame));
    frame->seq        = seq_.fetch_add(1, std::memory_order_relaxed);
    frame->channel_id = channel_id_;

    // 诊断：检测 MPP 输出帧 PTS 是否单调递增
    if (last_out_pts_ > 0 && frame->pts < last_out_pts_ && frame->pts + 1000 < last_out_pts_) {
        LOG_WARN(TAG, "ch%d PTS non-monotonic! seq=%llu pts=%u last_pts=%u (delta=%d)",
                 channel_id_, (unsigned long long)frame->seq, frame->pts,
                 last_out_pts_, (int)frame->pts - (int)last_out_pts_);
    }
    last_out_pts_ = frame->pts;

    // 设置清理回调：当 shared_ptr 析构时执行 mpp_frame_deinit，
    // 从而将 DMA-BUF 归还给 MPP 缓冲池。
    // 注意：只有在所有 RGA/RKNN 操作完成后 DecodedFrame 才能析构！
    frame->cleanup = [mpp_frame]() mutable {
        if (mpp_frame) {
            mpp_frame_deinit(&mpp_frame);
        }
    };

    decode_count_.fetch_add(1, std::memory_order_relaxed);
    return frame;
}


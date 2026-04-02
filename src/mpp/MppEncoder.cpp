#include "MppEncoder.h"
#include "../common/Logger.h"
#include "../common/AlignUtils.h"
#include <cstring>
#include <unistd.h>

static constexpr const char *TAG = "MppEncoder";

// Fix missing constants in some MPP versions
#ifndef MPP_ENC_PREP_CFG_CHANGE_INPUT
#define MPP_ENC_PREP_CFG_CHANGE_INPUT       (1 << 0)
#endif
#ifndef MPP_ENC_PREP_CFG_CHANGE_FORMAT
#define MPP_ENC_PREP_CFG_CHANGE_FORMAT      (1 << 1)
#endif

#ifndef MPP_ENC_RC_CFG_CHANGE_ALL
#define MPP_ENC_RC_CFG_CHANGE_ALL           (0xFFFFFFFF)
#endif

#ifndef MPP_ENC_H264_CFG_CHANGE_PROFILE
#define MPP_ENC_H264_CFG_CHANGE_PROFILE     (1 << 0)
#endif
#ifndef MPP_ENC_H264_CFG_CHANGE_LEVEL
#define MPP_ENC_H264_CFG_CHANGE_LEVEL       (1 << 1)
#endif
#ifndef MPP_ENC_H264_CFG_CHANGE_ENTROPY
#define MPP_ENC_H264_CFG_CHANGE_ENTROPY     (1 << 2)
#endif
#ifndef MPP_ENC_H264_CFG_CHANGE_TRANS_8x8
#define MPP_ENC_H264_CFG_CHANGE_TRANS_8x8   (1 << 3)
#endif

#ifndef MPP_PACKET_FLAG_INTRA
#define MPP_PACKET_FLAG_INTRA               (1 << 0)
#endif

MppEncoder::MppEncoder() = default;

MppEncoder::~MppEncoder() {
    destroy();
}

bool MppEncoder::init(const Config &cfg) {
    if (cfg.output_width > 0) {
        width_  = cfg.output_width;
        height_ = cfg.output_height;
        fps_    = cfg.fps;
    }
    // 注意：如果是通过 encode -> init 调用的，此时 width_ 和 height_ 已经被探测到了。

    MPP_RET ret = mpp_create(&ctx_, &mpi_);
    if (ret != MPP_OK) {
        LOG_ERROR(TAG, "mpp_create failed: %d", ret);
        return false;
    }

    ret = mpp_init(ctx_, MPP_CTX_ENC, MPP_VIDEO_CodingAVC);
    if (ret != MPP_OK) {
        LOG_ERROR(TAG, "mpp_init failed: %d", ret);
        destroy();
        return false;
    }

    if (!configure_prep(cfg)) { destroy(); return false; }
    if (!configure_rc(cfg))   { destroy(); return false; }

    // 输出码流缓冲池
    ret = mpp_buffer_group_get_internal(&out_buf_group_, MPP_BUFFER_TYPE_DRM);
    if (ret != MPP_OK) {
        LOG_ERROR(TAG, "mpp_buffer_group_get_internal failed: %d", ret);
        destroy();
        return false;
    }

    inited_ = true;
    LOG_INFO(TAG, "H.264 encoder initialized: %dx%d %dfps %dbps",
             width_, height_, fps_, cfg.encode_bitrate);
    return true;
}

bool MppEncoder::configure_prep(const Config &cfg) {
    int hor_stride = mpp_enc_hor_stride(width_);
    int ver_stride = mpp_enc_ver_stride(height_);

    MppEncCfg enc_cfg = nullptr;
    mpp_enc_cfg_init(&enc_cfg);

    // 获取当前配置
    mpi_->control(ctx_, MPP_ENC_GET_CFG, enc_cfg);

    mpp_enc_cfg_set_s32(enc_cfg, "prep:width",      width_);
    mpp_enc_cfg_set_s32(enc_cfg, "prep:height",     height_);
    mpp_enc_cfg_set_s32(enc_cfg, "prep:hor_stride", hor_stride);
    mpp_enc_cfg_set_s32(enc_cfg, "prep:ver_stride", ver_stride);
    mpp_enc_cfg_set_s32(enc_cfg, "prep:format",     MPP_FMT_YUV420SP);
    mpp_enc_cfg_set_s32(enc_cfg, "prep:change",     MPP_ENC_PREP_CFG_CHANGE_INPUT | 
                                                    MPP_ENC_PREP_CFG_CHANGE_FORMAT);

    MPP_RET ret = mpi_->control(ctx_, MPP_ENC_SET_CFG, enc_cfg);
    mpp_enc_cfg_deinit(enc_cfg);

    if (ret != MPP_OK) {
        LOG_ERROR(TAG, "MPP_ENC_SET_CFG (prep) failed: %d", ret);
        return false;
    }

    hor_stride_ = hor_stride;
    ver_stride_ = ver_stride;

    LOG_DEBUG(TAG, "prep_cfg: %dx%d stride=%dx%d",
              width_, height_, hor_stride, ver_stride);
    return true;
}

bool MppEncoder::configure_rc(const Config &cfg) {
    MppEncCfg enc_cfg = nullptr;
    mpp_enc_cfg_init(&enc_cfg);

    mpi_->control(ctx_, MPP_ENC_GET_CFG, enc_cfg);

    // Rate Control
    mpp_enc_cfg_set_s32(enc_cfg, "rc:mode",       MPP_ENC_RC_MODE_CBR);
    mpp_enc_cfg_set_s32(enc_cfg, "rc:bps_target", cfg.encode_bitrate);
    mpp_enc_cfg_set_s32(enc_cfg, "rc:bps_max",    cfg.encode_bitrate * 17 / 16);
    mpp_enc_cfg_set_s32(enc_cfg, "rc:bps_min",    cfg.encode_bitrate * 15 / 16);
    mpp_enc_cfg_set_s32(enc_cfg, "rc:fps_in_num", cfg.fps);
    mpp_enc_cfg_set_s32(enc_cfg, "rc:fps_in_den", 1);
    mpp_enc_cfg_set_s32(enc_cfg, "rc:fps_out_num",cfg.fps);
    mpp_enc_cfg_set_s32(enc_cfg, "rc:fps_out_den",1);
    mpp_enc_cfg_set_s32(enc_cfg, "rc:gop",        cfg.encode_gop);

    // Codec Spec (H.264)
    mpp_enc_cfg_set_s32(enc_cfg, "h264:profile",  100); // High Profile
    mpp_enc_cfg_set_s32(enc_cfg, "h264:level",    51);  // 5.1
    mpp_enc_cfg_set_s32(enc_cfg, "h264:cabac_en", 1);
    mpp_enc_cfg_set_s32(enc_cfg, "h264:trans8x8", 1);

    // 设置变更标志位，否则配置不会生效
    mpp_enc_cfg_set_s32(enc_cfg, "rc:change",       MPP_ENC_RC_CFG_CHANGE_ALL);
    mpp_enc_cfg_set_s32(enc_cfg, "h264:change",     MPP_ENC_H264_CFG_CHANGE_PROFILE |
                                                    MPP_ENC_H264_CFG_CHANGE_LEVEL   |
                                                    MPP_ENC_H264_CFG_CHANGE_ENTROPY |
                                                    MPP_ENC_H264_CFG_CHANGE_TRANS_8x8);

    MPP_RET ret = mpi_->control(ctx_, MPP_ENC_SET_CFG, enc_cfg);
    mpp_enc_cfg_deinit(enc_cfg);

    if (ret != MPP_OK) {
        LOG_ERROR(TAG, "MPP_ENC_SET_CFG (rc/codec) failed: %d", ret);
        return false;
    }
    return true;
}

void MppEncoder::destroy() {
    if (ctx_) {
        mpp_destroy(ctx_);
        ctx_ = nullptr;
        mpi_ = nullptr;
    }
    if (out_buf_group_) {
        mpp_buffer_group_put(out_buf_group_);
        out_buf_group_ = nullptr;
    }
    inited_ = false;
}

bool MppEncoder::reconfigure_fps(int new_fps) {
    if (!inited_ || new_fps <= 0 || new_fps == fps_) return false;

    MppEncCfg enc_cfg = nullptr;
    mpp_enc_cfg_init(&enc_cfg);
    mpi_->control(ctx_, MPP_ENC_GET_CFG, enc_cfg);

    mpp_enc_cfg_set_s32(enc_cfg, "rc:fps_in_num",  new_fps);
    mpp_enc_cfg_set_s32(enc_cfg, "rc:fps_in_den",  1);
    mpp_enc_cfg_set_s32(enc_cfg, "rc:fps_out_num", new_fps);
    mpp_enc_cfg_set_s32(enc_cfg, "rc:fps_out_den", 1);
    mpp_enc_cfg_set_s32(enc_cfg, "rc:change",      MPP_ENC_RC_CFG_CHANGE_ALL);

    MPP_RET ret = mpi_->control(ctx_, MPP_ENC_SET_CFG, enc_cfg);
    mpp_enc_cfg_deinit(enc_cfg);

    if (ret == MPP_OK) {
        LOG_INFO(TAG, "Encoder fps reconfigured: %d -> %d", fps_, new_fps);
        fps_ = new_fps;
        return true;
    }
    LOG_WARN(TAG, "Encoder fps reconfigure failed: %d", ret);
    return false;
}

EncodedPacketPtr MppEncoder::encode(int dma_fd, int width, int height,
                                     int hor_stride, int ver_stride,
                                     uint32_t pts) {
    if (!inited_ || dma_fd < 0) return nullptr;

    // 动态分辨率切换：如果输入分辨率与编码器当前设置不符，重新初始化
    if (width != width_ || height != height_) {
        LOG_INFO(TAG, "Resolution change detected: %dx%d -> %dx%d",
                 width_, height_, width, height);
        // 保存旧的配置
        Config cfg;
        cfg.output_width  = width;
        cfg.output_height = height;
        cfg.fps           = fps_;
        // 码率和 GOP 等通常保持不变或按比例缩放，这里演示简单重设
        cfg.encode_bitrate = 4000000; // 对应 config.h 默认
        cfg.encode_gop     = 60;
        
        destroy();
        if (!init(cfg)) {
            LOG_ERROR(TAG, "Failed to re-init encoder for resolution %dx%d", width, height);
            return nullptr;
        }
    }
    MppFrame mpp_frame = nullptr;
    mpp_frame_init(&mpp_frame);
    mpp_frame_set_width(mpp_frame,      width);
    mpp_frame_set_height(mpp_frame,     height);
    // ！ 必须使用与解码帧/合成帧完全一致的步长，否则编码器内存越界
    mpp_frame_set_hor_stride(mpp_frame, hor_stride);
    mpp_frame_set_ver_stride(mpp_frame, ver_stride);
    mpp_frame_set_fmt(mpp_frame,        MPP_FMT_YUV420SP);
    mpp_frame_set_pts(mpp_frame,        pts);

    // 包装 DMA-BUF fd 为 MppBuffer（引用外部 fd，不拷贝数据）
    MppBufferInfo buf_info{};
    buf_info.type  = MPP_BUFFER_TYPE_DRM;
    buf_info.fd    = dma_fd;
    // size 必须与分配时一致（使用对齐步长计算）
    buf_info.size  = static_cast<size_t>(hor_stride) * ver_stride * 3 / 2;
    buf_info.index = 0;

    MppBuffer input_buf = nullptr;
    mpp_buffer_import_with_tag(nullptr, &buf_info, &input_buf, "enc_input", __func__);
    mpp_frame_set_buffer(mpp_frame, input_buf);
    mpp_buffer_put(input_buf); // frame 已引用，这里减一次引用

    MppPacket out_pkt = nullptr;
    // 不再手动分配 out_buf，让 MPP 内部分配并返回
    // mpp_packet_init_with_buffer(&out_pkt, out_buf); 

    MPP_RET ret = mpi_->encode_put_frame(ctx_, mpp_frame);
    mpp_frame_deinit(&mpp_frame);
    if (ret != MPP_OK) {
        LOG_WARN(TAG, "encode_put_frame failed: %d", ret);
        return nullptr;
    }

    ret = mpi_->encode_get_packet(ctx_, &out_pkt);
    if (ret != MPP_OK || !out_pkt) {
        return nullptr;
    }

    void  *data = mpp_packet_get_data(out_pkt);
    size_t len  = mpp_packet_get_length(out_pkt);

    if (len == 0) {
        mpp_packet_deinit(&out_pkt);
        return nullptr;
    }

    bool   key  = (mpp_packet_get_flag(out_pkt) & MPP_PACKET_FLAG_INTRA) != 0;

    auto encoded = std::make_shared<EncodedPacket>();
    encoded->data.assign(static_cast<uint8_t *>(data),
                          static_cast<uint8_t *>(data) + len);
    
    // 使用编码器输出包自带的 PTS（由硬件透传，能完美解决内容与时戳错位导致的晃动）
    encoded->pts          = static_cast<uint32_t>(mpp_packet_get_pts(out_pkt));
    encoded->dts          = static_cast<uint32_t>(mpp_packet_get_dts(out_pkt));
    encoded->is_key_frame = key;

    mpp_packet_deinit(&out_pkt);
    encode_count_.fetch_add(1, std::memory_order_relaxed);
    return encoded;
}


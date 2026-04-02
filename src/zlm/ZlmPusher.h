#pragma once

#include "../common/Types.h"
#include "../common/Config.h"
#include <atomic>
#include <string>

// ZLMediaKit C API
#include <mk_mediakit.h>

/**
 * ZLMediaKit RTMP 推流模块（mk_media 注入模式）
 *
 * 通过 mk_media_input_h264() 将 MPP 编码后的 H.264 数据注入 ZLMediaKit，
 * ZLMediaKit 自动对外提供 RTMP/RTSP/HLS/HTTP-FLV/WebRTC 多协议访问。
 *
 * 输出地址（RK3588 本机作为流媒体服务器）：
 *   RTMP:      rtmp://<ip>/live/yolo_stream
 *   HTTP-FLV:  http://<ip>/live/yolo_stream.live.flv
 *   HLS:       http://<ip>/live/yolo_stream/hls.m3u8
 *   RTSP:      rtsp://<ip>/live/yolo_stream
 */
class ZlmPusher {
public:
    ZlmPusher();
    ~ZlmPusher();

    ZlmPusher(const ZlmPusher &) = delete;
    ZlmPusher &operator=(const ZlmPusher &) = delete;

    // stream_name 若非空则覆盖cfg.output_stream(多路独立模式使用)
    bool start(const Config &cfg, const std::string &stream_name = "");
    void stop();

    // fps 自动检测后重建 media source，使流元数据与实际帧率一致
    bool update_fps(int new_fps);

    // 注入一帧编码数据（在编码线程中调用，线程安全）
    void push(const EncodedPacket &pkt);
    void push(EncodedPacketPtr pkt);

    uint64_t pushed_frames() const { return push_count_.load(); }
    int  current_fps() const { return fps_; }

private:
    bool init_media_source();

    mk_media              media_{nullptr};
    std::atomic<bool>     started_{false};
    std::atomic<uint64_t> push_count_{0};
    int                   width_{0};
    int                   height_{0};
    int                   fps_{30};
    int                   bitrate_{4000000};
    std::string           app_;
    std::string           stream_name_;
};


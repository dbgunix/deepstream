#pragma once

#include "../common/Types.h"
#include "../common/Config.h"
#include <string>
#include <functional>
#include <atomic>

// ZLMediaKit C API
#include <mk_mediakit.h>

/**
 * ZLMediaKit RTSP/RTMP 拉流模块
 *
 * 通过 mk_player 异步回调获取 H.264 NALU 数据，
 * 将数据包交给外部注册的回调函数（通常是 Pipeline 将其放入解码队列）。
 *
 * 生命周期：
 *   ZlmPuller puller;
 *   puller.set_on_nalu([](NaluPacket pkt){ ... });
 *   puller.start(config);
 *   ...
 *   puller.stop();
 */
class ZlmPuller {
public:
    // H.264 NALU 数据到达时的回调（在 ZLMediaKit 内部 IO 线程调用，需快速返回）
    using NaluCallback = std::function<void(NaluPacket)>;

    // 连接状态变更回调
    using StatusCallback = std::function<void(bool connected, const std::string &msg)>;

    ZlmPuller();
    ~ZlmPuller();

    // 禁止拷贝
    ZlmPuller(const ZlmPuller &) = delete;
    ZlmPuller &operator=(const ZlmPuller &) = delete;

    void set_on_nalu(NaluCallback cb)     { nalu_cb_   = std::move(cb); }
    void set_on_status(StatusCallback cb) { status_cb_ = std::move(cb); }

    // url 参数覆盖 cfg.input_url，用于多路流场景
    bool start(const Config &cfg, const std::string &url = "");
    void stop();

    bool is_connected() const { return connected_.load(); }
    uint64_t pulled_frames()  const { return pull_count_.load(); }

private:
    // ZLMediaKit 回调（静态函数，通过 user_data 路由到实例）
    static void on_play_result(void *user_data, int err_code, const char *err_msg, mk_track tracks[], int track_count);
    static void on_shutdown(void *user_data, int err_code, const char *err_msg, mk_track tracks[], int track_count);
    static void on_frame(void *user_data, mk_frame frame);

    mk_player       player_{nullptr};
    NaluCallback    nalu_cb_;
    StatusCallback  status_cb_;
    std::atomic<bool>     connected_{false};
    std::atomic<uint64_t> pull_count_{0};
    std::string     url_;
};

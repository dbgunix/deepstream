#include "ZlmPusher.h"
#include "../common/Logger.h"

static constexpr const char *TAG = "ZlmPusher";

// ZLMediaKit 视频编码类型
static constexpr int ZLM_CODEC_H264 = 0;

ZlmPusher::ZlmPusher() = default;

ZlmPusher::~ZlmPusher() {
    stop();
}

bool ZlmPusher::start(const Config &cfg, const std::string &stream_name) {
    width_  = cfg.output_width;
    height_ = cfg.output_height;
    fps_    = cfg.fps;
    const std::string &sname = stream_name.empty() ? cfg.output_stream : stream_name;

    // 初始化 ZLMediaKit 环境（幂等，多次调用安全）
    mk_config zlm_cfg{};
    zlm_cfg.ini_is_path = 1;
    zlm_cfg.ini         = cfg.zlm_ini_path.c_str();
    zlm_cfg.log_level   = cfg.log_level;
    mk_env_init(&zlm_cfg);

    // ZLM Server 已在 OutputManager::init 中全局启动，此处无需重复启动
    LOG_INFO(TAG, "ZLMediaKit pusher initialized for stream: %s", stream_name.c_str());

    // 创建媒体源
    media_ = mk_media_create(
        "__defaultVhost__",
        cfg.output_app.c_str(),
        sname.c_str(),
        0,  // duration (0=live stream)
        0,  // enable_hls
        0   // enable_mp4
    );
    if (!media_) {
        LOG_ERROR(TAG, "mk_media_create() failed");
        return false;
    }

    mk_media_init_video(media_, ZLM_CODEC_H264,
                        cfg.output_width, cfg.output_height,
                        cfg.fps, cfg.encode_bitrate);
    mk_media_init_complete(media_);
    started_.store(true);

    LOG_INFO(TAG, "Push streams (stream=%s):", sname.c_str());
    LOG_INFO(TAG, "  RTMP:     rtmp://localhost:%d/%s/%s",
             cfg.zlm_rtmp_port, cfg.output_app.c_str(), sname.c_str());
    LOG_INFO(TAG, "  HTTP-FLV: http://localhost:%d/%s/%s.live.flv",
             cfg.zlm_http_port, cfg.output_app.c_str(), sname.c_str());
    LOG_INFO(TAG, "  HLS:      http://localhost:%d/%s/%s/hls.m3u8",
             cfg.zlm_http_port, cfg.output_app.c_str(), sname.c_str());
    LOG_INFO(TAG, "  RTSP:     rtsp://localhost:%d/%s/%s",
             cfg.zlm_rtsp_port, cfg.output_app.c_str(), sname.c_str());
    return true;
}

void ZlmPusher::stop() {
    started_.store(false);
    if (media_) {
        mk_media_release(media_);
        media_ = nullptr;
    }
    LOG_INFO(TAG, "Stopped (total pushed: %llu frames)",
             static_cast<unsigned long long>(push_count_.load()));
}

void ZlmPusher::push(const EncodedPacket &pkt) {
    if (!started_.load() || !media_) return;
    if (pkt.data.empty()) return;

    mk_media_input_h264(
        media_,
        pkt.data.data(),
        static_cast<int>(pkt.data.size()),
        static_cast<uint32_t>(pkt.dts),
        static_cast<uint32_t>(pkt.pts)
    );
    push_count_.fetch_add(1, std::memory_order_relaxed);
}

void ZlmPusher::push(EncodedPacketPtr pkt) {
    if (pkt) push(*pkt);
}

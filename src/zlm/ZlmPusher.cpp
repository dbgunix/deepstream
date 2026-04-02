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
    width_       = cfg.output_width;
    height_      = cfg.output_height;
    fps_         = cfg.fps;
    bitrate_     = cfg.encode_bitrate;
    app_         = cfg.output_app;
    stream_name_ = stream_name.empty() ? cfg.output_stream : stream_name;

    mk_config zlm_cfg{};
    zlm_cfg.ini_is_path = 1;
    zlm_cfg.ini         = cfg.zlm_ini_path.c_str();
    zlm_cfg.log_level   = cfg.log_level;
    mk_env_init(&zlm_cfg);

    if (!init_media_source()) return false;

    LOG_INFO(TAG, "Push streams (stream=%s):", stream_name_.c_str());
    LOG_INFO(TAG, "  RTMP:     rtmp://localhost:%d/%s/%s",
             cfg.zlm_rtmp_port, app_.c_str(), stream_name_.c_str());
    LOG_INFO(TAG, "  HTTP-FLV: http://localhost:%d/%s/%s.live.flv",
             cfg.zlm_http_port, app_.c_str(), stream_name_.c_str());
    LOG_INFO(TAG, "  HLS:      http://localhost:%d/%s/%s/hls.m3u8",
             cfg.zlm_http_port, app_.c_str(), stream_name_.c_str());
    LOG_INFO(TAG, "  RTSP:     rtsp://localhost:%d/%s/%s",
             cfg.zlm_rtsp_port, app_.c_str(), stream_name_.c_str());
    return true;
}

bool ZlmPusher::init_media_source() {
    if (media_) {
        mk_media_release(media_);
        media_ = nullptr;
    }

    media_ = mk_media_create(
        "__defaultVhost__", app_.c_str(), stream_name_.c_str(),
        0, 0, 0);
    if (!media_) {
        LOG_ERROR(TAG, "mk_media_create() failed");
        return false;
    }

    mk_media_init_video(media_, ZLM_CODEC_H264,
                        width_, height_, fps_, bitrate_);
    mk_media_init_complete(media_);
    started_.store(true);
    return true;
}

bool ZlmPusher::update_fps(int new_fps) {
    if (new_fps <= 0 || new_fps == fps_) return false;
    LOG_INFO(TAG, "Updating media source fps: %d -> %d (stream=%s)",
             fps_, new_fps, stream_name_.c_str());
    fps_ = new_fps;
    return init_media_source();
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


#include "ZlmPuller.h"
#include "../common/Logger.h"

static constexpr const char *TAG = "ZlmPuller";

ZlmPuller::ZlmPuller() = default;

ZlmPuller::~ZlmPuller() {
    stop();
}

bool ZlmPuller::start(const Config &cfg, const std::string &url) {
    url_ = url.empty() ? cfg.input_url() : url;

    player_ = mk_player_create();
    if (!player_) {
        LOG_ERROR(TAG, "mk_player_create() failed");
        return false;
    }

    // 注册核心回调
    mk_player_set_on_result(player_, on_play_result, this);
    mk_player_set_on_shutdown(player_, on_shutdown, this);

    // 配置拉流参数
    mk_player_set_option(player_, "rtp_type", "0");   // TCP 模式更稳定
    mk_player_set_option(player_, "recv_timeout", "10000"); // 10s 超时

    LOG_INFO(TAG, "Start pulling: %s", url_.c_str());
    mk_player_play(player_, url_.c_str());
    return true;
}

void ZlmPuller::stop() {
    if (player_) {
        mk_player_release(player_);
        player_ = nullptr;
    }
    connected_.store(false);
    LOG_INFO(TAG, "Stopped");
}

// ─────────────────────────────────────────────────────────────────────────────
// ZLMediaKit 回调实现
// ─────────────────────────────────────────────────────────────────────────────

void ZlmPuller::on_play_result(void *user_data, int err_code, const char *err_msg, mk_track tracks[], int track_count) {
    auto *self = static_cast<ZlmPuller *>(user_data);
    if (err_code == 0) {
        self->connected_.store(true);
        LOG_INFO(TAG, "Connected to: %s", self->url_.c_str());

        // 遍历 track，为视频轨注册数据回调
        for (int i = 0; i < track_count; ++i) {
            if (mk_track_is_video(tracks[i])) {
                mk_track_add_delegate(tracks[i], on_frame, self);
                LOG_INFO(TAG, "Track delegate added for video codec: %s", mk_track_codec_name(tracks[i]));
            }
        }

        if (self->status_cb_) self->status_cb_(true, "connected");
    } else {
        self->connected_.store(false);
        LOG_WARN(TAG, "Play failed [%d]: %s", err_code, err_msg ? err_msg : "unknown");
        if (self->status_cb_) self->status_cb_(false, err_msg ? err_msg : "");
    }
}

void ZlmPuller::on_frame(void *user_data, mk_frame frame) {
    auto *self = static_cast<ZlmPuller *>(user_data);

    // 只处理 H.264
    if (mk_frame_codec_id(frame) != MKCodecH264) {
        return;
    }

    if (!self->nalu_cb_) return;

    size_t len = mk_frame_get_data_size(frame);
    const char *data = mk_frame_get_data(frame);
    if (!data || len == 0) return;

    bool is_key = (mk_frame_get_flags(frame) & MK_FRAME_FLAG_IS_KEY) != 0;

    self->pull_count_.fetch_add(1, std::memory_order_relaxed);
    
    // NaluPacket 的构造函数会拷贝数据
    self->nalu_cb_(NaluPacket(data, len, 
                               static_cast<uint32_t>(mk_frame_get_dts(frame)), 
                               static_cast<uint32_t>(mk_frame_get_pts(frame)), 
                               is_key));
}

void ZlmPuller::on_shutdown(void *user_data, int err_code, const char *err_msg, mk_track tracks[], int track_count) {
    auto *self = static_cast<ZlmPuller *>(user_data);
    self->connected_.store(false);
    LOG_WARN(TAG, "Stream shutdown [%d]: %s — ZLMediaKit will auto-reconnect",
             err_code, err_msg ? err_msg : "");
    if (self->status_cb_) self->status_cb_(false, err_msg ? err_msg : "shutdown");
}

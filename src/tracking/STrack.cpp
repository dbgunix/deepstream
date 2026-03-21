#include "STrack.h"
#include <cstring>

std::atomic<int> STrack::_id_cnt{0};

int STrack::next_id() {
    return _id_cnt.fetch_add(1, std::memory_order_relaxed) + 1;
}

STrack::STrack(float tlwh_in[4], float score_in, int label_in)
    : score(score_in), label(label_in) {
    memcpy(_tlwh_init, tlwh_in, sizeof(_tlwh_init));
    memcpy(tlwh, tlwh_in, sizeof(tlwh));
    tlbr[0] = tlwh[0];
    tlbr[1] = tlwh[1];
    tlbr[2] = tlwh[0] + tlwh[2];
    tlbr[3] = tlwh[1] + tlwh[3];
}

void STrack::tlwh_to_xyah(const float t[4], float xyah[4]) {
    xyah[0] = t[0] + t[2] * 0.5f;
    xyah[1] = t[1] + t[3] * 0.5f;
    xyah[2] = (t[3] > 1e-4f) ? (t[2] / t[3]) : 1.f;
    xyah[3] = t[3];
}

void STrack::update_pos() {
    if (state == TrackState::New) {
        memcpy(tlwh, _tlwh_init, sizeof(tlwh));
    } else {
        float cx = kf_state.mean[0];
        float cy = kf_state.mean[1];
        float ar = kf_state.mean[2];
        float h  = kf_state.mean[3];
        float w  = ar * h;
        tlwh[0]  = cx - w * 0.5f;
        tlwh[1]  = cy - h * 0.5f;
        tlwh[2]  = w;
        tlwh[3]  = h;
    }
    tlbr[0] = tlwh[0];
    tlbr[1] = tlwh[1];
    tlbr[2] = tlwh[0] + tlwh[2];
    tlbr[3] = tlwh[1] + tlwh[3];
}

void STrack::activate(const byte_kalman::KalmanFilter &kf, int fid) {
    kf_        = kf;
    track_id   = next_id();

    float xyah[4];
    tlwh_to_xyah(_tlwh_init, xyah);
    kf_state = kf_.initiate(xyah);
    update_pos();

    tracklet_len = 0;
    state        = TrackState::Tracked;
    is_activated = true; // 强制首次高分检测立即激活，防止因跳帧或启动晚导致的轨迹不输出和被剔除
    frame_id     = fid;
    start_frame  = fid;
}

void STrack::re_activate(const STrack &new_track, int fid, bool new_id) {
    float xyah[4];
    tlwh_to_xyah(new_track.tlwh, xyah);
    kf_.update(kf_state, xyah);
    update_pos();

    tracklet_len = 0;
    state        = TrackState::Tracked;
    is_activated = true;
    frame_id     = fid;
    score        = new_track.score;
    if (new_id) track_id = next_id();
}

void STrack::update(const STrack &new_track, int fid) {
    frame_id = fid;
    tracklet_len++;

    float xyah[4];
    tlwh_to_xyah(new_track.tlwh, xyah);
    kf_.update(kf_state, xyah);
    update_pos();

    state        = TrackState::Tracked;
    is_activated = true;
    score        = new_track.score;
}

void STrack::multi_predict(std::vector<STrack *> &tracks) {
    for (auto *t : tracks) {
        if (t->state != TrackState::Tracked) {
            t->kf_state.mean[7] = 0.f;  // 抑制 lost 轨迹速度分量
        }
        t->kf_.predict(t->kf_state);
        t->update_pos();
    }
}

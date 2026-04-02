#include "ByteTracker.h"
#include "Lapjv.h"

#include <algorithm>
#include <cstring>
#include <cassert>
#include <cmath>
#include <unordered_set>
#include "../common/Logger.h"

ByteTracker::ByteTracker(int fps, int track_buffer,
                         float track_thresh, float high_thresh, float match_thresh)
    : track_thresh_(track_thresh)
    , high_thresh_(high_thresh)
    , match_thresh_(match_thresh)
    , max_time_lost_(static_cast<int>(fps / 30.0f * track_buffer))
    , track_buffer_(track_buffer)
    , frame_id_(0)
{}

void ByteTracker::reconfigure_fps(int new_fps) {
    max_time_lost_ = static_cast<int>(new_fps / 30.0f * track_buffer_);
}

// ─────────────────────────────────────────────────────────────────────────────
// IoU 计算（两 tlbr 框）
// ─────────────────────────────────────────────────────────────────────────────
float ByteTracker::iou(const float a[4], const float b[4]) {
    float ix1 = std::max(a[0], b[0]);
    float iy1 = std::max(a[1], b[1]);
    float ix2 = std::min(a[2], b[2]);
    float iy2 = std::min(a[3], b[3]);
    float inter_w = ix2 - ix1;
    float inter_h = iy2 - iy1;
    if (inter_w <= 0.f || inter_h <= 0.f) return 0.f;
    float inter = inter_w * inter_h;
    float area_a = (a[2]-a[0]) * (a[3]-a[1]);
    float area_b = (b[2]-b[0]) * (b[3]-b[1]);
    float uni = area_a + area_b - inter;
    return (uni > 1e-6f) ? (inter / uni) : 0.f;
}

void ByteTracker::iou_distance(const std::vector<STrack *> &a,
                               const std::vector<STrack *> &b,
                               std::vector<std::vector<float>> &dist) {
    dist.clear();
    if (a.empty() || b.empty()) return;

    dist.resize(a.size());
    for (size_t i = 0; i < a.size(); ++i) {
        dist[i].resize(b.size());
        for (size_t j = 0; j < b.size(); ++j) {
            dist[i][j] = 1.f - iou(a[i]->tlbr, b[j]->tlbr);
        }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// LAPJV 线性分配（代价矩阵补方形，阈值剪枝）
// ─────────────────────────────────────────────────────────────────────────────
void ByteTracker::linear_assignment(
    int na, int nb,
    const std::vector<std::vector<float>> &cost,
    float thresh,
    std::vector<std::pair<int, int>> &matches,
    std::vector<int> &unmatched_a,
    std::vector<int> &unmatched_b)
{
    matches.clear(); unmatched_a.clear(); unmatched_b.clear();

    if (na == 0 || nb == 0) {
        for (int i = 0; i < na; i++) unmatched_a.push_back(i);
        for (int j = 0; j < nb; j++) unmatched_b.push_back(j);
        return;
    }

    // 补方阵：大代价填 LAPJV_LARGE
    int n = std::max(na, nb);
    std::vector<std::vector<float>> sq(n, std::vector<float>(n, LAPJV_LARGE));
    for (int i = 0; i < na; i++)
        for (int j = 0; j < nb; j++)
            sq[i][j] = cost[i][j];

    // 构建 cost_t** （行指针数组）
    std::vector<cost_t *> cost_ptrs(n);
    for (int i = 0; i < n; i++) cost_ptrs[i] = sq[i].data();

    std::vector<int_t> rowsol(n), colsol(n);
    lapjv_internal(static_cast<uint_t>(n), cost_ptrs.data(),
                   rowsol.data(), colsol.data());

    // 解析分配结果
    for (int i = 0; i < na; i++) {
        int j = rowsol[i];
        if (j < nb && sq[i][j] <= thresh)
            matches.push_back({i, j});
        else
            unmatched_a.push_back(i);
    }
    for (int j = 0; j < nb; j++) {
        int i = colsol[j];
        if (i < 0 || i >= na || sq[i][j] > thresh)
            unmatched_b.push_back(j);
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// 将 DetectBox 转为临时 STrack（score 直接用于 ByteTrack 分拣）
// ─────────────────────────────────────────────────────────────────────────────
std::vector<std::unique_ptr<STrack>>
ByteTracker::dets_to_stracks(const std::vector<DetectBox> &dets) {
    std::vector<std::unique_ptr<STrack>> out;
    out.reserve(dets.size());
    for (const auto &d : dets) {
        float tw = d.x2 - d.x1;
        float th = d.y2 - d.y1;
        if (tw <= 0.f || th <= 0.f) continue;
        float tlwh[4] = { d.x1, d.y1, tw, th };
        out.push_back(std::make_unique<STrack>(tlwh, d.score, d.class_id));
    }
    return out;
}

// ─────────────────────────────────────────────────────────────────────────────
// 列表合并/差集（按 track_id 操作）
// ─────────────────────────────────────────────────────────────────────────────
void ByteTracker::joint_stracks(std::vector<STrack *> &a,
                                  const std::vector<STrack *> &b,
                                  std::vector<STrack *> &out) {
    if (&b == &out) {
        std::vector<STrack*> b_copy = b;
        return joint_stracks(a, b_copy, out);
    }
    
    std::unordered_set<int> ids;
    out.clear();
    for (auto *t : a) { ids.insert(t->track_id); out.push_back(t); }
    for (auto *t : b) {
        if (ids.find(t->track_id) == ids.end()) {
            ids.insert(t->track_id);
            out.push_back(t);
        }
    }
}

void ByteTracker::sub_stracks(std::vector<STrack *> &a,
                                const std::vector<STrack *> &b,
                                std::vector<STrack *> &out) {
    std::unordered_set<int> b_ids;
    for (auto *t : b) b_ids.insert(t->track_id);
    out.clear();
    for (auto *t : a)
        if (b_ids.find(t->track_id) == b_ids.end())
            out.push_back(t);
}

// ─────────────────────────────────────────────────────────────────────────────
// 跳帧模式：只做 Kalman 预测
// ─────────────────────────────────────────────────────────────────────────────
void ByteTracker::predict_only() {
    frame_id_++;
    auto all = raw_ptrs(tracked_stracks_);
    auto lost = raw_ptrs(lost_stracks_);
    for (auto *t : lost) all.push_back(t);
    STrack::multi_predict(all);
}

// ─────────────────────────────────────────────────────────────────────────────
// 主更新流程（ByteTrack 论文算法）
// ─────────────────────────────────────────────────────────────────────────────
std::vector<STrack> ByteTracker::update(const std::vector<DetectBox> &detections,
                                         int frame_id) {
    frame_id_ = frame_id;

    // ── 1. 分拣检测（高分 / 低分）────────────────────────────────────────────
    auto all_dets = dets_to_stracks(detections);
    std::vector<STrack *> high_dets, low_dets;
    for (auto &s : all_dets) {
        if (s->score >= high_thresh_)  high_dets.push_back(s.get());
        else if (s->score >= track_thresh_) low_dets.push_back(s.get());
    }
    
    LOG_DEBUG("ByteTracker", "fid=%d: all_dets=%zu, high_dets=%zu, low_dets=%zu (track_thresh=%.2f, high_thresh=%.2f)",
              frame_id, all_dets.size(), high_dets.size(), low_dets.size(), track_thresh_, high_thresh_);

    // ── 2. 区分未确认与已确认轨迹 ────────────────────────────────────────────
    std::vector<STrack *> unconfirmed_tr, confirmed_tr;
    for (auto &t : tracked_stracks_) {
        if (!t->is_activated) unconfirmed_tr.push_back(t.get());
        else                   confirmed_tr.push_back(t.get());
    }

    // ── 3. Kalman 预测 ────────────────────────────────────────────────────────
    {
        std::vector<STrack *> all_track;
        joint_stracks(confirmed_tr, raw_ptrs(lost_stracks_), all_track);
        for (auto *t : unconfirmed_tr) all_track.push_back(t);
        STrack::multi_predict(all_track);
    }

    // ── 4. 第一轮分配：已确认轨迹与丢失轨迹 ↔ 高分检测（IoU）──────────────────
    std::vector<STrack *> strack_pool;
    joint_stracks(confirmed_tr, raw_ptrs(lost_stracks_), strack_pool);

    std::vector<std::vector<float>> dists1;
    iou_distance(strack_pool, high_dets, dists1);

    std::vector<std::pair<int,int>> matches1;
    std::vector<int> r_tracked1, r_dets1;
    // match_thresh_ 在 ByteTrack 原作中是距离阈值上限 (Cost <= thresh)，即默认 0.8 表示 IoU >= 0.2 才认为是同一个物体
    linear_assignment(strack_pool.size(), high_dets.size(), dists1, match_thresh_, matches1, r_tracked1, r_dets1);

    std::vector<STrack *> activated, refind;
    for (auto [ti, di] : matches1) {
        auto *t = strack_pool[ti];
        auto *d = high_dets[di];
        if (t->state == TrackState::Tracked) { t->update(*d, frame_id); activated.push_back(t); }
        else                                 { t->re_activate(*d, frame_id); refind.push_back(t); }
    }

    // ── 5. 第二轮分配：剩余已确认 + 丢失轨迹 ↔ 低分检测（IoU 0.5）────────────
    std::vector<STrack *> r_tracked1_tracks;
    for (int i : r_tracked1) {
        if (strack_pool[i]->state == TrackState::Tracked) {
            r_tracked1_tracks.push_back(strack_pool[i]);
        }
    }

    std::vector<STrack *> second_assoc_tracks;
    for (int i : r_tracked1) {
        if (strack_pool[i]->state == TrackState::Lost) {
            second_assoc_tracks.push_back(strack_pool[i]);
        }
    }
    joint_stracks(r_tracked1_tracks, second_assoc_tracks, second_assoc_tracks);

    std::vector<std::vector<float>> dists2;
    iou_distance(second_assoc_tracks, low_dets, dists2);

    std::vector<std::pair<int,int>> matches2;
    std::vector<int> r_tracked2, r_dets2;
    linear_assignment(second_assoc_tracks.size(), low_dets.size(), dists2, kSecondMatchThresh, matches2, r_tracked2, r_dets2);

    for (auto [ti, di] : matches2) {
        auto *t = second_assoc_tracks[ti];
        auto *d = low_dets[di];
        if (t->state == TrackState::Tracked) { t->update(*d, frame_id); activated.push_back(t); }
        else                                  { t->re_activate(*d, frame_id); refind.push_back(t); }
    }

    // ── 6. 剩余已确认轨迹→丢失 ───────────────────────────────────────────────
    std::vector<STrack *> lost_now;
    for (int i : r_tracked2) {
        auto *t = second_assoc_tracks[i];
        if (t->state != TrackState::Lost) { t->mark_lost(); lost_now.push_back(t); }
    }

    // ── 7. 未确认轨迹 ↔ 剩余高分检测（IoU 0.7）──────────────────────────────
    std::vector<STrack *> r_dets1_tracks;
    for (int i : r_dets1) r_dets1_tracks.push_back(high_dets[i]);

    std::vector<std::vector<float>> dists3;
    iou_distance(unconfirmed_tr, r_dets1_tracks, dists3);

    std::vector<std::pair<int,int>> matches3;
    std::vector<int> r_unconf, r_dets3;
    linear_assignment(unconfirmed_tr.size(), r_dets1_tracks.size(), dists3, kUnconfirmedMatchThresh, matches3, r_unconf, r_dets3);

    for (auto [ti, di] : matches3) {
        auto *t = unconfirmed_tr[ti];
        auto *d = r_dets1_tracks[di];
        t->update(*d, frame_id);
        activated.push_back(t);
    }
    for (int i : r_unconf) {
        unconfirmed_tr[i]->mark_removed();
    }

    // ── 8. 初始化新轨迹 ───────────────────────────────────────────────────────
    for (int i : r_dets3) {
        auto *d = r_dets1_tracks[i];
        if (d->score >= high_thresh_) {  // should be high_thresh_, not track_thresh_
            d->activate(kf_, frame_id);
            activated.push_back(d);
            LOG_DEBUG("ByteTracker", "fid=%d: activated new track %d", frame_id, d->track_id);
        } else {
            LOG_DEBUG("ByteTracker", "fid=%d: skipped new track due to score %.2f < %.2f", frame_id, d->score, high_thresh_);
        }
    }

    // ── 9. 更新丢失/删除列表（超时剪枝） ─────────────────────────────────────
    // 原逻辑仅检查 lost_now (新丢失)，会导致历史丢失轨迹被漏掉形成 Leak
    for (auto &t : lost_stracks_) {
        if (frame_id - t->end_frame() > max_time_lost_) {
            t->mark_removed();
        }
    }
    for (auto *t : lost_now) {
        if (frame_id - t->end_frame() > max_time_lost_) {
            t->mark_removed();
        }
    }

    // ── 10. 重建轨迹池 ───────────────────────────────────────────────────────
    // 按各轨迹对象当前 state 重新分组
    {
        std::vector<std::unique_ptr<STrack>> new_tracked, new_lost, new_removed;

        // 重新分类现有已跟踪轨迹（状态可能已在本帧算法中改变）
        for (auto &t : tracked_stracks_) {
            switch (t->state) {
            case TrackState::Removed: new_removed.push_back(std::move(t)); break;
            case TrackState::Lost:    new_lost.push_back(std::move(t));    break;
            default:                  new_tracked.push_back(std::move(t)); break;
            }
        }
        // 重新分类已丢失轨迹（可能被重新激活或超时删除）
        for (auto &t : lost_stracks_) {
            if (t->state == TrackState::Removed) new_removed.push_back(std::move(t));
            else if (t->state == TrackState::Tracked) new_tracked.push_back(std::move(t));
            else                                       new_lost.push_back(std::move(t));
        }
        // 将历史 removed 列表续接（限制大小）
        for (auto &t : removed_stracks_)
            new_removed.push_back(std::move(t));

        // 将 all_dets 中新激活的轨迹（step 8 通过 activate 创建）纳入池
        // 新轨迹 state=Tracked，is_activated 在 fid==1 时为 true，其余为 false
        // 无论如何都要保留在 tracked 池中（下帧作为 unconfirmed 处理）
        for (auto &t : all_dets) {
            if (t && t->state == TrackState::Tracked) {
                LOG_DEBUG("ByteTracker", "fid=%d: moving track_id=%d to new_tracked", frame_id, t->track_id);
                new_tracked.push_back(std::move(t));
            } else if (t) {
                // LOG_DEBUG("ByteTracker", "fid=%d: dropping track (state=%d)", frame_id, (int)t->state);
            }
        }

        tracked_stracks_  = std::move(new_tracked);
        lost_stracks_     = std::move(new_lost);
        removed_stracks_  = std::move(new_removed);

        // 限制 removed 列表大小，防止内存持续增长
        if (static_cast<int>(removed_stracks_.size()) > kMaxRemovedTracks)
            removed_stracks_.erase(removed_stracks_.begin(),
                                   removed_stracks_.begin() + kRemovedPruneCount);
    }

    // ── 11. 构建输出（仅返回已激活的 Tracked 轨迹）──────────────────────────
    output_stracks_.clear();
    std::vector<STrack> result;
    for (auto &t : tracked_stracks_) {
        if (t->is_activated) {
            output_stracks_.push_back(t.get());
            result.push_back(*t);
        }
    }
    
    LOG_DEBUG("ByteTracker", "fid=%d: return %zu tracks. pool: tracked=%zu, lost=%zu, removed=%zu",
              frame_id, result.size(), tracked_stracks_.size(), lost_stracks_.size(), removed_stracks_.size());
              
    return result;
}


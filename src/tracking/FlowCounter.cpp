#include "FlowCounter.h"
#include "common/Logger.h"
#include <cmath>
#include <sstream>

// ─────────────────────────────────────────────────────────────────────────────
// 内部工具
// ─────────────────────────────────────────────────────────────────────────────
float FlowCounter::cross_sign(float px, float py, float lx1, float ly1,
                              float lx2, float ly2) {
  return (lx2 - lx1) * (py - ly1) - (ly2 - ly1) * (px - lx1);
}

bool FlowCounter::point_in_polygon(float px, float py,
                                    const std::vector<std::pair<float,float>> &verts) {
  // 射线法：从 (px,py) 向右发射水平射线，统计与多边形边的交点数，奇数=内部
  bool inside = false;
  int n = static_cast<int>(verts.size());
  for (int i = 0, j = n - 1; i < n; j = i++) {
    float yi = verts[i].second, yj = verts[j].second;
    float xi = verts[i].first,  xj = verts[j].first;
    if ((yi > py) != (yj > py) &&
        px < (xj - xi) * (py - yi) / (yj - yi) + xi) {
      inside = !inside;
    }
  }
  return inside;
}

// ─────────────────────────────────────────────────────────────────────────────
// 配置
// ─────────────────────────────────────────────────────────────────────────────
void FlowCounter::add_line(const Line &line) {
  LineData ld;
  ld.def = line;
  lines_.push_back(ld);
}

void FlowCounter::add_region(const Region &region) {
  if (region.vertices.size() < 3) return;
  RegionData rd;
  rd.def = region;
  regions_.push_back(rd);
}

void FlowCounter::set_frame_size(int w, int h) {
  frame_width_ = w;
  frame_height_ = h;
  history_.clear();
}

// ─────────────────────────────────────────────────────────────────────────────
// 每帧更新
// ─────────────────────────────────────────────────────────────────────────────
void FlowCounter::update(const std::vector<STrack> &tracks, int frame_id,
                          int track_w, int track_h) {
  int n_lines   = static_cast<int>(lines_.size());
  int n_regions = static_cast<int>(regions_.size());
  const float tw = std::max(1.f, static_cast<float>(track_w));
  const float th = std::max(1.f, static_cast<float>(track_h));

  // 每帧重置当前在区活跃计数
  if (n_regions > 0)
    region_active_inside_.assign(n_regions, 0);

  for (const auto &t : tracks) {
    if (!t.is_activated) continue;

    // 全局启发式模式需要积累足够多帧才有意义，绊线/ROI 模式不需要此限制
    if (n_lines == 0 && n_regions == 0 && t.tracklet_len < 2)
      continue;

    float cx = (t.tlwh[0] + t.tlwh[2] * 0.5f) / tw;
    float cy = (t.tlwh[1] + t.tlwh[3] * 0.5f) / th;
    float area = (t.tlwh[2] * t.tlwh[3]) / (tw * th);

    auto it = history_.find(t.track_id);
    if (it == history_.end()) {
      TrackHistory h;
      h.last_seen_frame = frame_id;
      h.first_area = area;
      h.last_area = area;
      h.first_y = cy;
      h.last_y = cy;
      h.label = t.label;

      if (n_lines > 0) {
        h.last_sign.resize(n_lines, 0.f);
        h.last_counted_frame = frame_id - cooldown_ - 1;
        for (int li = 0; li < n_lines; li++) {
          const auto &ld = lines_[li];
          h.last_sign[li] = cross_sign(cx, cy,
              ld.def.x1, ld.def.y1, ld.def.x2, ld.def.y2);
        }
      }
      if (n_regions > 0) {
        h.was_inside.resize(n_regions, false);
        bool in_any = false;
        for (int ri = 0; ri < n_regions; ri++) {
          h.was_inside[ri] = point_in_polygon(cx, cy, regions_[ri].def.vertices);
          if (h.was_inside[ri]) {
            region_active_inside_[ri]++;
            in_any = true;
          }
        }
        h.last_direction = in_any ? 1 : -1;
      }
      history_[t.track_id] = std::move(h);
      continue;
    }

    TrackHistory &h = it->second;
    h.last_seen_frame = frame_id;
    h.last_area = area;
    h.last_y = cy;

    // ── 射线穿越模式（归一化坐标下计算叉积符号变化）──────────────────────
    if (n_lines > 0) {
      for (int li = 0; li < n_lines; li++) {
        const auto &ld = lines_[li];
        float new_sign = cross_sign(cx, cy,
            ld.def.x1, ld.def.y1, ld.def.x2, ld.def.y2);
        float old_sign = h.last_sign[li];

        if ((frame_id - h.last_counted_frame) < cooldown_) {
          h.last_sign[li] = new_sign;
          continue;
        }

        if (old_sign * new_sign < 0.f) {
          auto &cnt = lines_[li].cnt[t.label];
          // old_sign < 0：目标原在线的上方（Y 较小），向下穿越（Y 增大）= IN
          // old_sign > 0：目标原在线的下方（Y 较大），向上穿越（Y 减小）= OUT
          if (old_sign < 0.f) {
            cnt.first++;
            h.last_direction = 1;
          } else {
            cnt.second++;
            h.last_direction = -1;
          }
          h.last_counted_frame = frame_id;

          LOG_DEBUG("FlowCounter",
                    "Line[%s] Track[%d] cls[%d] %s (cx=%.3f cy=%.3f)",
                    ld.def.name.c_str(), t.track_id, t.label,
                    (h.last_direction == 1 ? "IN" : "OUT"), cx, cy);
        }
        h.last_sign[li] = new_sign;
      }
    }

    // ── ROI 区域模式（点在多边形内判断）───────────────────────────────────
    if (n_regions > 0) {
      if (h.was_inside.size() < static_cast<size_t>(n_regions))
        h.was_inside.resize(n_regions, false);

      bool in_any = false;
      for (int ri = 0; ri < n_regions; ri++) {
        bool now_inside = point_in_polygon(cx, cy, regions_[ri].def.vertices);
        bool was = h.was_inside[ri];

        if (now_inside && !was) {
          regions_[ri].cnt[t.label].first++;
          LOG_DEBUG("FlowCounter",
                    "Region[%s] Track[%d] cls[%d] ENTER (cx=%.3f cy=%.3f)",
                    regions_[ri].def.name.c_str(), t.track_id, t.label, cx, cy);
        } else if (!now_inside && was) {
          regions_[ri].cnt[t.label].second++;
          LOG_DEBUG("FlowCounter",
                    "Region[%s] Track[%d] cls[%d] LEAVE (cx=%.3f cy=%.3f)",
                    regions_[ri].def.name.c_str(), t.track_id, t.label, cx, cy);
        }
        h.was_inside[ri] = now_inside;
        if (now_inside) {
          region_active_inside_[ri]++;
          in_any = true;
        }
      }
      // 始终根据当前 inside/outside 状态设置方向（红=区内，绿=区外）
      h.last_direction = in_any ? 1 : -1;
    }

    if (n_lines == 0 && n_regions == 0) {
      // ── 全局模式：面积/位移变化启发式统计（三态：IN / OUT / 中性）
      float area_ratio = (area - h.first_area) / std::max(h.first_area, 1e-6f);
      float y_dist = cy - h.first_y;

      // 每帧持续更新方向（用于 OSD 颜色）
      // 当面积和位移信号矛盾时保持上一帧方向，避免检测噪声导致跳变
      if (t.tracklet_len >= 5) {
        bool sig_in  = (area_ratio > 0.05f) || (y_dist > 0.02f);
        bool sig_out = (area_ratio < -0.05f) || (y_dist < -0.02f);

        if (sig_in && !sig_out) {
          h.last_direction = 1;   // IN：靠近摄像头
        } else if (sig_out && !sig_in) {
          h.last_direction = -1;  // OUT：远离摄像头
        } else if (!sig_in && !sig_out) {
          h.last_direction = 0;   // 中性：基本不动或横向移动
        }
        // sig_in && sig_out：信号矛盾（噪声），保持上一帧方向不变
      }

      // 统计计数只做一次（中性视为 OUT）
      if (!h.counted && t.tracklet_len >= 10) {
        auto &c = global_cnt_[t.label];
        if (h.last_direction == 1) {
          c.first++;
        } else {
          c.second++;
        }
        h.counted = true;

        LOG_DEBUG("FlowCounter",
                  "Global Track[%d] cls[%d] %s (area_ratio=%.3f y_dist=%.3f frames=%d)",
                  t.track_id, t.label,
                  (h.last_direction == 1 ? "IN" : (h.last_direction == -1 ? "OUT" : "NEUTRAL")),
                  area_ratio, y_dist, t.tracklet_len);
      }
    }
  }
}

int FlowCounter::crossing_direction(int track_id) const {
  auto it = history_.find(track_id);
  return (it != history_.end()) ? it->second.last_direction : 0;
}

std::vector<FlowCounter::RegionCount> FlowCounter::region_counts() const {
  std::vector<RegionCount> result;
  for (int ri = 0; ri < static_cast<int>(regions_.size()); ri++) {
    const auto &rd = regions_[ri];
    RegionCount rc;
    rc.region_name = rd.def.name.empty() ? ("R" + std::to_string(ri)) : rd.def.name;
    rc.region_idx = ri;
    rc.by_class = rd.cnt;
    for (auto &[label, p] : rd.cnt) {
      rc.total_in += p.first;
      rc.total_out += p.second;
    }
    // 使用当帧 update() 中统计的活跃在区计数（不含已消失的幽灵轨迹）
    rc.current_inside = (ri < static_cast<int>(region_active_inside_.size()))
                        ? region_active_inside_[ri] : 0;
    result.push_back(rc);
  }
  return result;
}

std::vector<FlowCounter::LineCount> FlowCounter::counts() const {
  std::vector<LineCount> result;

  if (!lines_.empty()) {
    for (int li = 0; li < static_cast<int>(lines_.size()); li++) {
      const auto &ld = lines_[li];
      LineCount lc;
      lc.line_name =
          ld.def.name.empty() ? ("line" + std::to_string(li)) : ld.def.name;
      lc.line_idx = li;
      lc.by_class = ld.cnt;
      for (auto &[label, p] : ld.cnt) {
        lc.total_in += p.first;
        lc.total_out += p.second;
      }
      result.push_back(lc);
    }
  } else if (regions_.empty()) {
    // 全局模式：仅在既没有绊线也没有 ROI 区域时才启用
    LineCount lc;
    lc.line_name = "GlobalPerspective";
    lc.line_idx = 0;
    lc.by_class = global_cnt_;
    for (auto &[label, p] : global_cnt_) {
      lc.total_in += p.first;
      lc.total_out += p.second;
    }
    result.push_back(lc);
  }
  // ROI-only 模式：不返回 line 计数，使用 region_counts() 获取区域数据
  return result;
}

std::string FlowCounter::summary(const std::vector<int> &class_ids) const {
  std::ostringstream ss;

  auto print_map = [&](const std::unordered_map<int, std::pair<int, int>> &m) {
    if (class_ids.empty()) {
      for (auto &[cls, p] : m)
        ss << " [" << cls << "]↑" << p.first << "↓" << p.second;
      if (m.empty())
        ss << " (no data)";
    } else {
      for (int cls : class_ids) {
        auto it = m.find(cls);
        int in = (it != m.end()) ? it->second.first : 0;
        int out = (it != m.end()) ? it->second.second : 0;
        ss << " [" << cls << "]↑" << in << "↓" << out;
      }
    }
  };

  if (!lines_.empty()) {
    for (int li = 0; li < static_cast<int>(lines_.size()); li++) {
      if (li > 0)
        ss << " | ";
      ss << (lines_[li].def.name.empty() ? "L" + std::to_string(li)
                                         : lines_[li].def.name)
         << ":";
      print_map(lines_[li].cnt);
    }
  }
  if (!regions_.empty()) {
    if (!lines_.empty()) ss << " | ";
    for (int ri = 0; ri < static_cast<int>(regions_.size()); ri++) {
      if (ri > 0) ss << " | ";
      ss << (regions_[ri].def.name.empty() ? "R" + std::to_string(ri)
                                           : regions_[ri].def.name)
         << ":";
      print_map(regions_[ri].cnt);
    }
  }
  if (lines_.empty() && regions_.empty()) {
    ss << "Global:";
    print_map(global_cnt_);
  }
  return ss.str();
}

void FlowCounter::reset_counts() {
  for (auto &ld : lines_)
    ld.cnt.clear();
  for (auto &rd : regions_)
    rd.cnt.clear();
  global_cnt_.clear();
}

void FlowCounter::gc(int current_frame, int max_age) {
  for (auto it = history_.begin(); it != history_.end();) {
    const auto &h = it->second;
    if (current_frame - h.last_seen_frame > max_age) {
      // gc() 不再需要处理全局统计，因为现在是在 update() 中实时统计的
      it = history_.erase(it);
    } else {
      ++it;
    }
  }
}


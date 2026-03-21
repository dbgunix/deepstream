#include "FlowCounter.h"
#include "common/Logger.h"
#include <cmath>
#include <sstream>

// ─────────────────────────────────────────────────────────────────────────────
// 内部工具
// ─────────────────────────────────────────────────────────────────────────────
float FlowCounter::cross_sign(float px, float py, float lx1, float ly1,
                              float lx2, float ly2) {
  // 叉积：(L2-L1) × (P-L1) 的 z 分量
  return (lx2 - lx1) * (py - ly1) - (ly2 - ly1) * (px - lx1);
}

// ─────────────────────────────────────────────────────────────────────────────
// 配置
// ─────────────────────────────────────────────────────────────────────────────
void FlowCounter::add_line(const Line &line) {
  LineData ld;
  ld.def = line;
  // 像素坐标延迟到 set_frame_size 时计算
  ld.px1 = line.x1;
  ld.py1 = line.y1;
  ld.px2 = line.x2;
  ld.py2 = line.y2;
  lines_.push_back(ld);
}

void FlowCounter::set_frame_size(int w, int h) {
  frame_width_ = w;
  frame_height_ = h;
  for (auto &ld : lines_) {
    ld.px1 = ld.def.x1 * w;
    ld.py1 = ld.def.y1 * h;
    ld.px2 = ld.def.x2 * w;
    ld.py2 = ld.def.y2 * h;
  }
  // 重新初始化历史（帧尺寸变化时叉积符号失效）
  history_.clear();
}

// ─────────────────────────────────────────────────────────────────────────────
// 每帧更新
// ─────────────────────────────────────────────────────────────────────────────
void FlowCounter::update(const std::vector<STrack> &tracks, int frame_id) {
  int n_lines = static_cast<int>(lines_.size());

  for (const auto &t : tracks) {
    if (!t.is_activated || t.tracklet_len < 2)
      continue;

    // 获取当前框信息
    float area = t.tlwh[2] * t.tlwh[3];
    float cy = t.tlwh[1] + t.tlwh[3] * 0.5f;
    float cx = t.tlwh[0] + t.tlwh[2] * 0.5f;

    // 查找/创建历史记录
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
          h.last_sign[li] = cross_sign(cx, cy, ld.px1, ld.py1, ld.px2, ld.py2);
        }
      }
      history_[t.track_id] = std::move(h);
      continue;
    }

    TrackHistory &h = it->second;
    h.last_seen_frame = frame_id;
    h.last_area = area;
    h.last_y = cy;

    // ── 射线穿越模式 ──────────────────────────────────────────────────────
    if (n_lines > 0) {
      for (int li = 0; li < n_lines; li++) {
        const auto &ld = lines_[li];
        float new_sign = cross_sign(cx, cy, ld.px1, ld.py1, ld.px2, ld.py2);
        float old_sign = h.last_sign[li];

        if ((frame_id - h.last_counted_frame) < cooldown_) {
          h.last_sign[li] = new_sign;
          continue;
        }

        if (old_sign * new_sign < 0.f) {
          auto &cnt = lines_[li].cnt[t.label];
          if (old_sign > 0.f)
            cnt.first++; // 正向 (in)
          else
            cnt.second++; // 反向 (out)
          h.last_counted_frame = frame_id;
        }
        h.last_sign[li] = new_sign;
      }
    } else {
      // ── 全局模式：实时判断物体靠近/远离 (鲁棒版)
      // ────────────────────────────── 如果轨迹存活超过 10
      // 帧，且还没被统计过，我们强制触发一次统计！
      // 不再死等面积变化，因为远距离摄像机或轨迹断裂会导致面积变化极小
      if (!h.counted && t.tracklet_len >= 10) {
        float area_ratio = (area - h.first_area) / std::max(h.first_area, 1.0f);
        float y_dist = (cy - h.first_y) / std::max((float)frame_height_, 1.0f);

        auto &c = global_cnt_[t.label];

        // 判断逻辑：如果车辆在画面中整体往下走（Y增大，远离地平线）或面积变大，我们认为是
        // IN（靠近自己） 否则认为是 OUT（远离）
        bool is_in = (area_ratio > 0.05f) || (y_dist > 0.02f);

        if (is_in) {
          c.first++; // IN
        } else {
          c.second++; // OUT
        }

        h.counted = true; // 标记已统计

        // 打印极其重要的调试日志！能在终端清晰看到具体是哪些目标被统计了
        LOG_DEBUG("FlowCounter",
                  "Global Counted! Track[%d] cls[%d] %s (area_ratio: %.3f, "
                  "y_dist: %.3f, frames: %d)",
                  t.track_id, t.label, (is_in ? "IN " : "OUT"), area_ratio,
                  y_dist, t.tracklet_len);
      }
    }
  }
}

std::vector<FlowCounter::LineCount> FlowCounter::counts() const {
  std::vector<LineCount> result;

  if (!lines_.empty()) {
    // 射线模式：报告每条线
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
  } else {
    // 全局模式：报告整体计数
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
  } else {
    ss << "Global:";
    print_map(global_cnt_);
  }
  return ss.str();
}

void FlowCounter::reset_counts() {
  for (auto &ld : lines_)
    ld.cnt.clear();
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

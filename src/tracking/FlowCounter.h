#pragma once

#include "STrack.h"
#include <unordered_map>
#include <vector>
#include <string>
#include <atomic>

/**
 * 流量计数器（绊线 + ROI 区域两种模式）
 *
 * 模式 1 — 绊线（Line Crossing）：
 *   虚拟线由归一化坐标 [0,1] 定义，轨迹重心穿越线段时计 IN/OUT。
 *   可通过交换线段两端点来反转 in/out 方向。
 *
 * 模式 2 — ROI 区域（Region of Interest）：
 *   多边形区域由归一化顶点序列定义，轨迹重心进入/离开区域时计 IN/OUT，
 *   同时提供实时在区人数。使用射线法（Ray Casting）判断点在多边形内。
 *
 * 两种模式可同时启用。所有坐标统一在归一化 [0,1] 空间计算。
 */
class FlowCounter {
public:
    // ── 绊线模式数据结构 ──────────────────────────────────────────────────────
    struct Line {
        float x1{0}, y1{0}, x2{0}, y2{0};
        std::string name;
    };

    struct LineCount {
        std::string line_name;
        int         line_idx{0};
        std::unordered_map<int, std::pair<int, int>> by_class;
        int total_in{0};
        int total_out{0};
    };

    // ── ROI 区域模式数据结构 ──────────────────────────────────────────────────
    struct Region {
        std::vector<std::pair<float, float>> vertices;  // 归一化 [0,1] 顶点序列
        std::string name;
    };

    struct RegionCount {
        std::string region_name;
        int region_idx{0};
        std::unordered_map<int, std::pair<int, int>> by_class;
        int total_in{0};
        int total_out{0};
        int current_inside{0};  // 实时在区人数
    };

    // ── 初始化 ────────────────────────────────────────────────────────────────
    void add_line(const Line &line);
    void add_region(const Region &region);
    void set_frame_size(int width, int height);
    void set_cooldown(int frames) { cooldown_ = frames; }
    void set_perspective_threshold(float scale) { threshold_ = scale; }

    // ── 更新（每帧调用）──────────────────────────────────────────────────────
    void update(const std::vector<STrack> &tracks, int frame_id,
                int track_w, int track_h);

    // ── 查询 ──────────────────────────────────────────────────────────────────
    std::vector<LineCount> counts() const;
    std::vector<RegionCount> region_counts() const;
    int crossing_direction(int track_id) const;

    std::vector<Line> line_defs() const {
        std::vector<Line> out;
        out.reserve(lines_.size());
        for (const auto &ld : lines_) out.push_back(ld.def);
        return out;
    }

    std::vector<Region> region_defs() const {
        std::vector<Region> out;
        out.reserve(regions_.size());
        for (const auto &rd : regions_) out.push_back(rd.def);
        return out;
    }

    bool has_regions() const { return !regions_.empty(); }
    bool has_lines()   const { return !lines_.empty(); }

    std::string summary(const std::vector<int> &class_ids = {}) const;
    void reset_counts();
    void gc(int current_frame, int max_age = 300);

private:
    int frame_width_{1920};
    int frame_height_{1080};
    int cooldown_{10};
    float threshold_{0.1f};

    // ── 绊线数据 ──────────────────────────────────────────────────────────────
    struct LineData {
        Line def;
        std::unordered_map<int, std::pair<int,int>> cnt;
    };
    std::vector<LineData> lines_;

    // ── ROI 区域数据 ──────────────────────────────────────────────────────────
    struct RegionData {
        Region def;
        std::unordered_map<int, std::pair<int,int>> cnt;  // label → {in, out}
    };
    std::vector<RegionData> regions_;
    std::vector<int> region_active_inside_;  // 每帧更新：当帧活跃且在区内的轨迹数

    // ── 全局计数 ──────────────────────────────────────────────────────────────
    std::unordered_map<int, std::pair<int,int>> global_cnt_;

    // ── 轨迹历史 ──────────────────────────────────────────────────────────────
    struct TrackHistory {
        // 绊线模式
        std::vector<float> last_sign;
        int last_counted_frame{-1000};
        int last_direction{0};         // 1=IN, -1=OUT, 0=无

        // ROI 区域模式
        std::vector<bool> was_inside;  // per-region 上一帧是否在区域内

        // 全局模式
        float first_area{0};
        float last_area{0};
        float first_y{0};
        float last_y{0};
        int   label{-1};
        bool  counted{false};

        int last_seen_frame{0};
    };
    std::unordered_map<int, TrackHistory> history_;

    static float cross_sign(float px, float py,
                             float lx1, float ly1, float lx2, float ly2);
    static bool point_in_polygon(float px, float py,
                                  const std::vector<std::pair<float,float>> &verts);
};


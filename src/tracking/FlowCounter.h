#pragma once

#include "STrack.h"
#include <unordered_map>
#include <vector>
#include <string>
#include <atomic>

/**
 * 虚拟线穿越计数器
 *
 * 每个实例管理一条或多条虚拟线。虚拟线由归一化坐标 [0,1] 定义，
 * 在使用前通过 set_frame_size() 转换为实际像素坐标。
 *
 * 穿越方向：
 *   "正向"（in）  — 轨迹重心从线的左侧/上方穿过到右侧/下方
 *   "反向"（out） — 相反方向
 *
 * 设计要点：
 *   - 仅在 STrack is_activated 且 tracklet_len > 1 时开始计数
 *   - 每条轨迹有防抖冷却（cooldown_frames），避免同一目标多次计数
 *   - 多类支持：按 label 分别计数
 */
class FlowCounter {
public:
    // 虚拟线定义（归一化坐标）
    struct Line {
        float x1{0}, y1{0}, x2{0}, y2{0};  // 归一化 [0,1]
        std::string name;                   // 线名（用于日志）
    };

    // 计数快照（每条线、每类别的 in/out 计数）
    struct LineCount {
        std::string line_name;
        int         line_idx{0};
        // label→{in, out}
        std::unordered_map<int, std::pair<int, int>> by_class;
        int total_in{0};
        int total_out{0};
    };

    // ── 初始化 ────────────────────────────────────────────────────────────────
    void add_line(const Line &line);
    void set_frame_size(int width, int height);

    // 冷却帧数（同一 track_id 重复计数的最小间隔，默认 10 帧）
    void set_cooldown(int frames) { cooldown_ = frames; }

    // 全局模式判定阈值：面积变化超过此比例才计入统计（默认 0.1 表示 10%）
    void set_perspective_threshold(float scale) { threshold_ = scale; }

    // ── 更新（每帧推理后调用）────────────────────────────────────────────────
    void update(const std::vector<STrack> &tracks, int frame_id);

    // ── 查询 ──────────────────────────────────────────────────────────────────
    // 获取每条线的计数（累计，不重置）
    // 如果没有线，会返回一个特殊的 "Global" 虚拟线计数
    std::vector<LineCount> counts() const;

    // 获取计数线的归一化坐标定义（顺序与 counts() 一一对应）
    std::vector<Line> line_defs() const {
        std::vector<Line> out;
        out.reserve(lines_.size());
        for (const auto &ld : lines_) out.push_back(ld.def);
        return out;
    }

    // 生成单行摘要字符串
    std::string summary(const std::vector<int> &class_ids = {}) const;

    // 重置所有计数
    void reset_counts();

    // 清理长期不见的轨迹历史，并在此处进行全局模式的离场统计
    void gc(int current_frame, int max_age = 300);

private:
    int frame_width_{1920};
    int frame_height_{1080};
    int cooldown_{10};       
    float threshold_{0.1f};  // 面积/位移变化阈值

    struct LineData {
        Line    def;
        float   px1, py1, px2, py2;
        std::unordered_map<int, std::pair<int,int>> cnt;
    };
    std::vector<LineData> lines_;

    // 全局计数（当 lines_ 为空时使用）
    // label → {in, out}
    std::unordered_map<int, std::pair<int,int>> global_cnt_;

    struct TrackHistory {
        // 射线模式使用
        std::vector<float> last_sign;  
        int last_counted_frame{-1000};

        // 全局模式使用
        float first_area{0};
        float last_area{0};
        float first_y{0};
        float last_y{0};
        int   label{-1};
        bool  counted{false}; // for global mode instantaneous counting

        int last_seen_frame{0};
    };
    std::unordered_map<int, TrackHistory> history_;

    // 计算点 (px,py) 相对线段 (lx1,ly1)→(lx2,ly2) 的叉积符号
    static float cross_sign(float px, float py,
                             float lx1, float ly1, float lx2, float ly2);
};

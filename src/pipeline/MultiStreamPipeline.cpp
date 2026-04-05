#include "MultiStreamPipeline.h"
#include "../common/Logger.h"

#include <sstream>
#include <iomanip>
#include <fstream>
#include <ctime>
#include <sys/stat.h>

static constexpr const char *TAG   = "Pipeline";
static constexpr const char *STAG  = "Stats";

// ═════════════════════════════════════════════════════════════════════════════
// 内部辅助：轻量缩进 JSON 构建器（无外部依赖）
// ═════════════════════════════════════════════════════════════════════════════
namespace {

class JsonBuilder {
public:
    JsonBuilder() { scopes_.push_back({true, 0}); os_ << '{'; indent_++; }

    // 进入命名对象
    JsonBuilder &push_obj(const char *key) {
        sep(); nl(); quote(key); os_ << ": {"; indent_++;
        scopes_.push_back({true, 0});
        return *this;
    }
    // 进入命名数组
    JsonBuilder &push_arr(const char *key) {
        sep(); nl(); quote(key); os_ << ": ["; indent_++;
        scopes_.push_back({false, 0});
        return *this;
    }
    // 数组内匿名对象（begin/end 配对）
    JsonBuilder &begin_obj() {
        sep(); nl(); os_ << '{'; indent_++;
        scopes_.push_back({true, 0});
        return *this;
    }
    JsonBuilder &end_obj() {
        scopes_.pop_back(); indent_--; nl(); os_ << '}';
        if (!scopes_.empty()) scopes_.back().count++;
        return *this;
    }
    // 关闭命名对象或数组
    JsonBuilder &pop() {
        bool is_obj = scopes_.back().is_obj;
        scopes_.pop_back(); indent_--;
        nl(); os_ << (is_obj ? '}' : ']');
        if (!scopes_.empty()) scopes_.back().count++;
        return *this;
    }

    // kv 系列（仅在对象内使用）
    JsonBuilder &kv(const char *k, int64_t v)  { sep(); nl(); quote(k); os_ << ": " << v; return *this; }
    JsonBuilder &kv(const char *k, uint64_t v) { sep(); nl(); quote(k); os_ << ": " << v; return *this; }
    JsonBuilder &kv(const char *k, int v)      { return kv(k, static_cast<int64_t>(v)); }
    JsonBuilder &kv(const char *k, double v, int p = 2) {
        sep(); nl(); quote(k);
        os_ << ": " << std::fixed << std::setprecision(p) << v;
        return *this;
    }
    JsonBuilder &kv(const char *k, const std::string &v) {
        sep(); nl(); quote(k); os_ << ": "; quote_str(v); return *this;
    }
    JsonBuilder &kv(const char *k, const char *v) {
        sep(); nl(); quote(k); os_ << ": "; quote_str(v); return *this;
    }
    JsonBuilder &kv(const char *k, bool v) {
        sep(); nl(); quote(k); os_ << ": " << (v ? "true" : "false"); return *this;
    }

    // 延迟快照（序列化为 {cnt,avg,min,max,hist} 对象）
    JsonBuilder &kv_lat(const char *k, const LatencyTracker::Snapshot &s) {
        push_obj(k);
        kv("cnt",    s.cnt);
        kv("avg_ms", s.avg_ms);
        kv("min_ms", s.min_ms);
        kv("max_ms", s.max_ms);
        push_obj("hist");
        static const char *hn[] =
            {"<1ms","<5ms","<10ms","<20ms","<50ms","<100ms",">=100ms"};
        for (int i = 0; i < 7; i++) kv(hn[i], s.h[i]);
        pop(); // hist
        pop(); // latency obj
        return *this;
    }

    // 生成最终 JSON 字符串（补上根对象闭括号）
    std::string finish() {
        scopes_.pop_back(); indent_--; nl(); os_ << "}\n";
        return os_.str();
    }

private:
    struct Scope { bool is_obj; int count; };
    std::ostringstream   os_;
    std::vector<Scope>   scopes_;
    int                  indent_{0};

    void nl()  { os_ << '\n'; os_ << std::string(static_cast<size_t>(indent_ * 2), ' '); }
    void sep() { if (!scopes_.empty() && scopes_.back().count++ > 0) os_ << ','; }
    void quote(const char *s) { os_ << '"' << s << '"'; }
    void quote_str(const char *s) { os_ << '"' << s << '"'; }
    void quote_str(const std::string &s) { os_ << '"' << s << '"'; }
};

// ── 时间戳工具 ────────────────────────────────────────────────────────────────

// 生成 ISO8601 格式字符串（本地时间）
static std::string iso8601_now() {
    auto now = std::chrono::system_clock::now();
    auto t   = std::chrono::system_clock::to_time_t(now);
    auto ms  = std::chrono::duration_cast<std::chrono::milliseconds>(
                   now.time_since_epoch()).count() % 1000;
    std::ostringstream ss;
    ss << std::put_time(std::localtime(&t), "%Y-%m-%dT%H:%M:%S");
    ss << '.' << std::setw(3) << std::setfill('0') << ms;
    return ss.str();
}

// 生成适合文件名的时间戳字符串
static std::string ts_filename() {
    auto now = std::chrono::system_clock::now();
    auto t   = std::chrono::system_clock::to_time_t(now);
    auto ms  = std::chrono::duration_cast<std::chrono::milliseconds>(
                   now.time_since_epoch()).count() % 1000;
    std::ostringstream ss;
    ss << std::put_time(std::localtime(&t), "%Y%m%d_%H%M%S");
    ss << '_' << std::setw(3) << std::setfill('0') << ms;
    return ss.str();
}

// Unix 毫秒时间戳
static int64_t ts_ms_now() {
    return static_cast<int64_t>(
        std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::system_clock::now().time_since_epoch()).count());
}

} // anonymous namespace

// ─────────────────────────────────────────────────────────────────────────────
// WindowData：report_window() 中计算的所有中间值，传给 write_json_file()
// ─────────────────────────────────────────────────────────────────────────────
struct MultiStreamPipeline::WindowData {
    // 基础
    int64_t  ts_ms{0};
    std::string ts_iso;
    uint64_t uptime_sec{0};
    double   window_sec{0.0};
    std::string output_mode;

    // 各输入通道
    struct ChInfo {
        int id{0};
        std::string url;
        double pull_fps{0};
        uint64_t pull_total{0};
        size_t   nalu_q_depth{0};
        size_t   nalu_q_max{0};
        double   dec_fps{0};
        uint64_t dec_total{0};
        uint64_t dec_drop{0};
        double   dec_drop_pct{0};
        LatencyTracker::Snapshot dec_lat;
        int      current_occupancy{0}; // 方案 C：当前人数
        int      peak_occupancy{0};    // 方案 C：窗口峰值
    };
    std::vector<ChInfo> channels;

    // 推理池
    struct WorkerInfo {
        int id{0};
        int core_mask{0};
        double infer_fps{0};
        double skip_fps{0};
        double skip_pct{0};
        LatencyTracker::Snapshot rga;
        LatencyTracker::Snapshot npu;
        LatencyTracker::Snapshot post;
    };
    std::vector<WorkerInfo> workers;
    size_t   infer_q_depth{0};
    size_t   infer_q_max{0};
    uint64_t infer_drop{0};
    double   infer_drop_pct{0};
    double   total_infer_fps{0};
    double   total_skip_fps{0};

    // 输出通道（INDEPENDENT 模式）
    struct OutChInfo {
        int id{0};
        double   fps{0};
        double   bitrate_kbps{0};
        uint64_t push_total{0};
        uint64_t drop{0};
        double   drop_pct{0};
        size_t   q_depth{0};
        size_t   q_max{0};
        LatencyTracker::Snapshot enc_lat;
        LatencyTracker::Snapshot trk_lat;
        LatencyTracker::Snapshot e2e_lat;
        // 流量计数
        bool has_flow{false};
        int  active_tracks{0};
        int  current_occupancy{0}; // 当前人数
        int  peak_occupancy{0};    // 窗口峰值
        struct FlowLine {
            std::string name;
            int in_window{0};
            int out_window{0};
            int in_total{0};
            int out_total{0};
            struct ClassCount {
                int cls{0};
                int in_w{0}, out_w{0};
                int in_t{0}, out_t{0};
            };
            std::vector<ClassCount> by_class;
        };
        std::vector<FlowLine> flow_lines;
        struct FlowRegion {
            std::string name;
            int in_window{0};
            int out_window{0};
            int in_total{0};
            int out_total{0};
            int current_inside{0};
        };
        std::vector<FlowRegion> flow_regions;
    };
    std::vector<OutChInfo> out_channels;

    // MERGE 模式输出
    struct MergeInfo {
        double   fps{0};
        double   bitrate_kbps{0};
        uint64_t push_total{0};
        LatencyTracker::Snapshot enc_lat;
        struct ChE2e { int id; LatencyTracker::Snapshot e2e; };
        std::vector<ChE2e> ch_e2e;
    } merge;
    bool is_merge{false};
};

// ═════════════════════════════════════════════════════════════════════════════
// 格式化辅助函数
// ═════════════════════════════════════════════════════════════════════════════

std::string MultiStreamPipeline::fmt_uptime(uint64_t sec) {
    std::ostringstream o;
    if (sec >= 3600) o << sec / 3600 << "h";
    if (sec >= 60)   o << (sec % 3600) / 60 << "m";
    o << sec % 60 << "s";
    return o.str();
}

std::string MultiStreamPipeline::fmt_rate(double fps) {
    std::ostringstream o;
    o << std::fixed << std::setprecision(1) << fps << " fps";
    return o.str();
}

std::string MultiStreamPipeline::fmt_bps(double bps) {
    std::ostringstream o;
    o << std::fixed << std::setprecision(2);
    if (bps >= 1e6)      o << bps / 1e6 << " Mbps";
    else if (bps >= 1e3) o << bps / 1e3 << " Kbps";
    else                 o << bps        << " bps";
    return o.str();
}

std::string MultiStreamPipeline::fmt_core_mask(int mask) {
    switch (mask) {
        case 0: return "AUTO";
        case 1: return "core0";
        case 2: return "core1";
        case 3: return "core0+1";
        case 4: return "core2";
        case 5: return "core0+2";
        case 6: return "core1+2";
        case 7: return "core0+1+2";
        default: {
            std::ostringstream o;
            o << "0x" << std::hex << mask;
            return o.str();
        }
    }
}

// ═════════════════════════════════════════════════════════════════════════════
// 生命周期
// ═════════════════════════════════════════════════════════════════════════════

MultiStreamPipeline::MultiStreamPipeline() = default;

MultiStreamPipeline::~MultiStreamPipeline() {
    stop();
}

bool MultiStreamPipeline::init(const Config &cfg) {
    cfg_          = cfg;
    num_channels_ = static_cast<int>(cfg.input_urls.size());

    LOG_INFO(TAG, "Initializing: %d ch, %d workers, mode=%s, stats_interval=%ds",
             num_channels_, cfg.infer_workers,
             cfg.output_mode == OutputMode::MERGE ? "merge" : "independent",
             cfg.stats_interval_sec);

    result_cache_ = std::make_shared<LatestResultCache>(num_channels_);

    if (!output_mgr_.init(cfg, num_channels_, result_cache_)) {
        LOG_ERROR(TAG, "OutputManager init failed");
        return false;
    }

    if (!infer_pool_.init(cfg, result_cache_,
            [this](InferResultPtr r) { output_mgr_.on_infer_result(std::move(r)); })) {
        LOG_ERROR(TAG, "InferWorkerPool init failed");
        return false;
    }

    channels_.reserve(num_channels_);
    for (int i = 0; i < num_channels_; ++i) {
        auto ch = std::make_unique<StreamChannel>(i);
        if (!ch->init(cfg, cfg.input_urls[i],
                      [this, i](DecodedFramePtr f) { 
                          uint64_t seq = f->seq;
                          auto rejected = infer_pool_.submit(std::move(f));
                          if (rejected) {
                              // 如果推理池拒绝该帧，我们构造一个带原帧的 bypass 结果
                              auto res = std::make_shared<InferResult>();
                              res->channel_id = i;
                              res->seq = seq;
                              res->is_dropped = true; 
                              res->frame = std::move(rejected); // 核心：把原图还给输出层
                              output_mgr_.on_infer_result(res);
                          }
                      })) {
            LOG_ERROR(TAG, "StreamChannel[%d] init failed", i);
            return false;
        }
        channels_.push_back(std::move(ch));
    }

    // 初始化 PrevSnapshot 容量
    prev_.ch_pull.assign(num_channels_, 0);
    prev_.ch_decode.assign(num_channels_, 0);
    prev_.ch_drop_decode.assign(num_channels_, 0);
    prev_.worker_infer.assign(infer_pool_.num_workers(), 0);
    prev_.worker_skip.assign(infer_pool_.num_workers(), 0);

    int out_cnt = (cfg.output_mode == OutputMode::INDEPENDENT) ? num_channels_ : 1;
    prev_.out_push.assign(out_cnt, 0);
    prev_.out_bytes.assign(out_cnt, 0);
    prev_.infer_dropped = 0;

    LOG_INFO(TAG, "MultiStreamPipeline initialized successfully");
    return true;
}

void MultiStreamPipeline::start() {
    running_.store(true);
    start_time_ = std::chrono::steady_clock::now();
    prev_.ts    = start_time_;

    output_mgr_.start();
    infer_pool_.start();
    for (auto &ch : channels_) ch->start();

    // 启动 stats 线程（若 interval==0 则不启动）
    if (cfg_.stats_interval_sec > 0) {
        stats_thread_ = std::thread(&MultiStreamPipeline::stats_thread_fn, this);
    }

    LOG_INFO(TAG, "All threads started (channels=%d workers=%d)",
             num_channels_, infer_pool_.num_workers());
}

void MultiStreamPipeline::stop() {
    if (!running_.exchange(false)) return;

    LOG_INFO(TAG, "Stopping...");

    for (auto &ch : channels_) ch->stop();
    infer_pool_.stop();
    output_mgr_.stop();

    if (stats_thread_.joinable()) stats_thread_.join();

    LOG_INFO(TAG, "Stopped");
    print_stats_summary();
}

// ═════════════════════════════════════════════════════════════════════════════
// Stats 线程：每 stats_interval_sec 秒打印一次窗口报告
// ═════════════════════════════════════════════════════════════════════════════

void MultiStreamPipeline::stats_thread_fn() {
    const auto interval = std::chrono::seconds(cfg_.stats_interval_sec);
    auto next_tick = std::chrono::steady_clock::now() + interval;

    while (running_.load()) {
        // 100ms 轮询一次，减少 stop() 后的等待时间
        std::this_thread::sleep_for(std::chrono::milliseconds(100));

        if (!running_.load()) break;
        if (std::chrono::steady_clock::now() < next_tick) continue;

        auto now_tp = std::chrono::steady_clock::now();
        double elapsed = std::chrono::duration<double>(now_tp - prev_.ts).count();
        prev_.ts = now_tp;
        next_tick = now_tp + interval;

        report_window(elapsed);
    }
}

// ═════════════════════════════════════════════════════════════════════════════
// 窗口性能报告（在 stats 线程中调用）
// ═════════════════════════════════════════════════════════════════════════════

void MultiStreamPipeline::report_window(double elapsed_sec) {
    if (elapsed_sec <= 0.0) return;

    auto uptime_s = static_cast<uint64_t>(
        std::chrono::duration<double>(
            std::chrono::steady_clock::now() - start_time_).count());

    static const char *SEP =
        "═══════════════════════════════════════════════════════════════════════";

    // ── 构建 WindowData（供 JSON 文件写入，日志从这里取数据）───────────────
    WindowData wd;
    wd.ts_ms      = ts_ms_now();
    wd.ts_iso     = iso8601_now();
    wd.uptime_sec = uptime_s;
    wd.window_sec = elapsed_sec;
    wd.output_mode = (output_mgr_.output_mode() == OutputMode::MERGE) ? "merge" : "independent";
    wd.is_merge   = (output_mgr_.output_mode() == OutputMode::MERGE);

    LOG_INFO(STAG, "%s", SEP);
    LOG_INFO(STAG, "  Pipeline Performance  [window=%.0fs  uptime=%s]",
             elapsed_sec, fmt_uptime(uptime_s).c_str());
    LOG_INFO(STAG, "%s", SEP);

    // ── 1. 各输入通道 ─────────────────────────────────────────────────────────
    // 提前获取一次输出快照（含原子计数），供 channel 循环和后续输出序列化共用
    // 注意：snapshot_channel_outputs() 会重置延迟采样器，只能调用一次
    std::vector<OutputManager::ChannelOutSnap> out_snaps_all;
    if (output_mgr_.output_mode() == OutputMode::INDEPENDENT) {
        out_snaps_all = output_mgr_.snapshot_channel_outputs();
    }

    for (int i = 0; i < num_channels_; ++i) {
        auto &ch = *channels_[i];

        uint64_t pull_now  = ch.pull_frames();
        uint64_t dec_now   = ch.decoded_frames();
        uint64_t drop_now  = ch.dropped_decode();

        double   pull_fps = (pull_now - prev_.ch_pull[i])    / elapsed_sec;
        double   dec_fps  = (dec_now  - prev_.ch_decode[i])  / elapsed_sec;
        uint64_t drop_d   = drop_now  - prev_.ch_drop_decode[i];

        prev_.ch_pull[i]        = pull_now;
        prev_.ch_decode[i]      = dec_now;
        prev_.ch_drop_decode[i] = drop_now;

        double drop_pct = (pull_fps * elapsed_sec > 0)
                          ? 100.0 * drop_d / (pull_fps * elapsed_sec) : 0.0;
        auto dec_lat = ch.snapshot_decode_latency();

        // 填 WindowData
        WindowData::ChInfo ci;
        ci.id = i; ci.url = cfg_.input_urls[i];
        ci.pull_fps = pull_fps; ci.pull_total = pull_now;
        ci.nalu_q_depth = ch.nalu_queue_size(); ci.nalu_q_max = ch.nalu_queue_max();
        ci.dec_fps = dec_fps; ci.dec_total = dec_now;
        ci.dec_drop = drop_d; ci.dec_drop_pct = drop_pct;
        ci.dec_lat = dec_lat;

        // 从已采集的快照中提取人数统计
        for (const auto& os : out_snaps_all) {
            if (os.ch_id == i) {
                ci.current_occupancy = os.current_occupancy;
                ci.peak_occupancy = os.peak_occupancy;
                break;
            }
        }
        wd.channels.push_back(ci);

        const std::string &url = cfg_.input_urls[i];
        std::string url_disp = (url.size() > 52) ? "..." + url.substr(url.size()-49) : url;
        LOG_INFO(STAG, "  ┌─ CH[%d]  %s", i, url_disp.c_str());
        LOG_INFO(STAG, "  │  Pull     : %-12s  total=%-8llu  NALU-queue=%zu/%zu",
                 fmt_rate(pull_fps).c_str(), static_cast<unsigned long long>(pull_now),
                 ch.nalu_queue_size(), ch.nalu_queue_max());
        LOG_INFO(STAG, "  │  Decode   : %-12s  total=%-8llu  drop=%llu(%.1f%%)",
                 fmt_rate(dec_fps).c_str(), static_cast<unsigned long long>(dec_now),
                 static_cast<unsigned long long>(drop_d), drop_pct);
        if (dec_lat.valid()) {
            LOG_INFO(STAG, "  │  Decode-lat: %s%s",
                     dec_lat.summary().c_str(), dec_lat.hist_str().c_str());
        } else {
            LOG_INFO(STAG, "  │  Decode-lat: no_data");
        }
        
        LOG_INFO(STAG, "  └─────────────────────────────────────────────────────────────");
    }

    // ── 2. 推理工作线程池 ─────────────────────────────────────────────────────
    auto worker_snaps = infer_pool_.snapshot_workers();
    size_t   infer_q    = infer_pool_.queue_size();
    size_t   infer_qmax = infer_pool_.queue_max_size();
    uint64_t infer_drop_now = infer_pool_.total_dropped();
    uint64_t infer_drop_d   = infer_drop_now - prev_.infer_dropped;
    prev_.infer_dropped = infer_drop_now;

    int nw = static_cast<int>(worker_snaps.size());
    std::vector<double> w_infer_fps(nw, 0.0), w_skip_fps(nw, 0.0);
    double total_infer_fps = 0.0, total_skip_fps = 0.0;
    for (int wi = 0; wi < nw; ++wi) {
        auto &ws = worker_snaps[wi];
        uint64_t inf_d  = ws.infer_count_cumul - prev_.worker_infer[wi];
        uint64_t skip_d = ws.skip_count_cumul  - prev_.worker_skip[wi];
        prev_.worker_infer[wi] = ws.infer_count_cumul;
        prev_.worker_skip[wi]  = ws.skip_count_cumul;
        w_infer_fps[wi] = inf_d  / elapsed_sec;
        w_skip_fps[wi]  = skip_d / elapsed_sec;
        total_infer_fps += w_infer_fps[wi];
        total_skip_fps  += w_skip_fps[wi];
    }
    double infer_total_w = total_infer_fps + total_skip_fps;
    double infer_drop_pct = 0.0;
    { double qi = infer_total_w * elapsed_sec + infer_drop_d;
      if (qi > 0) infer_drop_pct = 100.0 * infer_drop_d / qi; }

    wd.infer_q_depth = infer_q; wd.infer_q_max = infer_qmax;
    wd.infer_drop = infer_drop_d; wd.infer_drop_pct = infer_drop_pct;
    wd.total_infer_fps = total_infer_fps; wd.total_skip_fps = total_skip_fps;

    LOG_INFO(STAG, "  ┌─ Infer Pool  [workers=%d  queue=%zu/%zu  drop=%llu(%.1f%%)]",
             nw, infer_q, infer_qmax,
             static_cast<unsigned long long>(infer_drop_d), infer_drop_pct);
    for (int wi = 0; wi < nw; ++wi) {
        auto &ws = worker_snaps[wi];
        double w_total  = w_infer_fps[wi] + w_skip_fps[wi];
        double skip_pct = (w_total > 0) ? 100.0 * w_skip_fps[wi] / w_total : 0.0;
        double e2e_ms   = (ws.rga.valid() ? ws.rga.avg_ms : 0)
                        + (ws.npu.valid() ? ws.npu.avg_ms : 0)
                        + (ws.post.valid() ? ws.post.avg_ms : 0);
        LOG_INFO(STAG, "  │  W[%d] NPU=%-10s  infer=%-10s  skip=%.0f%%  e2e≈%.1fms",
                 ws.idx, fmt_core_mask(ws.core_mask).c_str(),
                 fmt_rate(w_infer_fps[wi]).c_str(), skip_pct, e2e_ms);
        if (ws.rga.valid())
            LOG_INFO(STAG, "  │         RGA preproc : %s%s",
                     ws.rga.summary().c_str(), ws.rga.hist_str().c_str());
        if (ws.npu.valid())
            LOG_INFO(STAG, "  │         NPU run     : %s%s",
                     ws.npu.summary().c_str(), ws.npu.hist_str().c_str());
        if (ws.post.valid())
            LOG_INFO(STAG, "  │         CPU postproc: %s%s",
                     ws.post.summary().c_str(), ws.post.hist_str().c_str());

        WindowData::WorkerInfo wi_info;
        wi_info.id = ws.idx; wi_info.core_mask = ws.core_mask;
        wi_info.infer_fps = w_infer_fps[wi]; wi_info.skip_fps = w_skip_fps[wi];
        wi_info.skip_pct = skip_pct;
        wi_info.rga = ws.rga; wi_info.npu = ws.npu; wi_info.post = ws.post;
        wd.workers.push_back(wi_info);
    }
    double total_skip_pct = (infer_total_w > 0) ? 100.0 * total_skip_fps / infer_total_w : 0.0;
    LOG_INFO(STAG, "  │  Pool total : infer=%-10s  skip=%.0f%%",
             fmt_rate(total_infer_fps).c_str(), total_skip_pct);
    LOG_INFO(STAG, "  └─────────────────────────────────────────────────────────────");

    // ── 3. 输出管理器 + 流量计数 delta 计算 ───────────────────────────────────
    // 获取最新流量快照（用于计算窗口 delta）
    auto flow_list = cfg_.enable_tracking ? output_mgr_.snapshot_flow_stats()
                                          : std::vector<FlowStats>{};

    if (output_mgr_.output_mode() == OutputMode::INDEPENDENT) {
        // 复用已在 channel 循环前采集的快照，避免重复调用导致计数器被清零
        auto &out_snaps = out_snaps_all;
        LOG_INFO(STAG, "  ┌─ Output  [INDEPENDENT  %d streams]",
                 static_cast<int>(out_snaps.size()));
        for (auto &os : out_snaps) {
            int idx = os.ch_id;
            uint64_t push_d  = os.push_frames_cumul - prev_.out_push[idx];
            uint64_t bytes_d = os.push_bytes_cumul  - prev_.out_bytes[idx];
            prev_.out_push[idx]  = os.push_frames_cumul;
            prev_.out_bytes[idx] = os.push_bytes_cumul;

            double push_fps = push_d  / elapsed_sec;
            double bitrate  = bytes_d * 8.0 / elapsed_sec;
            double drop_pct = (push_d + os.dropped_cumul > 0)
                              ? 100.0 * os.dropped_cumul / (push_d + os.dropped_cumul) : 0.0;

            LOG_INFO(STAG, "  │  CH[%d]  fps=%-8s  bitrate=%-14s  q=%zu/%zu  drop=%.1f%%",
                     idx, fmt_rate(push_fps).c_str(), fmt_bps(bitrate).c_str(),
                     os.queue_depth, os.queue_max, drop_pct);
            if (os.enc.valid())
                LOG_INFO(STAG, "  │         encode       : %s%s",
                         os.enc.summary().c_str(), os.enc.hist_str().c_str());
            if (os.trk.valid())
                LOG_INFO(STAG, "  │         tracking     : %s%s",
                         os.trk.summary().c_str(), os.trk.hist_str().c_str());
            if (os.e2e.valid())
                LOG_INFO(STAG, "  │         E2E(dec→push): %s%s",
                         os.e2e.summary().c_str(), os.e2e.hist_str().c_str());

            LOG_INFO(STAG, "  │         Occupancy    : current=%d  peak=%d", os.current_occupancy, os.peak_occupancy);

            // 流量计数（窗口 delta + 累计 total）
            WindowData::OutChInfo oci;
            oci.id = idx; oci.fps = push_fps;
            oci.bitrate_kbps = bitrate / 1000.0;
            oci.push_total = os.push_frames_cumul;
            oci.drop = os.dropped_cumul; oci.drop_pct = drop_pct;
            oci.q_depth = os.queue_depth; oci.q_max = os.queue_max;
            oci.enc_lat = os.enc; oci.trk_lat = os.trk; oci.e2e_lat = os.e2e;
            oci.current_occupancy = os.current_occupancy; // 赋值当前人数
            oci.peak_occupancy = os.peak_occupancy;       // 赋值峰值人数

            // 找该通道的流量快照
            const FlowStats *fs_ptr = nullptr;
            for (const auto &fs : flow_list)
                if (fs.channel_id == idx) { fs_ptr = &fs; break; }

            if (fs_ptr) {
                oci.has_flow = true;
                oci.active_tracks = fs_ptr->active_tracks;

                // 找上一周期对应通道的快照（用于 delta）
                const FlowStats *prev_fs = nullptr;
                for (const auto &pf : prev_.flow)
                    if (pf.channel_id == idx) { prev_fs = &pf; break; }

                for (const auto &lc : fs_ptr->lines) {
                    WindowData::OutChInfo::FlowLine fl;
                    fl.name     = lc.line_name;
                    fl.in_total = lc.total_in;
                    fl.out_total= lc.total_out;

                    // 找上一周期同名线的计数（算 delta）
                    int prev_in_total = 0, prev_out_total = 0;
                    if (prev_fs) {
                        for (const auto &pl : prev_fs->lines)
                            if (pl.line_name == lc.line_name) {
                                prev_in_total  = pl.total_in;
                                prev_out_total = pl.total_out;
                                break;
                            }
                    }
                    fl.in_window  = lc.total_in  - prev_in_total;
                    fl.out_window = lc.total_out - prev_out_total;

                    // 按类别
                    for (const auto &[cls, p] : lc.by_class) {
                        int prev_cin = 0, prev_cout = 0;
                        if (prev_fs) {
                            for (const auto &pl : prev_fs->lines)
                                if (pl.line_name == lc.line_name)
                                    for (const auto &[pc, pp] : pl.by_class)
                                        if (pc == cls) {
                                            prev_cin  = pp.first;
                                            prev_cout = pp.second;
                                        }
                        }
                        WindowData::OutChInfo::FlowLine::ClassCount cc;
                        cc.cls   = cls;
                        cc.in_t  = p.first;  cc.out_t  = p.second;
                        cc.in_w  = p.first  - prev_cin;
                        cc.out_w = p.second - prev_cout;
                        fl.by_class.push_back(cc);
                    }

                    // 日志：窗口 + 累计
                    LOG_INFO(STAG, "  │         Flow %s  window[in=%d out=%d]  total[in=%d out=%d]",
                             fl.name.c_str(), fl.in_window, fl.out_window,
                             fl.in_total, fl.out_total);
                    for (auto &cc : fl.by_class) {
                        LOG_INFO(STAG, "  │           cls[%d]  window[in=%d out=%d]  total[in=%d out=%d]",
                                 cc.cls, cc.in_w, cc.out_w, cc.in_t, cc.out_t);
                    }
                    oci.flow_lines.push_back(fl);
                }

                // ROI 区域计数
                for (const auto &rc : fs_ptr->regions) {
                    WindowData::OutChInfo::FlowRegion fr;
                    fr.name = rc.region_name;
                    fr.in_total = rc.total_in;
                    fr.out_total = rc.total_out;
                    fr.current_inside = rc.current_inside;

                    int prev_in_total = 0, prev_out_total = 0;
                    if (prev_fs) {
                        for (const auto &pr : prev_fs->regions)
                            if (pr.region_name == rc.region_name) {
                                prev_in_total = pr.total_in;
                                prev_out_total = pr.total_out;
                                break;
                            }
                    }
                    fr.in_window = rc.total_in - prev_in_total;
                    fr.out_window = rc.total_out - prev_out_total;

                    LOG_INFO(STAG, "  │         ROI %s  window[in=%d out=%d]  total[in=%d out=%d]  now=%d",
                             fr.name.c_str(), fr.in_window, fr.out_window,
                             fr.in_total, fr.out_total, fr.current_inside);
                    oci.flow_regions.push_back(fr);
                }
            }
            wd.out_channels.push_back(oci);
        }
        LOG_INFO(STAG, "  └─────────────────────────────────────────────────────────────");

    } else {
        auto ms = output_mgr_.snapshot_merge_output();
        uint64_t push_d  = ms.push_frames_cumul - prev_.out_push[0];
        uint64_t bytes_d = ms.push_bytes_cumul  - prev_.out_bytes[0];
        prev_.out_push[0]  = ms.push_frames_cumul;
        prev_.out_bytes[0] = ms.push_bytes_cumul;
        double push_fps = push_d  / elapsed_sec;
        double bitrate  = bytes_d * 8.0 / elapsed_sec;

        wd.merge.fps = push_fps; wd.merge.bitrate_kbps = bitrate / 1000.0;
        wd.merge.push_total = ms.push_frames_cumul; wd.merge.enc_lat = ms.enc;

        LOG_INFO(STAG, "  ┌─ Output  [MERGE  %dx%d → 1 stream]",
                 cfg_.output_width, cfg_.output_height);
        LOG_INFO(STAG, "  │  fps=%-8s  bitrate=%s",
                 fmt_rate(push_fps).c_str(), fmt_bps(bitrate).c_str());
        if (ms.enc.valid())
            LOG_INFO(STAG, "  │  encode   : %s%s",
                     ms.enc.summary().c_str(), ms.enc.hist_str().c_str());
        for (int ci = 0; ci < static_cast<int>(ms.ch_e2e.size()); ++ci) {
            if (ms.ch_e2e[ci].valid())
                LOG_INFO(STAG, "  │  CH[%d] E2E(dec→push): %s%s",
                         ci, ms.ch_e2e[ci].summary().c_str(),
                         ms.ch_e2e[ci].hist_str().c_str());
            wd.merge.ch_e2e.push_back({ci, ms.ch_e2e[ci]});
        }
        LOG_INFO(STAG, "  └─────────────────────────────────────────────────────────────");
    }

    // ── 4. 更新 prev_flow 供下轮 delta 计算 ──────────────────────────────────
    if (!flow_list.empty()) {
        prev_.flow = flow_list;
    }

    // ── 5. 全局摘要 ───────────────────────────────────────────────────────────
    double overall_fps = (uptime_s > 0)
                         ? static_cast<double>(output_mgr_.total_pushed()) / uptime_s : 0.0;
    LOG_INFO(STAG, "  Overall push avg : %s   uptime=%s",
             fmt_rate(overall_fps).c_str(), fmt_uptime(uptime_s).c_str());
    LOG_INFO(STAG, "%s", SEP);

    // ── 6. 写 JSON 文件（如果配置了 stats_dir）────────────────────────────────
    if (!cfg_.stats_dir.empty()) {
        write_json_file(wd);
    }
}

// ═════════════════════════════════════════════════════════════════════════════
// 停止时打印累计摘要
// ═════════════════════════════════════════════════════════════════════════════

void MultiStreamPipeline::print_stats_summary() const {
    auto uptime_s = static_cast<uint64_t>(
        std::chrono::duration<double>(
            std::chrono::steady_clock::now() - start_time_).count());

    LOG_INFO(TAG, "=== Final Summary (uptime=%s) ===", fmt_uptime(uptime_s).c_str());
    for (int i = 0; i < static_cast<int>(channels_.size()); ++i) {
        const auto &ch = *channels_[i];
        uint64_t pulled  = ch.pull_frames();
        uint64_t decoded = ch.decoded_frames();
        uint64_t dropped = ch.dropped_decode();
        double dec_ratio = pulled > 0 ? 100.0 * decoded / pulled : 0.0;
        LOG_INFO(TAG, "  CH[%d]: pull=%llu  decode=%llu(%.1f%%)  drop=%llu",
                 i,
                 static_cast<unsigned long long>(pulled),
                 static_cast<unsigned long long>(decoded), dec_ratio,
                 static_cast<unsigned long long>(dropped));
    }
    LOG_INFO(TAG, "  Infer  : total=%llu  skip=%llu  drop=%llu",
             static_cast<unsigned long long>(infer_pool_.total_inferred()),
             static_cast<unsigned long long>(infer_pool_.total_skipped()),
             static_cast<unsigned long long>(infer_pool_.total_dropped()));
    LOG_INFO(TAG, "  Push   : total=%llu",
             static_cast<unsigned long long>(output_mgr_.total_pushed()));
}

// ═════════════════════════════════════════════════════════════════════════════
// JSON 文件写入
// ═════════════════════════════════════════════════════════════════════════════

void MultiStreamPipeline::write_json_file(const WindowData &d) const {
    // ── 生成文件路径 ──────────────────────────────────────────────────────────
    std::string dir = cfg_.stats_dir;
    // 确保目录末尾有 /
    if (!dir.empty() && dir.back() != '/') dir += '/';
    // 尝试创建目录（已存在则忽略）
    mkdir(dir.c_str(), 0755);

    std::string path = dir + "stats_" + ts_filename() + ".json";

    // ── 构建 JSON ─────────────────────────────────────────────────────────────
    JsonBuilder j;
    j.kv("ts_ms",       d.ts_ms)
     .kv("ts_iso",      d.ts_iso)
     .kv("uptime_sec",  static_cast<uint64_t>(d.uptime_sec))
     .kv("window_sec",  d.window_sec, 3)
     .kv("output_mode", d.output_mode);

    // ── 输入通道 ──────────────────────────────────────────────────────────────
    j.push_arr("channels");
    for (const auto &ci : d.channels) {
        j.begin_obj()
          .kv("id",  ci.id)
          .kv("url", ci.url);
        j.push_obj("pull")
          .kv("fps",        ci.pull_fps)
          .kv("total",      ci.pull_total);
        j.push_obj("nalu_queue")
          .kv("depth", static_cast<uint64_t>(ci.nalu_q_depth))
          .kv("max",   static_cast<uint64_t>(ci.nalu_q_max))
          .pop();
        j.pop(); // pull
        j.push_obj("decode")
          .kv("fps",      ci.dec_fps)
          .kv("total",    ci.dec_total)
          .kv("drop",     ci.dec_drop)
          .kv("drop_pct", ci.dec_drop_pct);
        if (ci.dec_lat.valid()) j.kv_lat("latency_ms", ci.dec_lat);
        j.pop(); // decode
        j.end_obj();
    }
    j.pop(); // channels

    // ── 推理池 ────────────────────────────────────────────────────────────────
    j.push_obj("infer");
    j.push_obj("queue")
      .kv("depth", static_cast<uint64_t>(d.infer_q_depth))
      .kv("max",   static_cast<uint64_t>(d.infer_q_max))
      .pop();
    j.kv("drop",            d.infer_drop)
     .kv("drop_pct",        d.infer_drop_pct)
     .kv("total_infer_fps", d.total_infer_fps)
     .kv("total_skip_fps",  d.total_skip_fps);
    j.push_arr("workers");
    for (const auto &wi : d.workers) {
        j.begin_obj()
          .kv("id",        wi.id)
          .kv("core_mask", wi.core_mask)
          .kv("infer_fps", wi.infer_fps)
          .kv("skip_fps",  wi.skip_fps)
          .kv("skip_pct",  wi.skip_pct);
        if (wi.rga.valid())  j.kv_lat("rga_ms",  wi.rga);
        if (wi.npu.valid())  j.kv_lat("npu_ms",  wi.npu);
        if (wi.post.valid()) j.kv_lat("post_ms", wi.post);
        j.end_obj();
    }
    j.pop(); // workers
    j.pop(); // infer

    // ── 输出 ──────────────────────────────────────────────────────────────────
    j.push_obj("output");
    j.kv("mode", d.output_mode);

    if (!d.is_merge) {
        // INDEPENDENT 模式
        j.kv("total_push", static_cast<uint64_t>(output_mgr_.total_pushed()));
        j.push_arr("channels");
        for (const auto &oc : d.out_channels) {
            j.begin_obj()
              .kv("id",           oc.id)
              .kv("fps",          oc.fps)
              .kv("bitrate_kbps", oc.bitrate_kbps)
              .kv("push_total",   oc.push_total)
              .kv("drop",         oc.drop)
              .kv("drop_pct",     oc.drop_pct);
            j.push_obj("queue")
              .kv("depth", static_cast<uint64_t>(oc.q_depth))
              .kv("max",   static_cast<uint64_t>(oc.q_max))
              .pop();
            if (oc.enc_lat.valid()) j.kv_lat("encode_ms", oc.enc_lat);
            if (oc.trk_lat.valid()) j.kv_lat("track_ms",  oc.trk_lat);
            if (oc.e2e_lat.valid()) j.kv_lat("e2e_ms",    oc.e2e_lat);

            j.push_obj("occupancy")
              .kv("current", oc.current_occupancy)
              .kv("peak",    oc.peak_occupancy)
              .pop();

            // 流量计数
            if (oc.has_flow) {
                j.push_obj("flow")
                  .kv("active_tracks", oc.active_tracks);
                j.push_arr("lines");
                for (const auto &fl : oc.flow_lines) {
                    j.begin_obj().kv("name", fl.name);
                    // 窗口计数
                    j.push_obj("window")
                      .kv("in",  fl.in_window)
                      .kv("out", fl.out_window);
                    j.push_arr("by_class");
                    for (const auto &cc : fl.by_class) {
                        j.begin_obj()
                          .kv("class", cc.cls)
                          .kv("in",    cc.in_w)
                          .kv("out",   cc.out_w)
                          .end_obj();
                    }
                    j.pop(); // by_class
                    j.pop(); // window
                    // 累计计数
                    j.push_obj("total")
                      .kv("in",  fl.in_total)
                      .kv("out", fl.out_total);
                    j.push_arr("by_class");
                    for (const auto &cc : fl.by_class) {
                        j.begin_obj()
                          .kv("class", cc.cls)
                          .kv("in",    cc.in_t)
                          .kv("out",   cc.out_t)
                          .end_obj();
                    }
                    j.pop(); // by_class
                    j.pop(); // total
                    j.end_obj(); // line
                }
                j.pop(); // lines
                j.push_arr("regions");
                for (const auto &fr : oc.flow_regions) {
                    j.begin_obj().kv("name", fr.name);
                    j.push_obj("window")
                      .kv("in",  fr.in_window)
                      .kv("out", fr.out_window);
                    j.pop(); // window
                    j.push_obj("total")
                      .kv("in",  fr.in_total)
                      .kv("out", fr.out_total);
                    j.pop(); // total
                    j.kv("current_inside", fr.current_inside);
                    j.end_obj(); // region
                }
                j.pop(); // regions
                j.pop(); // flow
            }
            j.end_obj(); // channel
        }
        j.pop(); // channels

    } else {
        // MERGE 模式
        j.push_obj("merge")
          .kv("fps",          d.merge.fps)
          .kv("bitrate_kbps", d.merge.bitrate_kbps)
          .kv("push_total",   d.merge.push_total);
        if (d.merge.enc_lat.valid()) j.kv_lat("encode_ms", d.merge.enc_lat);
        j.push_arr("ch_e2e");
        for (const auto &ce : d.merge.ch_e2e) {
            if (ce.e2e.valid()) {
                j.begin_obj().kv("ch_id", ce.id);
                j.kv_lat("e2e_ms", ce.e2e);
                j.end_obj();
            }
        }
        j.pop(); // ch_e2e
        j.pop(); // merge
    }
    j.pop(); // output

    std::string json = j.finish();

    // ── 写文件 ────────────────────────────────────────────────────────────────
    std::ofstream f(path);
    if (!f.is_open()) {
        LOG_WARN(STAG, "Failed to open stats file: %s", path.c_str());
        return;
    }
    f << json;
    f.close();
    LOG_INFO(STAG, "Stats written → %s", path.c_str());
}

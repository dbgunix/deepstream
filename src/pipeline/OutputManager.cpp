#include "OutputManager.h"
#include "../common/Logger.h"
#include "../common/Types.h"

#include <chrono>
#include <mk_mediakit.h>
#include <unistd.h>
#include <iostream>
#include <sstream>
#include <thread>

static constexpr const char *TAG = "OutputManager";

// ─────────────────────────────────────────────────────────────────────────────
// 解析计数线字符串 "x1,y1,x2,y2[;x1,y1,x2,y2...]"
// ─────────────────────────────────────────────────────────────────────────────
static std::vector<FlowCounter::Line> parse_count_lines(const std::string &s) {
  std::vector<FlowCounter::Line> result;
  if (s.empty())
    return result;
  // 按 ';' 分割多条线
  std::istringstream ss(s);
  std::string token;
  int idx = 0;
  while (std::getline(ss, token, ';')) {
    float x1, y1, x2, y2;
    if (sscanf(token.c_str(), "%f,%f,%f,%f", &x1, &y1, &x2, &y2) == 4) {
      FlowCounter::Line l;
      l.x1 = x1;
      l.y1 = y1;
      l.x2 = x2;
      l.y2 = y2;
      l.name = "L" + std::to_string(idx++);
      result.push_back(l);
    }
  }
  return result;
}

// ─────────────────────────────────────────────────────────────────────────────
// 解析 ROI 区域字符串 "x1,y1,x2,y2,x3,y3,...[;x1,y1,...]"
// ─────────────────────────────────────────────────────────────────────────────
static std::vector<FlowCounter::Region> parse_count_rois(const std::string &s) {
  std::vector<FlowCounter::Region> result;
  if (s.empty())
    return result;
  std::istringstream ss(s);
  std::string token;
  int idx = 0;
  while (std::getline(ss, token, ';')) {
    FlowCounter::Region r;
    std::istringstream ts(token);
    std::string val;
    std::vector<float> nums;
    while (std::getline(ts, val, ',')) {
      nums.push_back(static_cast<float>(atof(val.c_str())));
    }
    if (nums.size() >= 6 && nums.size() % 2 == 0) {
      for (size_t i = 0; i < nums.size(); i += 2)
        r.vertices.push_back({nums[i], nums[i + 1]});
      r.name = "R" + std::to_string(idx++);
      result.push_back(r);
    }
  }
  return result;
}

// ─────────────────────────────────────────────────────────────────────────────
// 将 ByteTrack STrack 转为 TrackedObject（过滤需要的类别）
// ─────────────────────────────────────────────────────────────────────────────
static std::vector<TrackedObject>
stracks_to_objs(const std::vector<STrack> &tracks,
                const std::vector<int> &filter_classes) {
  std::vector<TrackedObject> objs;
  objs.reserve(tracks.size());
  for (const auto &t : tracks) {
    if (!filter_classes.empty()) {
      bool found = false;
      for (int c : filter_classes) {
        if (t.label == c) {
          found = true;
          break;
        }
      }
      if (!found)
        continue;
    }
    TrackedObject o;
    o.track_id = t.track_id;
    o.label = t.label;
    o.x1 = t.tlbr[0];
    o.y1 = t.tlbr[1];
    o.x2 = t.tlbr[2];
    o.y2 = t.tlbr[3];
    o.score = t.score;
    o.tracklet_len = t.tracklet_len;

    objs.push_back(o);
  }
  LOG_DEBUG("OutputManager",
            "stracks_to_objs: input %zu tracks -> output %zu objects",
            tracks.size(), objs.size());
  return objs;
}

OutputManager::OutputManager() = default;

OutputManager::~OutputManager() { stop(); }

bool OutputManager::init(const Config &cfg, int num_channels,
                         std::shared_ptr<LatestResultCache> result_cache) {
  cfg_ = cfg;
  mode_ = cfg.output_mode;
  num_channels_ = num_channels;
  result_cache_ = std::move(result_cache);

  // ZLMediaKit 环境初始化（只需一次）
  mk_config zlm_cfg{};
  zlm_cfg.ini_is_path = 1;
  zlm_cfg.ini = cfg.zlm_ini_path.c_str();
  zlm_cfg.log_level = cfg.log_level;
  mk_env_init(&zlm_cfg);

    // 动态获取当前绝对路径，兼顾“跨机器部署”和“定位准确性”
    char cwd[1024];
    std::string root_path = "./www";
    if (getcwd(cwd, sizeof(cwd)) != nullptr) {
        root_path = std::string(cwd) + "/www";
        LOG_INFO(TAG, "Detected absolute path for web root: %s", root_path.c_str());
    }
    
    // 检查目录是否存在
    if (access(root_path.c_str(), F_OK) != 0) {
        LOG_WARN(TAG, "Static web directory '%s' not found! Web UI may return 404.", root_path.c_str());
    }
    
    mk_set_option("http.rootPath", root_path.c_str());
    mk_set_option("http.default_page", "index.html");
    mk_set_option("http.allow_cross_domains", "1");
    mk_set_option("http.charSet", "utf-8");

    LOG_INFO(TAG, "ZLMediaKit HTTP server started at port %d", cfg.zlm_http_port);
    
    uint16_t http_port = mk_http_server_start(static_cast<uint16_t>(cfg.zlm_http_port), 0);
  uint16_t rtmp_port =
      mk_rtmp_server_start(static_cast<uint16_t>(cfg.zlm_rtmp_port), 0);
  uint16_t rtsp_port =
      mk_rtsp_server_start(static_cast<uint16_t>(cfg.zlm_rtsp_port), 0);

  if (http_port == 0)
    LOG_WARN(TAG, "Failed to start HTTP server on port %d", cfg.zlm_http_port);
  if (rtmp_port == 0)
    LOG_WARN(TAG, "Failed to start RTMP server on port %d", cfg.zlm_rtmp_port);
  if (rtsp_port == 0)
    LOG_WARN(TAG, "Failed to start RTSP server on port %d", cfg.zlm_rtsp_port);

  LOG_INFO(TAG, "ZLMediaKit servers started: RTMP=%d RTSP=%d HTTP=%d",
           rtmp_port, rtsp_port, http_port);

  if (mode_ == OutputMode::MERGE) {
    // MERGE 模式：为每路输入通道分配独立的 E2E 延迟追踪器
    merge_ch_e2e_.clear();
    for (int i = 0; i < num_channels; ++i) {
      merge_ch_e2e_.push_back(std::make_unique<LatencyTracker>());
    }

    // ── MERGE 模式初始化 ─────────────────────────────────────────────
    if (!composer_.init(cfg, num_channels)) {
      LOG_ERROR(TAG, "FrameCompositor init failed");
      return false;
    }
    if (!merge_encoder_.init(cfg)) {
      LOG_ERROR(TAG, "MppEncoder(merge) init failed");
      return false;
    }
    if (!merge_pusher_.start(cfg)) {
      LOG_ERROR(TAG, "ZlmPusher(merge) start failed");
      return false;
    }
    LOG_INFO(TAG, "OutputManager MERGE mode: %d channels → 1 stream",
             num_channels);
  } else {
    // ── INDEPENDENT 模式初始化 ───────────────────────────────────────
    channels_.reserve(num_channels);
    for (int i = 0; i < num_channels; ++i) {
      auto ch = std::make_unique<ChannelOutput>(
          static_cast<size_t>(cfg.encode_queue_size));

      // OSD：为了避免产生拖影（直接修改解码参考帧会导致画面污染），
      // 建议始终使用 non-inplace 模式（在拷贝出的新 buffer 上绘制）
      // 允许延迟初始化：如果宽度为 0，则由推流线程根据首帧分辨率自适应初始化
      if (cfg.output_width > 0 && cfg.output_height > 0) {
        bool use_inplace = false;
        if (!ch->osd.init(cfg.output_width, cfg.output_height, use_inplace)) {
          LOG_ERROR(TAG, "ch%d OSD init failed", i);
          return false;
        }
        if (!ch->encoder.init(cfg)) {
          LOG_ERROR(TAG, "ch%d encoder init failed", i);
          return false;
        }
      } else {
        LOG_INFO(TAG, "ch%d output resolution set to 0, entering auto-detect mode", i);
      }

      // 每路流名：<output_stream>_ch0 / _ch1 / ...
      std::string stream_name = cfg.output_stream + "_ch" + std::to_string(i);
      if (!ch->pusher.start(cfg, stream_name)) {
        LOG_ERROR(TAG, "ch%d pusher start failed", i);
        return false;
      }

      // ── ByteTracker 初始化（按需）────────────────────────────────────
      if (cfg.enable_tracking) {
        ch->tracker = std::make_unique<ByteTracker>(
            cfg.fps, cfg.track_buffer, cfg.track_thresh, cfg.track_high_thresh,
            cfg.track_match_thresh);
        LOG_INFO(TAG, "ch%d ByteTracker enabled (fps=%d buf=%d)", i, cfg.fps,
                 cfg.track_buffer);

        // ── FlowCounter 初始化（绊线 / ROI 区域 / 全局）────────────────
        ch->counter = std::make_unique<FlowCounter>();
        bool has_lines = false, has_rois = false;
        if (i < static_cast<int>(cfg.count_lines.size()) &&
            !cfg.count_lines[i].empty()) {
          auto lines = parse_count_lines(cfg.count_lines[i]);
          for (auto &l : lines)
            ch->counter->add_line(l);
          has_lines = !lines.empty();
          LOG_INFO(TAG, "ch%d FlowCounter: %d line(s)", i,
                   static_cast<int>(lines.size()));
        }
        if (i < static_cast<int>(cfg.count_rois.size()) &&
            !cfg.count_rois[i].empty()) {
          auto rois = parse_count_rois(cfg.count_rois[i]);
          for (auto &r : rois)
            ch->counter->add_region(r);
          has_rois = !rois.empty();
          LOG_INFO(TAG, "ch%d FlowCounter: %d ROI region(s)", i,
                   static_cast<int>(rois.size()));
        }
        if (!has_lines && !has_rois) {
          LOG_INFO(TAG, "ch%d FlowCounter: global mode", i);
        }
        ch->counter->set_frame_size(cfg.output_width, cfg.output_height);
        ch->counter->set_cooldown(cfg.fps / 2); // 0.5 秒防抖
      }

      channels_.push_back(std::move(ch));
      LOG_INFO(TAG, "ch%d → rtmp://localhost:%d/%s/%s_ch%d", i,
               cfg.zlm_rtmp_port, cfg.output_app.c_str(),
               cfg.output_stream.c_str(), i);
    }
    LOG_INFO(TAG, "OutputManager INDEPENDENT mode: %d streams", num_channels);
  }

  return true;
}

void OutputManager::start() {
  running_.store(true);

  if (mode_ == OutputMode::MERGE) {
    merge_thread_ = std::thread(&OutputManager::merge_thread_fn, this);
  } else {
    for (int i = 0; i < num_channels_; ++i) {
      channels_[i]->encode_thread =
          std::thread(&OutputManager::encode_thread_fn, this, i);
      LOG_INFO(TAG, "ch%d encode thread started", i);
    }
  }
  LOG_INFO(TAG, "OutputManager started");
}

void OutputManager::stop() {
  running_.store(false);

  if (mode_ == OutputMode::MERGE) {
    if (merge_thread_.joinable())
      merge_thread_.join();
    merge_pusher_.stop();
  } else {
    for (auto &ch : channels_) {
      ch->encode_queue.notify_stop();
      if (ch->encode_thread.joinable())
        ch->encode_thread.join();
      ch->pusher.stop();
    }
  }
  LOG_INFO(TAG, "OutputManager stopped (total push=%llu)",
           static_cast<unsigned long long>(push_total_.load()));
}

// ─────────────────────────────────────────────────────────────────────────────
// 入口：接收推理结果
// ─────────────────────────────────────────────────────────────────────────────

void OutputManager::on_infer_result(InferResultPtr result) {
  if (!result)
    return;

  if (mode_ == OutputMode::MERGE) {
    if (result_cache_) {
      result_cache_->update(result->channel_id, result);
    }
  } else {
    int ch_id = result->channel_id;
    if (ch_id < 0 || ch_id >= num_channels_)
      return;
    auto &ch = *channels_[ch_id];

    // 方案 C：更新实时人数统计
    int count = static_cast<int>(result->detections.size());
    ch.current_detect_count.store(count, std::memory_order_relaxed);

    // 竞争更新 5s 窗口峰值
    int prev_peak = ch.window_peak_detect_count.load(std::memory_order_relaxed);
    while (count > prev_peak && !ch.window_peak_detect_count.compare_exchange_weak(prev_peak, count));

    // ── 序列重排 ─────────────────────────────────────────────────────────
    {
      std::lock_guard<std::mutex> lg(ch.reorder_mu);
      ch.reorder_map[result->seq] = std::move(result);

      // 尝试从 next_seq 开始连续推入队列
      while (true) {
        auto it = ch.reorder_map.find(ch.next_seq);
        if (it == ch.reorder_map.end()) {
          // 自愈逻辑：如果 next_seq 落后于 map 中最小序号且积压开始出现，自动跳跃
          if (!ch.reorder_map.empty() && 
              ch.next_seq < ch.reorder_map.begin()->first && 
              ch.reorder_map.size() > 5) {
            LOG_DEBUG(TAG, "ch%d: next_seq(%llu) behind map start(%llu), jumping",
                      ch_id, (unsigned long long)ch.next_seq, 
                      (unsigned long long)ch.reorder_map.begin()->first);
            ch.next_seq = ch.reorder_map.begin()->first;
            continue;
          }
          break;
        }

        InferResultPtr ready = std::move(it->second);
        ch.reorder_map.erase(it);
        ch.next_seq++;

        // 如果该帧是被推理池丢弃的，不进入编码队列，直接忽略
        if (ready->is_dropped)
          continue;

        // 入队编码队列
        bool ok = ch.encode_queue.push_or_drop(std::move(ready));
        if (!ok) {
          uint64_t tot =
              ch.stats.dropped_encode.fetch_add(1, std::memory_order_relaxed) +
              1;
          if (tot % 1000 == 1) {
            LOG_DEBUG(TAG,
                      "ch%d frame dropped: encode_queue full "
                      "(depth=%zu/cap=%zu total_drop=%llu)",
                      ch_id, ch.encode_queue.size(), ch.encode_queue.max_size(),
                      (unsigned long long)tot);
          }
        }
      }

      // 防火墙：防止重排缓存无限增长
      if (ch.reorder_map.size() > 40) {
        LOG_WARN(TAG,
                 "ch%d reorder cache too large (%zu), force forwarding to next frame",
                 ch_id, ch.reorder_map.size());
        ch.next_seq = ch.reorder_map.rbegin()->first;
        ch.reorder_map.clear();
      }
    }
  }
}

// ─────────────────────────────────────────────────────────────────────────────
// MERGE 合成线程
// ─────────────────────────────────────────────────────────────────────────────

void OutputManager::merge_thread_fn() {
  LOG_INFO(TAG, "[merge] thread started");

  uint32_t pts = 0;
  const uint32_t frame_interval_ms = 1000u / static_cast<uint32_t>(cfg_.fps);

  while (running_.load()) {
    // 收集各路最新 InferResult
    std::vector<InferResultPtr> latest(num_channels_);
    for (int i = 0; i < num_channels_; ++i) {
      latest[i] = result_cache_ ? result_cache_->get(i) : nullptr;
    }

    // 合成画布（RGA NV12 拼贴）
    DmaBuf *canvas = composer_.compose(latest);
    if (canvas) {
      // MPP 编码（计时）
      const uint64_t t_enc0 = now_us();
      EncodedPacketPtr encoded = merge_encoder_.encode(
          canvas->fd, composer_.canvas_width(), composer_.canvas_height(),
          composer_.canvas_hor_stride(), composer_.canvas_ver_stride(), pts);
      merge_encode_latency_.record(now_us() - t_enc0);

      if (encoded) {
        merge_push_bytes_.fetch_add(encoded->data.size(),
                                    std::memory_order_relaxed);
        merge_pusher_.push(encoded);
        push_total_.fetch_add(1, std::memory_order_relaxed);

        // 记录每路输入通道的全链路 E2E 延迟
        // latest[i] 是本次合成时该通道最新的推理结果，其 frame->decode_done_us
        // 是该帧被 MPP 解码完成的时刻；push 完成时刻减去它即为全链路耗时。
        const uint64_t t_push_done = now_us();
        for (int ci = 0; ci < num_channels_; ++ci) {
          if (latest[ci] && latest[ci]->frame &&
              latest[ci]->frame->decode_done_us > 0 &&
              ci < static_cast<int>(merge_ch_e2e_.size())) {
            merge_ch_e2e_[ci]->record(t_push_done -
                                      latest[ci]->frame->decode_done_us);
          }
        }
      }
      composer_.release(canvas);
    }

    pts += frame_interval_ms;

    // 控制帧率（简单 sleep，实际应使用帧定时器）
    std::this_thread::sleep_for(std::chrono::milliseconds(frame_interval_ms));
  }

  LOG_INFO(TAG, "[merge] thread stopped");
}

// ─────────────────────────────────────────────────────────────────────────────
// INDEPENDENT 编码线程（每路一个）
// ─────────────────────────────────────────────────────────────────────────────

void OutputManager::encode_thread_fn(int channel_id) {
  LOG_INFO(TAG, "[encode ch%d] thread started", channel_id);
  auto &ch = *channels_[channel_id];

  while (running_.load()) {
    auto result_opt = ch.encode_queue.pop_wait(100 /*ms*/);
    if (!result_opt)
      continue;

    InferResultPtr result = std::move(*result_opt);
    const auto &frame = result->frame;
    if (!frame || frame->dma_fd < 0)
      continue;

    // ── 延迟初始化检查 (Lazy Initialization) ──────────────────────────
    // 如果 OSD 模块尚未初始化（代表进入了全自动探测模式），则根据首帧分辨率进行初始化
    if (!ch.osd.isInited()) {
        int w = frame->width;
        int h = frame->height;
        LOG_INFO("OutputManager", "ch%d first frame detect: %dx%d, initializing OSD/Encoder", 
                 channel_id, w, h);
        if (!ch.osd.init(w, h, false)) {
            LOG_ERROR("OutputManager", "ch%d lazy OSD init failed", channel_id);
            continue;
        }
        // 临时的配置副本，用于触发编码器初始化
        Config lazy_cfg = cfg_;
        lazy_cfg.output_width = w;
        lazy_cfg.output_height = h;
        if (!ch.encoder.init(lazy_cfg)) {
            LOG_ERROR("OutputManager", "ch%d lazy encoder init failed", channel_id);
            continue;
        }
    }

    // ── fps 自动检测（前几帧通过 PTS 间隔推算实际帧率）───────────────────
    if (!ch.fps_detected) {
        if (ch.detect_frame_count > 0) {
            int64_t delta = static_cast<int64_t>(frame->pts)
                          - static_cast<int64_t>(ch.prev_detect_pts);
            if (delta > 10 && delta < 500) {
                ch.detect_pts_sum += static_cast<uint64_t>(delta);
                ch.detect_valid_count++;
            }
        }
        ch.prev_detect_pts = frame->pts;
        ch.detect_frame_count++;

        if (ch.detect_valid_count >= 5) {
            uint32_t avg_interval = static_cast<uint32_t>(
                ch.detect_pts_sum / ch.detect_valid_count);
            int detected = (avg_interval > 0)
                ? static_cast<int>((1000 + avg_interval / 2) / avg_interval)
                : cfg_.fps;
            detected = std::max(1, std::min(120, detected));

            ch.actual_fps = detected;
            ch.fps_detected = true;

            if (detected != cfg_.fps) {
                LOG_INFO(TAG, "ch%d: auto-detected fps=%d (PTS interval=%ums, cfg=%d), reconfiguring pipeline",
                         channel_id, detected, avg_interval, cfg_.fps);
                ch.encoder.reconfigure_fps(detected);
                ch.pusher.update_fps(detected);
                if (ch.tracker)
                    ch.tracker->reconfigure_fps(detected);
                if (ch.counter)
                    ch.counter->set_cooldown(detected / 2);
            } else {
                LOG_INFO(TAG, "ch%d: detected fps=%d matches cfg", channel_id, detected);
            }
        }
        if (ch.detect_frame_count >= 30 && !ch.fps_detected) {
            ch.fps_detected = true;
            ch.actual_fps = cfg_.fps;
            LOG_WARN(TAG, "ch%d: fps detection failed after %d frames, using cfg.fps=%d",
                     channel_id, ch.detect_frame_count, cfg_.fps);
        }
    }

    ch.frame_id_seq++;
    const int fid = ch.frame_id_seq;

    // ── 跟踪逻辑（仅在推理帧上运行 update，跳帧时 predict_only）────────
    DmaBuf *osd_buf = nullptr;
    uint64_t t_trk0 = now_us();
    if (ch.tracker) {
      constexpr int kPredictGracePeriod = 5;
      std::vector<STrack> tracks;
      if (result->has_detections) {
        ch.no_detect_streak = 0;
        LOG_DEBUG(TAG, "ch%d frame %llu passing %zu detections to ByteTracker",
                  channel_id, (unsigned long long)fid,
                  result->detections.size());
        tracks = ch.tracker->update(result->detections, fid);
        LOG_DEBUG(TAG, "ch%d frame %llu ByteTracker returned %zu tracks",
                  channel_id, (unsigned long long)fid, tracks.size());
      } else if (result->was_inferred && ++ch.no_detect_streak > kPredictGracePeriod) {
        // 连续多帧推理都没检测到目标，目标确实已离开，正式清理轨迹
        tracks = ch.tracker->update({}, fid);
      } else {
        // 跳帧或宽限期内的短暂漏检：Kalman 预测维持轨迹平滑
        ch.tracker->predict_only();
        for (auto *t : ch.tracker->active_tracks()) {
          tracks.push_back(*t);
        }
      }

      // 流量计数更新（按 count_classes 过滤后再传入）
      if (ch.counter) {
        std::vector<STrack> counted_tracks;
        if (cfg_.count_classes.empty()) {
          counted_tracks = tracks;
        } else {
          for (const auto &t : tracks) {
            for (int c : cfg_.count_classes) {
              if (t.label == c) { counted_tracks.push_back(t); break; }
            }
          }
        }
        ch.counter->update(counted_tracks, fid, frame->width, frame->height);
        int gc_interval = (ch.actual_fps > 0) ? ch.actual_fps : cfg_.fps;
        if (gc_interval > 0 && fid % gc_interval == 0)
          ch.counter->gc(fid);
      }

      // OSD：组合绘制（跟踪框 + 流量线 + 计数文字）
      std::vector<RgaOsd::FlowLineOverlay> overlays;
      if (ch.counter) {
        auto ldefs = ch.counter->line_defs();
        auto lcnts = ch.counter->counts();

        if (ldefs.empty() && !ch.counter->has_regions() && !lcnts.empty()) {
          RgaOsd::FlowLineOverlay flo;
          flo.x1 = -1;
          flo.name = "Global";
          flo.total_in = lcnts[0].total_in;
          flo.total_out = lcnts[0].total_out;
          overlays.push_back(flo);
        } else {
          for (size_t li = 0; li < ldefs.size(); ++li) {
            RgaOsd::FlowLineOverlay flo;
            flo.x1 = ldefs[li].x1;
            flo.y1 = ldefs[li].y1;
            flo.x2 = ldefs[li].x2;
            flo.y2 = ldefs[li].y2;
            flo.name = ldefs[li].name.empty() ? ("L" + std::to_string(li))
                                              : ldefs[li].name;
            if (li < lcnts.size()) {
              flo.total_in = lcnts[li].total_in;
              flo.total_out = lcnts[li].total_out;
            }
            overlays.push_back(flo);
          }
        }
      }

      // 构建 ROI 区域 overlays
      std::vector<RgaOsd::FlowRegionOverlay> region_overlays;
      if (ch.counter && ch.counter->has_regions()) {
        auto rdefs = ch.counter->region_defs();
        auto rcnts = ch.counter->region_counts();
        for (size_t ri = 0; ri < rdefs.size(); ++ri) {
          RgaOsd::FlowRegionOverlay ro;
          ro.vertices = rdefs[ri].vertices;
          ro.name = rdefs[ri].name.empty() ? ("R" + std::to_string(ri))
                                           : rdefs[ri].name;
          if (ri < rcnts.size()) {
            ro.total_in = rcnts[ri].total_in;
            ro.total_out = rcnts[ri].total_out;
            ro.current_inside = rcnts[ri].current_inside;
          }
          region_overlays.push_back(ro);
        }
      }

      // ── 方向判定（EMA 平滑 + 迟滞切换）──────────────────────────────────
      auto tracked_objs = stracks_to_objs(tracks, cfg_.count_classes);
      {
        // kAlpha：EMA 系数；kThreshH/L：归一化速度阈值（相对目标高度）
        // mean[5] 单位是 像素/帧，÷ h 后得到归一化速度（无量纲）
        // 静止目标 Kalman 速度噪声约 h/160/帧 → 归一化后约 0.006/帧
        // 行走目标归一化速度约 0.03~0.15，故 H=0.03 可区分运动与静止
        constexpr float kAlpha     = 0.2f;   // EMA 系数（~5帧窗口）
        constexpr float kThreshH   = 0.03f;  // 触发切换阈值（归一化速度，相对目标高度）
        constexpr int   kMinFrames = 20;     // Kalman 收敛前不做判定

        for (auto &o : tracked_objs) {
          if (o.tracklet_len < kMinFrames) continue;

          float raw_vy = 0.f, raw_h = 1.f;
          for (const auto &t : tracks) {
            if (t.track_id == o.track_id) {
              raw_vy = t.kf_state.mean[5];
              raw_h  = std::max(t.kf_state.mean[3], 1.f);
              break;
            }
          }

          // 归一化：速度 ÷ 目标高度，消除目标大小/距离差异
          float norm_vy = raw_vy / raw_h;

          auto &ds = ch.track_dir[o.track_id];
          ds.vy_ema += kAlpha * (norm_vy - ds.vy_ema);

          // 死区迟滞：|vy_ema| > kThreshH 才切换，死区内保持上一帧方向
          if      (ds.vy_ema >  kThreshH) ds.direction =  1;
          else if (ds.vy_ema < -kThreshH) ds.direction = -1;

          o.direction = ds.direction;
        }

        // 低频 GC：每 200 帧清理一次已消失的轨迹
        if (fid % 200 == 0 && !ch.track_dir.empty()) {
          for (auto it = ch.track_dir.begin(); it != ch.track_dir.end(); ) {
            bool alive = false;
            for (const auto &o : tracked_objs) {
              if (o.track_id == it->first) { alive = true; break; }
            }
            if (!alive) it = ch.track_dir.erase(it); else ++it;
          }
        }
      }
      // FlowCounter 方向覆盖（绊线/ROI 穿越具有更高语义优先级）
      if (ch.counter) {
        bool line_mode = ch.counter->has_lines();
        for (auto &o : tracked_objs) {
          int dir = ch.counter->crossing_direction(o.track_id);
          if (dir != 0) {
            o.direction = dir;
          } else if (line_mode) {
            // 绊线模式下未穿越前保持橙色（direction=0），不显示 EMA 预测方向
            o.direction = 0;
          }
        }
      }

      osd_buf = ch.osd.draw_combined(frame, tracked_objs, overlays, region_overlays);

      // 更新流量快照（供 stats 线程读取）
      if (ch.counter) {
        FlowStats snap;
        snap.channel_id = channel_id;
        snap.active_tracks = static_cast<int>(tracks.size());
        auto lcs = ch.counter->counts();
        for (auto &lc : lcs) {
          FlowLineCount flc;
          flc.line_name = lc.line_name;
          flc.total_in = lc.total_in;
          flc.total_out = lc.total_out;
          for (auto &[cls, p] : lc.by_class)
            flc.by_class.push_back({cls, p});
          snap.lines.push_back(flc);
        }
        if (ch.counter->has_regions()) {
          auto rcs = ch.counter->region_counts();
          for (auto &rc : rcs) {
            FlowRegionCount frc;
            frc.region_name = rc.region_name;
            frc.total_in = rc.total_in;
            frc.total_out = rc.total_out;
            frc.current_inside = rc.current_inside;
            for (auto &[cls, p] : rc.by_class)
              frc.by_class.push_back({cls, p});
            snap.regions.push_back(frc);
          }
        }
        std::lock_guard<std::mutex> lg(ch.flow_mu);
        ch.flow_snap = std::move(snap);
      }
      ch.track_latency.record(now_us() - t_trk0);
    } else {
      // 未启用跟踪：普通 OSD
      if (result->has_detections && !result->detections.empty()) {
        osd_buf = ch.osd.draw(frame, result->detections);
      }
    }

    // ── MPP 编码 ────────────────────────────────────────────────────────
    // 使用 OSD 输出帧（non-inplace）或原始帧（inplace）
    int enc_fd = osd_buf ? osd_buf->fd : frame->dma_fd;
    int enc_w = osd_buf ? osd_buf->width : frame->width;
    int enc_h = osd_buf ? osd_buf->height : frame->height;
    int enc_hs = osd_buf ? osd_buf->hor_stride : frame->hor_stride;
    int enc_vs = osd_buf ? osd_buf->ver_stride : frame->ver_stride;

    // ── PTS 平滑（跟随源 PTS，仅在循环接缝处补偿）──────────────────────
    uint64_t raw_pts = frame->pts;
    int effective_fps = (ch.actual_fps > 0) ? ch.actual_fps : cfg_.fps;
    uint32_t nominal_interval = 1000u / static_cast<uint32_t>(std::max(effective_fps, 1));

    if (ch.last_raw_pts > 0 && raw_pts + 500 < ch.last_raw_pts) {
        // 源 PTS 大幅回退 → 视频循环接缝，用上一帧输出 PTS + 一帧间隔作为新起点
        ch.pts_offset = ch.last_out_pts + nominal_interval - raw_pts;
    }
    ch.last_raw_pts = raw_pts;

    uint64_t cur_pts = raw_pts + ch.pts_offset;
    if (cur_pts <= ch.last_out_pts)
        cur_pts = ch.last_out_pts + 1;
    ch.last_out_pts = cur_pts;

    const uint64_t t_enc0 = now_us();
    EncodedPacketPtr encoded =
        ch.encoder.encode(enc_fd, enc_w, enc_h, enc_hs, enc_vs, cur_pts);
    ch.encode_latency.record(now_us() - t_enc0);

    // 归还 OSD 缓冲（改为延迟 4 帧释放，不仅能防止硬件读写冲突，还能保持异步高性能）
    if (osd_buf) {
        ch.osd_history.push_back(osd_buf);
        if (ch.osd_history.size() > 4) {
            DmaBuf *old_buf = ch.osd_history.front();
            ch.osd_history.pop_front();
            ch.osd.release(old_buf);
        }
    }

    if (encoded) {
      ch.stats.push_bytes.fetch_add(encoded->data.size(),
                                    std::memory_order_relaxed);
      ch.pusher.push(encoded);
      push_total_.fetch_add(1, std::memory_order_relaxed);

      if (frame->decode_done_us > 0) {
        ch.stats.e2e_latency.record(now_us() - frame->decode_done_us);
      }
      ch.stats.push_frames.fetch_add(1, std::memory_order_relaxed);
    }
  }

  LOG_INFO(TAG, "[encode ch%d] stopped (pushed=%llu)", channel_id,
           static_cast<unsigned long long>(ch.stats.push_frames.load()));
}

// ─────────────────────────────────────────────────────────────────────────────
// Stats 快照接口
// ─────────────────────────────────────────────────────────────────────────────

std::vector<OutputManager::ChannelOutSnap>
OutputManager::snapshot_channel_outputs() {
  std::vector<ChannelOutSnap> snaps;
  for (int i = 0; i < static_cast<int>(channels_.size()); ++i) {
    auto &ch = *channels_[i];
    ChannelOutSnap s;
    s.ch_id = i;
    s.push_frames_cumul = ch.stats.push_frames.load(std::memory_order_relaxed);
    s.push_bytes_cumul = ch.stats.push_bytes.load(std::memory_order_relaxed);
    s.dropped_cumul = ch.stats.dropped_encode.load(std::memory_order_relaxed);
    s.queue_depth = ch.encode_queue.size();
    s.queue_max = ch.encode_queue.max_size();
    s.enc = ch.encode_latency.snapshot_and_reset();
    s.trk = ch.track_latency.snapshot_and_reset();
    s.e2e = ch.stats.e2e_latency.snapshot_and_reset();
    
    // 方案 C：从原子变量提取人数并重置峰值
    s.current_occupancy = ch.current_detect_count.load(std::memory_order_relaxed);
    s.peak_occupancy = ch.window_peak_detect_count.exchange(0, std::memory_order_relaxed);
    
    snaps.push_back(s);
  }
  return snaps;
}

std::vector<FlowStats> OutputManager::snapshot_flow_stats() const {
  std::vector<FlowStats> result;
  for (auto &ch : channels_) {
    if (!ch->tracker)
      continue;
    std::lock_guard<std::mutex> lg(ch->flow_mu);
    result.push_back(ch->flow_snap);
  }
  return result;
}

OutputManager::MergeOutSnap OutputManager::snapshot_merge_output() {
  MergeOutSnap s;
  s.push_frames_cumul = push_total_.load(std::memory_order_relaxed);
  s.push_bytes_cumul = merge_push_bytes_.load(std::memory_order_relaxed);
  s.enc = merge_encode_latency_.snapshot_and_reset();
  s.ch_e2e.reserve(merge_ch_e2e_.size());
  for (auto &tracker_ptr : merge_ch_e2e_) {
    s.ch_e2e.push_back(tracker_ptr->snapshot_and_reset());
  }
  return s;
}


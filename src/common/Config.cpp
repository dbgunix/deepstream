#include "Config.h"
#include "Logger.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>

static void print_usage(const char *prog) {
  fprintf(
      stderr,
      "Usage: %s [options]\n"
      "\n"
      "Input/Output:\n"
      "  --input <url>          RTSP input URL (repeat for multi-stream)\n"
      "  --output-app <app>     ZLMediaKit app name (default: live)\n"
      "  --output-stream <str>  ZLMediaKit stream name (default: deepstream)\n"
      "  --output-mode <mode>   Output mode: merge or independent (default: "
      "independent)\n"
      "  --output-width <n>     Output width (default: 0, auto-detect)\n"
      "  --output-height <n>    Output height (default: 0, auto-detect)\n"
      "  --grid-cols <n>        Columns in merge grid layout (default: 2)\n"
      "  --http-port <n>        ZLMediaKit HTTP/WS port (default: 20080)\n"
      "  --rtsp-port <n>        ZLMediaKit RTSP port (default: 10554)\n"
      "  --rtmp-port <n>        ZLMediaKit RTMP port (default: 11935)\n"
      "\n"
      "Video:\n"
      "  --fps <n>              Target FPS (default: 30)\n"
      "  --bitrate <bps>        Encode bitrate in bps (default: 4000000)\n"
      "\n"
      "YOLO:\n"
      "  --model <path>         RKNN model path (default: ./models/person5_n_relu.rknn)\n"
      "  --labels <path>        Labels text file (optional, default: ./models/person5_labels.txt)\n"
      "  --conf <f>             Confidence threshold (default: 0.45)\n"
      "  --nms <f>              NMS threshold (default: 0.45)\n"
      "  --infer-workers <n>    Inference thread count (default: 6)\n"
      "  --infer-interval <n>   Inference interval: 1=every frame (default: "
      "1)\n"
      "  --zero-copy-infer      Enable rknn_set_io_mem zero-copy (RKNN RT >= "
      "1.4.0)\n"
      "\n"
      "Tracking & Counting:\n"
      "  --enable-tracking      Enable ByteTrack multi-object tracking\n"
      "  --count-classes <ids>  Global filter: class IDs to keep (default: 0)\n"
      "                         Affects tracking, OSD drawing and counting.\n"
      "                         e.g. --count-classes 0,2 (person,car)\n"
      "  --count-line-ch0 <l>   Counting line for ch0: x1,y1,x2,y2 (normalized "
      "0-1)\n"
      "  --count-line-ch1 <l>   Counting line for ch1 (same format)\n"
      "  --count-roi-ch0 <r>    ROI region for ch0: x1,y1,x2,y2,...,xN,yN "
      "(normalized 0-1, >=3 vertices)\n"
      "                         Multiple regions separated by ';'\n"
      "  --count-roi-ch1 <r>    ROI region for ch1 (same format)\n"
      "  --track-thresh <f>     Track init score threshold (default: 0.5)\n"
      "  --track-high-thresh <f> High-score detection threshold (default: "
      "0.6)\n"
      "  --track-match-thresh <f> IoU match threshold (default: 0.8)\n"
      "  --track-buffer <n>     Track buffer frames (default: 30)\n"
      "\n"
      "Misc:\n"
      "Pipeline Buffers:\n"
      "  --infer-queue-size <n> Infer input queue cap (default: 8, "
      "actual=max(P*4,n))\n"
      "  --encode-queue-size <n> Per-channel encode queue cap (default: 8)\n"
      "\n"
      "Misc:\n"
      "  --stats-interval <n>   Stats report interval in seconds (default: 5, "
      "0=disable)\n"
      "  --stats-dir <path>     Directory to write JSON stats files (one per "
      "interval)\n"
      "  --log-level <0-3>      Log level: 0=DEBUG 1=INFO 2=WARN 3=ERROR "
      "(default: 1)\n"
      "  --version, -v          Show version information and exit\n"
      "  --help                 Show this help\n",
      prog);
}

bool Config::parse(int argc, char **argv) {
  bool input_set = false; // 是否已通过命令行覆盖了默认 input_urls

  for (int i = 1; i < argc; ++i) {
    auto next = [&]() -> const char * {
      if (i + 1 < argc)
        return argv[++i];
      fprintf(stderr, "Missing value for %s\n", argv[i]);
      return nullptr;
    };

    if (strcmp(argv[i], "--help") == 0) {
      print_usage(argv[0]);
      return false;
    } else if (strcmp(argv[i], "--input") == 0) {
      const char *v = next();
      if (!v)
        return false;
      if (!input_set) {
        input_urls.clear(); // 清除默认值
        input_set = true;
      }
      input_urls.push_back(v);
    } else if (strcmp(argv[i], "--output-app") == 0) {
      const char *v = next();
      if (!v)
        return false;
      output_app = v;
    } else if (strcmp(argv[i], "--output-stream") == 0) {
      const char *v = next();
      if (!v)
        return false;
      output_stream = v;
    } else if (strcmp(argv[i], "--output-mode") == 0) {
      const char *v = next();
      if (!v)
        return false;
      if (strcmp(v, "independent") == 0)
        output_mode = OutputMode::INDEPENDENT;
      else
        output_mode = OutputMode::MERGE;
    } else if (strcmp(argv[i], "--output-width") == 0) {
      const char *v = next();
      if (!v)
        return false;
      output_width = atoi(v);
    } else if (strcmp(argv[i], "--output-height") == 0) {
      const char *v = next();
      if (!v)
        return false;
      output_height = atoi(v);
    } else if (strcmp(argv[i], "--grid-cols") == 0) {
      const char *v = next();
      if (!v)
        return false;
      grid_cols = atoi(v);
    } else if (strcmp(argv[i], "--model") == 0) {
      const char *v = next();
      if (!v)
        return false;
      model_path = v;
    } else if (strcmp(argv[i], "--labels") == 0) {
      const char *v = next();
      if (!v)
        return false;
      labels_path = v;
    } else if (strcmp(argv[i], "--bitrate") == 0) {
      const char *v = next();
      if (!v)
        return false;
      encode_bitrate = atoi(v);
    } else if (strcmp(argv[i], "--fps") == 0) {
      const char *v = next();
      if (!v)
        return false;
      fps = atoi(v);
      encode_gop = fps * 2;
    } else if (strcmp(argv[i], "--conf") == 0) {
      const char *v = next();
      if (!v)
        return false;
      conf_threshold = static_cast<float>(atof(v));
    } else if (strcmp(argv[i], "--nms") == 0) {
      const char *v = next();
      if (!v)
        return false;
      nms_threshold = static_cast<float>(atof(v));
    } else if (strcmp(argv[i], "--http-port") == 0) {
      const char *v = next();
      if (!v)
        return false;
      zlm_http_port = atoi(v);
    } else if (strcmp(argv[i], "--rtsp-port") == 0) {
      const char *v = next();
      if (!v)
        return false;
      zlm_rtsp_port = atoi(v);
    } else if (strcmp(argv[i], "--rtmp-port") == 0) {
      const char *v = next();
      if (!v)
        return false;
      zlm_rtmp_port = atoi(v);
    } else if (strcmp(argv[i], "--infer-workers") == 0) {
      const char *v = next();
      if (!v)
        return false;
      infer_workers = atoi(v);
      if (infer_workers < 1)
        infer_workers = 1;
    } else if (strcmp(argv[i], "--zero-copy-infer") == 0) {
      zero_copy_infer = true; // 无值 flag，出现即启用
    } else if (strcmp(argv[i], "--infer-interval") == 0) {
      const char *v = next();
      if (!v)
        return false;
      infer_interval = atoi(v);
    } else if (strcmp(argv[i], "--infer-queue-size") == 0) {
      const char *v = next();
      if (!v)
        return false;
      infer_queue_size = std::max(1, atoi(v));
    } else if (strcmp(argv[i], "--encode-queue-size") == 0) {
      const char *v = next();
      if (!v)
        return false;
      encode_queue_size = std::max(1, atoi(v));
    } else if (strcmp(argv[i], "--stats-interval") == 0) {
      const char *v = next();
      if (!v)
        return false;
      stats_interval_sec = atoi(v);
    } else if (strcmp(argv[i], "--stats-dir") == 0) {
      const char *v = next();
      if (!v)
        return false;
      stats_dir = v;
    } else if (strcmp(argv[i], "--enable-tracking") == 0) {
      enable_tracking = true;
    } else if (strcmp(argv[i], "--count-classes") == 0) {
      const char *v = next();
      if (!v)
        return false;
      count_classes.clear();
      // 解析逗号分隔的 class ID 列表，如 "0,2,7"
      char buf[256];
      snprintf(buf, sizeof(buf), "%s", v);
      char *tok = strtok(buf, ",");
      while (tok) {
        count_classes.push_back(atoi(tok));
        tok = strtok(nullptr, ",");
      }
    } else if (strncmp(argv[i], "--count-line-ch", 15) == 0) {
      int ch = atoi(argv[i] + 15);
      const char *v = next();
      if (!v)
        return false;
      if (ch >= 0 && ch < 64) {
        if (static_cast<int>(count_lines.size()) <= ch)
          count_lines.resize(ch + 1);
        count_lines[ch] = v;
      }
    } else if (strncmp(argv[i], "--count-roi-ch", 14) == 0) {
      int ch = atoi(argv[i] + 14);
      const char *v = next();
      if (!v)
        return false;
      if (ch >= 0 && ch < 64) {
        if (static_cast<int>(count_rois.size()) <= ch)
          count_rois.resize(ch + 1);
        count_rois[ch] = v;
      }
    } else if (strcmp(argv[i], "--track-thresh") == 0) {
      const char *v = next();
      if (!v)
        return false;
      track_thresh = static_cast<float>(atof(v));
    } else if (strcmp(argv[i], "--track-high-thresh") == 0) {
      const char *v = next();
      if (!v)
        return false;
      track_high_thresh = static_cast<float>(atof(v));
    } else if (strcmp(argv[i], "--track-match-thresh") == 0) {
      const char *v = next();
      if (!v)
        return false;
      track_match_thresh = static_cast<float>(atof(v));
    } else if (strcmp(argv[i], "--track-buffer") == 0) {
      const char *v = next();
      if (!v)
        return false;
      track_buffer = atoi(v);
    } else if (strcmp(argv[i], "--log-level") == 0) {
      const char *v = next();
      if (!v)
        return false;
      log_level = atoi(v);
    } else if (strcmp(argv[i], "--version") == 0 ||
               strcmp(argv[i], "-v") == 0) {
      // Already handled in main.cpp, but we need to recognize it to avoid
      // "Unknown option" error.
      continue;
    } else {
      fprintf(stderr, "Unknown option: %s\n", argv[i]);
      print_usage(argv[0]);
      return false;
    }
  }

  if (input_urls.empty()) {
    fprintf(stderr, "Error: no input URL specified\n");
    return false;
  }

  return true;
}

void Config::dump() const {
  const char *mode_str =
      (output_mode == OutputMode::MERGE) ? "merge" : "independent";
  LOG_INFO("Config", "=== Pipeline Configuration ===");
  LOG_INFO("Config", "  Output mode    : %s", mode_str);
  LOG_INFO("Config", "  Input streams  : %d",
           static_cast<int>(input_urls.size()));
  for (int i = 0; i < static_cast<int>(input_urls.size()); ++i) {
    LOG_INFO("Config", "    [%d] %s", i, input_urls[i].c_str());
  }
  LOG_INFO("Config", "  Output canvas  : %dx%d (grid_cols=%d)", output_width,
           output_height, grid_cols);
  LOG_INFO("Config", "  RTMP           : rtmp://localhost:%d/%s/%s",
           zlm_rtmp_port, output_app.c_str(), output_stream.c_str());
  LOG_INFO("Config", "  RTSP           : rtsp://localhost:%d/%s/%s",
           zlm_rtsp_port, output_app.c_str(), output_stream.c_str());
  LOG_INFO("Config", "  HTTP/WS        : http://localhost:%d (for WebUI)",
           zlm_http_port);
  LOG_INFO("Config", "  RKNN Model     : %s", model_path.c_str());
  if (!labels_path.empty())
    LOG_INFO("Config", "  Labels File    : %s", labels_path.c_str());
  LOG_INFO("Config", "  Model Input    : %dx%d", model_input_w, model_input_h);
  LOG_INFO("Config", "  FPS / Bitrate  : %d / %d bps", fps, encode_bitrate);
  LOG_INFO("Config", "  Conf / NMS     : %.2f / %.2f", conf_threshold,
           nms_threshold);
  LOG_INFO("Config", "  Infer Workers  : %d", infer_workers);
  LOG_INFO("Config", "  Zero-copy infer: %s", zero_copy_infer ? "ON" : "OFF");
  LOG_INFO("Config", "  Infer Interval : every %d frame(s)", infer_interval);
  // NALU 队列容量为编译期常量 StreamChannel::kNaluQueueCapacity（当前=16）
  LOG_INFO("Config",
           "  Queue sizes    : nalu=16(compile-time) "
           "infer=%d(actual=max(workers*4,%d)) encode=%d",
           infer_queue_size, infer_queue_size, encode_queue_size);
  LOG_INFO("Config", "  Stats interval : %ds%s", stats_interval_sec,
           stats_interval_sec == 0 ? " (disabled)" : "");
  if (!stats_dir.empty())
    LOG_INFO("Config", "  Stats JSON dir : %s", stats_dir.c_str());
  LOG_INFO("Config", "  Tracking       : %s", enable_tracking ? "ON" : "OFF");
  if (enable_tracking) {
    LOG_INFO("Config", "  Track thresh   : %.2f / %.2f (high) / %.2f (match)",
             track_thresh, track_high_thresh, track_match_thresh);
    LOG_INFO("Config", "  Track buffer   : %d frames", track_buffer);
    if (!count_classes.empty()) {
      std::string cls;
      for (int c : count_classes)
        cls += std::to_string(c) + " ";
      LOG_INFO("Config", "  Count classes  : %s", cls.c_str());
    }
    for (int i = 0; i < static_cast<int>(count_lines.size()); i++) {
      if (!count_lines[i].empty())
        LOG_INFO("Config", "  Count line ch%d : %s", i, count_lines[i].c_str());
    }
    for (int i = 0; i < static_cast<int>(count_rois.size()); i++) {
      if (!count_rois[i].empty())
        LOG_INFO("Config", "  Count ROI  ch%d : %s", i, count_rois[i].c_str());
    }
  }
}


#pragma once

#include <cstdint>
#include <string>
#include <vector>

// 推流输出模式
enum class OutputMode {
  MERGE = 0, // 将所有输入流合并为一路 RTMP 推出（拼贴画布）
  INDEPENDENT = 1, // 每路输入流各自独立推一路 RTMP
};

struct Config {
  // ── ZLMediaKit ──────────────────────────────────────────────────────────
  std::string zlm_ini_path = "./zlm_config.ini";
  int zlm_rtmp_port = 11935;
  int zlm_rtsp_port = 10554;
  int zlm_http_port = 20080;

  // ── 输入流（支持多路）────────────────────────────────────────────────────
  // 通过 --input <url> 可重复指定多路，第一次 --input 覆盖默认值
  std::vector<std::string> input_urls = {"rtsp://192.168.1.100/stream"};

  // ── 输出流 ────────────────────────────────────────────────────────────────
  // MERGE 模式：rtmp://host:port/<output_app>/<output_stream>
  // INDEPENDENT 模式：rtmp://host:port/<output_app>/<output_stream>_ch0/ch1/...
  std::string output_app = "live";
  std::string output_stream = "deepstream";
  OutputMode output_mode = OutputMode::INDEPENDENT;

  // ── 视频参数 ──────────────────────────────────────────────────────────────
  // INDEPENDENT 模式下代表各路分辨率（各路必须相同，或由解码自动确定）
  // MERGE 模式下代表输出画布分辨率
  int output_width = 0;
  int output_height = 0;
  int fps = 30;
  int encode_bitrate = 4000000; // 4 Mbps CBR（MERGE 模式总码率）
  int encode_gop = 60;          // GOP = fps * 2

  // MERGE 模式画布布局（行列数）
  // 实际使用 ceil(N/grid_cols) 行，grid_cols 列
  int grid_cols = 2; // 每行最多几路

  // ── YOLO 模型 ─────────────────────────────────────────────────────────────
  std::string model_path = "./models/person5_n_relu.rknn";
  std::string labels_path = "./models/person5_labels.txt"; // 默认使用对应的标签文件
  int model_input_w = 640;
  int model_input_h = 640;
  // 要发挥 ByteTrack 的抗遮挡威力，YOLO必须输出低分框给它，所以这里降低
  float conf_threshold = 0.20f;
  float nms_threshold = 0.45f;

  // ── 推理线程池 ────────────────────────────────────────────────────────────
  // P 个 InferWorker，NPU core_mask 按如下策略自动分配：
  //   P=1 → RKNN_NPU_CORE_0_1_2 (7)   三核联合
  //   P=2 → core0=RKNN_NPU_CORE_0_1(3), core1=RKNN_NPU_CORE_2(4)
  //   P=3 → core[i]=RKNN_NPU_CORE_i (1/2/4)
  //   P≥4 → 全部 RKNN_NPU_CORE_AUTO (0)
  int infer_workers = 6;

  // ── 零拷贝推理（方案B）────────────────────────────────────────────────────
  // true : 使用 rknn_set_io_mem，NPU 直接 DMA 读取 RGA 输出的 DMA-BUF
  //        需要 RKNN Runtime >= 1.4.0，不兼容时自动 fallback 并打印警告
  // false: 使用 rknn_inputs_set（CPU memcpy 路径，默认，兼容所有版本）
  bool zero_copy_infer = false;

  // ── 流水线缓冲区 ──────────────────────────────────────────────────────────
  // NALU 解码队列：编译期固定容量（RingBuffer 模板参数），
  //   见 StreamChannel.h::kNaluQueueCapacity，无法在运行时调节
  int infer_queue_size = 8; // 推理输入队列上限（实际取 max(P*4, 此值)）
  int encode_queue_size = 8; // 每路编码队列上限（INDEPENDENT 模式）

  // ── 跳帧推理 ──────────────────────────────────────────────────────────────
  // 每隔 infer_interval 帧进行一次推理，其余帧复用上次检测结果
  int infer_interval = 1; // 1 = 每帧推理，2 = 隔帧推理

  // ── 统计报告 ──────────────────────────────────────────────────────────────
  // stats 线程每隔 stats_interval_sec 秒打印一次性能报告（0=禁用）
  // 报告包含每个时间窗口内：fps、延迟（min/max/avg）、队列深度、丢帧率等
  int stats_interval_sec = 5;

  // stats JSON 输出目录（空字符串=不输出文件，非空时每个统计周期写一个 JSON
  // 文件） 文件名格式：stats_YYYYMMDD_HHMMSS_mmm.json
  // 目录需提前创建，程序不自动创建
  std::string stats_dir;

  // ── 目标跟踪与流量计数 ────────────────────────────────────────────────────
  // 启用 ByteTrack 多目标跟踪（在推流前集成到编码线程）
  bool enable_tracking = false;

  // 需要统计流量的类别 ID（逗号分隔，空=统计所有检测类别）
  // 示例：--count-classes 0,2,7  (person=0, car=2, truck=7 in COCO)
  std::vector<int> count_classes = {0};

  // 每通道虚拟计数线，格式："x1,y1,x2,y2[;x1,y1,x2,y2...]"（归一化 0-1 坐标）
  // 通过 --count-line-ch0 / --count-line-ch1 ... 指定
  // 示例：--count-line-ch0 "0.5,0.0,0.5,1.0"  (垂直线 x=50%)
  std::vector<std::string> count_lines;

  // 每通道 ROI 区域，格式："x1,y1,x2,y2,x3,y3,...[;x1,y1,...]"（归一化顶点序列，至少 3 个顶点）
  // 通过 --count-roi-ch0 / --count-roi-ch1 ... 指定
  // 示例：--count-roi-ch0 "0.2,0.2,0.8,0.2,0.8,0.8,0.2,0.8"  (矩形区域)
  std::vector<std::string> count_rois;

  // ByteTrack 参数（为了兼顾轻量级模型的置信度，并且发挥高低分关联的威力）
  float track_high_thresh =
      0.5f; // 检测分数 >= 0.5 的框：才敢建新轨迹（第一轮）
  float track_thresh =
      0.2f; // 检测分数 0.2~0.49 的框：只用来辅助连接丢失轨迹（第二轮）
  float track_match_thresh = 0.8f; // 第一轮 IoU 相似度门限
  int track_buffer =
      60; // 轨迹缓冲帧数（增加到 60 帧，允许物体被遮挡 2-3 秒不切换ID）

  // ── 日志 ──────────────────────────────────────────────────────────────────
  int log_level = 1; // 0=DEBUG 1=INFO 2=WARN 3=ERROR

  // 从命令行参数解析（返回 false 表示解析失败或请求 --help）
  bool parse(int argc, char **argv);

  // 打印当前配置
  void dump() const;

  // 便捷访问第一个输入 URL（兼容旧代码）
  const std::string &input_url() const { return input_urls[0]; }
};


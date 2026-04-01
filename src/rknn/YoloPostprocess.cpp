#include "YoloPostprocess.h"
#include "../common/Logger.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>

// COCO 80 类别名称（简化版）
static const char *kCocoLabels[] = {
    "person",        "bicycle",      "car",
    "motorcycle",    "airplane",     "bus",
    "train",         "truck",        "boat",
    "traffic light", "fire hydrant", "stop sign",
    "parking meter", "bench",        "bird",
    "cat",           "dog",          "horse",
    "sheep",         "cow",          "elephant",
    "bear",          "zebra",        "giraffe",
    "backpack",      "umbrella",     "handbag",
    "tie",           "suitcase",     "frisbee",
    "skis",          "snowboard",    "sports ball",
    "kite",          "baseball bat", "baseball glove",
    "skateboard",    "surfboard",    "tennis racket",
    "bottle",        "wine glass",   "cup",
    "fork",          "knife",        "spoon",
    "bowl",          "banana",       "apple",
    "sandwich",      "orange",       "broccoli",
    "carrot",        "hot dog",      "pizza",
    "donut",         "cake",         "chair",
    "couch",         "potted plant", "bed",
    "dining table",  "toilet",       "tv",
    "laptop",        "mouse",        "remote",
    "keyboard",      "cell phone",   "microwave",
    "oven",          "toaster",      "sink",
    "refrigerator",  "book",         "clock",
    "vase",          "scissors",     "teddy bear",
    "hair drier",    "toothbrush"};
static constexpr int kNumClasses = 80;
static std::vector<std::string> g_user_labels;

static const char* get_label(int id) {
    if (id >= 0 && id < (int)g_user_labels.size()) {
        return g_user_labels[id].c_str();
    }
    if (id >= 0 && id < (int)(sizeof(kCocoLabels)/sizeof(kCocoLabels[0]))) {
        return kCocoLabels[id];
    }
    return "object";
}

// INT8 反量化辅助函数（affine quantization：f = (q - zp) * scale）
static inline float deqnt(int8_t q, int32_t zp, float scale) {
    return (static_cast<float>(q) - static_cast<float>(zp)) * scale;
}

// ─────────────────────────────────────────────────────────────────────────────
// IoU 计算
// ─────────────────────────────────────────────────────────────────────────────

float YoloPostprocess::iou(const DetectBox &a, const DetectBox &b) {
  float inter_x1 = std::max(a.x1, b.x1);
  float inter_y1 = std::max(a.y1, b.y1);
  float inter_x2 = std::min(a.x2, b.x2);
  float inter_y2 = std::min(a.y2, b.y2);

  float inter_w = std::max(0.f, inter_x2 - inter_x1);
  float inter_h = std::max(0.f, inter_y2 - inter_y1);
  float inter_area = inter_w * inter_h;

  float area_a = (a.x2 - a.x1) * (a.y2 - a.y1);
  float area_b = (b.x2 - b.x1) * (b.y2 - b.y1);
  float union_area = area_a + area_b - inter_area;

  return (union_area > 0) ? inter_area / union_area : 0.f;
}

// ─────────────────────────────────────────────────────────────────────────────
// Non-Maximum Suppression
// ─────────────────────────────────────────────────────────────────────────────

std::vector<DetectBox> YoloPostprocess::nms(std::vector<DetectBox> &candidates,
                                            float iou_thresh) {
  // 按置信度降序排序
  std::sort(
      candidates.begin(), candidates.end(),
      [](const DetectBox &a, const DetectBox &b) { return a.score > b.score; });

  // 性能与稳定性防火墙：限制参与 NMS 的候选框数量（取置信度最高的 top-K）
  if (candidates.size() > 1024) {
    candidates.resize(1024);
  }

  std::vector<bool> suppressed(candidates.size(), false);
  std::vector<DetectBox> results;

  for (size_t i = 0; i < candidates.size(); ++i) {
    if (suppressed[i])
      continue;
    results.push_back(candidates[i]);
    for (size_t j = i + 1; j < candidates.size(); ++j) {
      if (suppressed[j])
        continue;
      if (candidates[i].class_id != candidates[j].class_id)
        continue;
      if (iou(candidates[i], candidates[j]) > iou_thresh)
        suppressed[j] = true;
    }
  }
  return results;
}

// ─────────────────────────────────────────────────────────────────────────────
// YOLOv5 三头解码
// 输出格式：[batch, anchors * (5 + num_classes), h, w]
// ─────────────────────────────────────────────────────────────────────────────

std::vector<DetectBox>
YoloPostprocess::decode_yolov5(const std::vector<rknn_output> &outputs,
                               const std::vector<rknn_tensor_attr> &attrs,
                               int input_w, int input_h, float conf_thresh,
                               bool is_quantized) {
  static const float anchors[3][6] = {
      {10, 13, 16, 30, 33, 23},     // P3/8
      {30, 61, 62, 45, 59, 119},    // P4/16
      {116, 90, 156, 198, 373, 326} // P5/32
  };

  std::vector<DetectBox> candidates;

  for (int head = 0; head < 3 && head < static_cast<int>(outputs.size());
       ++head) {

    int grid_h = input_h / (8 << head); // 80, 40, 20
    int grid_w = input_w / (8 << head);
    int num_anchors = 3;
    int stride_w = input_w / grid_w;
    int stride_h = input_h / grid_h;
    int grid_len = grid_h * grid_w;

    if (is_quantized) {
      // ── INT8 量化路径：直接读 INT8 数据 + 量化参数反量化（速度比 want_float=1 快 100x）
      const int8_t *data = static_cast<const int8_t *>(outputs[head].buf);
      int32_t zp    = attrs[head].zp;
      float   scale = attrs[head].scale;

      // 确定类别数：从 Tensor 维度动态推导 (C = 3 * (5 + cls))
      int num_classes = (attrs[head].dims[1] / 3) - 5;
      
      // unsigmoid 阈值 -> INT8 阈值（增加安全性检查）
      float safe_conf = std::max(1e-7f, std::min(0.999999f, conf_thresh));
      float thres_f  = -std::log(1.f / safe_conf - 1.f); 
      float thres_qf = thres_f / scale + zp;
      int8_t thres_i8 = static_cast<int8_t>(
          std::max(-128.f, std::min(127.f, thres_qf)));
      
      for (int a = 0; a < num_anchors; ++a) {
        float aw = anchors[head][a * 2];
        float ah = anchors[head][a * 2 + 1];
        for (int gy = 0; gy < grid_h; ++gy) {
          for (int gx = 0; gx < grid_w; ++gx) {
            int base = (a * (5 + num_classes)) * grid_len + gy * grid_w + gx;
            int8_t obj_i8 = data[base + 4 * grid_len];
            if (obj_i8 < thres_i8) continue;

            // 找最大类别分（INT8 域内对比，不需要反量化）
            int best_cls = 0;
            int8_t best_cls_i8 = data[base + 5 * grid_len];
            for (int c = 1; c < num_classes; ++c) {
              int8_t s = data[base + (5 + c) * grid_len];
              if (s > best_cls_i8) { best_cls_i8 = s; best_cls = c; }
            }
            if (best_cls_i8 < thres_i8) continue;

            // 反量化并计算分数
            float obj  = 1.f / (1.f + std::exp(-(deqnt(obj_i8,      zp, scale))));
            float cls  = 1.f / (1.f + std::exp(-(deqnt(best_cls_i8, zp, scale))));
            float score = obj * cls;
            if (score < conf_thresh) continue;

            // YOLOv5 v5+ 缩放 sigmoid 公式（与参考实现一致）：
            //   cx = (sigmoid(tx) * 2 - 0.5 + gx) * stride
            //   bw = (sigmoid(tw) * 2)² * anchor_w
            float sig_tx = 1.f / (1.f + std::exp(-deqnt(data[base + 0 * grid_len], zp, scale)));
            float sig_ty = 1.f / (1.f + std::exp(-deqnt(data[base + 1 * grid_len], zp, scale)));
            float sig_tw = 1.f / (1.f + std::exp(-deqnt(data[base + 2 * grid_len], zp, scale)));
            float sig_th = 1.f / (1.f + std::exp(-deqnt(data[base + 3 * grid_len], zp, scale)));

            float cx = (sig_tx * 2.f - 0.5f + gx) * stride_w;
            float cy = (sig_ty * 2.f - 0.5f + gy) * stride_h;
            float bw  = (sig_tw * 2.f) * (sig_tw * 2.f) * aw;
            float bh  = (sig_th * 2.f) * (sig_th * 2.f) * ah;

            DetectBox box;
            box.x1 = cx - bw / 2; box.y1 = cy - bh / 2;
            box.x2 = cx + bw / 2; box.y2 = cy + bh / 2;
            box.score = score; box.class_id = best_cls;
            box.label = get_label(best_cls);
            candidates.push_back(box);
          }
        }
      }
    } else {
      // ── float32 路径（want_float=1 时，或模型本身输出 float）
      const float *data = static_cast<const float *>(outputs[head].buf);
      for (int a = 0; a < num_anchors; ++a) {
        float aw = anchors[head][a * 2];
        float ah = anchors[head][a * 2 + 1];
        for (int gy = 0; gy < grid_h; ++gy) {
          for (int gx = 0; gx < grid_w; ++gx) {
            // 动态获取类别数
            int num_classes = (attrs[head].dims[1] / 3) - 5;
            int offset = (a * grid_h * grid_w + gy * grid_w + gx) * (5 + num_classes);
            float obj = 1.f / (1.f + std::exp(-data[offset + 4]));
            if (obj < conf_thresh) continue;

            // YOLOv5 v5+ 缩放 sigmoid 公式
            float sig0 = 1.f / (1.f + std::exp(-data[offset + 0]));
            float sig1 = 1.f / (1.f + std::exp(-data[offset + 1]));
            float sig2 = 1.f / (1.f + std::exp(-data[offset + 2]));
            float sig3 = 1.f / (1.f + std::exp(-data[offset + 3]));

            float cx = (sig0 * 2.f - 0.5f + gx) * stride_w;
            float cy = (sig1 * 2.f - 0.5f + gy) * stride_h;
            float bw  = (sig2 * 2.f) * (sig2 * 2.f) * aw;
            float bh  = (sig3 * 2.f) * (sig3 * 2.f) * ah;

            for (int c = 0; c < num_classes; ++c) {
              float cls_score = 1.f / (1.f + std::exp(-data[offset + 5 + c]));
              float score = obj * cls_score;
              if (score < conf_thresh) continue;

              DetectBox box;
              box.x1 = cx - bw / 2; box.y1 = cy - bh / 2;
              box.x2 = cx + bw / 2; box.y2 = cy + bh / 2;
              box.score = score; box.class_id = c;
              box.label = get_label(c);
              candidates.push_back(box);
            }
          }
        }
      }
    }
  }
  return candidates;
}

// ─────────────────────────────────────────────────────────────────────────────
// YOLOv8 6-头解码 (3 scales * {reg, cls})
// reg shape: [1, 1, 4, H*W]  cls shape: [1, 80, H, W]
// ─────────────────────────────────────────────────────────────────────────────

std::vector<DetectBox>
YoloPostprocess::decode_yolov8(const std::vector<rknn_output> &outputs,
                               const std::vector<rknn_tensor_attr> &attrs,
                               int input_w, int input_h, float conf_thresh,
                               bool is_quantized) {
  std::vector<DetectBox> candidates;

  // 1-头路径（YOLOv5 合并头或 YOLOv8 导出时合并）
  if (outputs.size() == 1) {
    const auto &attr = attrs[0];
    int num_boxes = 0;
    int num_classes = 0;

    // 解析维度找到 Box 维度（通常是 4+cls）
    for (uint32_t i = 0; i < attr.n_dims; ++i) {
        if (attr.dims[i] > 80 && attr.dims[i] < 100000) num_boxes = attr.dims[i];
        else if (attr.dims[i] > 4 && attr.dims[i] <= 100) num_classes = attr.dims[i] - 4;
    }

    if (num_boxes <= 0 || num_classes <= 0) return candidates;

    if (is_quantized) {
        const int8_t *data = static_cast<const int8_t *>(outputs[0].buf);
        int32_t zp = attr.zp;
        float scale = attr.scale;
        
        for (int i = 0; i < num_boxes; ++i) {
            float best_score = 0.f; int best_cls = 0;
            // 简单假定 NCHW 格式：[1, 4+cls, num_boxes]
            for (int c = 0; c < num_classes; ++c) {
                float s = 1.f / (1.f + std::exp(-deqnt(data[(4 + c) * num_boxes + i], zp, scale)));
                if (s > best_score) { best_score = s; best_cls = c; }
            }
            if (best_score < conf_thresh) continue;
            
            float cx = deqnt(data[0 * num_boxes + i], zp, scale);
            float cy = deqnt(data[1 * num_boxes + i], zp, scale);
            float bw = deqnt(data[2 * num_boxes + i], zp, scale);
            float bh = deqnt(data[3 * num_boxes + i], zp, scale);

            DetectBox box;
            box.x1 = cx - bw/2; box.y1 = cy - bh/2; box.x2 = cx + bw/2; box.y2 = cy + bh/2;
            box.score = best_score; box.class_id = best_cls;
            box.label = get_label(best_cls);
            candidates.push_back(box);
        }
    } else {
        const float *data = static_cast<const float *>(outputs[0].buf);
        for (int i = 0; i < num_boxes; ++i) {
            float cx = data[0*num_boxes+i], cy = data[1*num_boxes+i];
            float bw = data[2*num_boxes+i], bh = data[3*num_boxes+i];
            float best_score = 0.f; int best_cls = 0;
            for (int c = 0; c < num_classes; ++c) {
                float s = 1.f / (1.f + std::exp(-data[(4 + c) * num_boxes + i]));
                if (s > best_score) { best_score = s; best_cls = c; }
            }
            if (best_score < conf_thresh) continue;

            DetectBox box;
            box.x1 = cx - bw/2; box.y1 = cy - bh/2; box.x2 = cx + bw/2; box.y2 = cy + bh/2;
            box.score = best_score; box.class_id = best_cls;
            box.label = (best_cls < 80) ? kCocoLabels[best_cls] : "object";
            candidates.push_back(box);
        }
    }
    return candidates;
  }

  // 6-头路径 (reg0, cls0, reg1, cls1, reg2, cls2)
  if (outputs.size() < 6) return candidates;

  int strides[3] = {8, 16, 32};
  for (int h = 0; h < 3; ++h) {
    int stride = strides[h];
    int grid_h = input_h / stride;
    int grid_w = input_w / stride;
    int num_grid = grid_h * grid_w;

    if (is_quantized) {
      // ── INT8 量化路径：直接读 int8 字节 ─────────────────────────────────────
      const int8_t *reg_data = static_cast<const int8_t *>(outputs[h * 2].buf);
      const int8_t *cls_data = static_cast<const int8_t *>(outputs[h * 2 + 1].buf);
      
      int32_t reg_zp = attrs[h * 2].zp;
      float reg_scale = attrs[h * 2].scale;
      int32_t cls_zp = attrs[h * 2 + 1].zp;
      float cls_scale = attrs[h * 2 + 1].scale;

      // 分数阈值 -> 原始 logit 阈值（反向推导，避免循环内 sigmoid）
      // score = 1/(1+e^-logit) -> logit = -log(1/score - 1)
      float logit_thresh = -std::log(1.0f / conf_thresh - 1.0f);
      // logit 阈值 -> INT8 阈值
      // logit = (q - zp) * scale -> q = logit / scale + zp
      int8_t thres_i8 = static_cast<int8_t>(std::max(-128.0f, std::min(127.0f, logit_thresh / cls_scale + cls_zp)));

      for (int g = 0; g < num_grid; ++g) {
        int8_t max_cls_i8 = cls_data[0 * num_grid + g];
        int best_cls = 0;
        for (int c = 1; c < kNumClasses; ++c) {
          int8_t s = cls_data[c * num_grid + g];
          if (s > max_cls_i8) { max_cls_i8 = s; best_cls = c; }
        }
        if (max_cls_i8 < thres_i8) continue;

        float score = 1.0f / (1.0f + std::exp(-deqnt(max_cls_i8, cls_zp, cls_scale)));
        
        float l, t, r, b;
        int reg_channels = attrs[h * 2].dims[1];
        if (reg_channels == 64) {
          // DFL 模式：取每组 16 个 bin 的最大值索引作为简单估算（优化性能）
          // 真正的 DFL 应该做 softmax + sum_{i=0}^{15} i*P(i)
          auto dfl_dec = [&](const int8_t *d, int reg_zp, float reg_scale) {
            float max_v = -1e9; int max_idx = 0;
            for (int i = 0; i < 16; ++i) {
                float v = deqnt(d[i * num_grid + g], reg_zp, reg_scale);
                if (v > max_v) { max_v = v; max_idx = i; }
            }
            return (float)max_idx;
          };
          l = dfl_dec(reg_data + 0 * 16 * num_grid, reg_zp, reg_scale);
          t = dfl_dec(reg_data + 1 * 16 * num_grid, reg_zp, reg_scale);
          r = dfl_dec(reg_data + 2 * 16 * num_grid, reg_zp, reg_scale);
          b = dfl_dec(reg_data + 3 * 16 * num_grid, reg_zp, reg_scale);
        } else {
          l = deqnt(reg_data[0 * num_grid + g], reg_zp, reg_scale);
          t = deqnt(reg_data[1 * num_grid + g], reg_zp, reg_scale);
          r = deqnt(reg_data[2 * num_grid + g], reg_zp, reg_scale);
          b = deqnt(reg_data[3 * num_grid + g], reg_zp, reg_scale);
        }

        float cx = (static_cast<float>(g % grid_w) + 0.5f) * static_cast<float>(stride);
        float cy = (static_cast<float>(static_cast<int>(g / (int)grid_w)) + 0.5f) * static_cast<float>(stride);

        DetectBox box;
        box.x1 = cx - l * static_cast<float>(stride);
        box.y1 = cy - t * static_cast<float>(stride);
        box.x2 = cx + r * static_cast<float>(stride);
        box.y2 = cy + b * static_cast<float>(stride);
        box.score = score;
        box.class_id = best_cls;
        box.label = get_label(best_cls);
        candidates.push_back(box);
      }
    } else {
      // ── float32 路径（want_float=1） ────────────────────────────────────────
      const float *reg_data = static_cast<const float *>(outputs[h * 2].buf);
      const float *cls_data = static_cast<const float *>(outputs[h * 2 + 1].buf);
      for (int g = 0; g < num_grid; ++g) {
        float best_score_raw = cls_data[0 * num_grid + g];
        int best_cls = 0;
        for (int c = 1; c < kNumClasses; ++c) {
          float s = cls_data[c * num_grid + g];
          if (s > best_score_raw) { best_score_raw = s; best_cls = c; }
        }
        if (best_score_raw < -2.0f) continue;
        float score = 1.0f / (1.0f + std::exp(-best_score_raw));
        if (score < conf_thresh) continue;

        float l, t, r, b;
        int reg_channels = attrs[h * 2].dims[1];
        if (reg_channels == 64) {
          auto dfl_dec = [&](const float *d) {
            float max_v = -1e9; int max_idx = 0;
            for (int i = 0; i < 16; ++i) {
                if (d[i * num_grid + g] > max_v) { max_v = d[i * num_grid + g]; max_idx = i; }
            }
            return (float)max_idx;
          };
          l = dfl_dec(reg_data + 0 * 16 * num_grid);
          t = dfl_dec(reg_data + 1 * 16 * num_grid);
          r = dfl_dec(reg_data + 2 * 16 * num_grid);
          b = dfl_dec(reg_data + 3 * 16 * num_grid);
        } else {
          l = reg_data[0 * num_grid + g];
          t = reg_data[1 * num_grid + g];
          r = reg_data[2 * num_grid + g];
          b = reg_data[3 * num_grid + g];
        }

        float cx = (static_cast<float>(g % grid_w) + 0.5f) * static_cast<float>(stride);
        float cy = (static_cast<float>(g / (int)grid_w) + 0.5f) * static_cast<float>(stride);

        DetectBox box;
        box.x1 = cx - l * static_cast<float>(stride);
        box.y1 = cy - t * static_cast<float>(stride);
        box.x2 = cx + r * static_cast<float>(stride);
        box.y2 = cy + b * static_cast<float>(stride);
        box.score = score;
        box.class_id = best_cls;
        box.label = get_label(best_cls);
        candidates.push_back(box);
      }
    }
  }


  return candidates;
}

// ─────────────────────────────────────────────────────────────────────────────
// 公开接口
// ─────────────────────────────────────────────────────────────────────────────

std::vector<DetectBox>
YoloPostprocess::decode(const std::vector<rknn_output> &outputs,
                        const std::vector<rknn_tensor_attr> &attrs, int input_w,
                        int input_h, float conf_thresh, float nms_thresh,
                        bool is_quantized) {
  std::vector<DetectBox> candidates;

  // 根据输出头数量和结构自动区分
  if (outputs.size() == 3) {
    // 典型 YOLOv5 是 3 个合并头 [1, 3*(5+80), H, W]
    candidates = decode_yolov5(outputs, attrs, input_w, input_h, conf_thresh, is_quantized);
  } else {
    // 1 个头（YOLOv8 合并）或 6 个头（YOLOv8 原始）都走 decode_yolov8
    candidates =
        decode_yolov8(outputs, attrs, input_w, input_h, conf_thresh, is_quantized);
  }


  return nms(candidates, nms_thresh);
}

void YoloPostprocess::restore_coords(std::vector<DetectBox> &boxes, float scale,
                                     int pad_x, int pad_y, int orig_w,
                                     int orig_h) {
  for (auto &box : boxes) {
    float ox1 = box.x1, oy1 = box.y1;
    box.x1 = std::max(0.f, (box.x1 - (float)pad_x) / scale);
    box.y1 = std::max(0.f, (box.y1 - (float)pad_y) / scale);
    box.x2 = std::min((float)orig_w, (box.x2 - (float)pad_x) / scale);
    box.y2 = std::min((float)orig_h, (box.y2 - (float)pad_y) / scale);

    static int rest_count = 0;
    if (rest_count++ % 1000 == 0) {
        LOG_DEBUG("YoloPostprocess", "Restore: [%.1f, %.1f] -> [%.1f, %.1f] scale=%.3f img=%dx%d",
                  ox1, oy1, box.x1, box.y1, scale, orig_w, orig_h);
    }
  }
}

void YoloPostprocess::load_labels(const std::string &path) {
  g_user_labels.clear();
  std::ifstream f(path);
  if (f.is_open()) {
    std::string line;
    while (std::getline(f, line)) {
      if (!line.empty()) {
        if (line.back() == '\r') line.pop_back();
        g_user_labels.push_back(line);
      }
    }
    LOG_INFO("YoloPostprocess", "Loaded %zu labels from %s", g_user_labels.size(), path.c_str());
  } else {
    LOG_ERROR("YoloPostprocess", "Failed to open labels file: %s", path.c_str());
  }
}

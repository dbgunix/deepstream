#pragma once

#include "../common/Types.h"
#include <rknn_api.h>
#include <vector>

/**
 * YOLO 输出后处理模块
 *
 * 支持 YOLOv5 / YOLOv8 输出格式（自动检测）：
 *  - YOLOv5: 3 个输出头（80x80, 40x40, 20x20），每格 (cx,cy,w,h,obj,cls...)
 *  - YOLOv8: 2 个输出头（box coords + class scores 分离）
 *
 * 处理流程：
 *  1. 解码特征图 -> 候选框列表（过滤低置信度）
 *  2. Non-Maximum Suppression（NMS）
 *  3. 坐标还原（模型输入坐标 -> 原始帧坐标）
 */
class YoloPostprocess {
public:
    /**
     * 解码 RKNN 输出为检测结果（坐标为 model 输入空间，即 input_w x input_h）
     *
     * @param outputs      RKNN 输出张量列表
     * @param attrs        输出张量属性列表
     * @param input_w      模型输入宽度（如 640）
     * @param input_h      模型输入高度（如 640）
     * @param conf_thresh  置信度阈值
     * @param nms_thresh   NMS IoU 阈值
     * @return 检测结果列表（坐标在 [0, input_w] x [0, input_h] 范围内）
     */
    static std::vector<DetectBox> decode(
        const std::vector<rknn_output> &outputs,
        const std::vector<rknn_tensor_attr> &attrs,
        int input_w, int input_h,
        float conf_thresh, float nms_thresh,
        bool is_quantized = false
    );

    /**
     * 将模型输入空间的坐标还原到原始帧坐标（Letterbox 逆变换）
     *
     * @param boxes     待转换的检测框列表（in-place 修改）
     * @param scale     Letterbox 缩放比例（RgaPreprocess::scale()）
     * @param pad_x     水平填充像素数（RgaPreprocess::pad_x()）
     * @param pad_y     垂直填充像素数（RgaPreprocess::pad_y()）
     * @param orig_w    原始帧宽度
     * @param orig_h    原始帧高度
     */
    static void restore_coords(std::vector<DetectBox> &boxes,
                                float scale, int pad_x, int pad_y,
                                int orig_w, int orig_h);

    static void load_labels(const std::string &path);

private:
    // YOLOv5 三头解码（支持 float32 和 INT8 量化模式）
    static std::vector<DetectBox> decode_yolov5(
        const std::vector<rknn_output> &outputs,
        const std::vector<rknn_tensor_attr> &attrs,
        int input_w, int input_h, float conf_thresh,
        bool is_quantized);

    // YOLOv8 两头解码（box + cls 分离格式，支持 float32 和 INT8 量化模式）
    static std::vector<DetectBox> decode_yolov8(
        const std::vector<rknn_output> &outputs,
        const std::vector<rknn_tensor_attr> &attrs,
        int input_w, int input_h, float conf_thresh,
        bool is_quantized);


    // Non-Maximum Suppression
    static std::vector<DetectBox> nms(std::vector<DetectBox> &candidates,
                                       float iou_thresh);

    static float iou(const DetectBox &a, const DetectBox &b);
};

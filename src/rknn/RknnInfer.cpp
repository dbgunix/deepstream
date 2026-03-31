#include "RknnInfer.h"
#include "YoloPostprocess.h"
#include "../common/Logger.h"

#include <fstream>
#include <cstring>

static constexpr const char *TAG = "RknnInfer";

RknnInfer::RknnInfer() = default;

RknnInfer::~RknnInfer() {
    destroy();
}

bool RknnInfer::init(const Config &cfg, int core_mask) {
    input_w_     = cfg.model_input_w;
    input_h_     = cfg.model_input_h;
    conf_thresh_ = cfg.conf_threshold;
    nms_thresh_  = cfg.nms_threshold;

    if (!load_model(cfg.model_path)) return false;

    // 设置 NPU 核心（core_mask=-1 时使用 cfg.npu_core，通常不再使用此字段）
    int mask = (core_mask >= 0) ? core_mask : RKNN_NPU_CORE_0_1_2;
    int ret  = rknn_set_core_mask(ctx_, static_cast<rknn_core_mask>(mask));
    if (ret != RKNN_SUCC) {
        LOG_WARN(TAG, "rknn_set_core_mask(0x%x) failed: %d (fallback to auto)", mask, ret);
    } else {
        LOG_INFO(TAG, "NPU core_mask=0x%x", mask);
    }

    if (!query_io_info()) {
        destroy();
        return false;
    }

    inited_ = true;
    LOG_INFO(TAG, "Ready: %s input=%dx%d conf=%.2f nms=%.2f",
             cfg.model_path.c_str(), input_w_, input_h_,
             conf_thresh_, nms_thresh_);
    return true;
}

bool RknnInfer::load_model(const std::string &path) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    if (!file.is_open()) {
        LOG_ERROR(TAG, "Cannot open model: %s", path.c_str());
        return false;
    }
    size_t model_size = static_cast<size_t>(file.tellg());
    file.seekg(0, std::ios::beg);

    std::vector<uint8_t> model_data(model_size);
    file.read(reinterpret_cast<char *>(model_data.data()),
              static_cast<std::streamsize>(model_size));
    file.close();

    int ret = rknn_init(&ctx_, model_data.data(),
                         static_cast<uint32_t>(model_size), 0, nullptr);
    if (ret != RKNN_SUCC) {
        LOG_ERROR(TAG, "rknn_init failed: %d", ret);
        return false;
    }

    LOG_INFO(TAG, "Model loaded: %s (%zu bytes)", path.c_str(), model_size);
    return true;
}

bool RknnInfer::query_io_info() {
    int ret = rknn_query(ctx_, RKNN_QUERY_IN_OUT_NUM, &io_num_, sizeof(io_num_));
    if (ret != RKNN_SUCC) {
        LOG_ERROR(TAG, "rknn_query IN_OUT_NUM failed: %d", ret);
        return false;
    }
    n_inputs_  = io_num_.n_input;
    n_outputs_ = io_num_.n_output;

    input_attrs_.resize(n_inputs_);
    for (int i = 0; i < n_inputs_; ++i) {
        input_attrs_[i].index = i;
        rknn_query(ctx_, RKNN_QUERY_INPUT_ATTR,
                   &input_attrs_[i], sizeof(rknn_tensor_attr));
        LOG_DEBUG(TAG, "Input[%d]: %s fmt=%d", i,
                  input_attrs_[i].name, input_attrs_[i].fmt);
    }

    output_attrs_.resize(n_outputs_);
    for (int i = 0; i < n_outputs_; ++i) {
        output_attrs_[i].index = i;
        rknn_query(ctx_, RKNN_QUERY_OUTPUT_ATTR,
                   &output_attrs_[i], sizeof(rknn_tensor_attr));
        
        std::string dims_str = "[";
        for (uint32_t d = 0; d < output_attrs_[i].n_dims; ++d) {
            dims_str += std::to_string(output_attrs_[i].dims[d]) + (d == output_attrs_[i].n_dims - 1 ? "" : ", ");
        }
        dims_str += "]";

        LOG_INFO(TAG, "Output[%d]: %s shape=%s fmt=%d type=%d", i,
                  output_attrs_[i].name, dims_str.c_str(), 
                  (int)output_attrs_[i].fmt, (int)output_attrs_[i].type);
    }

    LOG_INFO(TAG, "IO info: inputs=%d outputs=%d", n_inputs_, n_outputs_);
    return true;
}

void RknnInfer::destroy() {
    if (input_tensor_mem_) {
        if (ctx_) rknn_destroy_mem(ctx_, input_tensor_mem_);
        input_tensor_mem_ = nullptr;
        use_zero_copy_    = false;
    }

    if (ctx_) {
        rknn_destroy(ctx_);
        ctx_ = 0;
    }
    inited_ = false;
}

bool RknnInfer::register_input_bufs(const std::vector<DmaBuf*> &bufs) {
    if (!inited_ || bufs.empty()) {
        LOG_ERROR(TAG, "register_input_bufs: not inited or empty buf list");
        return false;
    }

    // 前置棃查：input[0] 必须是 NHWC 格式
    if (input_attrs_[0].fmt != RKNN_TENSOR_NHWC) {
        LOG_ERROR(TAG, "register_input_bufs: input[0].fmt is not NHWC (%d), "
                       "zero-copy requires NHWC layout", input_attrs_[0].fmt);
        return false;
    }

    // 释放旹可能已存在的旧分配
    if (input_tensor_mem_) {
        rknn_destroy_mem(ctx_, input_tensor_mem_);
        input_tensor_mem_ = nullptr;
    }

    // 由 RKNN 自己分配对齐好的固定 tensor 内存，避免 MPP DmaBuf 分配器的对齐不匹配问题
    uint32_t tensor_size = input_attrs_[0].size_with_stride;
    input_tensor_mem_ = rknn_create_mem(ctx_, tensor_size);
    if (!input_tensor_mem_) {
        LOG_ERROR(TAG, "rknn_create_mem failed (size=%u)", tensor_size);
        return false;
    }

    // 一次性把这块内存绑定到 NPU 输入 tensor
    // pass_through=0: 驱动层负责 UINT8-NHWC 转换为模型内部格式（包括 INT8 量化）
    rknn_tensor_attr attr = input_attrs_[0];
    attr.type         = RKNN_TENSOR_UINT8;  // 我们会输入 UINT8 RGB888
    attr.fmt          = RKNN_TENSOR_NHWC;
    attr.pass_through = 0;
    int ret = rknn_set_io_mem(ctx_, input_tensor_mem_, &attr);
    if (ret != RKNN_SUCC) {
        LOG_ERROR(TAG, "rknn_set_io_mem failed during setup: %d", ret);
        rknn_destroy_mem(ctx_, input_tensor_mem_);
        input_tensor_mem_ = nullptr;
        return false;
    }

    use_zero_copy_ = true;
    LOG_INFO(TAG, "Zero-copy enabled: rknn_create_mem size=%u, model type=%d",
             tensor_size, (int)input_attrs_[0].type);
    return true;
}

bool RknnInfer::infer(const DmaBuf *rgb_buf,
                       const LetterboxParams &lb,
                       int src_w, int src_h,
                       std::vector<DetectBox> &results) {
    if (!inited_ || !rgb_buf || rgb_buf->fd < 0) return false;

    int ret;

    // ── 阶段1：NPU 推理 ──────────────────────────────────────────────────────
    const uint64_t t_npu0 = now_us();

    bool zero_copy_ok = false;
    if (use_zero_copy_ && input_tensor_mem_ && input_tensor_mem_->virt_addr) {
        // 将 RGA 输出的 RGB888 拷贝进 RKNN 管理的固定 tensor 内存
        // 这是比 rknn_inputs_set 更快的方式：RKNN 不需要每次重新分配 + 采模板
        const size_t rgb_bytes = static_cast<size_t>(input_w_ * input_h_ * 3);
        if (rgb_buf->virt_addr) {
            memcpy(input_tensor_mem_->virt_addr, rgb_buf->virt_addr, rgb_bytes);
            zero_copy_ok = true;
        } else {
            LOG_WARN(TAG, "zero-copy: rgb_buf->virt_addr is null, fallback");
        }
    }

    if (!zero_copy_ok) {
        if (!rgb_buf->virt_addr) {
            LOG_WARN(TAG, "rgb_buf->virt_addr is null, cannot feed to RKNN");
            return false;
        }
        rknn_input inputs[1]{};
        inputs[0].index        = 0;
        inputs[0].type         = RKNN_TENSOR_UINT8;
        inputs[0].size         = static_cast<uint32_t>(input_w_ * input_h_ * 3);
        inputs[0].fmt          = RKNN_TENSOR_NHWC;
        inputs[0].pass_through = 0;
        inputs[0].buf          = rgb_buf->virt_addr;

        ret = rknn_inputs_set(ctx_, 1, inputs);
        if (ret != RKNN_SUCC) {
            LOG_WARN(TAG, "rknn_inputs_set failed: %d", ret);
            return false;
        }
    }

    ret = rknn_run(ctx_, nullptr);
    if (ret != RKNN_SUCC) {
        LOG_WARN(TAG, "rknn_run failed: %d", ret);
        return false;
    }

    // 针对所有量化模型（INT8/UINT8）启用直接读取优化：
    //   - want_float=0：后处理自己用 zp/scale 反量化（速度快 ~100x）
    //   - 避免驱动层进行全量 CPU 软件浮点转换（在大输出 head 时耗时严重）
    bool output_is_quantized = false;
    if (!output_attrs_.empty()) {
        auto t = output_attrs_[0].type;
        output_is_quantized = (t == RKNN_TENSOR_INT8 || t == RKNN_TENSOR_UINT8);
    }


    std::vector<rknn_output> outputs(n_outputs_);
    for (int i = 0; i < n_outputs_; ++i) {
        outputs[i].want_float  = output_is_quantized ? 0 : 1;
        outputs[i].is_prealloc = 0;
        outputs[i].index       = i;
    }

    ret = rknn_outputs_get(ctx_, n_outputs_, outputs.data(), nullptr);
    if (ret != RKNN_SUCC) {
        LOG_WARN(TAG, "rknn_outputs_get failed: %d", ret);
        return false;
    }

    npu_latency_.record(now_us() - t_npu0);

    // ── 阶段2：CPU 后处理（特征图解码 + NMS + 坐标还原）─────────────────────
    // 注意：NMS 在目标密集时是 O(n²) 操作，耗时可达 10-20ms，不可忽略
    const uint64_t t_post0 = now_us();

    results = YoloPostprocess::decode(
        outputs, output_attrs_,
        input_w_, input_h_,
        conf_thresh_, nms_thresh_,
        output_is_quantized);

    YoloPostprocess::restore_coords(
        results,
        lb.scale, lb.pad_x, lb.pad_y,
        src_w, src_h);

    post_latency_.record(now_us() - t_post0);

    rknn_outputs_release(ctx_, n_outputs_, outputs.data());
    
    ++infer_count_;
    return true;
}

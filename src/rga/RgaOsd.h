#pragma once

#include "../common/Types.h"
#include "../pipeline/DmaBufPool.h"

#include <string>

/**
 * RGA OSD 检测框叠加模块（含跟踪 ID 和流量计数文字渲染）
 *
 * 实现策略：
 *  - 矩形框：RGA imrectangle() 硬件绘制
 *  - 文字标签：CPU 直接写入 NV12 Y 通道（mmap DMA-BUF fd）
 *    使用内置 6×8 像素点阵字体，无外部依赖
 *
 * 两种工作模式：
 *  - use_inplace=true ：原地绘制（直接修改 frame->dma_fd，节省拷贝）
 *  - use_inplace=false：复制到新帧后绘制，返回新 DmaBuf
 */
class RgaOsd {
public:
    RgaOsd();
    ~RgaOsd();

    bool init(int width, int height, bool use_inplace = true);
    void destroy();

    /**
     * 绘制检测框（无跟踪 ID）
     */
    DmaBuf *draw(const DecodedFramePtr &frame,
                 const std::vector<DetectBox> &boxes);

    /**
     * 绘制跟踪结果（含 track_id 文字 + 检测框）
     *
     * @param frame     解码帧（NV12 DMA-BUF）
     * @param tracks    ByteTrack 输出的轨迹列表
     * @param overlay   左上角叠加文字（如流量计数，可为空）
     */
    DmaBuf *draw_tracked(const DecodedFramePtr &frame,
                          const std::vector<TrackedObject> &tracks,
                          const std::string &overlay = "");

    /**
     * 绘制流量计数线（红色实线）+ 左上角累计计数文字
     *
     * 在已渲染的 NV12 帧上叠加：
     *   - 每条虚拟线：红色 3px Bresenham 实线 + 线名标签
     *   - 左上角：每条线的方向计数，格式：
     *       [L0] in:42 out:38
     *       [L1] in:15 out:12
     *
     * @param dma_fd      目标帧的 DMA-BUF fd（draw_tracked 返回的 buf->fd，或 inplace 时 frame->dma_fd）
     * @param frame_size  NV12 字节数（hor_stride * ver_stride * 3 / 2）
     * @param hor_stride  行字节跨度
     * @param ver_stride  帧高字节跨度
     * @param frame_w     实际宽度（像素）
     * @param frame_h     实际高度（像素）
     * @param lines       计数线列表（含归一化坐标和计数值）
     */
    struct FlowLineOverlay {
        float x1{0}, y1{0}, x2{0}, y2{0};  // 归一化坐标 [0,1]
        std::string name;
        int total_in{0};
        int total_out{0};
    };

    /**
     * ROI 区域叠加层（多边形 + 计数）
     */
    struct FlowRegionOverlay {
        std::vector<std::pair<float, float>> vertices;  // 归一化 [0,1] 顶点序列
        std::string name;
        int total_in{0};
        int total_out{0};
        int current_inside{0};  // 实时在区人数
    };

    /**
     * 组合绘制：跟踪框 + 流量计数线 + ROI 区域 + 统计文字
     * 一次性完成所有绘制任务，最小化 RGA 提交次数和内存映射开销。
     * 支持 1080p@60fps 等高负载场景。
     *
     * @param frame     原始解码帧
     * @param tracks    跟踪目标
     * @param lines     计数线（可以为空）
     * @param regions   ROI 区域（可以为空，默认 {}）
     * @return 绘制后的 DmaBuf 指针（若 use_inplace=false 则返回新 buffer）
     */
    DmaBuf *draw_combined(const DecodedFramePtr &frame,
                          const std::vector<TrackedObject> &tracks,
                          const std::vector<FlowLineOverlay> &lines,
                          const std::vector<FlowRegionOverlay> &regions = {});

    void release(DmaBuf *buf);
    bool isInited() const { return inited_; }

    static uint32_t class_color(int class_id);

private:
    // RGA 硬件绘制矩形框
    void draw_rectangle(int dma_fd, float x1, float y1, float x2, float y2,
                        int width, int height,
                        int hor_stride, int ver_stride, uint32_t color);

    // CPU 写入文字到 NV12 Y 通道（通过 mmap DMA-BUF fd）
    // text_color: Y 亮度值（0=黑, 255=白）
    void draw_text_nv12(int dma_fd, int frame_size,
                        int x, int y, const char *text,
                        int hor_stride, uint8_t fg_y, uint8_t bg_y, int scale = 1);

    // 点阵字体：渲染单个字符到 NV12 Y 通道
    void draw_char_nv12(uint8_t *y_plane, int hor_stride, int frame_h,
                        int x, int y, char c,
                        uint8_t fg_y, uint8_t bg_y, int scale = 1);

    // 向已 mmap 的 NV12 缓冲区写入文字（避免重复 mmap）
    void draw_text_mapped(uint8_t *y_plane, int hor_stride, int frame_h,
                          int x, int y, const char *text,
                          uint8_t fg_y, uint8_t bg_y, int scale = 1);

    // 在 NV12 缓冲区上绘制单像素（含 UV 彩色分量）
    static void set_pixel_nv12(uint8_t *y_plane, int hor_stride, int ver_stride,
                                int frame_w, int frame_h,
                                int x, int y, uint8_t py, uint8_t cb, uint8_t cr);

    // Bresenham 带宽度线绘制（CPU，NV12，无需额外 mmap）
    static void draw_thick_line_nv12(uint8_t *y_plane, int hor_stride, int ver_stride,
                                     int frame_w, int frame_h,
                                     int x0, int y0, int x1, int y1,
                                     int thickness,
                                     uint8_t py, uint8_t cb, uint8_t cr);

    int         width_{0};
    int         height_{0};
    bool        use_inplace_{true};
    DmaBufPool  pool_;
    bool        inited_{false};
};


#include "RgaOsd.h"
#include "common/Logger.h"
#include "RgaLock.h"
#include <rga/rga.h>
#include <rga/im2d.h>
#include <rga/RgaUtils.h>
#include <sys/mman.h>
#include <linux/dma-buf.h>
#include <sys/ioctl.h>
#include <algorithm>
#include <cstring>
#include <cstdio>
#include <map>

static constexpr const char *TAG = "RgaOsd";

// ─────────────────────────────────────────────────────────────────────────────
// COCO 80 类颜色（循环使用）
// ─────────────────────────────────────────────────────────────────────────────
static const uint32_t kClassColors[] = {
    0xFF3838, 0xFF9D97, 0xFF701F, 0xFFB21D, 0xCFD231,
    0x48F90A, 0x92CC17, 0x3DDB86, 0x1A9334, 0x00D4BB,
    0x2C99A8, 0x00C2FF, 0x344593, 0x6473FF, 0x0018EC,
    0x8438FF, 0x520085, 0xCB38FF, 0xFF95C8, 0xFF37C7,
};
static constexpr int kColorCount = sizeof(kClassColors) / sizeof(kClassColors[0]);

uint32_t RgaOsd::class_color(int class_id) {
    if (class_id < 0) return 0xFFFFFF;
    return kClassColors[class_id % kColorCount];
}

// ─────────────────────────────────────────────────────────────────────────────
// 颜色空间转换：RGB888 -> YCbCr (BT.601 limited range)
// ─────────────────────────────────────────────────────────────────────────────
struct YUVColor { uint8_t y, cb, cr; };
static YUVColor rgb_to_yuv(uint32_t rgb) {
    uint8_t r = (rgb >> 16) & 0xFF;
    uint8_t g = (rgb >> 8) & 0xFF;
    uint8_t b = rgb & 0xFF;
    
    // Y  =  16 + 0.257R + 0.504G + 0.098B
    // Cb = 128 - 0.148R - 0.291G + 0.439B
    // Cr = 128 + 0.439R - 0.368G - 0.071B
    uint8_t y  = static_cast<uint8_t>(16  + 0.257 * r + 0.504 * g + 0.098 * b);
    uint8_t cb = static_cast<uint8_t>(128 - 0.148 * r - 0.291 * g + 0.439 * b);
    uint8_t cr = static_cast<uint8_t>(128 + 0.439 * r - 0.368 * g - 0.071 * b);
    return {y, cb, cr};
}

// ─────────────────────────────────────────────────────────────────────────────
// 6×8 点阵字体（ASCII 0x20 - 0x7E）
// 每个字符 6 列，每列 8 位（bit7=顶行）
// ─────────────────────────────────────────────────────────────────────────────
static const uint8_t kFont6x8[][6] = {
    {0x00,0x00,0x00,0x00,0x00,0x00}, // ' '
    {0x00,0x00,0x5F,0x00,0x00,0x00}, // '!'
    {0x00,0x07,0x00,0x07,0x00,0x00}, // '"'
    {0x14,0x7F,0x14,0x7F,0x14,0x00}, // '#'
    {0x24,0x2A,0x7F,0x2A,0x12,0x00}, // '$'
    {0x23,0x13,0x08,0x64,0x62,0x00}, // '%'
    {0x36,0x49,0x56,0x20,0x50,0x00}, // '&'
    {0x00,0x08,0x07,0x03,0x00,0x00}, // '\''
    {0x00,0x1C,0x22,0x41,0x00,0x00}, // '('
    {0x00,0x41,0x22,0x1C,0x00,0x00}, // ')'
    {0x2A,0x1C,0x7F,0x1C,0x2A,0x00}, // '*'
    {0x08,0x08,0x3E,0x08,0x08,0x00}, // '+'
    {0x00,0x80,0x70,0x30,0x00,0x00}, // ','
    {0x08,0x08,0x08,0x08,0x08,0x00}, // '-'
    {0x00,0x00,0x60,0x60,0x00,0x00}, // '.'
    {0x20,0x10,0x08,0x04,0x02,0x00}, // '/'
    // digits '0' - '9'
    {0x3E,0x51,0x49,0x45,0x3E,0x00}, // '0'
    {0x00,0x42,0x7F,0x40,0x00,0x00}, // '1'
    {0x72,0x49,0x49,0x49,0x46,0x00}, // '2'
    {0x21,0x41,0x49,0x4D,0x33,0x00}, // '3'
    {0x18,0x14,0x12,0x7F,0x10,0x00}, // '4'
    {0x27,0x45,0x45,0x45,0x39,0x00}, // '5'
    {0x3C,0x4A,0x49,0x49,0x31,0x00}, // '6'
    {0x41,0x21,0x11,0x09,0x07,0x00}, // '7'
    {0x36,0x49,0x49,0x49,0x36,0x00}, // '8'
    {0x46,0x49,0x49,0x29,0x1E,0x00}, // '9'
    // ':'
    {0x00,0x36,0x36,0x00,0x00,0x00},
    // ';'
    {0x00,0x56,0x36,0x00,0x00,0x00},
    // '<'
    {0x08,0x14,0x22,0x41,0x00,0x00},
    // '='
    {0x14,0x14,0x14,0x14,0x14,0x00},
    // '>'
    {0x00,0x41,0x22,0x14,0x08,0x00},
    // '?'
    {0x02,0x01,0x59,0x09,0x06,0x00},
    // '@'
    {0x3E,0x41,0x5D,0x59,0x4E,0x00},
    // 'A'
    {0x7C,0x12,0x11,0x12,0x7C,0x00},
    {0x7F,0x49,0x49,0x49,0x36,0x00}, // B
    {0x3E,0x41,0x41,0x41,0x22,0x00}, // C
    {0x7F,0x41,0x41,0x41,0x3E,0x00}, // D
    {0x7F,0x49,0x49,0x49,0x41,0x00}, // E
    {0x7F,0x09,0x09,0x09,0x01,0x00}, // F
    {0x3E,0x41,0x41,0x51,0x73,0x00}, // G
    {0x7F,0x08,0x08,0x08,0x7F,0x00}, // H
    {0x00,0x41,0x7F,0x41,0x00,0x00}, // I
    {0x20,0x40,0x41,0x3F,0x01,0x00}, // J
    {0x7F,0x08,0x14,0x22,0x41,0x00}, // K
    {0x7F,0x40,0x40,0x40,0x40,0x00}, // L
    {0x7F,0x02,0x1C,0x02,0x7F,0x00}, // M
    {0x7F,0x04,0x08,0x10,0x7F,0x00}, // N
    {0x3E,0x41,0x41,0x41,0x3E,0x00}, // O
    {0x7F,0x09,0x09,0x09,0x06,0x00}, // P
    {0x3E,0x41,0x51,0x21,0x5E,0x00}, // Q
    {0x7F,0x09,0x19,0x29,0x46,0x00}, // R
    {0x26,0x49,0x49,0x49,0x32,0x00}, // S
    {0x03,0x01,0x7F,0x01,0x03,0x00}, // T
    {0x3F,0x40,0x40,0x40,0x3F,0x00}, // U
    {0x1F,0x20,0x40,0x20,0x1F,0x00}, // V
    {0x3F,0x40,0x38,0x40,0x3F,0x00}, // W
    {0x63,0x14,0x08,0x14,0x63,0x00}, // X
    {0x03,0x04,0x78,0x04,0x03,0x00}, // Y
    {0x61,0x59,0x49,0x4D,0x43,0x00}, // Z
    {0x00,0x7F,0x41,0x41,0x00,0x00}, // [
    {0x02,0x04,0x08,0x10,0x20,0x00}, // backslash
    {0x00,0x41,0x41,0x7F,0x00,0x00}, // ]
    {0x04,0x02,0x01,0x02,0x04,0x00}, // ^
    {0x40,0x40,0x40,0x40,0x40,0x00}, // _
    {0x00,0x03,0x07,0x08,0x00,0x00}, // `
    // 'a' - 'z'
    {0x20,0x54,0x54,0x54,0x78,0x00}, // a
    {0x7F,0x44,0x44,0x44,0x38,0x00}, // b
    {0x38,0x44,0x44,0x44,0x20,0x00}, // c
    {0x38,0x44,0x44,0x48,0x7F,0x00}, // d
    {0x38,0x54,0x54,0x54,0x18,0x00}, // e
    {0x08,0x7E,0x09,0x01,0x02,0x00}, // f
    {0x18,0xA4,0xA4,0xA4,0x7C,0x00}, // g
    {0x7F,0x08,0x04,0x04,0x78,0x00}, // h
    {0x00,0x44,0x7D,0x40,0x00,0x00}, // i
    {0x20,0x40,0x44,0x3D,0x00,0x00}, // j
    {0x7F,0x10,0x28,0x44,0x00,0x00}, // k
    {0x00,0x41,0x7F,0x40,0x00,0x00}, // l
    {0x7C,0x04,0x78,0x04,0x78,0x00}, // m
    {0x7C,0x08,0x04,0x04,0x78,0x00}, // n
    {0x38,0x44,0x44,0x44,0x38,0x00}, // o
    {0xFC,0x24,0x24,0x24,0x18,0x00}, // p
    {0x18,0x24,0x24,0x18,0xFC,0x00}, // q
    {0x7C,0x08,0x04,0x04,0x08,0x00}, // r
    {0x48,0x54,0x54,0x54,0x24,0x00}, // s
    {0x04,0x3F,0x44,0x40,0x20,0x00}, // t
    {0x3C,0x40,0x40,0x20,0x7C,0x00}, // u
    {0x1C,0x20,0x40,0x20,0x1C,0x00}, // v
    {0x3C,0x40,0x30,0x40,0x3C,0x00}, // w
    {0x44,0x28,0x10,0x28,0x44,0x00}, // x
    {0x4C,0x90,0x90,0x90,0x7C,0x00}, // y
    {0x44,0x64,0x54,0x4C,0x44,0x00}, // z
    {0x00,0x08,0x36,0x41,0x00,0x00}, // {
    {0x00,0x00,0x7F,0x00,0x00,0x00}, // |
    {0x00,0x41,0x36,0x08,0x00,0x00}, // }
    {0x10,0x08,0x08,0x10,0x08,0x00}, // ~
};
static constexpr int kFontW = 6;
static constexpr int kFontH = 8;

// ─────────────────────────────────────────────────────────────────────────────
// 初始化 / 销毁
// ─────────────────────────────────────────────────────────────────────────────
RgaOsd::RgaOsd() = default;
RgaOsd::~RgaOsd() { destroy(); }

bool RgaOsd::init(int width, int height, bool use_inplace) {
    width_       = width;
    height_      = height;
    use_inplace_ = use_inplace;

    if (!use_inplace_) {
        if (!pool_.init(16, width, height, RK_FORMAT_YCbCr_420_SP)) {
            LOG_ERROR(TAG, "Failed to init OSD NV12 pool");
            return false;
        }
        DmaBuf *test = pool_.acquire();
        if (test) {
            LOG_INFO(TAG, "OSD pool: %dx%d(stride=%dx%d)",
                     test->width, test->height,
                     test->hor_stride, test->ver_stride);
            pool_.release(test);
        }
    }
    inited_ = true;
    LOG_INFO(TAG, "Initialized %dx%d inplace=%s", width, height,
             use_inplace ? "true" : "false");
    return true;
}

void RgaOsd::destroy() {
    if (!use_inplace_) pool_.destroy();
    inited_ = false;
}

// ─────────────────────────────────────────────────────────────────────────────
// 点阵字符写入（NV12 Y 通道，CPU 写入）
// ─────────────────────────────────────────────────────────────────────────────
void RgaOsd::draw_char_nv12(uint8_t *y_plane, int hor_stride, int frame_h,
                              int px, int py, char c,
                              uint8_t fg_y, uint8_t bg_y, int scale) {
    if (c < 0x20 || c > 0x7E) return;
    const uint8_t *glyph = kFont6x8[c - 0x20];
    for (int col = 0; col < kFontW; col++) {
        uint8_t bits = glyph[col];
        for (int row = 0; row < kFontH; row++) {
            uint8_t c_y = (bits & (1 << row)) ? fg_y : bg_y;
            for (int sy = 0; sy < scale; sy++) {
                for (int sx = 0; sx < scale; sx++) {
                    int x = px + col * scale + sx;
                    int y = py + row * scale + sy;
                    if (x >= 0 && x < hor_stride && y >= 0 && y < frame_h) {
                        y_plane[y * hor_stride + x] = c_y;
                    }
                }
            }
        }
    }
}

void RgaOsd::draw_text_nv12(int dma_fd, int frame_size,
                              int x, int y, const char *text,
                              int hor_stride, uint8_t fg_y, uint8_t bg_y, int scale) {
    if (!text || !*text || dma_fd < 0) return;

    void *vaddr = mmap(nullptr, static_cast<size_t>(frame_size),
                       PROT_READ | PROT_WRITE, MAP_SHARED, dma_fd, 0);
    if (vaddr == MAP_FAILED) return;

    struct dma_buf_sync sync = {0};
    sync.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW;
    ioctl(dma_fd, DMA_BUF_IOCTL_SYNC, &sync);

    auto *y_plane = static_cast<uint8_t *>(vaddr);
    int cx = x;
    for (const char *p = text; *p; p++) {
        if (*p == '\n') { cx = x; y += (kFontH + 1) * scale; continue; }
        draw_char_nv12(y_plane, hor_stride, height_, cx, y, *p, fg_y, bg_y, scale);
        cx += kFontW * scale;
    }

    sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW;
    ioctl(dma_fd, DMA_BUF_IOCTL_SYNC, &sync);

    munmap(vaddr, static_cast<size_t>(frame_size));
}

// ─────────────────────────────────────────────────────────────────────────────
// CPU 矩形框绘制（NV12）
// ─────────────────────────────────────────────────────────────────────────────
void RgaOsd::draw_rectangle(int dma_fd, float fx1, float fy1, float fx2, float fy2,
                              int width, int height,
                              int hor_stride, int ver_stride, uint32_t color) {
    // 已废弃硬件画框，改用 draw_combined 内部的 CPU 画框（draw_rectangle_mapped）以确保 NV12 下的兼容性
}

// ─────────────────────────────────────────────────────────────────────────────
// 公开接口：检测框绘制
// ─────────────────────────────────────────────────────────────────────────────
DmaBuf *RgaOsd::draw(const DecodedFramePtr &frame,
                      const std::vector<DetectBox> &boxes) {
    if (!inited_ || !frame || frame->dma_fd < 0) return nullptr;

    const int src_w = frame->width;
    const int src_h = frame->height;
    
    int dst_w = width_;
    int dst_h = height_;
    int dst_hs = width_;
    int dst_vs = height_;

    int draw_fd = frame->dma_fd;
    DmaBuf *out = nullptr;

    if (!use_inplace_) {
        out = pool_.acquire();
        if (!out) return nullptr;
        draw_fd = out->fd;
        dst_w = out->width;
        dst_h = out->height;
        dst_hs = out->hor_stride;
        dst_vs = out->ver_stride;

        rga_buffer_t src_b = wrapbuffer_fd(frame->dma_fd, src_w, src_h, RK_FORMAT_YCbCr_420_SP, frame->hor_stride, frame->ver_stride);
        rga_buffer_t dst_b = wrapbuffer_fd(out->fd, dst_w, dst_h, RK_FORMAT_YCbCr_420_SP, dst_hs, dst_vs);
        
        RgaLock::Guard rga_guard;
        improcess(src_b, dst_b, {}, {}, {}, {}, IM_SYNC);
    } else {
        dst_w = src_w;
        dst_h = src_h;
        dst_hs = frame->hor_stride;
        dst_vs = frame->ver_stride;
    }

    const float sx = (float)dst_w / src_w;
    const float sy = (float)dst_h / src_h;

    // 限制绘制框的数量以保证性能（取前 100 个）
    size_t draw_count = std::min(boxes.size(), (size_t)100);

    const size_t fs = static_cast<size_t>(dst_hs * dst_vs * 3 / 2);
    void *vaddr = mmap(nullptr, fs, PROT_READ | PROT_WRITE, MAP_SHARED, draw_fd, 0);
    if (vaddr != MAP_FAILED) {
        struct dma_buf_sync sync = {0};
        sync.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW;
        ioctl(draw_fd, DMA_BUF_IOCTL_SYNC, &sync);

        auto *y_plane = static_cast<uint8_t *>(vaddr);

        for (size_t i = 0; i < draw_count; ++i) {
            const auto &b = boxes[i];
            YUVColor c = rgb_to_yuv(class_color(b.class_id));
            
            int x1 = static_cast<int>(b.x1 * sx);
            int y1 = static_cast<int>(b.y1 * sy);
            int x2 = static_cast<int>(b.x2 * sx);
            int y2 = static_cast<int>(b.y2 * sy);

            // 越界保护
            x1 = std::max(0, std::min(x1, dst_w - 1));
            y1 = std::max(0, std::min(y1, dst_h - 1));
            x2 = std::max(0, std::min(x2, dst_w - 1));
            y2 = std::max(0, std::min(y2, dst_h - 1));

            draw_thick_line_nv12(y_plane, dst_hs, dst_vs, dst_w, dst_h, x1, y1, x2, y1, 1, c.y, c.cb, c.cr);
            draw_thick_line_nv12(y_plane, dst_hs, dst_vs, dst_w, dst_h, x2, y1, x2, y2, 1, c.y, c.cb, c.cr);
            draw_thick_line_nv12(y_plane, dst_hs, dst_vs, dst_w, dst_h, x2, y2, x1, y2, 1, c.y, c.cb, c.cr);
            draw_thick_line_nv12(y_plane, dst_hs, dst_vs, dst_w, dst_h, x1, y2, x1, y1, 1, c.y, c.cb, c.cr);

            // 绘制标签
            if (b.class_id >= 0) {
                char l_buf[32];
                snprintf(l_buf, sizeof(l_buf), "C:%d %.2f", b.class_id, b.score);
                int tx = std::max(0, x1);
                int ty = std::max(0, y1 - kFontH - 2);
                draw_text_mapped(y_plane, dst_hs, dst_h, tx, ty, l_buf, 235, 16);
            }
        }

        // D. 统计各类物体数量并叠加显示在左上角
        std::map<std::string, int> counts;
        for (const auto &b : boxes) {
            if (!b.label.empty()) counts[b.label]++;
            else counts["unknown"]++;
        }

        int ty_summary = 20;
        int summary_scale = 3;
        for (auto const& [cls, count] : counts) {
            char buf[64];
            snprintf(buf, sizeof(buf), "%s: %d", cls.c_str(), count);
            draw_text_mapped(y_plane, dst_hs, dst_h, 20, ty_summary, buf, 235, 16, summary_scale);
            ty_summary += (kFontH + 4) * summary_scale;
        }

        sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW;
        ioctl(draw_fd, DMA_BUF_IOCTL_SYNC, &sync);

        munmap(vaddr, fs);
    }

    return out;
}

// ─────────────────────────────────────────────────────────────────────────────
// 公开接口：跟踪结果叠加（检测框 + track_id 文字 + 计数 overlay）
//
// NV12 帧尺寸 = hor_stride * ver_stride * 3 / 2
// ─────────────────────────────────────────────────────────────────────────────
DmaBuf *RgaOsd::draw_tracked(const DecodedFramePtr &frame,
                               const std::vector<TrackedObject> &tracks,
                               const std::string &overlay) {
    if (!inited_ || !frame) return nullptr;

    DmaBuf *out  = nullptr;
    bool    own  = false;
    void   *vptr = frame->virt_addr;

    if (!use_inplace_) {
        out = pool_.acquire();
        if (!out) return nullptr;
        own = true;
        
        rga_buffer_t src_b = wrapbuffer_fd(frame->dma_fd, frame->width, frame->height, 
                                          RK_FORMAT_YCbCr_420_SP, frame->hor_stride, frame->ver_stride);
        rga_buffer_t dst_b = wrapbuffer_fd(out->fd, out->width, out->height, 
                                          RK_FORMAT_YCbCr_420_SP, out->hor_stride, out->ver_stride);
        
        RgaLock::Guard rga_guard;
        improcess(src_b, dst_b, {}, {}, {}, {}, IM_SYNC);
        vptr = out->virt_addr;
    }

    if (!vptr) return own ? out : nullptr;

    auto *y_plane = static_cast<uint8_t *>(vptr);
    const int hs  = own ? out->hor_stride : frame->hor_stride;
    const int vs  = own ? out->ver_stride : frame->ver_stride;
    const int w   = own ? out->width : frame->width;
    const int h   = own ? out->height : frame->height;

    int draw_fd = own ? out->fd : frame->dma_fd;
    struct dma_buf_sync sync = {0};
    sync.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW;
    ioctl(draw_fd, DMA_BUF_IOCTL_SYNC, &sync);

    // 1. 绘制追踪框
    for (const auto &t : tracks) {
        YUVColor c = rgb_to_yuv(class_color(t.label));
        int x1 = static_cast<int>(t.x1);
        int y1 = static_cast<int>(t.y1);
        int x2 = static_cast<int>(t.x2);
        int y2 = static_cast<int>(t.y2);

        draw_thick_line_nv12(y_plane, hs, vs, w, h, x1, y1, x2, y1, 1, c.y, c.cb, c.cr);
        draw_thick_line_nv12(y_plane, hs, vs, w, h, x2, y1, x2, y2, 1, c.y, c.cb, c.cr);
        draw_thick_line_nv12(y_plane, hs, vs, w, h, x2, y2, x1, y2, 1, c.y, c.cb, c.cr);
        draw_thick_line_nv12(y_plane, hs, vs, w, h, x1, y2, x1, y1, 1, c.y, c.cb, c.cr);
    }

    // 2. 绘制文本
    for (const auto &t : tracks) {
        if (t.tracklet_len < 3) continue;
        char l_buf[32];
        snprintf(l_buf, sizeof(l_buf), "ID:%d", t.track_id);
        int tx = std::max(0, static_cast<int>(t.x1));
        int ty = std::max(0, static_cast<int>(t.y1) - kFontH - 2);
        draw_text_mapped(y_plane, hs, h, tx, ty, l_buf, 235, 16);
    }

    if (!overlay.empty()) {
        draw_text_mapped(y_plane, hs, h, 8, 8, overlay.c_str(), 235, 16);
    }

    sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW;
    ioctl(draw_fd, DMA_BUF_IOCTL_SYNC, &sync);

    return own ? out : nullptr;
}

DmaBuf *RgaOsd::draw_combined(const DecodedFramePtr &frame,
                               const std::vector<TrackedObject> &tracks,
                               const std::vector<FlowLineOverlay> &lines,
                               const std::vector<FlowRegionOverlay> &regions) {
    if (!inited_ || !frame || frame->dma_fd < 0) return nullptr;

    const int src_w = frame->width;
    const int src_h = frame->height;
    
    int dst_w = width_;
    int dst_h = height_;
    int dst_hs = width_;
    int dst_vs = height_;

    int draw_fd = frame->dma_fd;
    DmaBuf *out = nullptr;

    if (!use_inplace_) {
        out = pool_.acquire();
        if (!out) return nullptr;
        draw_fd = out->fd;
        dst_w = out->width;
        dst_h = out->height;
        dst_hs = out->hor_stride;
        dst_vs = out->ver_stride;

        if (src_w <= 0 || src_h <= 0 || dst_w <= 0 || dst_h <= 0) {
            LOG_WARN("RgaOsd", "Invalid dimensions: src %dx%d -> dst %dx%d, skipping RGA",
                     src_w, src_h, dst_w, dst_h);
            pool_.release(out);
            return nullptr;
        }

        rga_buffer_t src_b = wrapbuffer_fd(frame->dma_fd, src_w, src_h, RK_FORMAT_YCbCr_420_SP, frame->hor_stride, frame->ver_stride);
        rga_buffer_t dst_b = wrapbuffer_fd(out->fd, dst_w, dst_h, RK_FORMAT_YCbCr_420_SP, dst_hs, dst_vs);
        
        RgaLock::Guard rga_guard;
        improcess(src_b, dst_b, {}, {}, {}, {}, IM_SYNC);
    } else {
        dst_w = src_w;
        dst_h = src_h;
        dst_hs = frame->hor_stride;
        dst_vs = frame->ver_stride;
    }

    const float sx = (float)dst_w / src_w;
    const float sy = (float)dst_h / src_h;

    // 绘制逻辑全部放在一次 mmap 下完成（包含检测框和文字）
    const size_t fs = static_cast<size_t>(dst_hs * dst_vs * 3 / 2);
    void *vaddr = mmap(nullptr, fs, PROT_READ | PROT_WRITE, MAP_SHARED, draw_fd, 0);
    if (vaddr != MAP_FAILED) {
        struct dma_buf_sync sync = {0};
        sync.flags = DMA_BUF_SYNC_START | DMA_BUF_SYNC_RW;
        ioctl(draw_fd, DMA_BUF_IOCTL_SYNC, &sync);

        auto *y_plane = static_cast<uint8_t *>(vaddr);

        // A. 绘制检测框（CPU 绘制，比硬件更稳定）
        for (const auto &t : tracks) {
            uint32_t c = class_color(t.label);
            (void)c; // Ignore unused 'c' if not converting exact RGB to YUV for simplicity
            
            // 用颜色区分方向：IN=红色, OUT=绿色, 中性(不动/横走)=橙色
            uint8_t py, pcb, pcr;
            if (t.direction == 1) { 
                py = 76; pcb = 84; pcr = 255;    // IN = 红色
            } else if (t.direction == -1) {
                py = 149; pcb = 43; pcr = 21;    // OUT = 绿色
            } else {
                // 这个修改只应在单独的绊线模式下生效，不能影响 ROI 模式和全局模式
                if (!lines.empty() && regions.empty()) {
                    continue; 
                }
                py = 178; pcb = 53; pcr = 192;   // 中性 = 橙色
            }

            int x1 = static_cast<int>(t.x1 * sx);
            int y1 = static_cast<int>(t.y1 * sy);
            int x2 = static_cast<int>(t.x2 * sx);
            int y2 = static_cast<int>(t.y2 * sy);
            
            // 越界保护
            x1 = std::max(0, std::min(x1, dst_w - 1));
            y1 = std::max(0, std::min(y1, dst_h - 1));
            x2 = std::max(0, std::min(x2, dst_w - 1));
            y2 = std::max(0, std::min(y2, dst_h - 1));

            // 对检测框加粗 2 倍，颜色更为明显
            draw_thick_line_nv12(y_plane, dst_hs, dst_vs, dst_w, dst_h, x1, y1, x2, y1, 2, py, pcb, pcr);
            draw_thick_line_nv12(y_plane, dst_hs, dst_vs, dst_w, dst_h, x1, y2, x2, y2, 2, py, pcb, pcr);
            draw_thick_line_nv12(y_plane, dst_hs, dst_vs, dst_w, dst_h, x1, y1, x1, y2, 2, py, pcb, pcr);
            draw_thick_line_nv12(y_plane, dst_hs, dst_vs, dst_w, dst_h, x2, y1, x2, y2, 2, py, pcb, pcr);

            // B. 绘制追踪 ID 文字 (放大 3 倍)
            char txt[32];
            snprintf(txt, sizeof(txt), "ID:%d", t.track_id);
            int text_scale = 3;
            draw_text_mapped(y_plane, dst_hs, dst_h, x1, std::max(0, y1 - kFontH * text_scale - 2), txt, 235, 16, text_scale);
        }


        // C. 绘制流量十字线/计数线
        static constexpr uint8_t kRedY  = 82;
        static constexpr uint8_t kRedCb = 90;
        static constexpr uint8_t kRedCr = 240;
        for (const auto &fl : lines) {
            if (fl.x1 >= 0) {
                int px0 = static_cast<int>(fl.x1 * dst_w);
                int py0 = static_cast<int>(fl.y1 * dst_h);
                int px1 = static_cast<int>(fl.x2 * dst_w);
                int py1 = static_cast<int>(fl.y2 * dst_h);
                draw_thick_line_nv12(y_plane, dst_hs, dst_vs, dst_w, dst_h, px0, py0, px1, py1, 1, kRedY, kRedCb, kRedCr);
                if (!fl.name.empty()) {
                    int text_scale = 3;
                    int mx = (px0 + px1) / 2; int my = (py0 + py1) / 2 - kFontH * text_scale - 2;
                    draw_text_mapped(y_plane, dst_hs, dst_h, mx, my, fl.name.c_str(), 235, 16, text_scale);
                }
            }
        }

        // C2. 绘制 ROI 区域多边形（青色边框）
        static constexpr uint8_t kCyanY  = 170;
        static constexpr uint8_t kCyanCb = 166;
        static constexpr uint8_t kCyanCr = 16;
        for (const auto &rg : regions) {
            int n = static_cast<int>(rg.vertices.size());
            if (n < 3) continue;
            for (int i = 0; i < n; i++) {
                int j = (i + 1) % n;
                int px0 = static_cast<int>(rg.vertices[i].first  * dst_w);
                int py0 = static_cast<int>(rg.vertices[i].second * dst_h);
                int px1 = static_cast<int>(rg.vertices[j].first  * dst_w);
                int py1 = static_cast<int>(rg.vertices[j].second * dst_h);
                draw_thick_line_nv12(y_plane, dst_hs, dst_vs, dst_w, dst_h,
                                     px0, py0, px1, py1, 2, kCyanY, kCyanCb, kCyanCr);
            }
            if (!rg.name.empty()) {
                float cx = 0, cy = 0;
                for (auto &v : rg.vertices) { cx += v.first; cy += v.second; }
                cx /= n; cy /= n;
                int text_scale = 3;
                int mx = static_cast<int>(cx * dst_w);
                int my = static_cast<int>(cy * dst_h) - kFontH * text_scale / 2;
                draw_text_mapped(y_plane, dst_hs, dst_h, mx, my,
                                 rg.name.c_str(), 235, 16, text_scale);
            }
        }

        // D. 累计计数叠加（左上角）
        int tx = 20, ty = 20;
        for (const auto &fl : lines) {
            char buf[64];
            snprintf(buf, sizeof(buf), "[%s] IN:%-d OUT:%-d",
                     fl.name.empty() ? "Total" : fl.name.c_str(), fl.total_in, fl.total_out);
            int text_scale = 3;
            draw_text_mapped(y_plane, dst_hs, dst_h, tx, ty, buf, 235, 16, text_scale);
            ty += (kFontH + 4) * text_scale;
        }
        for (const auto &rg : regions) {
            char buf[96];
            snprintf(buf, sizeof(buf), "[%s] IN:%-d OUT:%-d NOW:%d",
                     rg.name.empty() ? "ROI" : rg.name.c_str(),
                     rg.total_in, rg.total_out, rg.current_inside);
            int text_scale = 3;
            draw_text_mapped(y_plane, dst_hs, dst_h, tx, ty, buf, 235, 16, text_scale);
            ty += (kFontH + 4) * text_scale;
        }

        sync.flags = DMA_BUF_SYNC_END | DMA_BUF_SYNC_RW;
        ioctl(draw_fd, DMA_BUF_IOCTL_SYNC, &sync);

        munmap(vaddr, fs);
    }

    return out;
}

void RgaOsd::release(DmaBuf *buf) {
    if (!use_inplace_ && buf) pool_.release(buf);
}

// ─────────────────────────────────────────────────────────────────────────────
// 内部 NV12 像素写入（已 mmap，含 UV 彩色分量）
// NV12 内存布局：
//   [Y plane] hor_stride × ver_stride 字节
//   [UV plane] hor_stride × ver_stride/2 字节（Cb/Cr 行交替各半）
// ─────────────────────────────────────────────────────────────────────────────
inline void set_pixel_nv12_fast(uint8_t *y_plane, uint8_t *uv_plane, 
                               int hor_stride, int frame_w, int frame_h,
                               int x, int y,
                               uint8_t py, uint8_t cb, uint8_t cr) {
    if (x < 0 || x >= frame_w || y < 0 || y >= frame_h) return;
    y_plane[y * hor_stride + x] = py;

    int uv_x = x & ~1;
    int uv_y = y >> 1;
    uv_plane[uv_y * hor_stride + uv_x    ] = cb;
    uv_plane[uv_y * hor_stride + uv_x + 1] = cr;
}

// ─────────────────────────────────────────────────────────────────────────────
// Bresenham 粗线（CPU，直接写入已 mmap 的 NV12 buffer）
// ─────────────────────────────────────────────────────────────────────────────
void RgaOsd::draw_thick_line_nv12(uint8_t *y_plane, int hor_stride, int ver_stride,
                                   int frame_w, int frame_h,
                                   int x0, int y0, int x1, int y1,
                                   int thickness,
                                   uint8_t py, uint8_t cb, uint8_t cr) {
    uint8_t *uv_plane = y_plane + static_cast<size_t>(hor_stride) * ver_stride;
    int dx =  std::abs(x1 - x0);
    int dy = -std::abs(y1 - y0);
    int sx = (x0 < x1) ? 1 : -1;
    int sy = (y0 < y1) ? 1 : -1;
    int err = dx + dy;
    int x = x0, y = y0;

    // 根据线段的主要延伸方向，决定粗细补偿的扩展方向
    bool steep = std::abs(dy) > dx;

    while (true) {
        if (thickness <= 0) {
            set_pixel_nv12_fast(y_plane, uv_plane, hor_stride, frame_w, frame_h, x, y, py, cb, cr);
        } else {
            // 优化：不再使用 O(thickness^2) 的方块笔刷，而是沿着垂直于直线的方向扩展 O(thickness)
            if (steep) {
                // 如果是比较垂直的线，我们只在 X 轴（水平）方向做厚度补偿
                for (int tx = -thickness; tx <= thickness; ++tx) {
                    set_pixel_nv12_fast(y_plane, uv_plane, hor_stride, frame_w, frame_h, x + tx, y, py, cb, cr);
                }
            } else {
                // 如果是比较水平的线，我们只在 Y 轴（垂直）方向做厚度补偿
                for (int ty = -thickness; ty <= thickness; ++ty) {
                    set_pixel_nv12_fast(y_plane, uv_plane, hor_stride, frame_w, frame_h, x, y + ty, py, cb, cr);
                }
            }
        }
        if (x == x1 && y == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x += sx; }
        if (e2 <= dx) { err += dx; y += sy; }
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// 向已 mmap 的 NV12 buffer 写入多行文字（重用 draw_char_nv12）
// ─────────────────────────────────────────────────────────────────────────────
void RgaOsd::draw_text_mapped(uint8_t *y_plane, int hor_stride, int frame_h,
                               int x, int y, const char *text,
                               uint8_t fg_y, uint8_t bg_y, int scale) {
    if (!text || !*text) return;
    int cx = x;
    for (const char *p = text; *p; ++p) {
        if (*p == '\n') { cx = x; y += (kFontH + 1) * scale; continue; }
        draw_char_nv12(y_plane, hor_stride, frame_h, cx, y, *p, fg_y, bg_y, scale);
        cx += kFontW * scale;
    }
}

// draw_flow_lines 已整合进 draw_combined，此处不再独立实现


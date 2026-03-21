#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>
#include <mutex>
#include <queue>
#include <functional>

// ─────────────────────────────────────────────────────────────────────────────
// DMA-BUF 缓冲区描述符
//
// 使用 MPP Buffer Group 分配（MPP_BUFFER_TYPE_DRM），保证：
//   1. fd 可直接传递给 RGA wrapbuffer_fd / RKNN rknn_inputs_set
//   2. virt_addr 是 mmap 后的 CPU 虚拟地址（可进行 memset 等 CPU 操作）
//   3. hor_stride / ver_stride 已按 RGA 要求对齐（16 像素/行）
//
// ！ 对于 wrapbuffer_fd 调用：
//   wrapbuffer_fd(fd, width, height, hor_stride, ver_stride, format)
//   必须使用 buf.hor_stride / buf.ver_stride，不能用 buf.width / buf.height！
// ─────────────────────────────────────────────────────────────────────────────
struct DmaBuf {
    int      fd{-1};              // DMA-BUF 文件描述符
    void    *virt_addr{nullptr};  // CPU 虚拟地址（mmap）
    size_t   size{0};             // Buffer 字节数（= hor_stride * ver_stride * bpp）
    int      width{0};            // 实际图像宽度（像素）
    int      height{0};           // 实际图像高度（像素）
    int      hor_stride{0};       // Buffer 水平步长（像素，≥ width，已 16 对齐）
    int      ver_stride{0};       // Buffer 垂直步长（行，≥ height，已 16 对齐）
    uint32_t format{0};           // RGA 格式（RK_FORMAT_* 枚举值）

    // 内部：MPP buffer 句柄（opaque 指针），用于 mpp_buffer_put() 归还
    void    *mpp_buf{nullptr};
};

// ─────────────────────────────────────────────────────────────────────────────
// DMA-BUF 对象池
//
// 预分配固定数量的 DMA-BUF，通过 acquire/release 管理租借。线程安全。
//
// 典型用法：
//   pool.init(4, 640, 640, RK_FORMAT_RGB_888);
//   DmaBuf *buf = pool.acquire();    // 借出
//   ...使用 buf->fd 与 buf->virt_addr...
//   pool.release(buf);               // 归还
// ─────────────────────────────────────────────────────────────────────────────
class DmaBufPool {
public:
    /**
     * 初始化缓冲池
     * @param count   预分配缓冲区数量
     * @param width   图像内容宽度（像素，实际分配步长将按 16 对齐）
     * @param height  图像内容高度（像素，实际分配步长将按 16 对齐）
     * @param format  RGA 格式常量（RK_FORMAT_YCbCr_420_SP / RK_FORMAT_RGB_888 等）
     */
    bool init(int count, int width, int height, uint32_t format);
    void destroy();

    // 借出一块 DMA-BUF（无可用时返回 nullptr）
    DmaBuf *acquire();

    // 归还 DMA-BUF（必须来自同一个 pool）
    void release(DmaBuf *buf);

    int available() const;
    int total()     const { return static_cast<int>(bufs_.size()); }

    // 枚举 pool 中所有已分配的 DmaBuf（无论是否已借出）
    // 用于 RKNN 零拷贝路径在 init 时一次性注册所有 fd
    void enumerate(std::function<void(DmaBuf*)> fn);

    ~DmaBufPool() { destroy(); }

private:
    bool alloc_one(DmaBuf &buf, int width, int height, uint32_t format);
    void free_one(DmaBuf &buf);

    std::vector<DmaBuf>  bufs_;
    std::queue<DmaBuf *> free_list_;
    mutable std::mutex   mu_;

    // MPP Buffer Group（每个 pool 独立一个 group，便于限制总内存）
    void *mpp_group_{nullptr}; // 实际类型 MppBufferGroup，opaque 避免头文件依赖
};

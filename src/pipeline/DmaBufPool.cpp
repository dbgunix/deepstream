#include "DmaBufPool.h"
#include "../common/Logger.h"
#include "../common/AlignUtils.h"

// MPP Buffer 分配（取代原来的 DRM ioctl 方案）
// mpp_buffer_group 提供 DRM 类型的 DMA-BUF，与 RGA / RKNN 零拷贝完全兼容
#include <rockchip/rk_mpi.h>
#include <rockchip/mpp_buffer.h>

static constexpr const char *TAG = "DmaBufPool";

// ─────────────────────────────────────────────────────────────────────────────
// alloc_one / free_one
// ─────────────────────────────────────────────────────────────────────────────

bool DmaBufPool::alloc_one(DmaBuf &buf, int width, int height, uint32_t format) {
    // 计算对齐后的步长（RGA3 要求 16 像素对齐）
    int  hor_stride = rga_hor_stride(width);
    int  ver_stride = rga_ver_stride(height);
    size_t size     = rga_buf_size(hor_stride, ver_stride, format);

    MppBufferGroup group = static_cast<MppBufferGroup>(mpp_group_);
    MppBuffer mpp_buf = nullptr;

    MPP_RET ret = mpp_buffer_get(group, &mpp_buf, size);
    if (ret != MPP_OK || !mpp_buf) {
        LOG_ERROR(TAG, "mpp_buffer_get failed: ret=%d size=%zu", ret, size);
        return false;
    }

    buf.fd         = mpp_buffer_get_fd(mpp_buf);
    buf.virt_addr  = mpp_buffer_get_ptr(mpp_buf);
    buf.size       = size;
    buf.width      = width;
    buf.height     = height;
    buf.hor_stride = hor_stride;
    buf.ver_stride = ver_stride;
    buf.format     = format;
    buf.mpp_buf    = static_cast<void *>(mpp_buf);

    if (buf.fd < 0) {
        LOG_ERROR(TAG, "mpp_buffer_get_fd returned invalid fd");
        mpp_buffer_put(mpp_buf);
        return false;
    }

    LOG_DEBUG(TAG, "Alloc DmaBuf: fd=%d size=%zu %dx%d(stride=%dx%d) fmt=0x%x",
              buf.fd, size, width, height, hor_stride, ver_stride, format);
    return true;
}

void DmaBufPool::free_one(DmaBuf &buf) {
    if (buf.mpp_buf) {
        mpp_buffer_put(static_cast<MppBuffer>(buf.mpp_buf));
        buf.mpp_buf   = nullptr;
        buf.fd        = -1;
        buf.virt_addr = nullptr;
    }
}

// ─────────────────────────────────────────────────────────────────────────────
// 公开接口
// ─────────────────────────────────────────────────────────────────────────────

bool DmaBufPool::init(int count, int width, int height, uint32_t format) {
    std::lock_guard<std::mutex> lk(mu_);

    // 创建独立 MPP Buffer Group（MPP_BUFFER_TYPE_DRM 即 DMA-BUF 类型）
    MppBufferGroup group = nullptr;
    MPP_RET ret = mpp_buffer_group_get_internal(&group, MPP_BUFFER_TYPE_DRM);
    if (ret != MPP_OK) {
        LOG_ERROR(TAG, "mpp_buffer_group_get_internal failed: %d", ret);
        return false;
    }
    mpp_group_ = static_cast<void *>(group);

    // 预分配所有缓冲区
    bufs_.resize(count);
    for (int i = 0; i < count; ++i) {
        if (!alloc_one(bufs_[i], width, height, format)) {
            LOG_ERROR(TAG, "Failed to alloc DmaBuf #%d", i);
            return false;
        }
        free_list_.push(&bufs_[i]);
    }

    LOG_INFO(TAG, "Pool ready: count=%d %dx%d(stride=%dx%d) fmt=0x%x",
             count, width, height,
             rga_hor_stride(width), rga_ver_stride(height), format);
    return true;
}

void DmaBufPool::destroy() {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto &buf : bufs_) {
        free_one(buf);
    }
    bufs_.clear();
    while (!free_list_.empty()) free_list_.pop();

    if (mpp_group_) {
        mpp_buffer_group_put(static_cast<MppBufferGroup>(mpp_group_));
        mpp_group_ = nullptr;
    }
}

DmaBuf *DmaBufPool::acquire() {
    std::lock_guard<std::mutex> lk(mu_);
    if (free_list_.empty()) return nullptr;
    DmaBuf *buf = free_list_.front();
    free_list_.pop();
    return buf;
}

void DmaBufPool::release(DmaBuf *buf) {
    if (!buf) return;
    std::lock_guard<std::mutex> lk(mu_);
    free_list_.push(buf);
}

int DmaBufPool::available() const {
    std::lock_guard<std::mutex> lk(mu_);
    return static_cast<int>(free_list_.size());
}

void DmaBufPool::enumerate(std::function<void(DmaBuf*)> fn) {
    std::lock_guard<std::mutex> lk(mu_);
    for (auto &buf : bufs_) fn(&buf);
}

#!/bin/bash

# =============================================================================
# scripts/check_env.sh — 用于单独检测 RK3588 环境驱动设备状态的工具
# =============================================================================

# 颜色设置
RED='\033[0;31m'
GREEN='\033[0;32m'
YELLOW='\033[1;33m'
BROWN='\033[0;33m'
CYAN='\033[0;36m'
NC='\033[0m' # No Color

echo -e "${CYAN}====================================================${NC}"
echo -e "${CYAN}         Rockchip RK3588 驱动探测小工具             ${NC}"
echo -e "${CYAN}====================================================${NC}\n"

USER_NAME=$(whoami)
echo -e "当前执行用户: ${BROWN}${USER_NAME}${NC}\n"

check_node() {
    local node=$1
    local name=$2
    local critical=$3

    echo -n "检测 $name ($node) ... "

    if [[ -e "$node" ]]; then
        if [[ -w "$node" ]]; then
            echo -e "${GREEN}[OK]${NC} (节点存在且当前用户有读写权限)"
        else
            echo -e "${YELLOW}[警告]${NC} 节点存在，但当前执行用户 (${USER_NAME}) 没有权限读写！"
            echo -e "         建议: 将用户加入 video 组，或以 root 权限执行程序"
        fi
    else
        if [[ "$critical" == "true" ]]; then
            echo -e "${RED}[缺失]${NC} 严重: 硬件节点不存在，程序一启动就会崩溃。"
        else
            echo -e "${YELLOW}[警告]${NC} 该特性设备未找到或名称变更。"
        fi
    fi
    echo ""
}

# 1. 检查基础外设图形节点
check_node "/dev/rga" "RGA 2D图形加速引擎" "true"
check_node "/dev/mpp_service" "MPP 媒体音视频编解码核心" "true"

# 2. 检查 NPU 驱动情况
# NPU 有时候设备名叫 /dev/galcore 等，也可能叫 /dev/rknpu，所以通过 debug 目录辅差排查
echo -n "检测 NPU(AI加速) 底层挂载 ... "
if [[ -e "/dev/rknpu" || -e "/dev/galcore" ]]; then
     echo -e "${GREEN}[OK]${NC} 探测到直接 NPU 通信设备节点 /dev/rknpu 或 galcore。"
else
    # /sys/kernel/debug 只有 root 权限可以完全访问
    if sudo -n ls "/sys/kernel/debug/rknpu/version" &>/dev/null; then
        echo -e "${GREEN}[OK]${NC} 在 debugfs 中发现了 rknpu 初始化痕迹。但好像并没有暴露出 /dev/rknpu 节点。请留意最终程序模型推理是否报错。"
    elif ls "/sys/kernel/debug/rknpu" &>/dev/null 2>&1; then
        echo -e "${GREEN}[OK]${NC} NPU 驱动在深层内核被点亮。"
    else
        echo -e "${YELLOW}[警告]${NC} 由于权限不够或尚未挂载，未能在常用位置扫描出 NPU 设备节点。运行检测遇到此报错不影响后续，只要跑 AI 推理没问题即可。"
    fi
fi
echo ""

# 3. 检查 DMA buffer 相关设置
echo -n "检测 DMA 零拷贝内存分配器 ... "
if [[ -d "/dev/dma_heap" ]]; then
     echo -e "${GREEN}[OK]${NC} 存在新型 dma_heap 池:"
     # 显示出来 dma_heap 的节点及其所属权限
     ls -l /dev/dma_heap/ | awk '/^[cd]/ {print "    -  " $NF " \t (权限: " $1 ", 属组: " $4 ")"}'
elif [[ -c "/dev/ion" ]]; then
     echo -e "${GREEN}[OK]${NC} 存在旧型 ion 内存池。"
else
     echo -e "${RED}[缺失]${NC} 找不到给 MPP 分配 DMA 内存用的专属管道，会导致极严重的内存拷贝开销或崩溃。"
fi

echo -e "\n${CYAN}====================================================${NC}"
echo -e "说明: 如果以上所有带 ${GREEN}[OK]${NC} 或虽然有缺失但不影响你的环境跑通的话，你就可以直接编译运行主程序了。"

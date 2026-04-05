#!/bin/bash
set -eo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"

# 颜色定义
GREEN='\033[0;32m'
NC='\033[0m' # No Color

# ─────────────────────────────────────────────────────────────────────────────
# 0. 清理可能残留的相关进程
# ─────────────────────────────────────────────────────────────────────────────
echo "=== Cleaning up any lingering processes ==="
killall -9 DeepStream  2>/dev/null || true
killall -9 mediamtx    2>/dev/null || true
killall -9 ffmpeg      2>/dev/null || true
pkill -9 -f "viewer.py" 2>/dev/null || true
sleep 1
echo "    Done."

# ─────────────────────────────────────────────────────────────────────────────
# 1. 编译
# ─────────────────────────────────────────────────────────────────────────────
echo "=== Building DeepStream ==="
mkdir -p logs stats/flow stats/det
cmake --build "${SCRIPT_DIR}/build" -j$(nproc) || exit 1

# ─────────────────────────────────────────────────────────────────────────────
# 1. 启动 mediamtx RTSP 服务
# ─────────────────────────────────────────────────────────────────────────────
MTX_DIR="${SCRIPT_DIR}/tests/mock_server"
mkdir -p "${MTX_DIR}"

if [ ! -f "${MTX_DIR}/mediamtx" ]; then
    echo "=== Downloading mediamtx ==="
    ARCH=$(uname -m)
    if [ "$ARCH" = "aarch64" ]; then
        MTX_ARCH="arm64v8"
    elif [ "$ARCH" = "x86_64" ]; then
        MTX_ARCH="amd64"
    else
        echo "Unsupported architecture: $ARCH"
        exit 1
    fi
    curl -L -o "${MTX_DIR}/mediamtx.tar.gz" \
        "https://github.com/bluenviron/mediamtx/releases/download/v1.9.3/mediamtx_v1.9.3_linux_${MTX_ARCH}.tar.gz"
    tar -xzf "${MTX_DIR}/mediamtx.tar.gz" -C "${MTX_DIR}"
fi

# 确保 mediamtx 允许自动创建所有路径（支持 live/test0 这种路径）
echo "paths:" > "${MTX_DIR}/mediamtx.yml"
echo "  all_others:" >> "${MTX_DIR}/mediamtx.yml"

echo "=== Starting mediamtx RTSP server ==="
"${MTX_DIR}/mediamtx" "${MTX_DIR}/mediamtx.yml" > "${MTX_DIR}/mediamtx.log" 2>&1 &
MTX_PID=$!
sleep 2

if kill -0 $MTX_PID 2>/dev/null; then
    echo -e "  mediamtx (PID $MTX_PID) started successfully ${GREEN}✓${NC}"
else
    echo "  ERROR: mediamtx failed to start. Check ${MTX_DIR}/mediamtx.log"
    exit 1
fi

# ─────────────────────────────────────────────────────────────────────────────
# 2. 查找视频源并推流
# ─────────────────────────────────────────────────────────────────────────────
VIDEO_SRC=(
    "${SCRIPT_DIR}/media/11.mp4"
    "${SCRIPT_DIR}/media/22.mp4"
    "${SCRIPT_DIR}/media/33.mp4"
    "${SCRIPT_DIR}/media/44.mp4"
)

VALID_SRCS=()
for src in "${VIDEO_SRC[@]}"; do
    if [ -f "$src" ]; then
        VALID_SRCS+=("$src")
    fi
done

if [ ${#VALID_SRCS[@]} -eq 0 ]; then
    echo "Preferred files not found, searching media/ directory..."
    while IFS= read -r line; do
        VALID_SRCS+=("$line")
    done < <(ls "${SCRIPT_DIR}/media/"*.mp4 2>/dev/null | head -n 4)
fi

if [ ${#VALID_SRCS[@]} -eq 0 ]; then
    echo "Error: No mp4 files found in ${SCRIPT_DIR}/media/"
    exit 1
fi

echo "=== Starting FFmpeg mock RTSP streams ==="
FFMPEG_PIDS=()
for i in "${!VALID_SRCS[@]}"; do
    SRC="${VALID_SRCS[$i]}"
    STREAM_ID="test${i}"
    URL="rtsp://localhost:8554/live/${STREAM_ID}"
    echo "  [stream ${i}] ${URL} <- $(basename "$SRC")"
    ffmpeg -re -stream_loop -1 -i "$SRC" -c copy -f rtsp "$URL" \
        > "${MTX_DIR}/ffmpeg_${STREAM_ID}.log" 2>&1 &
    FF_PID=$!
    FFMPEG_PIDS+=($FF_PID)
    
    sleep 0.5
    if kill -0 $FF_PID 2>/dev/null; then
        echo -e "  [stream ${i}] process (PID $FF_PID) started ${GREEN}✓${NC}"
    else
        echo "  [stream ${i}] process FAILED to start. Check ${MTX_DIR}/ffmpeg_${STREAM_ID}.log"
    fi
done

# 等待所有 RTSP 流就绪（最多等 15 秒/路）
echo "    Waiting for RTSP streams to become available..."
for i in "${!VALID_SRCS[@]}"; do
    URL="rtsp://localhost:8554/live/test${i}"
    for attempt in $(seq 1 15); do
        if ffprobe -v quiet -rtsp_transport tcp \
               -i "$URL" -show_entries format=duration \
               -of default=noprint_wrappers=1 >/dev/null 2>&1; then
            echo -e "  [stream ${i}] ready ${GREEN}✓${NC}"
            break
        fi
        if [ "$attempt" -eq 15 ]; then
            echo "  [stream ${i}] WARNING: not ready after 15s, continuing anyway"
        fi
        sleep 1
    done
done

# ─────────────────────────────────────────────────────────────────────────────
# 3. 启动 DeepStream — 检测管道 (test0, test1)
# ─────────────────────────────────────────────────────────────────────────────
echo "=== Starting DeepStream Detect (test0, test1) ==="
nohup "${SCRIPT_DIR}/build/DeepStream" \
  --model "${SCRIPT_DIR}/models/person5_s_relu.rknn" \
  --stats-dir "${SCRIPT_DIR}/stats/det" \
  --infer-workers 3 \
  --conf 0.4 \
  --count-classes 0 \
  --encode-queue-size 16 \
  --input "rtsp://localhost:8554/live/test0" \
  --input "rtsp://localhost:8554/live/test1" \
  --http-port 20080 \
  --rtsp-port 10554 \
  --rtmp-port 11935 \
  > "logs/deepstream_det_$(date +%Y%m%d).log" 2>&1 &
PID1=$!

sleep 2
if kill -0 $PID1 2>/dev/null; then
    echo -e "  DeepStream Detect (PID $PID1) started successfully ${GREEN}✓${NC}"
else
    echo "  ERROR: DeepStream Detect failed to start. Check logs/deepstream_det_$(date +%Y%m%d).log"
    # 不要立即退出，尝试启动其他进程，但在最后给出警告
fi

# ─────────────────────────────────────────────────────────────────────────────
# 4. 启动 DeepStream — 追踪管道 (test2, test3)
# ─────────────────────────────────────────────────────────────────────────────
echo "=== Starting DeepStream Tracking (test2, test3) ==="
nohup "${SCRIPT_DIR}/build/DeepStream" \
  --model "${SCRIPT_DIR}/models/person5_s_relu.rknn" \
  --stats-dir "${SCRIPT_DIR}/stats/flow" \
  --infer-workers 3 \
  --conf 0.4 \
  --count-classes 0 \
  --enable-tracking \
  --encode-queue-size 16 \
  --input "rtsp://localhost:8554/live/test2" \
  --input "rtsp://localhost:8554/live/test3" \
  --count-line-ch0 "0.0,0.5, 1.0,0.5" \
  --count-line-ch1 "0.0,0.6, 1.0,0.6" \
  --http-port 20081 \
  --rtsp-port 10555 \
  --rtmp-port 11936 \
  > "logs/deepstream_flow_$(date +%Y%m%d).log" 2>&1 &
PID2=$!

sleep 2
if kill -0 $PID2 2>/dev/null; then
    echo -e "  DeepStream Tracking (PID $PID2) started successfully ${GREEN}✓${NC}"
else
    echo "  ERROR: DeepStream Tracking failed to start. Check logs/deepstream_flow_$(date +%Y%m%d).log"
fi

# ─────────────────────────────────────────────────────────────────────────────
# 5. 启动 Web Dashboard
# ─────────────────────────────────────────────────────────────────────────────
echo "=== Starting Web Dashboard ==="
nohup python3 "${SCRIPT_DIR}/viewer.py" > "logs/viewer_$(date +%Y%m%d).log" 2>&1 &
PID3=$!

sleep 1
if kill -0 $PID3 2>/dev/null; then
    echo -e "  Web Dashboard (PID $PID3) started successfully ${GREEN}✓${NC}"
else
    echo "  ERROR: Web Dashboard failed to start. Check logs/viewer_$(date +%Y%m%d).log"
fi

# ─────────────────────────────────────────────────────────────────────────────
# 6. 退出时清理所有子进程
# ─────────────────────────────────────────────────────────────────────────────
cleanup() {
    echo ""
    echo "=== Stopping all processes ==="
    kill "$PID1" "$PID2" "$PID3" 2>/dev/null || true
    for pid in "${FFMPEG_PIDS[@]}"; do
        kill "$pid" 2>/dev/null || true
    done
    kill "$MTX_PID" 2>/dev/null || true
    wait 2>/dev/null || true
    echo "All stopped."
}
trap cleanup EXIT INT TERM

# ─────────────────────────────────────────────────────────────────────────────
# 7. 等待并提示访问方式
# ─────────────────────────────────────────────────────────────────────────────
LOCAL_IP=$(hostname -I 2>/dev/null | awk '{print $1}')
echo ""
echo "╔══════════════════════════════════════════════════════════════════╗"
echo "║               🎥  DeepStream Demo Started!                      ║"
echo "╠══════════════════════════════════════════════════════════════════╣"
echo "║  Web Dashboard  :  http://${LOCAL_IP}:8080                     "
echo "║                    (在同一局域网的浏览器中打开以查看实时结果)   ║"
echo "║                                                                  ║"
echo "║  RTSP 流地址   :                                                 ║"
echo "║    Detect 0    :  rtsp://${LOCAL_IP}:10554/live/deepstream_ch0  "
echo "║    Detect 1    :  rtsp://${LOCAL_IP}:10554/live/deepstream_ch1  "
echo "║    Tracking 0  :  rtsp://${LOCAL_IP}:10555/live/deepstream_ch0  "
echo "║    Tracking 1  :  rtsp://${LOCAL_IP}:10555/live/deepstream_ch1  "
echo "║                                                                  ║"
echo "║  排查 & 统计   :                                                 ║"
echo "║    日志目录    :  ${SCRIPT_DIR}/logs/                           "
echo "║    统计数据(测):  ${SCRIPT_DIR}/stats/det/                      "
echo "║    统计数据(流):  ${SCRIPT_DIR}/stats/flow/                     "
echo "║                                                                  ║"
echo "║  Press Ctrl+C to stop all services.                             ║"
echo "╚══════════════════════════════════════════════════════════════════╝"
echo ""

wait "$PID1" "$PID2" "$PID3"

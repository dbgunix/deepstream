#!/bin/bash
SCRIPTS_DIR="$( cd "$( dirname "${BASH_SOURCE[0]}" )" && pwd )"
PROJ_ROOT="$(dirname "$SCRIPTS_DIR")"
MOCK_SERVER_DIR="$PROJ_ROOT/tests/mock_server"

# 1. Ensure MediaMTX is running
if ! pgrep -x "mediamtx" > /dev/null; then
    echo "Starting MediaMTX..."
    cd "$MOCK_SERVER_DIR"
    nohup ./mediamtx > mediamtx.log 2>&1 &
    sleep 1
    cd - > /dev/null
fi

# 2. Check for device node
VIDEO_DEV="/dev/video4"
if [ ! -e "$VIDEO_DEV" ]; then
    echo "Error: Device $VIDEO_DEV not found. Please check RealSense connection."
    exit 1
fi

# 3. Start RealSense RTSP Push (Hardware Accelerated)
echo "------------------------------------------------"
echo "RealSense D435: $VIDEO_DEV -> rtsp://localhost:8554/realsense"
echo "Using RK3588 Hardware Encoder (h264_rkmpp)"
echo "------------------------------------------------"

ffmpeg -hide_banner \
  -f v4l2 -video_size 1280x720 -framerate 30 -i "$VIDEO_DEV" \
  -c:v h264_rkmpp -b:v 4M \
  -f rtsp -rtsp_transport tcp rtsp://localhost:8554/realsense

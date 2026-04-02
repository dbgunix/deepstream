#!/bin/bash
SCRIPTS_DIR="$( cd "$( dirname "${BASH_SOURCE[0]}" )" && pwd )"
PROJ_ROOT="$(dirname "$SCRIPTS_DIR")"
MOCK_SERVER_DIR="$PROJ_ROOT/tests/mock_server"

# 1. Start mediamtx if it's not running
if ! pgrep -x "mediamtx" > /dev/null; then
    echo "Starting MediaMTX..."
    cd "$MOCK_SERVER_DIR"
    nohup ./mediamtx > mediamtx.log 2>&1 &
    sleep 1
    cd - > /dev/null
fi

# 2. Check for RKMPP encoder
ENCODER="h264_rkmpp"
if ! ffmpeg -encoders | grep -q "$ENCODER"; then
    ENCODER="libx264"
fi

# 3. Start pushing mock stream
echo "推流地址: rtsp://localhost:8554/live/test"
ffmpeg -hide_banner -re -f lavfi -i "testsrc=size=1280x720:rate=30" \
  -vf "drawtext=text='MOCK_STREAM %{localtime\:%H\\\\\:%M\\\\\:%S}':x=20:y=20:fontsize=40:fontcolor=white:box=1:boxcolor=black@0.6" \
  -c:v "$ENCODER" -b:v 2M \
  -f rtsp -rtsp_transport tcp rtsp://localhost:8554/live/test

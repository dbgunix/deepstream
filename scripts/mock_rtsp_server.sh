#!/bin/bash
set -eo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
WORK_DIR="${SCRIPT_DIR}/../tests/mock_server"
mkdir -p "${WORK_DIR}"
cd "${WORK_DIR}"

if [ ! -f "mediamtx" ]; then
    echo "Downloading mediamtx..."
    ARCH=$(uname -m)
    if [ "$ARCH" = "aarch64" ]; then
        MTX_ARCH="arm64v8"
    elif [ "$ARCH" = "x86_64" ]; then
        MTX_ARCH="amd64"
    else
        echo "Unsupported architecture: $ARCH"
        exit 1
    fi
    curl -L -o mediamtx.tar.gz "https://github.com/bluenviron/mediamtx/releases/download/v1.9.3/mediamtx_v1.9.3_linux_${MTX_ARCH}.tar.gz"
    tar -xzf mediamtx.tar.gz
fi

echo "Starting mediamtx..."
./mediamtx > mediamtx.log 2>&1 &
MTX_PID=$!

sleep 2

echo "Starting ffmpeg to push mock streams..."
#VIDEO_SRC="${SCRIPT_DIR}/../media/sample_720p.mp4"
#VIDEO_SRC="${SCRIPT_DIR}/../media/people-detection.mp4"
VIDEO_SRC="${SCRIPT_DIR}/../media/c3_1080.mp4"
#VIDEO_SRC="${SCRIPT_DIR}/../media/03.mp4"
#VIDEO_SRC="${SCRIPT_DIR}/../media/44.mp4"

if [ ! -f "$VIDEO_SRC" ]; then
    # if sample_720p.mp4 is not there, pick any available mp4
    VIDEO_SRC=$(ls "${SCRIPT_DIR}/../media/"*.mp4 2>/dev/null | head -n 1)
fi

echo "Using video source: $VIDEO_SRC"
ffmpeg -re -stream_loop -1 -i "$VIDEO_SRC" -c copy -f rtsp rtsp://localhost:8554/live/test > ffmpeg.log 2>&1 &
FFMPEG_PID=$!

echo "Mock RTSP server running at rtsp://localhost:8554/live/test"
echo "Press Ctrl+C to stop"

cleanup() {
    echo "Stopping servers..."
    kill $FFMPEG_PID 2>/dev/null || true
    kill $MTX_PID 2>/dev/null || true
    wait $FFMPEG_PID 2>/dev/null || true
    wait $MTX_PID 2>/dev/null || true
}

trap cleanup EXIT

wait

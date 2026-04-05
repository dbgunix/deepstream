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
VIDEO_SRC=(
    "${SCRIPT_DIR}/../media/11.mp4"
    "${SCRIPT_DIR}/../media/22.mp4"
    "${SCRIPT_DIR}/../media/33.mp4"
    "${SCRIPT_DIR}/../media/44.mp4"
#    "${SCRIPT_DIR}/../media/55.mp4"
#    "${SCRIPT_DIR}/../media/66.mp4"
#    "${SCRIPT_DIR}/../media/77.mp4"
)

# If array is empty or files don't exist, try to find some defaults
VALID_SRCS=()
for src in "${VIDEO_SRC[@]}"; do
    if [ -f "$src" ]; then
        VALID_SRCS+=("$src")
    fi
done

if [ ${#VALID_SRCS[@]} -eq 0 ]; then
    echo "No valid video sources found in array, searching in media directory..."
    # Read up to 4 mp4 files into the array
    while IFS= read -r line; do
        VALID_SRCS+=("$line")
    done < <(ls "${SCRIPT_DIR}/../media/"*.mp4 2>/dev/null | head -n 4)
fi

if [ ${#VALID_SRCS[@]} -eq 0 ]; then
    echo "Error: No mp4 files found in ${SCRIPT_DIR}/../media/"
    exit 1
fi

FFMPEG_PIDS=()
echo "Starting streams:"
for i in "${!VALID_SRCS[@]}"; do
    SRC="${VALID_SRCS[$i]}"
    STREAM_ID="test${i}"
    URL="rtsp://localhost:8554/live/${STREAM_ID}"
    echo "  [$i] $URL <- $(basename "$SRC")"
    ffmpeg -re -stream_loop -1 -i "$SRC" -c copy -f rtsp "$URL" > "ffmpeg_${STREAM_ID}.log" 2>&1 &
    FFMPEG_PIDS+=($!)
done

echo "Press Ctrl+C to stop"

cleanup() {
    echo "Stopping servers..."
    for pid in "${FFMPEG_PIDS[@]}"; do
        kill $pid 2>/dev/null || true
    done
    kill $MTX_PID 2>/dev/null || true
    for pid in "${FFMPEG_PIDS[@]}"; do
        wait $pid 2>/dev/null || true
    done
    wait $MTX_PID 2>/dev/null || true
}

trap cleanup EXIT

wait

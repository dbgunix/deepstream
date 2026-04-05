#!/bin/bash
set -eo pipefail

# 4路 RTSP 拼接录制为本地视频（2x2 网格布局）
# 用法:
#   ./scripts/record_grid.sh                          # 使用默认 RTSP 地址
#   ./scripts/record_grid.sh out.mp4                  # 指定输出文件名
#   ./scripts/record_grid.sh out.mp4 30               # 指定录制时长(秒)
#   RTSP0=rtsp://x RTSP1=rtsp://y ... ./scripts/record_grid.sh  # 自定义源

OUTPUT="${1:-record_$(date +%Y%m%d_%H%M%S).mp4}"
DURATION="${2:-60}"
CELL_W="${CELL_W:-960}"
CELL_H="${CELL_H:-540}"
FPS="${FPS:-25}"

RTSP0="${RTSP0:-rtsp://localhost:10554/live/deepstream_ch0}"
RTSP1="${RTSP1:-rtsp://localhost:10554/live/deepstream_ch1}"
RTSP2="${RTSP2:-rtsp://localhost:10554/live/deepstream_ch2}"
RTSP3="${RTSP3:-rtsp://localhost:10554/live/deepstream_ch3}"

CANVAS_W=$((CELL_W * 2))
CANVAS_H=$((CELL_H * 2))

echo "Recording 2x2 grid (${CANVAS_W}x${CANVAS_H}) for ${DURATION}s → ${OUTPUT}"
echo "  [0] ${RTSP0}"
echo "  [1] ${RTSP1}"
echo "  [2] ${RTSP2}"
echo "  [3] ${RTSP3}"

ffmpeg -y \
  -rtsp_transport tcp -i "${RTSP0}" \
  -rtsp_transport tcp -i "${RTSP1}" \
  -rtsp_transport tcp -i "${RTSP2}" \
  -rtsp_transport tcp -i "${RTSP3}" \
  -filter_complex "
    [0:v]scale=${CELL_W}:${CELL_H},setpts=PTS-STARTPTS[v0];
    [1:v]scale=${CELL_W}:${CELL_H},setpts=PTS-STARTPTS[v1];
    [2:v]scale=${CELL_W}:${CELL_H},setpts=PTS-STARTPTS[v2];
    [3:v]scale=${CELL_W}:${CELL_H},setpts=PTS-STARTPTS[v3];
    [v0][v1][v2][v3]xstack=inputs=4:layout=0_0|w0_0|0_h0|w0_h0[out]
  " \
  -map "[out]" \
  -c:v libx264 -preset fast -crf 23 \
  -r ${FPS} \
  -t ${DURATION} \
  -an \
  "${OUTPUT}"

echo "Done: ${OUTPUT}"

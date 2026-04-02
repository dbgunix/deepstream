cmake --build build -j$(nproc) && \
  ./build/DeepStream \
  --fps 30 \
 --enable-tracking \
  --infer-workers 36 \
  --count-classes 0 \
  --input "rtsp://localhost:8554/live/test" \
  --input "rtsp://localhost:8554/live/test" \
  --input "rtsp://localhost:8554/live/test" \
  --input "rtsp://localhost:8554/live/test" \
  --input "rtsp://localhost:8554/live/test" \
  --input "rtsp://localhost:8554/live/test" \
  --input "rtsp://localhost:8554/live/test" \
  --input "rtsp://localhost:8554/live/test" \
  --input "rtsp://localhost:8554/live/test"

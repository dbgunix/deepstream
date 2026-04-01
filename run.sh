cmake --build build -j$(nproc) && \
  ./build/DeepStream \
  --fps 25 \
  --infer-workers 12 \
  --count-classes 0 \
  --enable-tracking \
  --input "rtsp://localhost:8554/live/test?transport=tcp" \
  --input "rtsp://localhost:8554/live/test?transport=tcp" \
  --input "rtsp://localhost:8554/live/test?transport=tcp" \
  --input "rtsp://localhost:8554/live/test?transport=tcp" \
  --input "rtsp://localhost:8554/live/test?transport=tcp" \
  --input "rtsp://localhost:8554/live/test?transport=tcp" \
  --input "rtsp://localhost:8554/live/test?transport=tcp" \
  --input "rtsp://localhost:8554/live/test?transport=tcp" \
  --input "rtsp://localhost:8554/live/test?transport=tcp"

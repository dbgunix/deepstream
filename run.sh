cmake --build build -j$(nproc) && \
  ./build/DeepStream \
  --fps 25 \
  --infer-workers 18 \
  --count-classes 0 \
  --enable-tracking \
  --count-line-ch0 "0.3,0.3,0.7,0.3;0.3,0.7,0.7,0.7;0.3,0.3,0.3,0.7;0.7,0.3,0.7,0.7" \
  --input "rtsp://localhost:8554/live/test"

cmake --build build -j$(nproc) && \
  ./build/DeepStream \
  --infer-workers 6 \
  --model ./models/yolov5s.rknn \
  --input rtsp://localhost:8554/live/test \
  --input rtsp://localhost:8554/live/test \
  --input rtsp://localhost:8554/live/test \
  --input rtsp://localhost:8554/live/test \
  --count-classes 0 \
  --enable-tracking 

cmake --build build -j$(nproc) && \
  ./build/DeepStream \
  --fps 30 \
  --model ./models/person5_s_relu.rknn \
  --infer-workers 18 \
  --infer-interval 2 \
  --conf 0.5 \
  --count-classes 0 \
  --enable-tracking \
  --encode-queue-size 64 \
  --input "rtsp://localhost:8554/live/test" \
  --input "rtsp://localhost:8554/live/test" \
  --input "rtsp://localhost:8554/live/test" \
  --input "rtsp://localhost:8554/live/test" \
  --input "rtsp://localhost:8554/live/test" \
  --input "rtsp://localhost:8554/live/test" \
  --input "rtsp://localhost:8554/live/test" \
  --input "rtsp://localhost:8554/live/test" \
  --input "rtsp://localhost:8554/live/test"

  #--count-roi-ch0 "0.2,0.2, 0.8,0.2, 0.8,0.8, 0.2,0.8" \
  #--count-roi-ch1 "0.2,0.2, 0.8,0.2, 0.8,0.8, 0.2,0.8" \
  #--count-roi-ch2 "0.2,0.2, 0.8,0.2, 0.8,0.8, 0.2,0.8" \
  #--count-roi-ch3 "0.2,0.2, 0.8,0.2, 0.8,0.8, 0.2,0.8" \
  #--count-roi-ch4 "0.2,0.2, 0.8,0.2, 0.8,0.8, 0.2,0.8" \
  #--count-roi-ch5 "0.2,0.2, 0.8,0.2, 0.8,0.8, 0.2,0.8" \
  #--count-roi-ch6 "0.2,0.2, 0.8,0.2, 0.8,0.8, 0.2,0.8" \
  #--count-roi-ch7 "0.2,0.2, 0.8,0.2, 0.8,0.8, 0.2,0.8" \
  #--count-roi-ch8 "0.2,0.2, 0.8,0.2, 0.8,0.8, 0.2,0.8" \

#  --count-line-ch0 "0.0,0.5, 1.0,0.5" \
#  --count-line-ch1 "0.0,0.5, 1.0,0.5" \
#  --count-line-ch2 "0.0,0.5, 1.0,0.5" \
#  --count-line-ch3 "0.0,0.5, 1.0,0.5" \
#  --count-line-ch4 "0.0,0.5, 1.0,0.5" \
#  --count-line-ch5 "0.0,0.5, 1.0,0.5" \
#  --count-line-ch6 "0.0,0.5, 1.0,0.5" \
#  --count-line-ch7 "0.0,0.5, 1.0,0.5" \
#  --count-line-ch8 "0.0,0.5, 1.0,0.5" \
mkdir -p logs stats/flow stats/det
cmake --build build -j$(nproc) || exit 1

echo "Cleaning up lingering DeepStream processes..."
killall -9 DeepStream 2>/dev/null || true

trap 'echo "Stopping all processes..."; kill $PID1 $PID2 $PID3 2>/dev/null' EXIT INT TERM

echo "Starting DeepStream Detect (test0, test1)..."
nohup ./build/DeepStream \
  --model ./models/person5_s_relu.rknn \
  --stats-dir ./stats/det \
  --infer-workers 6 \
  --conf 0.4 \
  --count-classes 0 \
  --encode-queue-size 16 \
  --input "rtsp://localhost:8554/live/test0" \
  --input "rtsp://localhost:8554/live/test1" \
  --http-port 20080 \
  --rtsp-port 10554 \
  --rtmp-port 11935 \
  > logs/deepstream_det_$(date +%Y%m%d).log 2>&1 &
PID1=$!

echo "Starting DeepStream Tracking (test2, test3)..."
nohup ./build/DeepStream \
  --model ./models/person5_s_relu.rknn \
  --stats-dir ./stats/flow \
  --infer-workers 6 \
  --conf 0.4 \
  --count-classes 0 \
  --enable-tracking \
  --encode-queue-size 16 \
  --input "rtsp://localhost:8554/live/test2" \
  --input "rtsp://localhost:8554/live/test3" \
  --count-line-ch0 "0.0,0.5, 1.0,0.5" \
  --count-line-ch1 "0.0,0.6, 1.0,0.6" \
  --http-port 20081 \
  --rtsp-port 10555 \
  --rtmp-port 11936 \
  > logs/deepstream_flow_$(date +%Y%m%d).log 2>&1 &
PID2=$!

echo "Starting Web Dashboard (viewer.py)..."
nohup python3 viewer.py > logs/viewer_$(date +%Y%m%d).log 2>&1 &
PID3=$!

echo "All processes started. Press Ctrl+C to stop."
wait $PID1 $PID2 $PID3


  #--input "rtsp://localhost:8554/live/test2" 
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

#  --count-line-ch1 "0.15,0.55, 0.85,0.55" \
import http.server
import socketserver

PORT = 8080

HTML_CONTENT = """
<!DOCTYPE html>
<html lang="en">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0">
    <title>DeepStream Monitor Dashboard</title>
    <!-- Use flv.js from reliable CDN -->
    <script src="https://cdnjs.cloudflare.com/ajax/libs/flv.js/1.6.2/flv.min.js"></script>
    <script src="https://cdn.jsdelivr.net/npm/chart.js"></script>
    <style>
        :root {
            --bg-color: hsl(230, 20%, 10%);
            --card-bg: rgba(255, 255, 255, 0.05);
            --card-border: rgba(255, 255, 255, 0.1);
            --accent-primary: hsl(180, 100%, 40%);
            --accent-secondary: hsl(40, 100%, 50%);
            --text-main: hsl(0, 0%, 95%);
            --text-dim: hsl(0, 0%, 70%);
        }

        body {
            background-color: var(--bg-color);
            background-image: radial-gradient(circle at top right, rgba(0,212,187,0.15) 0%, transparent 40%),
                              radial-gradient(circle at bottom left, rgba(255,178,29,0.1) 0%, transparent 40%);
            color: var(--text-main);
            font-family: 'Segoe UI', system-ui, -apple-system, sans-serif;
            margin: 0;
            padding: 20px;
            min-height: 100vh;
        }

        .top-bar {
            display: flex;
            justify-content: center;
            align-items: center;
            gap: 20px;
            margin-bottom: 40px;
        }

        h1 {
            text-align: center;
            font-weight: 600;
            margin: 0;
            font-size: 2.5rem;
            letter-spacing: 1px;
            text-transform: uppercase;
            background: linear-gradient(90deg, var(--accent-primary), var(--accent-secondary));
            -webkit-background-clip: text;
            -webkit-text-fill-color: transparent;
        }

        .master-fullscreen-btn {
            background: linear-gradient(90deg, var(--accent-primary), var(--accent-secondary));
            border: none;
            color: #111;
            font-weight: bold;
            padding: 10px 25px;
            border-radius: 25px;
            cursor: pointer;
            font-size: 1.1rem;
            transition: transform 0.2s, box-shadow 0.2s;
            box-shadow: 0 4px 15px rgba(0, 212, 187, 0.3);
            display: flex;
            align-items: center;
            gap: 8px;
        }

        .master-fullscreen-btn:hover {
            transform: scale(1.05);
            box-shadow: 0 6px 20px rgba(0, 212, 187, 0.5);
        }

        .grid-container {
            display: grid;
            grid-template-columns: repeat(auto-fit, minmax(600px, 1fr));
            gap: 20px;
            max-width: 1400px;
            margin: 0 auto;
        }

        .video-card {
            background: var(--card-bg);
            backdrop-filter: blur(10px);
            border: 1px solid var(--card-border);
            border-radius: 16px;
            padding: 14px;
            box-shadow: 0 8px 32px rgba(0, 0, 0, 0.3);
            transition: transform 0.3s ease, box-shadow 0.3s ease;
            position: relative;
        }

        .video-card:hover {
            transform: translateY(-5px);
            box-shadow: 0 12px 40px rgba(0, 0, 0, 0.4);
            border-color: rgba(255, 255, 255, 0.2);
        }

        .video-header {
            display: flex;
            justify-content: space-between;
            align-items: center;
            margin-bottom: 10px;
        }

        .video-title {
            margin: 0;
            font-size: 1.2rem;
            font-weight: 500;
            display: flex;
            align-items: center;
            gap: 10px;
        }

        .status-dot {
            width: 8px;
            height: 8px;
            background-color: var(--accent-primary);
            border-radius: 50%;
            box-shadow: 0 0 10px var(--accent-primary);
            animation: pulse 2s infinite;
        }

        .tag {
            background: rgba(0, 0, 0, 0.5);
            padding: 4px 10px;
            border-radius: 20px;
            font-size: 0.8rem;
            color: var(--text-dim);
            letter-spacing: 0.5px;
        }

        .fullscreen-btn {
            background: rgba(255, 255, 255, 0.1);
            border: 1px solid rgba(255, 255, 255, 0.2);
            color: var(--text-main);
            border-radius: 8px;
            width: 32px;
            height: 32px;
            cursor: pointer;
            display: flex;
            align-items: center;
            justify-content: center;
            font-size: 1.1rem;
            transition: all 0.2s ease;
        }

        .fullscreen-btn:hover {
            background: rgba(255, 255, 255, 0.2);
            transform: scale(1.05);
            color: var(--accent-primary);
        }

        .header-actions {
            display: flex;
            align-items: center;
            gap: 15px;
        }

        video {
            width: 100%;
            aspect-ratio: 16 / 9;
            border-radius: 8px;
            background: #000;
            object-fit: contain;
            box-shadow: inset 0 0 20px rgba(0,0,0,1);
            cursor: pointer;
            flex-grow: 1;
        }

        /* 监控矩阵全屏模式 */
        body.is-fullscreen {
            padding: 0;
            margin: 0;
            overflow: hidden;
            background: #000;
        }

        body.is-fullscreen .top-bar {
            display: none;
        }

        body.is-fullscreen .grid-container {
            max-width: 100%;
            height: 100vh;
            gap: 4px;
            grid-template-columns: 1fr 1fr;
            grid-template-rows: 1fr 1fr;
            margin: 0;
        }

        body.is-fullscreen .video-card {
            border-radius: 0;
            border: none;
            padding: 0;
            box-shadow: none;
            display: flex;
            flex-direction: column;
            position: relative;
        }

        body.is-fullscreen .video-header {
            position: absolute;
            top: 0;
            left: 0;
            width: 100%;
            padding: 10px 20px;
            background: linear-gradient(to bottom, rgba(0,0,0,0.8), transparent);
            box-sizing: border-box;
            margin: 0;
            opacity: 0;
            transition: opacity 0.3s;
            z-index: 10;
        }

        body.is-fullscreen .video-card:hover .video-header {
            opacity: 1;
        }

        body.is-fullscreen video {
            border-radius: 0;
            height: 100%;
            box-shadow: none;
            object-fit: fill;
        }

        /* Hide native fullscreen button due to our custom wrapper scaling */
        video::-webkit-media-controls-fullscreen-button {
            display: none !important;
        }

        .video-card:fullscreen {
            border: none;
            border-radius: 0;
            padding: 0;
            margin: 0;
            display: flex;
            flex-direction: column;
            background: #000;
        }
        .video-card:fullscreen .video-header { display: none; }
        .video-card:fullscreen video { flex-grow: 1; aspect-ratio: auto; border-radius: 0; }
        .video-card:fullscreen .stats-overlay { top: 20px; }
        .video-card:fullscreen .chart-container { bottom: 40px; }
        
        .video-card:-webkit-full-screen { border: none; border-radius: 0; padding: 0; margin: 0; display: flex; flex-direction: column; background: #000; }
        .video-card:-webkit-full-screen .video-header { display: none; }
        .video-card:-webkit-full-screen video { flex-grow: 1; aspect-ratio: auto; border-radius: 0; }
        .video-card:-webkit-full-screen .stats-overlay { top: 20px; }
        .video-card:-webkit-full-screen .chart-container { bottom: 40px; }

        .stats-overlay {
            position: absolute;
            top: 20px;
            right: 20px;
            background: rgba(0, 20, 0, 0.7);
            color: #0f0;
            font-family: 'Courier New', Courier, monospace;
            font-size: 0.8rem;
            padding: 6px 10px;
            border-radius: 6px;
            border: 1px solid rgba(0, 255, 0, 0.3);
            pointer-events: none;
            z-index: 5;
            display: none;
            backdrop-filter: blur(2px);
            line-height: 1.3;
            box-shadow: 0 4px 10px rgba(0,0,0,0.5);
            text-shadow: 0 0 5px rgba(0,255,0,0.5);
        }

        body.is-fullscreen .stats-overlay {
            top: 20px;
            border: none;
            background: transparent;
            text-shadow: 1px 1px 2px #000;
        }

        .chart-container {
            position: absolute;
            bottom: 20px;
            left: 20px;
            width: 35%;
            height: 30%;
            background: rgba(0, 20, 0, 0.7);
            border-radius: 6px;
            border: 1px solid rgba(0, 255, 0, 0.3);
            pointer-events: none;
            z-index: 5;
            backdrop-filter: blur(2px);
            display: none;
            padding: 5px;
            box-sizing: border-box;
        }

        body.is-fullscreen .chart-container {
            bottom: 20px;
        }

        @keyframes pulse {
            0% { opacity: 1; box-shadow: 0 0 0 0 rgba(0, 212, 187, 0.4); }
            70% { opacity: 0.5; box-shadow: 0 0 0 6px rgba(0, 212, 187, 0); }
            100% { opacity: 1; box-shadow: 0 0 0 0 rgba(0, 212, 187, 0); }
        }

        @media (max-width: 768px) {
            .grid-container { grid-template-columns: 1fr; }
            h1 { font-size: 1.8rem; }
        }
    </style>
</head>
<body>
    <div class="top-bar">
        <h1>Intelligent Monitoring System</h1>
        <button class="master-fullscreen-btn" onclick="toggleMasterFullscreen()">⛶ 进入四屏监控矩阵</button>
    </div>
    <div class="grid-container">
        
        <!-- Detector Streams (Port 20080) -->
        <div class="video-card" id="card1">
            <div class="video-header">
                <h3 class="video-title"><div class="status-dot"></div> Detect: test0</h3>
                <div class="header-actions">
                    <span class="tag">Port 20080 / CH0</span>
                    <button class="fullscreen-btn" onclick="toggleFullScreen('card1')" title="Fullscreen">⛶</button>
                </div>
            </div>
            <video id="video1" controls autoplay muted ondblclick="toggleFullScreen('card1')"></video>
            <div class="stats-overlay" id="stats-v1"></div>
            <div class="chart-container" id="chart-container-v1">
                <canvas id="chart-v1"></canvas>
            </div>
        </div>

        <div class="video-card" id="card2">
            <div class="video-header">
                <h3 class="video-title"><div class="status-dot"></div> Detect: test1</h3>
                <div class="header-actions">
                    <span class="tag">Port 20080 / CH1</span>
                    <button class="fullscreen-btn" onclick="toggleFullScreen('card2')" title="Fullscreen">⛶</button>
                </div>
            </div>
            <video id="video2" controls autoplay muted ondblclick="toggleFullScreen('card2')"></video>
            <div class="stats-overlay" id="stats-v2"></div>
            <div class="chart-container" id="chart-container-v2">
                <canvas id="chart-v2"></canvas>
            </div>
        </div>

        <!-- Tracking Streams (Port 20081) -->
        <div class="video-card" id="card3" style="border-top: 3px solid var(--accent-secondary);">
            <div class="video-header">
                <h3 class="video-title" style="color: var(--accent-secondary);"><div class="status-dot" style="background: var(--accent-secondary); box-shadow: 0 0 10px var(--accent-secondary);"></div> Tracking: test2</h3>
                <div class="header-actions">
                    <span class="tag">Port 20081 / CH0</span>
                    <button class="fullscreen-btn" onclick="toggleFullScreen('card3')" title="Fullscreen">⛶</button>
                </div>
            </div>
            <video id="video3" controls autoplay muted ondblclick="toggleFullScreen('card3')"></video>
            <div class="stats-overlay" id="stats-v3"></div>
            <div class="chart-container" id="chart-container-v3">
                <canvas id="chart-v3"></canvas>
            </div>
        </div>

        <div class="video-card" id="card4" style="border-top: 3px solid var(--accent-secondary);">
            <div class="video-header">
                <h3 class="video-title" style="color: var(--accent-secondary);"><div class="status-dot" style="background: var(--accent-secondary); box-shadow: 0 0 10px var(--accent-secondary);"></div> Tracking: test3</h3>
                <div class="header-actions">
                    <span class="tag">Port 20081 / CH1</span>
                    <button class="fullscreen-btn" onclick="toggleFullScreen('card4')" title="Fullscreen">⛶</button>
                </div>
            </div>
            <video id="video4" controls autoplay muted ondblclick="toggleFullScreen('card4')"></video>
            <div class="stats-overlay" id="stats-v4"></div>
            <div class="chart-container" id="chart-container-v4">
                <canvas id="chart-v4"></canvas>
            </div>
        </div>
    </div>

    <script>
        const chartConfigTemplate = (title, label1='IN', label2='OUT', color1='#0f0', color2='#f00') => ({
            type: 'line',
            data: {
                labels: Array(20).fill(''),
                datasets: [
                    { label: label1, data: Array(20).fill(0), borderColor: color1, backgroundColor: color1 + '1a', borderWidth: 2, tension: 0.3, pointRadius: 1, fill: true },
                    { label: label2, data: Array(20).fill(0), borderColor: color2, backgroundColor: color2 + '1a', borderWidth: 2, tension: 0.3, pointRadius: 1, fill: true }
                ]
            },
            options: {
                responsive: true, maintainAspectRatio: false,
                plugins: {
                    legend: { display: true, labels: { color: color1, boxWidth: 10, font: {size: 10} } },
                    title: { display: true, text: title, color: color1, font: { size: 11 } }
                },
                scales: {
                    x: { display: false },
                    y: { 
                        display: true, 
                        position: 'right',
                        ticks: { color: color1, font: { size: 9 }, stepSize: 1 },
                        grid: { color: color1 + '33' },
                        min: 0,
                        suggestedMax: 2
                    }
                },
                animation: { duration: 500 }
            }
        });

        let charts = {};
        let lastFlowTs = 0;
        let lastDetTs = 0;

        function toggleMasterFullscreen() {
            var elem = document.documentElement;
            if (!document.fullscreenElement && !document.webkitFullscreenElement) {
                if (elem.requestFullscreen) elem.requestFullscreen();
                else if (elem.webkitRequestFullscreen) elem.webkitRequestFullscreen();
                else if (elem.msRequestFullscreen) elem.msRequestFullscreen();
            } else {
                if (document.exitFullscreen) document.exitFullscreen();
                else if (document.webkitExitFullscreen) document.webkitExitFullscreen();
                else if (document.msExitFullscreen) document.msExitFullscreen();
            }
        }

        // 监听全屏状态改变，切换 CSS 类
        function handleFullscreenChange() {
            if (document.fullscreenElement || document.webkitFullscreenElement) {
                document.body.classList.add('is-fullscreen');
            } else {
                document.body.classList.remove('is-fullscreen');
            }
        }
        document.addEventListener("fullscreenchange", handleFullscreenChange);
        document.addEventListener("webkitfullscreenchange", handleFullscreenChange);

        function toggleFullScreen(elementId) {
            var elem = document.getElementById(elementId);
            // 只有在非四屏全屏状态下，才允许小屏幕单独全屏
            if (document.body.classList.contains('is-fullscreen')) return;

            if (!document.fullscreenElement) {
                if (elem.requestFullscreen) {
                    elem.requestFullscreen();
                } else if (elem.webkitRequestFullscreen) { /* Safari */
                    elem.webkitRequestFullscreen();
                } else if (elem.msRequestFullscreen) { /* IE11 */
                    elem.msRequestFullscreen();
                }
            } else {
                if (document.exitFullscreen) {
                    document.exitFullscreen();
                }
            }
        }

        function playFlv(elementId, url) {
            if (flvjs.isSupported()) {
                var videoElement = document.getElementById(elementId);
                var player = flvjs.createPlayer({
                    type: 'flv',
                    isLive: true,
                    url: url,
                    hasAudio: true
                });
                player.attachMediaElement(videoElement);
                player.load();
                
                // Add robust error recovery
                player.on(flvjs.Events.ERROR, (errorType, errorDetail, errorInfo) => {
                    console.error("Player error for", url, errorType, errorDetail);
                    try {
                        player.pause();
                        player.unload();
                        player.detachMediaElement();
                        player.destroy();
                    } catch (e) {
                        console.warn("Error destroying player:", e);
                    }
                    setTimeout(() => {
                        console.log("Attempting to reconnect...", url);
                        playFlv(elementId, url);
                    }, 3000);
                });

                videoElement.addEventListener('canplay', () => {
                    player.play().catch(e => console.warn("Auto-play prevented", e));
                });
            } else {
                console.error("MSE is not supported by your browser.");
            }
        }

        window.onload = function() {
            // 通过 8080 的内建代理规避跨域和防火墙限制
            const host = window.location.host;
            const streams = [
                { id: "video1", url: `http://${host}/proxy/20080/live/deepstream_ch0.live.flv` },
                { id: "video2", url: `http://${host}/proxy/20080/live/deepstream_ch1.live.flv` },
                { id: "video3", url: `http://${host}/proxy/20081/live/deepstream_ch0.live.flv` },
                { id: "video4", url: `http://${host}/proxy/20081/live/deepstream_ch1.live.flv` }
            ];

            // Add short delay between starting players to prevent browser overload
            streams.forEach((stream, index) => {
                setTimeout(() => playFlv(stream.id, stream.url), index * 300);
            });

            charts['v1'] = new Chart(document.getElementById('chart-v1'), chartConfigTemplate('CH0 Occupancy', 'CUR', 'PEAK', '#00ff88', '#fffb00'));
            charts['v2'] = new Chart(document.getElementById('chart-v2'), chartConfigTemplate('CH1 Occupancy', 'CUR', 'PEAK', '#00ff88', '#fffb00'));
            charts['v3'] = new Chart(document.getElementById('chart-v3'), chartConfigTemplate('CH0 Flow (5s window)', 'OUT', 'IN', '#00ff00', '#ff0000'));
            charts['v4'] = new Chart(document.getElementById('chart-v4'), chartConfigTemplate('CH1 Flow (5s window)', 'OUT', 'IN', '#00ff00', '#ff0000'));

            // Start polling stats
            setInterval(fetchStats, 2000);
        };

        function updateChart(chartId, inVal, outVal) {
            if (!charts[chartId]) return;
            const chart = charts[chartId];
            chart.data.datasets[0].data.shift();
            chart.data.datasets[0].data.push(inVal);
            chart.data.datasets[1].data.shift();
            chart.data.datasets[1].data.push(outVal);
            chart.update();
        }

        function fetchStats() {
            fetch('/api/stats')
                .then(r => r.json())
                .then(data => {
                    function renderStats(cardId, statsData, chIdx) {
                        const el = document.getElementById(cardId);
                        if (!statsData || !statsData.channels || !statsData.channels[chIdx] || !statsData.output || !statsData.output.channels) return;
                        
                        const ch = statsData.channels[chIdx];
                        const outCh = statsData.output.channels[chIdx];
                        el.style.display = 'block';
                        
                        const currentOcc = (outCh.occupancy && outCh.occupancy.current !== undefined) ? outCh.occupancy.current : 0;
                        const peakOcc    = (outCh.occupancy && outCh.occupancy.peak !== undefined) ? outCh.occupancy.peak : 0;
                        
                        const e2eLat    = (outCh.e2e_ms && outCh.e2e_ms.avg_ms !== undefined) ? outCh.e2e_ms.avg_ms.toFixed(1) : "0.0";
                        const chInferFps = (statsData.infer && statsData.infer.total_infer_fps) ? (statsData.infer.total_infer_fps / 2).toFixed(1) : "N/A";
                        
                        // 计算平均推理延迟 (NPU avg)
                        let inferLat = "N/A";
                        if (statsData.infer && statsData.infer.workers && statsData.infer.workers.length > 0) {
                            let totalLat = 0;
                            let count = 0;
                            statsData.infer.workers.forEach(w => {
                                if (w.npu_ms && w.npu_ms.cnt > 0) {
                                    totalLat += w.npu_ms.avg_ms;
                                    count++;
                                }
                            });
                            if (count > 0) inferLat = (totalLat / count).toFixed(1);
                        }
                        
                        el.innerHTML = `
                            [PERFORMANCE]<br>
                            Pull FPS: ${ch.pull.fps.toFixed(1)}<br>
                            Dec FPS : ${ch.decode.fps.toFixed(1)}<br>
                            Out Mbps: ${(outCh.bitrate_kbps / 1000).toFixed(2)}<br>
                            E2E Lat : ${e2eLat} ms<br>
                            Infer   : ${chInferFps} fps (Lat: ${inferLat}ms)<br>
                        `;
                    }
                    if(data.det) {
                        renderStats('stats-v1', data.det, 0);
                        renderStats('stats-v2', data.det, 1);

                        // update detection charts
                        if (data.det.ts_ms > lastDetTs) {
                            lastDetTs = data.det.ts_ms;
                            const out0 = (data.det.output && data.det.output.channels) ? data.det.output.channels[0] : null;
                            const out1 = (data.det.output && data.det.output.channels) ? data.det.output.channels[1] : null;

                            if (out0 && out0.occupancy) {
                                updateChart('v1', out0.occupancy.current, out0.occupancy.peak);
                                document.getElementById('chart-container-v1').style.display = 'block';
                            }
                            if (out1 && out1.occupancy) {
                                updateChart('v2', out1.occupancy.current, out1.occupancy.peak);
                                document.getElementById('chart-container-v2').style.display = 'block';
                            }
                        }
                    }
                    if(data.flow) {
                        renderStats('stats-v3', data.flow, 0);
                        renderStats('stats-v4', data.flow, 1);
                        
                        // update flow charts independently
                        if (data.flow.ts_ms > lastFlowTs) {
                            lastFlowTs = data.flow.ts_ms;
                            
                            const ch0 = data.flow.output.channels[0];
                            const ch1 = data.flow.output.channels[1];
                            
                            let ch0_in = 0, ch0_out = 0;
                            if (ch0 && ch0.flow && ch0.flow.lines[0]) {
                                ch0_in = ch0.flow.lines[0].window.in;
                                ch0_out = ch0.flow.lines[0].window.out;
                            }
                            
                            let ch1_in = 0, ch1_out = 0;
                            if (ch1 && ch1.flow && ch1.flow.lines[0]) {
                                ch1_in = ch1.flow.lines[0].window.in;
                                ch1_out = ch1.flow.lines[0].window.out;
                            }
                            
                            updateChart('v3', ch0_out, ch0_in);
                            updateChart('v4', ch1_out, ch1_in);
                            
                            document.getElementById('chart-container-v3').style.display = 'block';
                            document.getElementById('chart-container-v4').style.display = 'block';
                        }
                    }
                })
                .catch(e => console.error("Stats fetch error:", e));
        }
    </script>
</body>
</html>
"""

import time
import urllib.request
import json
import glob
import os
from http.server import HTTPServer, SimpleHTTPRequestHandler
from socketserver import ThreadingMixIn

class ThreadingSimpleServer(ThreadingMixIn, HTTPServer):
    pass

class RequestHandler(SimpleHTTPRequestHandler):
    def do_GET(self):
        if self.path == '/' or self.path == '/index.html':
            self.send_response(200)
            self.send_header("Content-type", "text/html; charset=utf-8")
            self.send_header("Access-Control-Allow-Origin", "*")
            self.end_headers()
            self.wfile.write(HTML_CONTENT.encode('utf-8'))
        elif self.path == '/api/stats':
            try:
                def get_latest(folder):
                    files = glob.glob(folder)
                    if not files: return None
                    latest = max(files, key=os.path.getmtime)
                    with open(latest, 'r') as f:
                        return json.load(f)
                
                data = {
                    "det": get_latest('stats/det/*.json'),
                    "flow": get_latest('stats/flow/*.json')
                }
                self.send_response(200)
                self.send_header("Content-Type", "application/json")
                self.send_header("Access-Control-Allow-Origin", "*")
                self.end_headers()
                self.wfile.write(json.dumps(data).encode('utf-8'))
            except Exception as e:
                self.send_error(500, str(e))
        elif self.path.startswith('/proxy/'):
            # /proxy/20080/live/deepstream_ch0.live.flv
            parts = self.path.split('/')
            if len(parts) >= 4:
                port = parts[2]
                real_path = '/' + '/'.join(parts[3:])
                target_url = f"http://127.0.0.1:{port}{real_path}"
                headers_sent = False
                try:
                    req = urllib.request.Request(target_url, headers={"Connection": "keep-alive"})
                    
                    response = None
                    for attempt in range(15):
                        try:
                            response = urllib.request.urlopen(req, timeout=30)
                            break
                        except Exception as e:
                            time.sleep(1)
                            
                    if response is None:
                        raise Exception("Backend stream server not reachable after 15s")
                        
                    with response:
                        self.send_response(200)
                        self.send_header("Content-type", "video/x-flv")
                        self.send_header("Access-Control-Allow-Origin", "*")
                        self.send_header("Connection", "keep-alive")
                        self.end_headers()
                        headers_sent = True
                        while True:
                            chunk = response.read(8192)
                            if not chunk:
                                break
                            self.wfile.write(chunk)
                            self.wfile.flush()
                except Exception as e:
                    print(f"Proxy error for {target_url}: {e}")
                    if not headers_sent:
                        try:
                            self.send_error(502)
                        except Exception:
                            pass
            else:
                self.send_error(400)
        else:
            super().do_GET()

if __name__ == "__main__":
    server_address = ("", PORT)
    httpd = ThreadingSimpleServer(server_address, RequestHandler)
    httpd.allow_reuse_address = True
    print(f"\\n✅ HTML Viewer Dashboard started (Threaded Proxy Mode)!")
    print(f"👉 Please open: http://localhost:{PORT}")
    print("Press Ctrl+C to stop the dashboard server.\\n")
    try:
        httpd.serve_forever()
    except KeyboardInterrupt:
        print("\\nServer stopped.")

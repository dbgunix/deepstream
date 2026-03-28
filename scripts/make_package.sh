#!/bin/bash
set -e

# 配置
DATE=$(date +%Y%m%d)
PKG_NAME="deepstream_release_${DATE}"
PKG_DIR="deepstream_release"
ROOT_DIR=$(pwd)

echo ">>> Building project..."
if [ ! -d "build" ]; then
    mkdir build
    cd build && cmake .. && cd ..
fi
cmake --build build -j$(nproc)

echo ">>> Preparing package for DeepStream (${PKG_NAME})..."

# 清清理
rm -rf "${PKG_DIR}"
mkdir -p "${PKG_DIR}/bin"
mkdir -p "${PKG_DIR}/lib"
mkdir -p "${PKG_DIR}/models"

# 1. 拷贝主程序
if [ ! -f "build/DeepStream" ]; then
    echo "Error: build/DeepStream not found. Please build the project first."
    exit 1
fi
cp build/DeepStream "${PKG_DIR}/bin/"

# 2. 拷贝共享库 (RKNN, RGA, ZLMediaKit)
echo ">>> Copying shared libraries..."
cp -d third_party/install/lib/librga.so* "${PKG_DIR}/lib/" 2>/dev/null || true
cp -d third_party/install/lib/librknnrt.so* "${PKG_DIR}/lib/" 2>/dev/null || true
cp -d third_party/install/lib/libmk_api.so* "${PKG_DIR}/lib/" 2>/dev/null || true

# 3. 拷贝模型文件
echo ">>> Copying models..."
if [ -f "models/yolov5s.rknn" ]; then
    cp models/yolov5s.rknn "${PKG_DIR}/models/"
fi

# 4. 拷贝 ZLM 配置文件
if [ -f "zlm_config.ini" ]; then
    cp zlm_config.ini "${PKG_DIR}/bin/"
fi

# 5. 创建运行脚本 (处理 LD_LIBRARY_PATH)
cat << 'EOF' > "${PKG_DIR}/run.sh"
#!/bin/bash
# 获取脚本所在目录的绝对路径
SCRIPT_DIR="$( cd "$( dirname "${BASH_SOURCE[0]}" )" && pwd )"
export LD_LIBRARY_PATH="${SCRIPT_DIR}/lib:${LD_LIBRARY_PATH}"

# 直接从根目录执行，统一相对路径为当前包目录
# 默认模型路径 ./models/... 和 默认配置 ./zlm_config.ini 都能正确找到
if [ -f "${SCRIPT_DIR}/bin/zlm_config.ini" ] && [ ! -f "${SCRIPT_DIR}/zlm_config.ini" ]; then
    ln -sf bin/zlm_config.ini "${SCRIPT_DIR}/zlm_config.ini"
fi

"${SCRIPT_DIR}/bin/DeepStream" --enable-tracking "$@"
EOF
chmod +x "${PKG_DIR}/run.sh"

# 6. 创建安装脚本 (install.sh)
cat << 'EOF' > "${PKG_DIR}/install.sh"
#!/bin/bash
set -e

# 此脚本用于将程序安装到系统目录（可选）
INSTALL_PATH="/opt/deepstream"

echo ">>> Installing DeepStream to ${INSTALL_PATH}..."
sudo mkdir -p "${INSTALL_PATH}"
sudo cp -r ./* "${INSTALL_PATH}/"

# 创建软链接到 /usr/local/bin
sudo ln -sf "${INSTALL_PATH}/run.sh" /usr/local/bin/deepstream

echo ">>> Installation complete."
echo ">>> You can now run the app by simply typing: deepstream --input RTPS_URL ..."
EOF
chmod +x "${PKG_DIR}/install.sh"

# 7. 创建 README.md
cat << 'EOF' > "${PKG_DIR}/README.md"
# DeepStream RK3588 Deployment Package

这是一个针对 RK3588 环境优化的视频流 AI 分析部署包。

## 快速开始

1. **解压包**: 
   `tar -xzvf deepstream_release_*.tar.gz`
2. **运行程序**: 
   `./run.sh --input rtsp://你的摄像头地址`

## 默认配置说明
- **默认模型**: `./models/yolov5s.rknn` (已内置)
- **默认过滤**: 仅识别“人” (`class_id: 0`)
- **默认流名**: `deepstream`
- **默认模式**: 独立多路推流 (`independent`)
- **默认追踪**: **已开启** (`--enable-tracking`)

## 目录结构
- `/bin`: 可执行文件及 ZLM 配置文件
- `/lib`: RKNN/RGA/ZLMediaKit 共享库
- `/models`: 已转换的 RKNN 模型文件
- `run.sh`: **推荐的启动方式**。它会自动关联 lib 目录。
- `install.sh`: 可选。将程序安装到系统目录 `/opt/deepstream` 并创建全局链接。

## 查看输出流 (ffplay)

程序启动后，你可以使用 `ffplay` 或 `VLC` 从网络拉取实时结果流（假设板子 IP 为 `192.168.1.10`）：

### 1. 独立多路模式 (默认)
每一路输入对应一路独立的输出流：
```bash
# 通道 0
ffplay rtsp://192.168.1.10:10554/live/deepstream_ch0
# 通道 1
ffplay rtsp://192.168.1.10:10554/live/deepstream_ch1
```

### 2. 合并拼贴模式
若使用了 `--output-mode merge`，所有画面将合并为一幅画布：
```bash
ffplay rtsp://192.168.1.10:10554/live/deepstream
```

> **提示**：为了降低实时查看的延迟，建议 ffplay 使用以下参数：
> `ffplay -fflags nobuffer -flags low_delay -rtsp_transport tcp <URL>`

## 常用参数说明
- `--input <url>`: 输入 RTSP 地址（支持多次指定进行多路并发）。
- `--count-classes <ids>`: 全局过滤器，指定需要检测/追踪的类别 ID (默认: 0)。
- `--enable-tracking`: 启用 ByteTrack 目标追踪。
- `--stats-dir <dir>`: 指定性能统计 JSON 文件的输出目录。
- `--help`: 查看完整参数列表。

## 注意事项
- 请确保当前用户具有访问 `/dev/dma_heap/` 和 `/dev/rga` 的权限。
- 如需更改模型，请使用 `--model` 参数指定路径。
EOF

# 8. 最终打包
tar -czvf "${PKG_NAME}.tar.gz" "${PKG_DIR}"
rm -rf "${PKG_DIR}"

echo "--------------------------------------------------------"
echo "Package created successfully: ${PKG_NAME}.tar.gz"
echo "To deploy:"
echo "  1. Copy ${PKG_NAME}.tar.gz to target board"
echo "  2. tar -xzvf ${PKG_NAME}.tar.gz"
echo "  3. cd ${PKG_NAME} && ./run.sh --input <url> --model ../models/yolov5s.rknn"
echo "--------------------------------------------------------"

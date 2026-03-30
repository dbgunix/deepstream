# DeepStream (RK3588)

DeepStream 是一个专为 Rockchip RK3588 平台优化的超高性能多路视频流 AI 分析和推送应用。它利用了 RKNN、RGA 以及 MPP (Media Process Platform) 等硬件加速特性，并集成了 ZLMediaKit 进行低延迟的 RTSP/RTMP 流分发，支持 ByteTrack 目标追踪组件。

本文档主要介绍此项目的依赖环境、如何从源码编译构建以及如何进行出厂打包部署。

## 目录
- [环境依赖](#环境依赖)
- [构建说明](#构建说明)
  - [1. 编译三方依赖库](#1-编译三方依赖库)
  - [2. 编译主程序](#2-编译主程序)
- [快速运行](#快速运行)
- [出厂打包与部署](#出厂打包与部署)

---

## 环境依赖

该项目针对 **RK3588** 架构设计（例如使用 Cortex-A76/A55 优化编译参数），建议在具有 Rockchip SDK 环境的板端直接编译，或使用对应的交叉编译工具链。

### 1. 系统工具及库文件
安装必需的基础构建工具和系统依赖库：
```bash
sudo apt-get update
sudo apt-get install -y git cmake make gcc g++ pkg-config libdrm-dev libssl-dev
```

- `libdrm-dev`: MPP 强依赖此库进行 DMA Buffer 相关的处理。
- `libssl-dev`: ZLMediaKit 需要此包以支持加密传输或 WebSocket 等功能。

### 2. MPP 库特别说明 (系统库 vs 自编译)
本项目**强烈建议使用目标系统上官方预装的 Rockchip MPP 库**（通常位于 `/usr/lib`，如 `librockchip_mpp.so`）。
- **如果使用自编译的 MPP：**
  如果你必须使用自己编译的 MPP，**一定要将其编译为动态链接库 (`.so`)** 而不是静态库 (`.a`)。因为 MPP 内部使用了插件化的加载机制，如果静态链接到项目中，会导致部分 HAL（硬件抽象层）编码器/解码器的构造函数在链接时被丢弃（因为没有被显式引用），从而导致运行时出现初始化或无法找到特定编解码器等诡异问题。
  若自编译为 `.so` 库，请确保将其更新至系统的依赖搜索路径（或是修改本项目的 `CMakeLists.txt` 让 `find_library` 优先寻找你的自定义路径）。

### 3. 底层硬件驱动要求 (内核支持)
MPP 和 RGA 是纯粹的 Rockchip 专属硬件加速引擎，它们底层强依赖位于系统中 `/dev` 目录下的硬件驱动节点。**一般来说，如果是基于官方 Rockchip SDK 的标准镜像（如 Radxa, Firefly, 香橙派等），这些驱动已经是内核内置的，不需要自己去下载安装任何“额外驱动”。** 
但你在运行本程序时，请务必保证当前**执行用户**有权限读写以下设备节点（或者直接使用 `sudo`/`root` 运行）：
- **RGA 节点:** `/dev/rga`
- **MPP 节点:** `/dev/mpp_service` (或旧内核的 `vpu_service` 等相关底层通信设备)
- **内存分配节点:** `/dev/dma_heap/*` (或 `/dev/ion`)，尤其是 MPP 与 RGA 交互时重度使用 DMA Buf 进行零拷贝（Zero-Copy）内存流转。

> **💡 快速环境自检小工具**
> 为了方便排查上述设备的挂载和访问权限是否正常，本项目提供了一个绿色的一键检测脚本。建议在正式运行之前或排障时先运行一次评估环境状况：
> ```bash
> chmod +x scripts/check_env.sh
> ./scripts/check_env.sh
> ```

---

## 构建说明

本项目采用 **CMake** 作为构建系统。为了避免污染系统环境，本项目内嵌了针对所需三方运行库（RGA, RKNN Runtime, ZLMediaKit）的构建配置。

### 1. 编译三方依赖库

所有的三方组件源码和编译配置都在 `third_party` 目录下统一管理。初次编译本工程之前，必须执行这个一键拉取和构建脚本：

```bash
# 在项目根目录下执行
bash third_party/build.sh -j$(nproc)
```

**此脚本会自动执行以下操作：**
1. 获取并解压 `librga` 的源码，配置并编译生成。
2. 稀疏克隆 `rknn-toolkit2` 仓库，提取对应的预编译 `librknnrt.so` 和 `rknn_api.h`。
3. 克隆 `ZLMediaKit`，屏蔽不需要的组件（如推拉流客户端以外的其他特性），编译生成 `libmk_api.so`（Fat 动态库）。

编译后的产物会统一放置在 `third_party/install` 目录下的 `include` 和 `lib` 子级目录中，为主工程提供依赖服务，无需写入 `/usr/lib` 等系统目录。

**其它按需参数：**
- `--force`：若需要强制重新拉取/构建，追加该参数。
- `--only <rga|rknn|zlmk>`：单独构建指定的库。

### 2. 编译主程序

配置好三方库后，即可开始编译 `DeepStream` 主应用。

```bash
# 在项目根目录执行
mkdir -p build
cd build

# 运行 CMake 生成 Makefile (配置 C++17 及 Release 模式)
cmake -DCMAKE_BUILD_TYPE=Release ..

# 并行编译项目 
cmake --build . -j$(nproc)
```

成功后会在 `build/` 目录下生成 `DeepStream` 可执行文件。

---

## 快速运行

编译完成后，可以使用根目录提供的 `run.sh` 脚本来进行快速的一键验证及测试。

> **注意：** 该脚本默认假设运行环境中有 RTSP 推流服务器和 YOLOv5s 的模型支持。你可以使用 `scripts/mock_rtsp_server.sh` 建立模拟源。

```bash
# 一键运行测试脚本
./run.sh
```

**核心启动参数说明**：
可以直接调用 `./build/DeepStream` 使用如下类似参数：
- `--input <url>`: 输入视频流 RTSP 地址（支持多次指定此参数以达到多路并发分析效果）。
- `--model <path>`: 指定使用的 RKNN 模型文件路径（例如 `./models/yolov5s.rknn`）。
- `--enable-tracking`: 开启 ByteTrack 目标追踪。
- `--count-classes <id>`: 根据类别 ID 过滤。

---

## 出厂打包与部署

如果你想把编译好的程序直接分发给其余无需编译环境（或是同一架构的纯净系统）的 RK3588 板卡，本工程提供了一键封包部署脚本。

```bash
# 在项目根目录下执行
bash scripts/make_package.sh
```

**该脚本将执行以下功能：**
1. 自动调用 `cmake` 完整编译一遍 Release 的主程序。
2. 在本地创建名为 `deepstream_release` 的目录。
3. 将主程序 `DeepStream` 拷贝至 `bin` 内部。
4. 整理所有 `.so` 动态运行链接库（包括 RKNN、RGA、ZLMediaKit）并拷贝进 `lib` 中。
5. 生成免配置库查找路径（`LD_LIBRARY_PATH`处理）的封包专属启动脚本 `run.sh` 和快捷全局安装脚本 `install.sh`。
6. 最后打包成便于分发的压缩文档，形式如：`deepstream_release_202xMMDD.tar.gz`。

将其拷入目标机后，直接解压并执行里头的 `run.sh` 即可正常运行深度流处理分析功能。

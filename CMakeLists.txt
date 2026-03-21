cmake_minimum_required(VERSION 3.16)
project(DeepStream LANGUAGES C CXX)

# ── 输出系统信息 ─────────────────────────────────────────────────────────────────
message(STATUS "System: ${CMAKE_SYSTEM_NAME} ${CMAKE_SYSTEM_VERSION}")
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type")

option(BUILD_TESTING "Build the testing tree" ON)
option(ENABLE_COVERAGE "Enable code coverage reporting" OFF)

if(ENABLE_COVERAGE)
    set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} --coverage -g")
    set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} --coverage -g")
endif()

# ── 编译选项 ─────────────────────────────────────────────────────────────────
add_compile_options(
    -Wall -Wextra -Wno-unused-parameter
    -O2 -ffast-math
    # RK3588 Cortex-A76/A55 架构优化
    -march=armv8.2-a -mtune=cortex-a55
)

# ── 三方库前缀 ────────────────────────────────────────────────────────────────
# 默认使用项目内 third_party/install（运行 third_party/build.sh 后生成）
# 如需使用系统路径，可覆盖：cmake -B build -DTP_ROOT=/usr/local
set(TP_ROOT "${CMAKE_SOURCE_DIR}/third_party/install"
    CACHE PATH "三方依赖安装前缀（third_party/install 或系统路径）")

set(TP_INC "${TP_ROOT}/include")
set(TP_LIB "${TP_ROOT}/lib")

# ── 头文件搜索路径 ────────────────────────────────────────────────────────────
include_directories(
    ${CMAKE_SOURCE_DIR}/src
    ${TP_INC}               # rknn_api.h, mk_mediakit.h
    ${TP_INC}/rockchip      # rk_mpi.h 等 MPP 头文件
    ${TP_INC}/rga           # rga.h, im2d.h 等 RGA 头文件
    ${TP_INC}/libdrm        # drm.h（MPP 依赖）
)

# ── 动态库优先查找策略 ────────────────────────────────────────────────────────
# 优先找 .so，因为 MPP 等插件架构依赖动态加载链接，静态会导致模块丢失
set(CMAKE_FIND_LIBRARY_SUFFIXES ".so;.a")

# MPP (优先使用系统库，防止静态链接导致 HAL 编码器构造函数被丢弃)
find_library(LIB_MPP
    NAMES rockchip_mpp
    REQUIRED
)

# RGA
find_library(LIB_RGA
    NAMES rga
    HINTS "${TP_LIB}"
    REQUIRED
)

# RKNN Runtime（只有 .so，Rockchip 预编译）
set(CMAKE_FIND_LIBRARY_SUFFIXES ".so;.a")   # .so 优先
find_library(LIB_RKNN
    NAMES rknnrt
    HINTS "${TP_LIB}"
    NO_DEFAULT_PATH
    REQUIRED
)

# ZLMediaKit C API（只有 .so，fat 自包含）
find_library(LIB_ZLMK
    NAMES mk_api
    HINTS "${TP_LIB}"
    NO_DEFAULT_PATH
    REQUIRED
)

# 恢复 .a 优先（影响后续可能的 find_library 调用）
set(CMAKE_FIND_LIBRARY_SUFFIXES ".a;.so")

# 打印找到的库路径，方便排查
message(STATUS "LIB_MPP  : ${LIB_MPP}")
message(STATUS "LIB_RGA  : ${LIB_RGA}")
message(STATUS "LIB_RKNN : ${LIB_RKNN}")
message(STATUS "LIB_ZLMK : ${LIB_ZLMK}")

# ── RPATH 设置（运行时能找到 .so 动态库）────────────────────────────────────
# 优先从 TP_LIB 加载，再回退到系统路径，避免依赖 LD_LIBRARY_PATH
set(CMAKE_INSTALL_RPATH_USE_LINK_PATH TRUE)
set(CMAKE_BUILD_RPATH   "${TP_LIB}")
set(CMAKE_INSTALL_RPATH "${TP_LIB};\$ORIGIN/../lib;\$ORIGIN")

# ── 源文件列表 ───────────────────────────────────────────────────────────────
set(SOURCES
    # src/main.cpp 不在库文件中，防止和 unit test 的 main 冲突

    # common
    src/common/Config.cpp

    # pipeline（核心调度模块）
    src/pipeline/DmaBufPool.cpp
    src/pipeline/StreamChannel.cpp
    src/pipeline/InferWorkerPool.cpp
    src/pipeline/FrameCompositor.cpp
    src/pipeline/OutputManager.cpp
    src/pipeline/MultiStreamPipeline.cpp

    # zlm
    src/zlm/ZlmPuller.cpp
    src/zlm/ZlmPusher.cpp

    # mpp
    src/mpp/MppDecoder.cpp
    src/mpp/MppEncoder.cpp

    # rga
    src/rga/RgaPreprocess.cpp
    src/rga/RgaOsd.cpp

    # rknn
    src/rknn/RknnInfer.cpp
    src/rknn/YoloPostprocess.cpp

    # tracking（ByteTrack + FlowCounter，无 OpenCV/Eigen 依赖）
    src/tracking/KalmanFilter.cpp
    src/tracking/STrack.cpp
    src/tracking/Lapjv.cpp
    src/tracking/ByteTracker.cpp
    src/tracking/FlowCounter.cpp
)

# ── tracking 模块单独优化（矩阵运算受益于向量化，KalmanFilter 最热路径）───
# -O3 / -ffast-math 对小型固定矩阵乘法可产生 NEON 向量指令
set_source_files_properties(
    src/tracking/KalmanFilter.cpp
    src/tracking/ByteTracker.cpp
    PROPERTIES COMPILE_FLAGS "-O3 -ffast-math"
)

# ── 对象库和可执行目标 ───────────────────────────────────────────────────────
add_library(deep_stream_obj OBJECT ${SOURCES})
add_executable(DeepStream src/main.cpp $<TARGET_OBJECTS:deep_stream_obj>)

# ── 链接库 ───────────────────────────────────────────────────────────────────
# 静态库（MPP/RGA）直接链接进可执行文件；动态库（RKNN/ZLMK）运行时加载
# MPP 静态链接时需要显式声明其依赖
# 如果系统没有安装 libdrm-dev，可能会缺少 libdrm.so 软链接，
# 我们尝试寻找 libdrm.so.2 或 libdrm.so
find_library(LIB_DRM NAMES drm libdrm.so.2 libdrm.so)

target_link_libraries(DeepStream
    PRIVATE
    # 静态库（librockchip_mpp.a / librga.a）
    # 用 -Wl,--start-group / --end-group 处理静态库间可能的循环符号依赖
    -Wl,--start-group
    ${LIB_MPP}
    ${LIB_RGA}
    -Wl,--end-group

    # 动态库（librknnrt.so / libmk_api.so）
    ${LIB_RKNN}
    ${LIB_ZLMK}

    ${LIB_DRM}

    pthread
    dl
)

# ── 安装 ─────────────────────────────────────────────────────────────────────
install(TARGETS DeepStream DESTINATION bin)
install(DIRECTORY models/ DESTINATION bin/models OPTIONAL)

install(FILES
    "${TP_LIB}/librknnrt.so"
    "${TP_LIB}/libmk_api.so"
    DESTINATION lib
    OPTIONAL
)


# ── 测试配置 ─────────────────────────────────────────────────────────────────
if(BUILD_TESTING)
    include(CTest)
    include(FetchContent)
    FetchContent_Declare(
      googletest
      URL https://github.com/google/googletest/archive/03597a01ee50ed33e9dfd640b249b4be3799d395.zip
    )
    # 对于Windows: 防止因为运行时库不一致导致的构建错误
    set(gtest_force_shared_crt ON CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(googletest)

    # 包含 tests 目录以便能够使用 add_subdirectory 或只在根目录下处理
    # 我们可以直接在这里声明 test executable
    file(GLOB TEST_SOURCES "tests/*.cpp")
    
    if(TEST_SOURCES)
        add_executable(deep_stream_test ${TEST_SOURCES} $<TARGET_OBJECTS:deep_stream_obj>)
        target_link_libraries(deep_stream_test
            PRIVATE
            gtest_main
            -Wl,--start-group
            ${LIB_MPP}
            ${LIB_RGA}
            -Wl,--end-group
            ${LIB_RKNN}
            ${LIB_ZLMK}
            ${LIB_DRM}
            pthread
            dl
        )
        include(GoogleTest)
        gtest_discover_tests(deep_stream_test)
    endif()
endif()

# ── 构建信息 ─────────────────────────────────────────────────────────────────
message(STATUS "Build type   : ${CMAKE_BUILD_TYPE}")
message(STATUS "TP_ROOT      : ${TP_ROOT}")
message(STATUS "CXX standard : ${CMAKE_CXX_STANDARD}")

foreach(src ${SOURCES})
    message(STATUS "  Source: ${src}")
endforeach()

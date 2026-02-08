cmake_minimum_required(VERSION 3.20)
project(btc-collision LANGUAGES CXX C)

# --- 0. 环境信息打印 ---
message(STATUS "Build System Info:")
message(STATUS "  - C++ Compiler: ${CMAKE_CXX_COMPILER_ID} ${CMAKE_CXX_COMPILER_VERSION}")
message(STATUS "  - Host System: ${CMAKE_SYSTEM_NAME} ${CMAKE_SYSTEM_VERSION}")

# --- 1. 编译器特定设置 (Windows/MSVC) ---
if(MSVC)
    # 强制源码和执行字符集为 UTF-8，防止中文注释乱码
    add_compile_options("$<$<COMPILE_LANGUAGE:C>:/utf-8>")
    add_compile_options("$<$<COMPILE_LANGUAGE:CXX>:/utf-8>")
    add_compile_options("$<$<COMPILE_LANGUAGE:CUDA>:-Xcompiler=/utf-8>")

    # 使用静态运行时库 (配合 vcpkg x64-windows-static-md)
    # 注意：如果 vcpkg 默认是 MD，这里通常不需要强制指定，依赖 vcpkg toolchain 自动处理
    set(CMAKE_CUDA_RUNTIME_LIBRARY Static) 

    # 压制一些不必要的安全警告和标准库警告
    # add_compile_definitions(_CRT_SECURE_NO_WARNINGS)

endif()

if(WIN32)
    # 强制开启 Unicode 字符集，解决宽字符转换报错
    add_compile_definitions(UNICODE _UNICODE)
    
    # 设定最低支持 Windows 10
    add_compile_definitions(_WIN32_WINNT=0x0A00 WINVER=0x0A00)
    
    # 防止 Windows.h 包含 min/max 宏导致与 std 冲突
    add_compile_definitions(NOMINMAX)

    # vcpkg triplet 提示
    if(NOT DEFINED VCPKG_TARGET_TRIPLET)
        message(STATUS "VCPKG_TARGET_TRIPLET not defined. Recommend: x64-windows-static-md")
    endif()
endif()

# --- 2. 基础 C++/CUDA 设置 ---
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# --- 3. CUDA 核心设置 ---
# 智能判断：macOS 默认关闭，其他默认开启
if(CMAKE_SYSTEM_NAME MATCHES "Darwin")
    set(DEFAULT_USE_CUDA OFF)
    message(STATUS "Platform is macOS. Defaulting USE_CUDA to OFF.")
else()
    set(DEFAULT_USE_CUDA ON)
endif()

option(USE_CUDA "Enable CUDA implementation" ${DEFAULT_USE_CUDA})

if(USE_CUDA)
    message(STATUS "CUDA Mode: ENABLED")
    enable_language(CUDA)
    set(CMAKE_CUDA_STANDARD 20)
    
    # 显卡架构适配
    # 86: Ampere (RTX 3080/3090)
    # 89: Ada Lovelace (RTX 4090) - 针对高性能优化
    if(WIN32)
        set(CMAKE_CUDA_ARCHITECTURES 89 86)
    else()
        # Linux 服务器可能卡比较杂，保留多一点兼容性
        set(CMAKE_CUDA_ARCHITECTURES 89 86 75)
    endif()
    set(CMAKE_CUDA_SEPARABLE_COMPILATION ON)

    # 压制 NVCC 警告 (特别是 fmt 库在 CUDA 12.x 下的兼容性警告)
    if(MSVC)
        # 1. 压制 NVCC 的 EDG 前端告警
        # 27: character value out of range (针对 fmt 库)
        set(CMAKE_CUDA_FLAGS "${CMAKE_CUDA_FLAGS} -Xcudafe \"--diag_suppress=27\"")
    endif()
    add_compile_definitions(USE_CUDA)
    find_package(CUDAToolkit REQUIRED)
else()
    message(STATUS "CUDA Mode: DISABLED (CPU Only), Building purely for CPU (Slow but functional)")
    add_compile_definitions(ENABLE_CPU_ONLY)
endif()

# --- 4. 功能开关 (Feature Flags) ---
# 控制是否启用旧的 Block Parser ETL (比较慢，依赖 RocksDB 做中间层)
option(ENABLE_LEGACY_ETL "Enable legacy block parsing ETL logic" OFF)
# option(ENABLE_LEGACY_ETL "Enable legacy block parsing ETL logic" ON)

if(ENABLE_LEGACY_ETL)
    message(STATUS "ETL Strategy: HYBRID (Chainstate + Legacy Block Parsing)")
    add_compile_definitions(ENABLE_LEGACY_ETL)
else()
    message(STATUS "ETL Strategy: MODERN (Chainstate Only)")
endif()

# --- 5. 依赖查找 (通用) ---
find_package(RocksDB CONFIG REQUIRED)
find_package(leveldb CONFIG REQUIRED)
find_package(nlohmann_json CONFIG REQUIRED)
find_package(CLI11 CONFIG REQUIRED)
find_package(spdlog CONFIG REQUIRED)
find_package(fmt CONFIG REQUIRED)
find_package(tomlplusplus CONFIG REQUIRED)
find_package(GTest CONFIG REQUIRED)
find_package(AWSSDK CONFIG REQUIRED COMPONENTS s3)
find_package(CURL CONFIG REQUIRED)

# --- 6. GUI 依赖查找 (仅 Windows) ---
# 准备 GUI 环境依赖
option(ENABLE_GUI "Enable Windows GUI (ImGui+DX11)" ON)
if(WIN32 AND ENABLE_GUI)
    message(STATUS "GUI Support: ENABLED (Windows)")

    # 查找 ImGui (通过 vcpkg)
    find_package(imgui CONFIG REQUIRED)

    # 标记 GUI 宏，代码中可用 #ifdef HAS_GUI
    add_compile_definitions(HAS_GUI)
else()
    message(STATUS "GUI Support: DISABLED (CLI Only Mode)")
endif()

# --- 7. 输出目录设置 ---
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/lib)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY ${CMAKE_BINARY_DIR}/bin)

# --- 8. 构建子目录 ---
add_subdirectory(src)

# 测试与工具 (可选开启)
# enable_testing()
# add_subdirectory(tests)
# add_subdirectory(tools/helper)

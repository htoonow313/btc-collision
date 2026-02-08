# --- 收集源文件 ---

# Common
set(SRC_COMMON
    common/Base.h
    common/Types.h
    common/PtxOps.cuh
    common/Config.cpp 
    common/LoggerDual.cpp
    common/StdOutCapture.cpp
)

# Notification
set(SRC_NOTIFY
    notification/WechatNotifier.cpp 
)

# State
set(SRC_STATE
    state/OSSSync.cpp
    state/RocksDBAdapter.cpp
    state/StateEngine.cpp
)

# Data
set(SRC_DATA
    data/BalanceLoader.cpp
    data/DataSyncer.cpp
    data/BalanceChecker.cpp
)

# Pipeline
set(SRC_PIPELINE
    pipeline/EntropyPool.cpp
    pipeline/ResultProcessor.cpp
    pipeline/PipelineController.cpp
)

# Crypto (Core Algorithms - Hand Written / CUDA Optimized)
set(SRC_CRYPTO
    crypto/sha256.cu
    crypto/sha512.cu
    crypto/ripemd160.cu
    crypto/secp256k1.cu
)

# BIP (Bitcoin Protocols)
set(SRC_BIP
    bip/hd_wallet.cu
    bip/address.cu
    bip/encoding.cu
)

# Device (CUDA Kernels)
set(SRC_DEVICE
    device/launcher.cu
)

# --- ETL Module (Conditional) ---

# 1. 基础组件 (无论新旧都需要)
set(SRC_ETL_COMMON
    etl/Types.cpp
    etl/Utils.cpp
    etl/ScriptToAddress.cpp
)

# 2. 现代 Chainstate 解析 (LevelDB Direct)
set(SRC_ETL_MODERN
    etl/BitcoinCompression.cpp
    etl/ChainstateLoader.cpp
)

# 3. 传统 Block 解析 (RocksDB Intermediate)
set(SRC_ETL_LEGACY
    etl/BlockParser.cpp
    etl/StorageEngine.cpp
    etl/ProgressTracker.cpp
    etl/QueryEngine.cpp
    etl/ETL.cpp
)

if(ENABLE_LEGACY_ETL)
    # 开启旧模式：包含所有文件
    set(SRC_ETL ${SRC_ETL_COMMON} ${SRC_ETL_MODERN} ${SRC_ETL_LEGACY})
else()
    # 仅现代模式：排除旧文件
    set(SRC_ETL ${SRC_ETL_COMMON} ${SRC_ETL_MODERN})
endif()

# GUI (Windows Only)
if(WIN32 AND ENABLE_GUI)
    set(SRC_GUI
        gui/TrayIcon.cpp
        gui/GuiEngine.cpp
        gui/SessionMonitor.cpp
    )
endif()

# --- 核心静态库 btc_core ---
if(USE_CUDA)
    add_library(btc_core STATIC 
        ${SRC_COMMON} ${SRC_NOTIFY} ${SRC_STATE} ${SRC_DATA} ${SRC_PIPELINE}
        ${SRC_CRYPTO} ${SRC_BIP} ${SRC_DEVICE} ${SRC_ETL}
        ${SRC_GUI}
    )
    target_link_libraries(btc_core PUBLIC CUDA::cudart)
    set_target_properties(btc_core PROPERTIES 
        CUDA_SEPARABLE_COMPILATION ON 
        CUDA_RESOLVE_DEVICE_SYMBOLS ON
    )
else()
    add_library(btc_core STATIC 
        ${SRC_COMMON} ${SRC_NOTIFY} ${SRC_STATE} ${SRC_DATA} ${SRC_PIPELINE}
        ${SRC_CRYPTO} ${SRC_BIP} ${SRC_DEVICE} ${SRC_ETL}
        ${SRC_GUI}
    )
    # CPU 模式编译设置
    foreach(file ${SRC_CRYPTO} ${SRC_BIP} ${SRC_DEVICE})
        # 1. 基础设置：告诉 CMake 这些文件使用 C++ 语言
        set_source_files_properties(${file} PROPERTIES LANGUAGE CXX)
        
        # 2. 编译器特定设置
        if(MSVC)
            # MSVC 不需要 "-x c++"，设置 LANGUAGE CXX 后 CMake 会自动添加 /TP (Treat as C++)
        else()
            # GCC/Clang 需要显式强制识别
            set_source_files_properties(${file} APPEND_STRING PROPERTIES COMPILE_FLAGS "-x c++")
        endif()
    endforeach()
endif()

# 核心库通用配置
target_include_directories(btc_core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# MSVC 静态链接宏
if(MSVC)
    target_compile_definitions(btc_core PUBLIC
        SPDLOG_COMPILED_LIB
        ROCKSDB_STATIC_LIB
        AWS_STATIC
        CURL_STATICLIB
    )
    # CUDA UTF-8 支持
    target_compile_options(btc_core PRIVATE 
        $<$<COMPILE_LANGUAGE:CUDA>:-Xcompiler=/utf-8>
    )
    # 压制 fmt 库的警告
    target_compile_definitions(btc_core PRIVATE 
        $<$<COMPILE_LANGUAGE:CUDA>:FMT_UNICODE=0> 
    )
    # Windows 基础系统库
    target_link_libraries(btc_core PUBLIC Shlwapi.lib Rpcrt4.lib)
endif()

# 链接依赖
target_link_libraries(btc_core PUBLIC 
    RocksDB::rocksdb
    leveldb::leveldb
    spdlog::spdlog 
    fmt::fmt 
    tomlplusplus::tomlplusplus 
    nlohmann_json::nlohmann_json
    CURL::libcurl
    aws-cpp-sdk-s3 
    aws-cpp-sdk-core
)

# Windows GUI 依赖链接
if(WIN32 AND ENABLE_GUI)
    # imgui::imgui 是 vcpkg 提供的目标，包含 dx11/win32 backend 实现
    target_link_libraries(btc_core PUBLIC imgui::imgui)
    
    # 链接 DirectX 和 Windows 系统库
    target_link_libraries(btc_core PUBLIC 
        d3d11.lib 
        d3dcompiler.lib 
        dwmapi.lib 
        wtsapi32.lib
    )
endif()

# --- CLI Executable: btc_miner ---
# 传统的命令行入口，适用于 Linux 服务器或 Windows 调试
add_executable(btc_miner main.cpp)
target_link_libraries(btc_miner PRIVATE btc_core CLI11::CLI11)

if(USE_CUDA)
    set_target_properties(btc_miner PROPERTIES CUDA_RESOLVE_DEVICE_SYMBOLS ON)
endif()

# MSVC 额外配置
if(MSVC)
    target_compile_definitions(btc_miner PUBLIC
        SPDLOG_COMPILED_LIB
        ROCKSDB_STATIC_LIB
        AWS_STATIC
        CURL_STATICLIB
    )
    target_compile_options(btc_miner PRIVATE 
        $<$<COMPILE_LANGUAGE:CUDA>:-Xcompiler=/utf-8>
    )
    target_compile_definitions(btc_miner PRIVATE 
        $<$<COMPILE_LANGUAGE:CUDA>:FMT_UNICODE=0> # 或根据需要设为 1
    )

    # 链接 Win32 基础库
    target_link_libraries(btc_miner PUBLIC Shlwapi.lib Rpcrt4.lib)
endif()

# --- GUI Executable: btc_miner_gui ---
# 仅在 Windows 且 ENABLE_GUI 开启时构建
if(WIN32 AND ENABLE_GUI)
    add_executable(btc_miner_gui WIN32 main_gui.cpp) # 注意：这里只包含 GUI 特有源文件，核心逻辑在 btc_core
    
    # 链接核心库 (包含了所有业务逻辑)
    target_link_libraries(btc_miner_gui PRIVATE btc_core)
    
    # 链接 GUI 依赖
    target_link_libraries(btc_miner_gui PRIVATE imgui::imgui)
    target_link_libraries(btc_miner_gui PRIVATE 
        d3d11.lib 
        d3dcompiler.lib 
        dwmapi.lib 
        wtsapi32.lib
    )
    
    if(USE_CUDA)
        set_target_properties(btc_miner_gui PROPERTIES CUDA_RESOLVE_DEVICE_SYMBOLS ON)
    endif()
    
    # MSVC Resources (Optional: Icon)
    # target_sources(btc_miner_gui PRIVATE resources/app.rc)
    
    # Copy config example to bin
    # add_custom_command(TARGET btc_miner_gui POST_BUILD
    #     COMMAND ${CMAKE_COMMAND} -E copy_if_different
    #     ${CMAKE_SOURCE_DIR}/config.example.toml
    #     ${CMAKE_RUNTIME_OUTPUT_DIRECTORY}/config.toml
    # )
endif()

# --- Executable: Analyzer ---
# Analyzer 工具现在默认包含 Modern ETL，Legacy 逻辑根据 ENABLE_LEGACY_ETL 决定
add_executable(btc_analyzer btc_analyzer.cpp)
target_link_libraries(btc_analyzer PRIVATE btc_core CLI11::CLI11)

/**
 * @file Base.h
 * @brief 项目基础宏定义与环境检测
 * @details 
 * 1. 检测 CUDA 环境并定义 `HOST_DEVICE` 等修饰符。
 * 2. 提供跨平台的包含文件和基础工具宏。
 * 3. 定义全局功能开关。
 */

#pragma once
#include "common/LoggerDual.h"

// ==========================================
// 1. CUDA / C++ 环境检测与宏定义
// ==========================================
#ifdef USE_CUDA
#include <cuda_runtime.h>
#include <device_launch_parameters.h>

// 允许函数同时在 Host 和 Device 端编译
#define HOST_DEVICE __host__ __device__
#define DEVICE __device__
#define GLOBAL __global__
#define HOST __host__
#define CONSTANT __constant__

// 强制内联宏 (NVCC)
#define FORCE_INLINE __forceinline__
#else
// 纯 CPU 模式下的回退定义
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#define HOST_DEVICE
#define DEVICE
#define GLOBAL
#define HOST
#define CONSTANT
#define FORCE_INLINE inline
#endif

// ==========================================
// 2. 通用工具宏
// ==========================================
#ifndef MAX
#define MAX(a, b) ((a) > (b) ? (a) : (b))
#endif

#ifndef MIN
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#endif

// ==========================================
// 3. 功能开关 (Feature Flags)
// ==========================================

// 启用 SegWit 地址派生支持 (P2WPKH)
#define BTC_GEN_SEGWIT 1

// 启用 Taproot 地址派生支持 (P2TR)
// 目前主要用于研究，生产环境视情况开启
#define BTC_GEN_TAPROOT 0

/**
 * @brief 跨平台循环展开宏 (Industrial Grade)
 * @details 
 * 1. 在 CUDA 编译时 (NVCC)，调用 GPU 特有的 unroll。
 * 2. 在 Clang (macOS) 编译时，调用 Clang 的 unroll。
 * 3. 在 GCC (Linux) 编译时，调用 GCC 8+ 引入的 unroll。
 * 4. 在 MSVC (Windows) 下保持静默，避免警告。
 */
#if defined(__CUDA_ARCH__)
    // CUDA NVCC 编译器 (全平台一致)
    #define LOOP_UNROLL _Pragma("unroll")
#elif defined(__clang__)
    // macOS 或 Linux 下的 Clang 编译器
    #define LOOP_UNROLL _Pragma("unroll")
#elif defined(__GNUC__)
    // Linux 下的 GCC
    #define LOOP_UNROLL _Pragma("unroll")
#else
    // Windows MSVC 或其他不支持的编译器
    #define LOOP_UNROLL 
#endif

// ==========================================
// 4. 日志适配
// ==========================================
// 新的日志系统位于 common/LoggerDual.h，此处不再定义 LOG 宏
// 包含 Base.h 的文件通常也会需要 LoggerDual.h，但在头文件中尽量减少 include
// 建议在 .cpp/.cu 文件中按需 include "common/LoggerDual.h"
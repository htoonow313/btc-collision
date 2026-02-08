/**
 * @file launcher.h
 * @brief GPU Kernel 启动器接口
 * @details 定义了 Host 端调用 GPU 计算内核的接口，以及设备资源的初始化。
 *
 * @author htoonow
 */

#pragma once
#include <vector>

#include "common/Types.h"
#include "data/BloomFilter.cuh"
#include "pipeline/EntropyPool.h"

/**
 * @brief 初始化设备资源
 * @details 包含：
 * 1. 拷贝 BIP39 单词表到显存
 * 2. 初始化 Secp256k1 预计算表
 * 3. 设置 CUDA 栈大小限制
 */
void init_device();

/**
 * @brief 核心 Kernel 启动器 (Batch 模式)
 * @details 
 * 将 CPU 准备好的 EntropyBatch 发送到 GPU，启动计算内核。
 * 
 * @param batch 熵任务批次
 * @param bloom_params 布隆过滤器参数 (GPU 内存指针)
 * @param results_out [out] 命中结果集合
 * @param output [out/debug] 调试用，回传第一个钱包的地址数据
 * @return size_t 实际计算的钱包数量
 */
size_t launch_compute_kernel_batch(const btc::pipeline::EntropyBatch& batch,
                                   const btc::data::BloomDeviceParams& bloom_params,
                                   std::vector<KernelHit>& results_out, WalletKernelOutput& output);
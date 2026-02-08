/**
 * @file BloomFilter.cuh
 * @brief GPU 友好的布隆过滤器实现
 * @details
 * 包含两个部分：
 * 1. BloomFilter (Host Class): 负责参数计算、内存管理、文件序列化/反序列化。
 * 2. BloomDeviceParams (Device Struct): 轻量级 POD 结构，用于传入 CUDA Kernel 执行查询。
 *
 * @author htoonow
 */

#pragma once
#include <cmath>
#include <fstream>
#include <string>
#include <vector>

#include "common/Base.h"
#include "common/LoggerDual.h"

namespace btc::data {

/**
 * @brief GPU 端查询参数包 (POD 类型)
 * @details 这是一个轻量级结构，专为传值 (Pass-by-value) 到 CUDA Kernel 设计。
 *          包含了核心的布隆过滤器查询逻辑，不拥有内存所有权。
 */
struct BloomDeviceParams {
    uint64_t* bits;     ///< 位图数据指针 (Global Memory)
    size_t total_bits;  ///< 总位数 (m)
    int k;              ///< 哈希函数数量 (k)
    bool enabled;       ///< 过滤器开关

    /**
     * @brief 核心查询逻辑 (HOST_DEVICE 兼容)
     * @details 使用 Double Hashing 技术模拟 k 个哈希函数：
     *          g_i(x) = (h1(x) + i * h2(x)) mod m
     * 
     * @param hash160 输入的 20字节 Hash160
     * @return true 可能存在 (Maybe Present)
     * @return false 肯定不存在 (Definitely Not Present)
     */
    HOST_DEVICE bool query(const uint8_t* hash160) const {
        if (!enabled || !bits) {
            return false;
        }

        // [一致性关键] 手动解包 Hash160 (前16字节) 为两个 64位 整数
        // 这种写法确保了无论是在 Host 还是 Device，无论机器大小端，
        // 解析出的 h1/h2 都是一致的 Little-Endian 整数值。
        uint64_t h1 = ((uint64_t)hash160[0]) | ((uint64_t)hash160[1] << 8) | ((uint64_t)hash160[2] << 16) |
                      ((uint64_t)hash160[3] << 24) | ((uint64_t)hash160[4] << 32) | ((uint64_t)hash160[5] << 40) |
                      ((uint64_t)hash160[6] << 48) | ((uint64_t)hash160[7] << 56);

        uint64_t h2 = ((uint64_t)hash160[8]) | ((uint64_t)hash160[9] << 8) | ((uint64_t)hash160[10] << 16) |
                      ((uint64_t)hash160[11] << 24) | ((uint64_t)hash160[12] << 32) | ((uint64_t)hash160[13] << 40) |
                      ((uint64_t)hash160[14] << 48) | ((uint64_t)hash160[15] << 56);

        // Double Hashing 探测循环
        for (int i = 0; i < k; ++i) {
            // 计算第 i 个哈希位置
            uint64_t combined = h1 + i * h2;
            size_t bit_idx = combined % total_bits;

            // 检查位状态
            // bits[] 是 uint64_t 数组，需定位到具体的 word 和 bit
            uint64_t word = bits[bit_idx / 64];
            if (!((word >> (bit_idx % 64)) & 1ULL)) {
                return false;  // 只要有一位为 0，则肯定不存在
            }
        }
        return true;  // 所有位都为 1，可能存在
    }
};

/**
 * @brief 布隆过滤器宿主类 (Host Side)
 * @details 负责在 Host 端构建位图、管理显存同步以及文件持久化。
 */
class BloomFilter {
public:
    /**
     * @brief 构造函数
     * @param expected_items 预计插入的元素数量 (n)
     * @param false_positive_rate 容忍的误报率 (p)
     */
    BloomFilter(size_t expected_items, double false_positive_rate) {
        // 计算最佳位图大小 (m) 和 哈希函数数量 (k)
        // m = - (n * ln(p)) / (ln(2)^2)
        // k = (m / n) * ln(2)

        double n = (double)expected_items;
        double p = false_positive_rate;

        // 计算 m (bits)
        size_t m = (size_t)ceil((n * ::log(p)) / ::log(1.0 / (pow(2.0, ::log(2.0)))));

        // 计算 k
        k_ = (int)::round((double)m / n * ::log(2.0));
        if (k_ < 1) {
            k_ = 1;
        }

        // 向上取整到 64 的倍数 (方便 uint64_t 存储)
        size_t num_u64 = (m + 63) / 64;
        bits_bytes_ = num_u64 * 8;

        h_bits_.resize(num_u64, 0);

        LOG_INFO("BloomFilter Init: Items=%zu, Rate=%f, Size=%.2fMB, HashFuncs=%d", expected_items, p,
                 (double)bits_bytes_ / (1024.0 * 1024.0), k_);
    }

    ~BloomFilter() {
        cleanup_device();
    }

    // --- Host Functions ---

    /**
     * @brief 插入元素 (Host 端构建)
     * @param hash160 20字节的 Hash160 数据
     */
    void insert(const uint8_t* hash160) {
        // [一致性关键] 使用与 BloomDeviceParams::query 完全相同的解包逻辑
        uint64_t h1 = ((uint64_t)hash160[0]) | ((uint64_t)hash160[1] << 8) | ((uint64_t)hash160[2] << 16) |
                      ((uint64_t)hash160[3] << 24) | ((uint64_t)hash160[4] << 32) | ((uint64_t)hash160[5] << 40) |
                      ((uint64_t)hash160[6] << 48) | ((uint64_t)hash160[7] << 56);

        uint64_t h2 = ((uint64_t)hash160[8]) | ((uint64_t)hash160[9] << 8) | ((uint64_t)hash160[10] << 16) |
                      ((uint64_t)hash160[11] << 24) | ((uint64_t)hash160[12] << 32) | ((uint64_t)hash160[13] << 40) |
                      ((uint64_t)hash160[14] << 48) | ((uint64_t)hash160[15] << 56);

        size_t total_bits = h_bits_.size() * 64;

        for (int i = 0; i < k_; ++i) {
            uint64_t combined = h1 + i * h2;
            size_t bit_idx = combined % total_bits;

            // 设置位 (OR 操作)
            h_bits_[bit_idx / 64] |= (1ULL << (bit_idx % 64));
        }
    }

    /**
     * @brief Host 端查询接口
     * @details 主要用于单元测试验证 insert 逻辑的一致性。
     */
    bool query_host(const uint8_t* hash160) const {
        // 复用 Device Params 的逻辑，但在 Host 端执行
        // 这种"自举"验证确保了 Host/Device 逻辑一致
        auto params = get_device_params();
        return params.query(hash160);
    }

    /**
     * @brief 序列化到文件
     * @details 格式: Version(4B) + K(4B) + SizeBytes(8B) + Data(...)
     */
    bool save_to_file(const std::string& path) {
        std::ofstream ofs(path, std::ios::binary);
        if (!ofs) {
            return false;
        }

        // Header: Version(1) + K(4) + SizeBytes(8)
        uint32_t ver = 1;
        uint32_t k_val = (uint32_t)k_;
        uint64_t sz = bits_bytes_;

        ofs.write((char*)&ver, 4);
        ofs.write((char*)&k_val, 4);
        ofs.write((char*)&sz, 8);

        // 写入位图数据
        ofs.write((char*)h_bits_.data(), bits_bytes_);
        return true;
    }

    /**
     * @brief 从文件加载
     */
    bool load_from_file(const std::string& path) {
        std::ifstream ifs(path, std::ios::binary);
        if (!ifs) {
            return false;
        }

        uint32_t ver, k_val;
        uint64_t sz;

        ifs.read((char*)&ver, 4);
        ifs.read((char*)&k_val, 4);
        ifs.read((char*)&sz, 8);

        if (ver != 1) {
            LOG_ERROR("BloomFilter version mismatch. Expected 1, got %u", ver);
            return false;
        }

        k_ = k_val;
        bits_bytes_ = sz;
        h_bits_.resize(sz / 8);  // sz is bytes, vector is uint64

        ifs.read((char*)h_bits_.data(), sz);
        LOG_INFO("BloomFilter Loaded: Size=%.2fMB, HashFuncs=%d", (double)sz / (1024 * 1024), k_);
        return true;
    }

    // --- Device Functions ---

    /**
     * @brief 上传数据到 GPU
     */
    void to_device() {
#ifdef USE_CUDA
        if (d_bits_) {
            cleanup_device();
        }
        cudaError_t err = cudaMalloc(&d_bits_, bits_bytes_);
        if (err != cudaSuccess) {
            LOG_ERROR("CUDA Malloc failed for BloomFilter: %s", cudaGetErrorString(err));
            return;
        }
        cudaMemcpy(d_bits_, h_bits_.data(), bits_bytes_, cudaMemcpyHostToDevice);
#endif
    }

    /**
     * @brief 释放 GPU 资源
     */
    void cleanup_device() {
#ifdef USE_CUDA
        if (d_bits_) {
            cudaFree(d_bits_);
            d_bits_ = nullptr;
        }
#endif
    }

    /**
     * @brief 获取 GPU 参数包
     * @details 在 CPU 模式下，bits 指针指向 Host 内存以支持模拟运行。
     */
    BloomDeviceParams get_device_params() const {
        uint64_t* ptr = d_bits_;
#ifndef USE_CUDA
        // 在 CPU 模式下，直接指向 Host 内存，以便测试能运行 Kernel 逻辑
        ptr = (uint64_t*)h_bits_.data();
#endif
        // 安全检查：如果 CUDA 模式下未 upload 且 h_bits 有数据，可能存在逻辑错误
        // 但为了防止 nullptr crash，这里不抛出异常
        if (ptr == nullptr && !h_bits_.empty() && bits_bytes_ > 0) {
            // 仅在非 CUDA 编译或显式未 upload 时可能发生
        }

        return {ptr, h_bits_.size() * 64, k_, (ptr != nullptr)};
    }

private:
    std::vector<uint64_t> h_bits_;  ///< Host 端位图数据
    uint64_t* d_bits_ = nullptr;    ///< Device 端位图指针
    size_t bits_bytes_ = 0;         ///< 位图总字节数
    int k_ = 0;                     ///< 哈希函数数量
};

}  // namespace btc::data
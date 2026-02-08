/**
 * @file launcher.cu
 * @brief GPU 计算内核与启动逻辑
 * @details
 * 包含了核心的 CUDA Kernel:
 * - 熵生成 (Base + ThreadIdx)
 * - Mnemonic -> Seed -> Master Key -> Child Key -> Address
 * - 布隆过滤器并行查询
 */

#include <cstdio>

#include "bip/hd_wallet.h"
#include "bip/wordlist.h"
#include "common/Base.h"
#include "common/LoggerDual.h"
#include "common/PtxOps.cuh"
#include "crypto/secp256k1.h"
#include "crypto/sha256.h"
#include "device/launcher.h"

// 调试用：指定某个钱包索引打印详细信息
#define DEBUG_WALLET_IDX 3

// --- Device Globals ---
#define MAX_HITS_PER_BATCH 1024

// Host端缓存 (用于初始化 Device 内存)
static std::vector<char> h_wordlist_flat;

#ifdef USE_CUDA
// Device 端全局变量
DEVICE uint32_t d_hit_count = 0;              ///< 命中计数器 (Atomic)
DEVICE KernelHit d_hits[MAX_HITS_PER_BATCH];  ///< 结果缓冲区
static char* d_wordlist_flat = nullptr;       ///< 显存单词表指针
#else
// CPU 模拟全局变量
static uint32_t h_hit_count = 0;
static std::vector<KernelHit> h_hits(MAX_HITS_PER_BATCH);
#endif

// --- Functor Definition ---

/**
 * @brief 结果验证算子 (Functor)
 * @details 封装了 BloomFilter 的查询逻辑和结果写入逻辑。
 *          作为模板参数传递给 HDWallet，实现回调机制。
 */
struct BloomCheckFunctor {
    btc::data::BloomDeviceParams bloom;  // 布隆参数 (包含 bits 指针)
    uint32_t wallet_idx;                 // 当前线程处理的钱包索引

    // 结果写入接口 (Device or Host pointers)
    uint32_t* hit_count_ptr;
    KernelHit* hits_ptr;

    /**
     * @brief 运算符重载，由 HDWallet::derive_batch_single_type 调用
     * @param hash160 生成的地址 Hash160 (20 bytes)
     * @param addr_idx 地址在钱包中的索引 (0-99)
     * @param type 地址类型 (P2PKH/Segwit/Taproot)
     */
    HOST_DEVICE void operator()(const uint8_t* hash160, int addr_idx, int type) const {
        // [DEBUG] 打印第一个钱包的第一个地址 Hash (用于验证派生逻辑)
        if (wallet_idx == DEBUG_WALLET_IDX && addr_idx == 0 && type == BTC_TYPE_P2PKH) {
            LOG_HEX_INFO("P2PKH[0] Hash160: ", hash160, 20);

            bool found = bloom.query(hash160);
            // Device 端无法打印 string format，简化输出
            // LOG_INFO("Bloom Check: %d", found);
        }

        // 1. 快速过滤 (Bloom Filter Query)
        if (!bloom.query(hash160)) {
            return;  // 未命中，直接返回
        }

        // 2. 命中处理 (Atomic Append)
        uint32_t pos = 0;
#ifdef __CUDA_ARCH__
        pos = atomicAdd(hit_count_ptr, 1);
#else
        // CPU 单线程模拟
        pos = *hit_count_ptr;
        (*hit_count_ptr)++;
#endif

        // 3. 记录结果 (写入 Global Memory)
        if (pos < MAX_HITS_PER_BATCH) {
            KernelHit& hit = hits_ptr[pos];
            hit.wallet_idx = wallet_idx;      // 记录这是第几个钱包
            hit.offset = (uint32_t)addr_idx;  // 记录是第几个地址
            hit.type = (uint32_t)type;        // 记录类型

            // 拷贝 Hash160 数据
            LOOP_UNROLL
            for (int i = 0; i < 20; ++i) {
                hit.hash160[i] = hash160[i];
            }
        }
    }
};

/**
 * @brief 准备单词表 (Flatten)
 */
void prepare_wordlist() {
    size_t total_size = BIP39_WORD_COUNT * BIP39_MAX_WORD_LEN;
    h_wordlist_flat.resize(total_size);

    // 将指针数组展平为一维字符数组
    for (int i = 0; i < BIP39_WORD_COUNT; ++i) {
        const char* word = WordlistProvider::get(i);
        char* dest = &h_wordlist_flat[i * BIP39_MAX_WORD_LEN];
        int j = 0;
        while (word[j] != 0 && j < BIP39_MAX_WORD_LEN - 1) {
            dest[j] = word[j];
            j++;
        }
        dest[j] = 0;  // Null terminator
    }

#ifdef USE_CUDA
    if (d_wordlist_flat != nullptr) {
        cudaFree(d_wordlist_flat);
    }
    cudaError_t err = cudaMalloc(&d_wordlist_flat, total_size);
    if (err == cudaSuccess) {
        cudaMemcpy(d_wordlist_flat, h_wordlist_flat.data(), total_size, cudaMemcpyHostToDevice);
    }
#endif
}

/**
 * @brief 应用索引偏移到熵 (Entropy + Index)
 * @details 将 32位 索引加到 256位 熵的低位上 (Big Endian Addition)。
 */
HOST_DEVICE void apply_index_to_entropy(uint8_t* local_entropy, const uint8_t* base_entropy, int entropy_len, int idx) {
    // 拷贝 Base
    LOOP_UNROLL
    for (int i = 0; i < 32; ++i) {
        local_entropy[i] = base_entropy[i];
    }

#ifdef __CUDA_ARCH__
    // GPU: 使用优化过的 add256_be
    if (entropy_len == 32) {
        uint32_t v[8];
        // Load Big Endian Bytes to Registers
        LOOP_UNROLL
        for (int i = 0; i < 8; ++i) {
            const uint8_t* p = &local_entropy[i * 4];
            v[i] = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
        }

        ptx::add256_be(v, (uint32_t)idx);

        // Store back
        LOOP_UNROLL
        for (int i = 0; i < 8; ++i) {
            local_entropy[i * 4 + 0] = (v[i] >> 24) & 0xFF;
            local_entropy[i * 4 + 1] = (v[i] >> 16) & 0xFF;
            local_entropy[i * 4 + 2] = (v[i] >> 8) & 0xFF;
            local_entropy[i * 4 + 3] = v[i] & 0xFF;
        }
    }
#else
    // CPU: 简单的进位加法
    uint32_t carry = idx;
    for (int i = entropy_len - 1; i >= 0 && carry > 0; --i) {
        uint32_t val = local_entropy[i] + (carry & 0xFF);
        local_entropy[i] = (uint8_t)val;
        carry = (val >> 8) + (carry >> 8);  // 进位传递
    }
#endif
}

/**
 * @brief 处理单个钱包的完整流程
 * @details 
 * 1. Entropy Generation
 * 2. BIP39 Mnemonic
 * 3. BIP39 Seed (PBKDF2)
 * 4. BIP32 Master Key
 * 5. BIP44/84/86 Derivation & Check
 */
template <typename ResultFunctor>
HOST_DEVICE void process_single_wallet(const uint8_t* base_entropy_bytes, int idx, int entropy_len,
                                       const char* wordlist_flat, ResultFunctor check_op, WalletKernelOutput* output) {
    // 1. 计算当前线程的熵
    uint8_t my_entropy[32];
    apply_index_to_entropy(my_entropy, base_entropy_bytes, entropy_len, idx);

    // 2. Mnemonic (BIP39)
    char mnemonic_buf[256];
    int mnemonic_len = 0;
    btc::bip::HDWallet::entropy_to_mnemonic(my_entropy, entropy_len, wordlist_flat, mnemonic_buf, mnemonic_len);

    if (idx == DEBUG_WALLET_IDX) {
        // LOG_HEX_INFO("Entropy", my_entropy, entropy_len);
        // LOG_INFO("Mnemonic: %s", mnemonic_buf); // %s works with char* on GPU (modern CUDA)
    }

    // 3. Seed (PBKDF2)
    uint8_t seed[64];
    btc::bip::HDWallet::mnemonic_to_seed(mnemonic_buf, mnemonic_len, seed);

    // 4. Master Key (BIP32)
    uint256_t master_priv, master_chain;
    btc::bip::HDWallet::get_master_key(seed, master_priv, master_chain);

    // 5. 派生并验证 (Inject Functor)
    btc::bip::HDWallet::derive_batch_and_verify(master_priv, master_chain, 100, output, check_op);
}

/**
 * @brief CUDA Kernel 入口
 */
GLOBAL void compute_kernel_range(const uint8_t* base_entropy, int entropy_len, const char* wordlist_flat,
                                 btc::data::BloomDeviceParams bloom, WalletKernelOutput* output, int count) {
    // 构造 Functor
    BloomCheckFunctor functor;
    functor.bloom = bloom;

#if defined(USE_CUDA)
    // GPU Thread Index
    int idx = blockIdx.x * blockDim.x + threadIdx.x;
    if (idx >= count) {
        return;
    }
    // 设置全局变量指针
    functor.hit_count_ptr = &d_hit_count;
    functor.hits_ptr = d_hits;
    functor.wallet_idx = idx;

    process_single_wallet(base_entropy, idx, entropy_len, wordlist_flat, functor, output);
#else
    // CPU Loop
    for (int idx = 0; idx < count; ++idx) {
        functor.wallet_idx = idx;
        functor.hit_count_ptr = &h_hit_count;
        functor.hits_ptr = h_hits.data();
        process_single_wallet(base_entropy, idx, entropy_len, wordlist_flat, functor, output);
    }
#endif
}

void init_device() {
    prepare_wordlist();
    secp256k1::init();  // Upload tables
#ifdef USE_CUDA
    // 增加栈大小以支持 PBKDF2 和 派生中的大数组
    cudaDeviceSetLimit(cudaLimitStackSize, 16384);

    cudaDeviceSynchronize();
    // 检查错误
    cudaError_t err = cudaGetLastError();
    if (err != cudaSuccess) {
        LOG_ERROR("CUDA Init Error: %s", cudaGetErrorString(err));
    }
#endif
}

size_t launch_compute_kernel_batch(const btc::pipeline::EntropyBatch& batch,
                                   const btc::data::BloomDeviceParams& bloom_params,
                                   std::vector<KernelHit>& results_out, WalletKernelOutput& output) {
    LOG_DEBUG("launch_compute_kernel_batch start, batch size: %d", batch.count);
    // 准备熵数据 (Host -> Device copy handled by kernel arg or manual)
    // 这里我们手动 unpack 并 copy
    uint8_t base_bytes[32];
    LOOP_UNROLL
    for (int i = 0; i < 8; ++i) {
        base_bytes[i * 4 + 0] = batch.start_entropy.v[i] >> 24;
        base_bytes[i * 4 + 1] = batch.start_entropy.v[i] >> 16;
        base_bytes[i * 4 + 2] = batch.start_entropy.v[i] >> 8;
        base_bytes[i * 4 + 3] = batch.start_entropy.v[i];
    }

#ifdef USE_CUDA
    // 1. Reset Counter
    uint32_t zero = 0;
    cudaMemcpyToSymbol(d_hit_count, &zero, sizeof(uint32_t));

    // 2. Prep Memory
    uint8_t* d_entropy;
    WalletKernelOutput* d_outputs;  // Debug outputs
    size_t entropy_size = sizeof(base_bytes);
    size_t output_size = sizeof(WalletKernelOutput);

    cudaMalloc(&d_entropy, entropy_size);
    cudaMalloc(&d_outputs, output_size);
    cudaMemcpy(d_entropy, base_bytes, entropy_size, cudaMemcpyHostToDevice);

    // 3. Launch
    int blockSize = 256;
    int gridSize = (batch.count + blockSize - 1) / blockSize;

    compute_kernel_range<<<gridSize, blockSize>>>(d_entropy, batch.entropy_len, d_wordlist_flat, bloom_params,
                                                  d_outputs, batch.count);

    cudaDeviceSynchronize();

    // 4. Read Results
    // Debug info
    cudaMemcpy(&output, d_outputs, output_size, cudaMemcpyDeviceToHost);

    // Hit count
    uint32_t count = 0;
    cudaMemcpyFromSymbol(&count, d_hit_count, sizeof(uint32_t));
    if (count > MAX_HITS_PER_BATCH) {
        count = MAX_HITS_PER_BATCH;
    }
    if (count > 0) {
        results_out.resize(count);
        cudaMemcpyFromSymbol(results_out.data(), d_hits, count * sizeof(KernelHit));
    }

    cudaFree(d_entropy);
    cudaFree(d_outputs);
#else
    // CPU Path
    h_hit_count = 0;
    compute_kernel_range(base_bytes, batch.entropy_len, h_wordlist_flat.data(), bloom_params, &output, batch.count);

    // Collect
    for (uint32_t i = 0; i < h_hit_count; ++i) {
        results_out.push_back(h_hits[i]);
    }
#endif

    // Post-Processing: 还原真实的熵 (Entropy Recovery)
    // Kernel 中只记录了 offset 和 wallet_idx，需要结合 batch.start 计算 absolute entropy
    if (!results_out.empty()) {
        LOG_INFO("Recovering %zu hits...", results_out.size());
        for (auto& hit : results_out) {
            // Actual Entropy = BatchStart + WalletIndex
            hit.seed_entropy = batch.start_entropy.add(hit.wallet_idx);
        }
    }
    LOG_DEBUG("launch_compute_kernel_batch end, batch size: %d", batch.count);
    return results_out.size();
}
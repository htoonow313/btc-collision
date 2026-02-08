/**
 * @file sha256.cu
 * @brief SHA-256 算法实现
 * @details
 * 实现了标准的 FIPS 180-4 SHA-256 算法。
 * 针对 CUDA 架构进行了部分优化（如 byte swap）。
 */

#include <cstring>

#include "crypto/sha256.h"

// --- 常量定义 ---
// SHA-256 常量表 K (前 64 个质数的立方根的小数部分前 32 位)
CONSTANT static const uint32_t K[64] = {
    0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
    0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
    0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
    0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
    0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
    0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
    0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
    0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2};

// 宏：适配 Host/Device 端的常量访问
#define GET_K_PTR() K

// --- 逻辑函数宏 ---
// ROTR: 循环右移
#define ROTR(x, n) (((x) >> (n)) | ((x) << (32 - (n))))
// SHR: 逻辑右移
#define SHR(x, n) ((x) >> (n))

// Ch: 选择函数 (Choose) -> (x & y) ^ (~x & z)
#define Ch(x, y, z) ((x & y) ^ (~x & z))
// Maj: 多数函数 (Majority) -> (x & y) ^ (x & z) ^ (y & z)
#define Maj(x, y, z) ((x & y) ^ (x & z) ^ (y & z))

// Sigma0/1: 消息扩展函数
#define Sigma0(x) (ROTR(x, 2) ^ ROTR(x, 13) ^ ROTR(x, 22))
#define Sigma1(x) (ROTR(x, 6) ^ ROTR(x, 11) ^ ROTR(x, 25))
// sigma0/1: 压缩循环辅助函数
#define sigma0(x) (ROTR(x, 7) ^ ROTR(x, 18) ^ SHR(x, 3))
#define sigma1(x) (ROTR(x, 17) ^ ROTR(x, 19) ^ SHR(x, 10))

// 字节序交换 (Big Endian <-> Little Endian)
HOST_DEVICE FORCE_INLINE uint32_t bswap_32(uint32_t x) {
#ifdef __CUDA_ARCH__
    return __byte_perm(x, 0, 0x0123);  // PTX 高效指令
#else
    return ((x & 0xFF000000) >> 24) | ((x & 0x00FF0000) >> 8) | ((x & 0x0000FF00) << 8) | ((x & 0x000000FF) << 24);
#endif
}

// --- 实现 ---

HOST_DEVICE Sha256::Sha256() {
    init();
}

HOST_DEVICE void Sha256::init() {
    // 初始哈希值 (Initial Hash Value, H0)
    // 取自前 8 个质数的平方根的小数部分前 32 位
    state[0] = 0x6a09e667;
    state[1] = 0xbb67ae85;
    state[2] = 0x3c6ef372;
    state[3] = 0xa54ff53a;
    state[4] = 0x510e527f;
    state[5] = 0x9b05688c;
    state[6] = 0x1f83d9ab;
    state[7] = 0x5be0cd19;
    bitlen[0] = 0;
    bitlen[1] = 0;
}

HOST_DEVICE void Sha256::transform(const uint8_t* block) {
    uint32_t W[64];  // 消息调度表 (Message Schedule)
    uint32_t a, b, c, d, e, f, g, h;
    const uint32_t* k_ptr = GET_K_PTR();

    // 1. 准备 W[0..15] (将输入 Block 转为 Big Endian)
    LOOP_UNROLL
    for (int i = 0; i < 16; ++i) {
        // 安全加载：memcpy + bswap (兼容非对齐内存访问)
        // 手动组装 4 个字节为 1 个 uint32
        uint32_t val;
        const uint8_t* p = block + i * 4;
        val = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
        W[i] = val;
    }

    // 2. 扩展 W[16..63]
    LOOP_UNROLL
    for (int i = 16; i < 64; ++i) {
        W[i] = sigma1(W[i - 2]) + W[i - 7] + sigma0(W[i - 15]) + W[i - 16];
    }

    // 3. 初始化工作变量
    a = state[0];
    b = state[1];
    c = state[2];
    d = state[3];
    e = state[4];
    f = state[5];
    g = state[6];
    h = state[7];

    // 4. 主压缩循环 (64 轮)
    LOOP_UNROLL
    for (int i = 0; i < 64; ++i) {
        uint32_t T1 = h + Sigma1(e) + Ch(e, f, g) + k_ptr[i] + W[i];
        uint32_t T2 = Sigma0(a) + Maj(a, b, c);
        h = g;
        g = f;
        f = e;
        e = d + T1;
        d = c;
        c = b;
        b = a;
        a = T1 + T2;
    }

    // 5. 更新状态向量
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

HOST_DEVICE void Sha256::update(const uint8_t* data, size_t len) {
    size_t index = (size_t)((bitlen[0] >> 3) & 0x3f);  // 当前 buffer 内的偏移量 (mod 64)

    // 更新 bitlen (64位计数器，分两个 32位 存储)
    uint32_t bit_len_lo = (uint32_t)(len << 3);
    uint32_t old_lo = bitlen[0];
    bitlen[0] += bit_len_lo;
    if (bitlen[0] < old_lo) {
        bitlen[1]++;  // 进位
    }
    bitlen[1] += (uint32_t)(len >> 29);

    size_t part_len = 64 - index;
    size_t i = 0;

    // 如果输入足够填满当前 buffer
    if (len >= part_len) {
        for (size_t j = 0; j < part_len; ++j) {
            buffer[index + j] = data[j];
        }
        transform(buffer);
        // 处理后续完整的 64 字节块
        for (i = part_len; i + 64 <= len; i += 64) {
            transform(&data[i]);
        }
        index = 0;
    }

    // 缓存剩余不足 64 字节的数据
    for (; i < len; ++i) {
        buffer[index++] = data[i];
    }
}

HOST_DEVICE void Sha256::final(uint8_t* hash) {
    // 1. 保存长度 (Big Endian)
    uint32_t len_hi = bitlen[1];
    uint32_t len_lo = bitlen[0];

    // 2. 填充 0x80 (1 bit)
    size_t index = (size_t)((bitlen[0] >> 3) & 0x3f);
    buffer[index++] = 0x80;

    // 3. 填充 0x00，直到 buffer 剩余 8 字节用于存放长度
    if (index > 56) {
        while (index < 64) {
            buffer[index++] = 0;
        }
        transform(buffer);
        index = 0;
    }
    while (index < 56) {
        buffer[index++] = 0;
    }

    // 4. 追加 64位 长度 (Big Endian)
    buffer[56] = (len_hi >> 24) & 0xff;
    buffer[57] = (len_hi >> 16) & 0xff;
    buffer[58] = (len_hi >> 8) & 0xff;
    buffer[59] = len_hi & 0xff;
    buffer[60] = (len_lo >> 24) & 0xff;
    buffer[61] = (len_lo >> 16) & 0xff;
    buffer[62] = (len_lo >> 8) & 0xff;
    buffer[63] = len_lo & 0xff;

    transform(buffer);

    // 5. 输出结果 (Big Endian)
    for (int i = 0; i < 8; ++i) {
        hash[i * 4] = (state[i] >> 24) & 0xff;
        hash[i * 4 + 1] = (state[i] >> 16) & 0xff;
        hash[i * 4 + 2] = (state[i] >> 8) & 0xff;
        hash[i * 4 + 3] = state[i] & 0xff;
    }
}

HOST_DEVICE void Sha256::hash(const uint8_t* data, size_t len, uint8_t* out) {
    Sha256 ctx;
    ctx.update(data, len);
    ctx.final(out);
}

HOST_DEVICE void Sha256::double_hash(const uint8_t* data, size_t len, uint8_t* out) {
    uint8_t tmp[32];
    hash(data, len, tmp);
    hash(tmp, 32, out);
}
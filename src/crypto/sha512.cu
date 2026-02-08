/**
 * @file sha512.cu
 * @brief SHA-512 算法实现
 * @details
 * 实现了 FIPS 180-4 定义的 SHA-512。
 * 使用 PTX 汇编指令优化了 64位 循环移位 (ROTR64) 和字节序交换 (BSWAP64)。
 */

#include <cstring>

#include "common/PtxOps.cuh"
#include "crypto/sha512.h"

// --- 宏定义与辅助函数 ---

// 使用 common/PtxOps.cuh 中的硬件加速实现
// 编译器会将其内联，消除函数调用开销
#define ROTR64(x, n) ptx::rotr64(x, n)
#define SHR64(x, n) ptx::shr64(x, n)

// SHA-512 核心逻辑函数 (Ch, Maj, Sigma, sigma)
#define Ch(x, y, z) ((x & y) ^ (~x & z))
#define Maj(x, y, z) ((x & y) ^ (x & z) ^ (y & z))

// 消息扩展函数 (大写的 Sigma 用于压缩循环)
#define Sigma0(x) (ROTR64(x, 28) ^ ROTR64(x, 34) ^ ROTR64(x, 39))
#define Sigma1(x) (ROTR64(x, 14) ^ ROTR64(x, 18) ^ ROTR64(x, 41))

// 消息预处理函数 (小写的 sigma 用于 W 数组扩展)
#define sigma0(x) (ROTR64(x, 1) ^ ROTR64(x, 8) ^ SHR64(x, 7))
#define sigma1(x) (ROTR64(x, 19) ^ ROTR64(x, 61) ^ SHR64(x, 6))

// SHA-512 常量表 K (80个 64位常数)
CONSTANT static const uint64_t K[80] = {
    0x428a2f98d728ae22ULL, 0x7137449123ef65cdULL, 0xb5c0fbcfec4d3b2fULL, 0xe9b5dba58189dbbcULL, 0x3956c25bf348b538ULL,
    0x59f111f1b605d019ULL, 0x923f82a4af194f9bULL, 0xab1c5ed5da6d8118ULL, 0xd807aa98a3030242ULL, 0x12835b0145706fbeULL,
    0x243185be4ee4b28cULL, 0x550c7dc3d5ffb4e2ULL, 0x72be5d74f27b896fULL, 0x80deb1fe3b1696b1ULL, 0x9bdc06a725c71235ULL,
    0xc19bf174cf692694ULL, 0xe49b69c19ef14ad2ULL, 0xefbe4786384f25e3ULL, 0x0fc19dc68b8cd5b5ULL, 0x240ca1cc77ac9c65ULL,
    0x2de92c6f592b0275ULL, 0x4a7484aa6ea6e483ULL, 0x5cb0a9dcbd41fbd4ULL, 0x76f988da831153b5ULL, 0x983e5152ee66dfabULL,
    0xa831c66d2db43210ULL, 0xb00327c898fb213fULL, 0xbf597fc7beef0ee4ULL, 0xc6e00bf33da88fc2ULL, 0xd5a79147930aa725ULL,
    0x06ca6351e003826fULL, 0x142929670a0e6e70ULL, 0x27b70a8546d22ffcULL, 0x2e1b21385c26c926ULL, 0x4d2c6dfc5ac42aedULL,
    0x53380d139d95b3dfULL, 0x650a73548baf63deULL, 0x766a0abb3c77b2a8ULL, 0x81c2c92e47edaee6ULL, 0x92722c851482353bULL,
    0xa2bfe8a14cf10364ULL, 0xa81a664bbc423001ULL, 0xc24b8b70d0f89791ULL, 0xc76c51a30654be30ULL, 0xd192e819d6ef5218ULL,
    0xd69906245565a910ULL, 0xf40e35855771202aULL, 0x106aa07032bbd1b8ULL, 0x19a4c116b8d2d0c8ULL, 0x1e376c085141ab53ULL,
    0x2748774cdf8eeb99ULL, 0x34b0bcb5e19b48a8ULL, 0x391c0cb3c5c95a63ULL, 0x4ed8aa4ae3418acbULL, 0x5b9cca4f7763e373ULL,
    0x682e6ff3d6b2b8a3ULL, 0x748f82ee5defb2fcULL, 0x78a5636f43172f60ULL, 0x84c87814a1f0ab72ULL, 0x8cc702081a6439ecULL,
    0x90befffa23631e28ULL, 0xa4506cebde82bde9ULL, 0xbef9a3f7b2c67915ULL, 0xc67178f2e372532bULL, 0xca273eceea26619cULL,
    0xd186b8c721c0c207ULL, 0xeada7dd6cde0eb1eULL, 0xf57d4f7fee6ed178ULL, 0x06f067aa72176fbaULL, 0x0a637dc5a2c898a6ULL,
    0x113f9804bef90daeULL, 0x1b710b35131c471bULL, 0x28db77f523047d84ULL, 0x32caab7b40c72493ULL, 0x3c9ebe0a15c9bebcULL,
    0x431d67c49c100d4cULL, 0x4cc5d4becb3e42b6ULL, 0x597f299cfc657e2aULL, 0x5fcb6fab3ad6faecULL, 0x6c44198c4a475817ULL};

// 适配常量访问
#ifndef __CUDA_ARCH__
static const uint64_t* get_k_ptr() {
    return K;
}
#else
#define get_k_ptr() K
#endif

// --- 实现 ---

HOST_DEVICE Sha512::Sha512() {
    init();
}

HOST_DEVICE void Sha512::init() {
    count[0] = count[1] = 0;
    // 初始哈希值 (H0, 来自前8个质数的平方根小数部分前64位)
    state[0] = 0x6a09e667f3bcc908ULL;
    state[1] = 0xbb67ae8584caa73bULL;
    state[2] = 0x3c6ef372fe94f82bULL;
    state[3] = 0xa54ff53a5f1d36f1ULL;
    state[4] = 0x510e527fade682d1ULL;
    state[5] = 0x9b05688c2b3e6c1fULL;
    state[6] = 0x1f83d9abfb41bd6bULL;
    state[7] = 0x5be0cd19137e2179ULL;
}

HOST_DEVICE void Sha512::transform(const uint8_t* block) {
    uint64_t W[80];  // 消息调度表
    uint64_t a, b, c, d, e, f, g, h;
    const uint64_t* k_ptr = get_k_ptr();

    // 1. 准备 W[0..15] (Big Endian Load)
    // 使用 ptx::bswap_64 替换原来的手动移位逻辑，编译器会自动识别并生成 prmt 指令
    for (int i = 0; i < 16; ++i) {
        uint64_t val;
#ifdef __CUDA_ARCH__
        // GPU: 强制使用 64位 加载指令 (ld.64) 然后 Bswap
        // 假设 input data 在 Global Memory，现代 GPU 处理 unaligned load 效率较高
        val = ((const uint64_t*)block)[i];
        val = ptx::bswap_64(val);
#else
        // CPU: 安全拷贝并 Bswap，防止未对齐崩溃
        uint64_t temp;
        std::memcpy(&temp, block + i * 8, 8);
        val = ptx::bswap_64(temp);
#endif
        W[i] = val;
    }

    // 2. 扩展 W[16..79]
    LOOP_UNROLL
    for (int i = 16; i < 80; ++i) {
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

    // 4. 主循环 (80 轮)
    LOOP_UNROLL
    for (int i = 0; i < 80; ++i) {
        uint64_t T1 = h + Sigma1(e) + Ch(e, f, g) + k_ptr[i] + W[i];
        uint64_t T2 = Sigma0(a) + Maj(a, b, c);
        h = g;
        g = f;
        f = e;
        e = d + T1;
        d = c;
        c = b;
        b = a;
        a = T1 + T2;
    }

    // 5. 更新状态
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
    state[5] += f;
    state[6] += g;
    state[7] += h;
}

HOST_DEVICE void Sha512::update(const uint8_t* data, size_t len) {
    size_t index = (size_t)((count[0] >> 3) % 128);  // 当前块中的字节偏移
    uint64_t bit_len = (uint64_t)len << 3;

    // 更新总长度计数器
    uint64_t old_count = count[0];
    count[0] += bit_len;
    if (count[0] < old_count) {
        count[1]++;  // 进位
    }
    count[1] += (uint64_t)len >> 61;  // 处理长度本身非常大的情况

    size_t part_len = 128 - index;
    size_t i = 0;

    // 填满当前块
    if (len >= part_len) {
        for (int j = 0; j < part_len; ++j) {
            buffer[index + j] = data[j];
        }
        transform(buffer);
        // 处理完整的 128 字节块
        for (i = part_len; i + 128 <= len; i += 128) {
            transform(&data[i]);
        }
        index = 0;
    }
    // 缓存剩余
    for (; i < len; ++i) {
        buffer[index++] = data[i];
    }
}

HOST_DEVICE void Sha512::final(uint8_t* hash) {
    // 1. 保存长度 (Big Endian)
    uint64_t original_count_l = count[0];
    uint64_t original_count_h = count[1];
    size_t index = (size_t)((count[0] >> 3) % 128);

    // 2. 填充 0x80
    buffer[index++] = 0x80;

    // 3. 填充 0x00，保留最后 16 字节用于存长度
    if (index > 112) {
        while (index < 128) {
            buffer[index++] = 0;
        }
        transform(buffer);
        index = 0;
    }
    while (index < 112) {
        buffer[index++] = 0;
    }

    // 4. 追加长度 (128 bits, Big Endian)
    // High 64 bits
    for (int i = 0; i < 8; ++i) {
        buffer[112 + i] = (original_count_h >> (56 - i * 8)) & 0xFF;
    }
    // Low 64 bits
    for (int i = 0; i < 8; ++i) {
        buffer[120 + i] = (original_count_l >> (56 - i * 8)) & 0xFF;
    }

    transform(buffer);

    // 5. 输出结果 (Big Endian)
    for (int i = 0; i < 8; ++i) {
        uint64_t s = state[i];
        for (int j = 0; j < 8; ++j) {
            hash[i * 8 + j] = (s >> (56 - j * 8)) & 0xFF;
        }
    }
}

HOST_DEVICE void Sha512::hash(const uint8_t* data, size_t len, uint8_t* out) {
    Sha512 ctx;
    ctx.update(data, len);
    ctx.final(out);
}

HOST_DEVICE void Sha512::hmac(const uint8_t* key, size_t key_len, const uint8_t* data, size_t data_len, uint8_t* out) {
    uint8_t k[128];
    uint8_t ipad[128];
    uint8_t opad[128];

    // Key 处理：若超过 Block Size (128)，先 Hash
    if (key_len > 128) {
        Sha512::hash(key, key_len, k);
        key_len = 64;  // SHA-512 输出长度
        for (int i = 64; i < 128; ++i) {
            k[i] = 0;
        }
    } else {
        for (size_t i = 0; i < key_len; ++i) {
            k[i] = key[i];
        }
        for (size_t i = key_len; i < 128; ++i) {
            k[i] = 0;
        }
    }

    // 准备 XOR Pad
    for (int i = 0; i < 128; ++i) {
        ipad[i] = k[i] ^ 0x36;
        opad[i] = k[i] ^ 0x5c;
    }

    // Inner Hash: H(K^ipad || data)
    Sha512 inner;
    inner.update(ipad, 128);
    inner.update(data, data_len);
    uint8_t inner_hash[64];
    inner.final(inner_hash);

    // Outer Hash: H(K^opad || Inner_Hash)
    Sha512 outer;
    outer.update(opad, 128);
    outer.update(inner_hash, 64);
    outer.final(out);
}
/**
 * @file ripemd160.cu
 * @brief RIPEMD-160 算法实现
 * @details
 * 包含复杂的非线性函数和多轮置换表。
 * 针对 CUDA 架构使用了 Constant Memory 优化表查找（如果启用）。
 */

#include <cstring>

#include "crypto/ripemd160.h"

// --- 基础宏定义 ---

// 循环左移
#define ROL(x, n) (((x) << (n)) | ((x) >> (32 - (n))))

// 非线性布尔函数 (Non-linear functions)
#define F(x, y, z) ((x) ^ (y) ^ (z))
#define G(x, y, z) (((x) & (y)) | (~(x) & (z)))
#define H(x, y, z) (((x) | ~(y)) ^ (z))
#define I(x, y, z) (((x) & (z)) | ((y) & ~(z)))
#define J(x, y, z) ((x) ^ ((y) | ~(z)))

// --- 常量表定义 ---
// Device
#ifdef __CUDACC__
// 常数加法表 (用于 5 轮，每轮 16 步)
CONSTANT static const uint32_t d_KL[5] = {0x00000000, 0x5A827999, 0x6ED9EBA1, 0x8F1BBCDC, 0xA953FD4E};
CONSTANT static const uint32_t d_KR[5] = {0x50A28BE6, 0x5C4DD124, 0x6D703EF3, 0x7A6D76E9, 0x00000000};

// 消息块索引置换表 (Selection vectors)
CONSTANT static const uint8_t d_RL[80] = {0,  1, 2,  3, 4,  5,  6, 7,  8, 9,  10, 11, 12, 13, 14, 15, 7,  4,  13, 1,
                                          10, 6, 15, 3, 12, 0,  9, 5,  2, 14, 11, 8,  3,  10, 14, 4,  9,  15, 8,  1,
                                          2,  7, 0,  6, 13, 11, 5, 12, 1, 9,  11, 10, 0,  8,  12, 4,  13, 3,  7,  15,
                                          14, 5, 6,  2, 4,  0,  5, 9,  7, 12, 2,  10, 14, 1,  3,  8,  11, 6,  15, 13};

CONSTANT static const uint8_t d_RR[80] = {5,  14, 7,  0,  9,  2,  11, 4,  13, 6, 15, 8, 1,  10, 3,  12, 6, 11, 3, 7,
                                          0,  13, 5,  10, 14, 15, 8,  12, 4,  9, 1,  2, 15, 5,  1,  3,  7, 14, 6, 9,
                                          11, 8,  12, 2,  10, 0,  4,  13, 8,  6, 4,  1, 3,  11, 15, 0,  5, 12, 2, 13,
                                          9,  7,  10, 14, 12, 15, 10, 4,  1,  5, 8,  7, 6,  2,  13, 14, 0, 3,  9, 11};

// 循环左移量表 (Shift amounts)
CONSTANT static const uint8_t d_SL[80] = {11, 14, 15, 12, 5, 8,  7,  9,  11, 13, 14, 15, 6,  7,  9,  8,  7,  6,  8,  13,
                                          11, 9,  7,  15, 7, 12, 15, 9,  11, 7,  13, 12, 11, 13, 6,  7,  14, 9,  13, 15,
                                          14, 8,  13, 6,  5, 12, 7,  5,  11, 12, 14, 15, 14, 15, 9,  8,  9,  14, 5,  6,
                                          8,  6,  5,  12, 9, 15, 5,  11, 6,  8,  13, 12, 5,  12, 13, 14, 11, 8,  5,  6};

CONSTANT static const uint8_t d_SR[80] = {
    8, 9,  9,  11, 13, 15, 15, 5,  7,  7, 8, 11, 14, 14, 12, 6, 9,  13, 15, 7,  12, 8,  9,  11, 7,  7,  12,
    7, 6,  15, 13, 11, 9,  7,  15, 11, 8, 6, 6,  14, 12, 13, 5, 14, 13, 13, 7,  5,  15, 5,  8,  11, 14, 14,
    6, 14, 6,  9,  12, 9,  12, 5,  15, 8, 8, 5,  12, 9,  12, 5, 14, 6,  8,  13, 6,  5,  15, 13, 11, 11};
#endif
// Host
#ifndef __CUDA_ARCH__
// 常数加法表 (用于 5 轮，每轮 16 步)
static const uint32_t h_KL[5] = {0x00000000, 0x5A827999, 0x6ED9EBA1, 0x8F1BBCDC, 0xA953FD4E};
static const uint32_t h_KR[5] = {0x50A28BE6, 0x5C4DD124, 0x6D703EF3, 0x7A6D76E9, 0x00000000};

// 消息块索引置换表 (Selection vectors)
static const uint8_t h_RL[80] = {0,  1, 2,  3, 4,  5,  6, 7,  8, 9,  10, 11, 12, 13, 14, 15, 7,  4,  13, 1,
                                 10, 6, 15, 3, 12, 0,  9, 5,  2, 14, 11, 8,  3,  10, 14, 4,  9,  15, 8,  1,
                                 2,  7, 0,  6, 13, 11, 5, 12, 1, 9,  11, 10, 0,  8,  12, 4,  13, 3,  7,  15,
                                 14, 5, 6,  2, 4,  0,  5, 9,  7, 12, 2,  10, 14, 1,  3,  8,  11, 6,  15, 13};

static const uint8_t h_RR[80] = {5,  14, 7,  0,  9,  2,  11, 4,  13, 6, 15, 8, 1,  10, 3,  12, 6, 11, 3, 7,
                                 0,  13, 5,  10, 14, 15, 8,  12, 4,  9, 1,  2, 15, 5,  1,  3,  7, 14, 6, 9,
                                 11, 8,  12, 2,  10, 0,  4,  13, 8,  6, 4,  1, 3,  11, 15, 0,  5, 12, 2, 13,
                                 9,  7,  10, 14, 12, 15, 10, 4,  1,  5, 8,  7, 6,  2,  13, 14, 0, 3,  9, 11};

// 循环左移量表 (Shift amounts)
static const uint8_t h_SL[80] = {11, 14, 15, 12, 5, 8,  7,  9,  11, 13, 14, 15, 6,  7,  9,  8,  7,  6,  8,  13,
                                 11, 9,  7,  15, 7, 12, 15, 9,  11, 7,  13, 12, 11, 13, 6,  7,  14, 9,  13, 15,
                                 14, 8,  13, 6,  5, 12, 7,  5,  11, 12, 14, 15, 14, 15, 9,  8,  9,  14, 5,  6,
                                 8,  6,  5,  12, 9, 15, 5,  11, 6,  8,  13, 12, 5,  12, 13, 14, 11, 8,  5,  6};

static const uint8_t h_SR[80] = {8,  9,  9,  11, 13, 15, 15, 5, 7,  7,  8,  11, 14, 14, 12, 6,  9,  13, 15, 7,
                                 12, 8,  9,  11, 7,  7,  12, 7, 6,  15, 13, 11, 9,  7,  15, 11, 8,  6,  6,  14,
                                 12, 13, 5,  14, 13, 13, 7,  5, 15, 5,  8,  11, 14, 14, 6,  14, 6,  9,  12, 9,
                                 12, 5,  15, 8,  8,  5,  12, 9, 12, 5,  14, 6,  8,  13, 6,  5,  15, 13, 11, 11};

#endif

// 访问宏：适配 Host/Device
#ifdef __CUDA_ARCH__
#define GET_KL(i) d_KL[i]
#define GET_KR(i) d_KR[i]
#define GET_RL(i) d_RL[i]
#define GET_RR(i) d_RR[i]
#define GET_SL(i) d_SL[i]
#define GET_SR(i) d_SR[i]
#else
#define GET_KL(i) h_KL[i]
#define GET_KR(i) h_KR[i]
#define GET_RL(i) h_RL[i]
#define GET_RR(i) h_RR[i]
#define GET_SL(i) h_SL[i]
#define GET_SR(i) h_SR[i]
#endif

// --- 实现 ---

HOST_DEVICE Ripemd160::Ripemd160() {
    init();
}

HOST_DEVICE void Ripemd160::init() {
    // 初始状态 IV (Little Endian words)
    state[0] = 0x67452301;
    state[1] = 0xEFCDAB89;
    state[2] = 0x98BADCFE;
    state[3] = 0x10325476;
    state[4] = 0xC3D2E1F0;
    count = 0;  // 字节数
}

HOST_DEVICE void Ripemd160::transform(const uint8_t* block) {
    uint32_t al, bl, cl, dl, el;  // Left line vars
    uint32_t ar, br, cr, dr, er;  // Right line vars
    uint32_t X[16];               // 消息块

    // 1. 加载消息块 (Little Endian)
    // RIPEMD-160 和 MD4/5 类似，使用小端序字。
    // x86 和 NV GPU 都是小端序，但为了对齐安全，使用手动移位。
    LOOP_UNROLL
    for (int i = 0; i < 16; ++i) {
        uint32_t val;
        const uint8_t* p = block + i * 4;
        val = ((uint32_t)p[0]) | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
        X[i] = val;
    }

    // 2. 初始化变量
    al = ar = state[0];
    bl = br = state[1];
    cl = cr = state[2];
    dl = dr = state[3];
    el = er = state[4];

    // 3. 执行循环
    // 5 轮 * 16 步 = 80 步
    // 为了减小代码体积，我们使用循环。
    // 如果追求极致速度，可以完全展开，但 PTX 指令缓存压力大。

    // --- Left Line ---
    for (int i = 0; i < 80; ++i) {
        uint32_t t;
        int round = i / 16;

        // 选择非线性函数
        uint32_t f_val;
        if (round == 0) {
            f_val = F(bl, cl, dl);
        } else if (round == 1) {
            f_val = G(bl, cl, dl);
        } else if (round == 2) {
            f_val = H(bl, cl, dl);
        } else if (round == 3) {
            f_val = I(bl, cl, dl);
        } else {
            f_val = J(bl, cl, dl);
        }

        t = al + f_val + X[GET_RL(i)] + GET_KL(round);
        t = ROL(t, GET_SL(i)) + el;

        al = el;
        el = dl;
        dl = ROL(cl, 10);
        cl = bl;
        bl = t;
    }

    // --- Right Line ---
    for (int i = 0; i < 80; ++i) {
        uint32_t t;
        int round = i / 16;

        // 选择非线性函数 (顺序相反: J, I, H, G, F)
        uint32_t f_val;
        if (round == 0) {
            f_val = J(br, cr, dr);
        } else if (round == 1) {
            f_val = I(br, cr, dr);
        } else if (round == 2) {
            f_val = H(br, cr, dr);
        } else if (round == 3) {
            f_val = G(br, cr, dr);
        } else {
            f_val = F(br, cr, dr);
        }

        t = ar + f_val + X[GET_RR(i)] + GET_KR(round);
        t = ROL(t, GET_SR(i)) + er;

        ar = er;
        er = dr;
        dr = ROL(cr, 10);
        cr = br;
        br = t;
    }

    // 4. 合并结果
    uint32_t t = state[1] + cl + dr;
    state[1] = state[2] + dl + er;
    state[2] = state[3] + el + ar;
    state[3] = state[4] + al + br;
    state[4] = state[0] + bl + cr;
    state[0] = t;
}

HOST_DEVICE void Ripemd160::update(const uint8_t* data, size_t len) {
    size_t index = (size_t)(count % 64);
    count += len;

    size_t part_len = 64 - index;
    size_t i = 0;

    if (len >= part_len) {
        // 填满当前 buffer
        for (int j = 0; j < part_len; ++j) {
            buffer[index + j] = data[j];
        }
        transform(buffer);

        // 处理完整的 64 字节块
        for (i = part_len; i + 64 <= len; i += 64) {
            transform(&data[i]);
        }
        index = 0;
    }

    // 缓存剩余数据
    for (; i < len; ++i) {
        buffer[index++] = data[i];
    }
}

HOST_DEVICE void Ripemd160::final(uint8_t* hash) {
    // Padding 规则: 0x80 ... 0x00 ... Length(64bit LE)

    // 1. 构造长度 (Little Endian, bits)
    uint8_t bits[8];
    uint64_t total_bits = count * 8;

    bits[0] = total_bits & 0xFF;
    bits[1] = (total_bits >> 8) & 0xFF;
    bits[2] = (total_bits >> 16) & 0xFF;
    bits[3] = (total_bits >> 24) & 0xFF;
    bits[4] = (total_bits >> 32) & 0xFF;
    bits[5] = (total_bits >> 40) & 0xFF;
    bits[6] = (total_bits >> 48) & 0xFF;
    bits[7] = (total_bits >> 56) & 0xFF;

    // 2. 填充 0x80
    size_t index = (size_t)(count % 64);
    size_t pad_len = (index < 56) ? (56 - index) : (64 + 56 - index);

    uint8_t pad[64];
    pad[0] = 0x80;
    for (int i = 1; i < 64; ++i) {
        pad[i] = 0;
    }

    update(pad, pad_len);

    // 3. 追加长度
    update(bits, 8);

    // 4. 输出 (Little Endian)
    for (int i = 0; i < 5; ++i) {
        hash[i * 4] = state[i] & 0xFF;
        hash[i * 4 + 1] = (state[i] >> 8) & 0xFF;
        hash[i * 4 + 2] = (state[i] >> 16) & 0xFF;
        hash[i * 4 + 3] = (state[i] >> 24) & 0xFF;
    }
}

HOST_DEVICE void Ripemd160::hash(const uint8_t* data, size_t len, uint8_t* out) {
    Ripemd160 ctx;
    ctx.update(data, len);
    ctx.final(out);
}
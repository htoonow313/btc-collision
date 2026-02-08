/**
 * @file PtxOps.cuh
 * @brief CUDA PTX 内联汇编操作封装
 * @details 
 * 封装了 NVIDIA GPU 的底层 PTX (Parallel Thread Execution) 指令，
 * 用于实现高效的 256 位大数算术运算（加法、减法、位移、字节序交换）。
 * 这些操作在密码学计算（SHA256, Secp256k1）中至关重要。
 *
 * @author htoonow
 */

#pragma once
#include <cstdint>
#if defined(_MSC_VER) && !defined(__CUDA_ARCH__)
#include <stdlib.h>  // MSVC 的 _byteswap_uint64 在这里
#endif

#include "common/Base.h"

namespace ptx {

/**
 * @brief 64位字节序交换 (Byte Swap)
 * @details 将 Little Endian 转为 Big Endian，或反之。
 */
HOST_DEVICE FORCE_INLINE uint64_t bswap_64(uint64_t x) {
#if defined(__CUDA_ARCH__)
    // --- 情况 A: CUDA 显卡端代码 ---
    // 使用 CUDA 的 __byte_perm 指令进行字节重排
    // 0x0123 模式无法直接处理 64位，需拆分为两个 32位 向量处理
    uint2 tmp = *reinterpret_cast<uint2*>(&x);
    uint2 ret;
    // 交换高低 32位，并内部反转
    ret.x = __byte_perm(tmp.y, 0, 0x0123);
    ret.y = __byte_perm(tmp.x, 0, 0x0123);
    return *reinterpret_cast<uint64_t*>(&ret);
#elif defined(_MSC_VER)
    // --- 情况 B: MSVC 编译器 ---
    return _byteswap_uint64(x);

#elif defined(__GNUC__) || defined(__clang__)
    // --- 情况 C: GCC 或 Clang ---
    return __builtin_bswap64(x);

#else
    // --- 情况 D: 通用回退逻辑 ---
    return ((x << 56) & 0xff00000000000000ULL) | ((x << 40) & 0x00ff000000000000ULL) |
           ((x << 24) & 0x0000ff0000000000ULL) | ((x << 8) & 0x000000ff00000000ULL) |
           ((x >> 8) & 0x00000000ff000000ULL) | ((x >> 24) & 0x0000000000ff0000ULL) |
           ((x >> 40) & 0x000000000000ff00ULL) | ((x >> 56) & 0x00000000000000ffULL);
#endif
}

/**
 * @brief 64位循环右移 (Rotate Right)
 * @details 实现了 (x >> n) | (x << (64 - n))
 */
HOST_DEVICE FORCE_INLINE uint64_t rotr64(uint64_t x, uint32_t n) {
#if defined(__CUDA_ARCH__)
    // 使用 CUDA 漏斗移位指令 (Funnel Shift)
    // __funnelshift_r(lo, hi, shift): 将 hi:lo 拼接后右移 shift 位，取低 32 位
    uint2 tmp = *reinterpret_cast<uint2*>(&x);
    uint2 ret;
    if (n < 32) {
        ret.x = __funnelshift_r(tmp.x, tmp.y, n);
        ret.y = __funnelshift_r(tmp.y, tmp.x, n);
    } else {
        ret.x = __funnelshift_r(tmp.y, tmp.x, n);
        ret.y = __funnelshift_r(tmp.x, tmp.y, n);
    }
    return *reinterpret_cast<uint64_t*>(&ret);
#else
    return (x >> n) | (x << (64 - n));
#endif
}

/**
 * @brief 64位逻辑右移
 */
HOST_DEVICE FORCE_INLINE uint64_t shr64(uint64_t x, uint32_t n) {
    return x >> n;
}

/**
 * @brief 256位加法 (r = a + b)
 * @details 使用 PTX 的进位加法链 (add.cc, addc.cc) 实现高精度加法。
 * 
 * @param r [out] 结果 (8个uint32)
 * @param a [in] 加数1
 * @param b [in] 加数2
 * @return uint32_t 最终的进位 (Carry out)
 */
HOST_DEVICE FORCE_INLINE uint32_t add256(uint32_t* r, const uint32_t* a, const uint32_t* b) {
#if defined(__CUDA_ARCH__)
    uint32_t c;  // Carry
    asm volatile(
        "add.cc.u32      %0, %9, %17;\n\t"   // r[0] = a[0] + b[0], set Carry
        "addc.cc.u32     %1, %10, %18;\n\t"  // r[1] = a[1] + b[1] + Carry, set Carry
        "addc.cc.u32     %2, %11, %19;\n\t"
        "addc.cc.u32     %3, %12, %20;\n\t"
        "addc.cc.u32     %4, %13, %21;\n\t"
        "addc.cc.u32     %5, %14, %22;\n\t"
        "addc.cc.u32     %6, %15, %23;\n\t"
        "addc.cc.u32     %7, %16, %24;\n\t"  // r[7] = a[7] + b[7] + Carry, set Carry
        "addc.u32        %8, 0, 0;\n\t"      // c = 0 + 0 + Carry (获取最终进位)
        : "=r"(r[0]), "=r"(r[1]), "=r"(r[2]), "=r"(r[3]), "=r"(r[4]), "=r"(r[5]), "=r"(r[6]), "=r"(r[7]), "=r"(c)
        : "r"(a[0]), "r"(a[1]), "r"(a[2]), "r"(a[3]), "r"(a[4]), "r"(a[5]), "r"(a[6]), "r"(a[7]), "r"(b[0]), "r"(b[1]),
          "r"(b[2]), "r"(b[3]), "r"(b[4]), "r"(b[5]), "r"(b[6]), "r"(b[7]));
    return c;
#else
    // CPU 模拟实现
    uint64_t c_in = 0;
    LOOP_UNROLL
    for (int i = 0; i < 8; ++i) {
        c_in += (uint64_t)a[i] + b[i];
        r[i] = (uint32_t)c_in;
        c_in >>= 32;
    }
    return (uint32_t)c_in;
#endif
}

/**
 * @brief 256位减法 (r = a - b)
 * @details 使用 PTX 的借位减法链 (sub.cc, subc.cc)。
 * 
 * @param r [out] 结果
 * @param a [in] 被减数
 * @param b [in] 减数
 * @return uint32_t 最终的借位 (Borrow out)
 */
HOST_DEVICE FORCE_INLINE uint32_t sub256(uint32_t* r, const uint32_t* a, const uint32_t* b) {
#if defined(__CUDA_ARCH__)
    uint32_t borrow;
    asm volatile(
        "sub.cc.u32      %0, %9, %17;\n\t"   // r[0] = a[0] - b[0]
        "subc.cc.u32     %1, %10, %18;\n\t"  // r[1] = a[1] - b[1] - Borrow
        "subc.cc.u32     %2, %11, %19;\n\t"
        "subc.cc.u32     %3, %12, %20;\n\t"
        "subc.cc.u32     %4, %13, %21;\n\t"
        "subc.cc.u32     %5, %14, %22;\n\t"
        "subc.cc.u32     %6, %15, %23;\n\t"
        "subc.cc.u32     %7, %16, %24;\n\t"
        "subc.u32        %8, 0, 0;\n\t"  // 获取最终借位
        : "=r"(r[0]), "=r"(r[1]), "=r"(r[2]), "=r"(r[3]), "=r"(r[4]), "=r"(r[5]), "=r"(r[6]), "=r"(r[7]), "=r"(borrow)
        : "r"(a[0]), "r"(a[1]), "r"(a[2]), "r"(a[3]), "r"(a[4]), "r"(a[5]), "r"(a[6]), "r"(a[7]), "r"(b[0]), "r"(b[1]),
          "r"(b[2]), "r"(b[3]), "r"(b[4]), "r"(b[5]), "r"(b[6]), "r"(b[7]));
    return borrow & 1;
#else
    uint64_t c = 0;
    LOOP_UNROLL
    for (int i = 0; i < 8; ++i) {
        uint64_t diff = (uint64_t)a[i] - b[i] - c;
        r[i] = (uint32_t)diff;
        c = (diff >> 63) & 1;
    }
    return (uint32_t)c;
#endif
}

/**
 * @brief 256位加法 (Big Endian 布局，加 32位小整数)
 * @details 专门优化用于在 GPU 上对 Big Endian 的 256 位熵进行递增。
 *          val_be[0] 是高位，val_be[7] 是低位。
 */
#if defined(__CUDA_ARCH__)
__device__ __forceinline__ void add256_be(uint32_t* val_be, uint32_t delta) {
    // 这里的 val_be 是 Big Endian，但 PTX add.cc 是处理 Little Endian 的。
    // 因此我们需要从 val_be[7] 开始加，向 val_be[0] 进位。
    asm volatile(
        "add.cc.u32      %7, %7, %8;\n\t"  // 低位加 delta
        "addc.cc.u32     %6, %6, 0;\n\t"   // 进位传递
        "addc.cc.u32     %5, %5, 0;\n\t"
        "addc.cc.u32     %4, %4, 0;\n\t"
        "addc.cc.u32     %3, %3, 0;\n\t"
        "addc.cc.u32     %2, %2, 0;\n\t"
        "addc.cc.u32     %1, %1, 0;\n\t"
        "addc.u32        %0, %0, 0;\n\t"
        : "+r"(val_be[0]), "+r"(val_be[1]), "+r"(val_be[2]), "+r"(val_be[3]), "+r"(val_be[4]), "+r"(val_be[5]),
          "+r"(val_be[6]), "+r"(val_be[7])
        : "r"(delta));
}
#endif

}  // namespace ptx
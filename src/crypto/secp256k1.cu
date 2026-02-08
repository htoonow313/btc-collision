/**
 * @file secp256k1.cu
 * @brief Secp256k1 核心实现
 * @details
 * 包含了有限域算术 (Field Arithmetic) 的实现：
 * - 大数加减乘 (256-bit arithmetic)
 * - 模逆 (Modular Inverse)
 * - 点加 (Point Addition) 和 点倍 (Point Doubling)
 * - 预计算表生成与 GPU 内存管理
 */

#include <cstdio>
#include <cstring>
#include <vector>

#include "common/LoggerDual.h"  // [Refactor] 替换 printf
#include "common/PtxOps.cuh"
#include "crypto/secp256k1.h"

// --- 曲线参数 ---
// 模数 P = 2^256 - 2^32 - 977
CONSTANT static const uint32_t SECP256K1_P[8] = {0xFFFFFC2F, 0xFFFFFFFE, 0xFFFFFFFF, 0xFFFFFFFF,
                                                 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF};
// 阶数 N = FFFFFFFF FFFFFFFF FFFFFFFF FFFFFFFE BAAEDCE6 AF48A03B BFD25E8C D0364141
CONSTANT static const uint32_t SECP256K1_N[8] = {0xD0364141, 0xBFD25E8C, 0xAF48A03B, 0xBAAEDCE6,
                                                 0xFFFFFFFE, 0xFFFFFFFF, 0xFFFFFFFF, 0xFFFFFFFF};
// 基点 G (x, y)
CONSTANT static const uint32_t SECP256K1_G_X[8] = {0x16F81798, 0x59F2815B, 0x2DCE28D9, 0x029BFCDB,
                                                   0xCE870B07, 0x55A06295, 0xF9DCBBAC, 0x79BE667E};
CONSTANT static const uint32_t SECP256K1_G_Y[8] = {0xFB10D4B8, 0x9C47D08F, 0xA6855419, 0xFD17B448,
                                                   0x0E1108A8, 0x5DA4FBFC, 0x26A3C465, 0x483ADA77};
// 补数 (用于快速取模)
CONSTANT static const uint32_t SECP256K1_COMPLEMENT_P[8] = {977, 1, 0, 0, 0, 0, 0, 0};
CONSTANT static const uint32_t SECP256K1_COMPLEMENT_N[8] = {0x2FC9BEBF, 0x402DA173, 0x50B75FC4, 0x45512319, 1, 0, 0, 0};

// 宏定义：适配常量访问
#define GET_P_PTR() SECP256K1_P
#define GET_N_PTR() SECP256K1_N
#define GET_GX_PTR() SECP256K1_G_X
#define GET_GY_PTR() SECP256K1_G_Y
#define GET_COMP_P_PTR() SECP256K1_COMPLEMENT_P
#define GET_COMP_N_PTR() SECP256K1_COMPLEMENT_N

// GPU 全局变量：预计算表指针
#ifdef USE_CUDA
__device__ SecpAffine* d_precomp_table = nullptr;
#endif
static SecpAffine* h_precomp_table_cpu = nullptr;

HOST_DEVICE FORCE_INLINE uint64_t mul32(uint32_t a, uint32_t b) {
    return (uint64_t)a * b;
}

// 内部使用的 256位整数 (8个uint32)
struct alignas(16) FieldInt {
    uint32_t v[8];
    HOST_DEVICE void set_zero() {
        LOOP_UNROLL
        for (int i = 0; i < 8; i++) {
            v[i] = 0;
        }
    }
    HOST_DEVICE void set_int(uint32_t val) {
        v[0] = val;
        LOOP_UNROLL
        for (int i = 1; i < 8; i++) {
            v[i] = 0;
        }
    }
    // Big Endian 导入
    HOST_DEVICE void import_be(const uint256_t& src) {
        const uint8_t* bytes = (const uint8_t*)src.v;
        LOOP_UNROLL
        for (int i = 0; i < 8; ++i) {
            int offset = 32 - 4 * (i + 1);
            v[i] = ((uint32_t)bytes[offset] << 24) | ((uint32_t)bytes[offset + 1] << 16) |
                   ((uint32_t)bytes[offset + 2] << 8) | ((uint32_t)bytes[offset + 3]);
        }
    }
    // Big Endian 导出
    HOST_DEVICE void export_be(uint8_t* out) const {
        LOOP_UNROLL
        for (int i = 0; i < 8; ++i) {
            uint32_t val = v[7 - i];
            out[i * 4] = (val >> 24) & 0xFF;
            out[i * 4 + 1] = (val >> 16) & 0xFF;
            out[i * 4 + 2] = (val >> 8) & 0xFF;
            out[i * 4 + 3] = val & 0xFF;
        }
    }
};

// 比较: a >= b ?
HOST_DEVICE bool gte(const FieldInt& a, const uint32_t* b) {
    LOOP_UNROLL
    for (int i = 7; i >= 0; --i) {
        if (a.v[i] > b[i]) {
            return true;
        }
        if (a.v[i] < b[i]) {
            return false;
        }
    }
    return true;
}

// 原始加法 (返回进位)
HOST_DEVICE uint32_t add_raw(FieldInt& r, const FieldInt& a, const FieldInt& b) {
    return ptx::add256(r.v, a.v, b.v);
}

// 原始减法 (返回借位)
HOST_DEVICE uint32_t sub_raw(FieldInt& r, const FieldInt& a, const uint32_t* b) {
    return ptx::sub256(r.v, a.v, b);
}

// 模加 (r = (a + b) % P)
HOST_DEVICE void mod_add(FieldInt& r, const FieldInt& a, const FieldInt& b) {
    if (add_raw(r, a, b)) {
        // 溢出，加回补数 (实际上等于减 P，因为 overflow 2^256)
        // 2^256 = P + COMPLEMENT
        FieldInt comp;
        const uint32_t* c_ptr = GET_COMP_P_PTR();
        LOOP_UNROLL
        for (int i = 0; i < 8; i++) {
            comp.v[i] = c_ptr[i];
        }
        add_raw(r, r, comp);
    } else {
        // 未溢出但可能 >= P
        if (gte(r, GET_P_PTR())) {
            sub_raw(r, r, GET_P_PTR());
        }
    }
}

// 模减 (r = (a - b) % P)
HOST_DEVICE void mod_sub(FieldInt& r, const FieldInt& a, const FieldInt& b) {
    if (sub_raw(r, a, b.v)) {
        // 借位，加 P
        FieldInt p_struct;
        const uint32_t* p_ptr = GET_P_PTR();
        LOOP_UNROLL
        for (int i = 0; i < 8; i++) {
            p_struct.v[i] = p_ptr[i];
        }
        add_raw(r, r, p_struct);
    }
}

// 模乘 (r = (a * b) % P)
HOST_DEVICE void mod_mul(FieldInt& r, const FieldInt& a, const FieldInt& b) {
    uint32_t t[16];  // 512 bit intermediate
    for (int i = 0; i < 16; i++) {
        t[i] = 0;
    }

    // 1. 全乘 (Multiplication)
    for (int i = 0; i < 8; ++i) {
        uint64_t c = 0;
        for (int j = 0; j < 8; ++j) {
            uint64_t uv = mul32(a.v[i], b.v[j]) + t[i + j] + c;
            t[i + j] = (uint32_t)uv;
            c = uv >> 32;
        }
        t[i + 8] = (uint32_t)c;
    }

    // 2. 快速归约 (Fast Reduction using P = 2^256 - 2^32 - 977)
    // 利用 P 的特殊形式将高位折叠到低位
    uint32_t s[9];
    uint64_t c = 0;
    for (int i = 0; i < 8; i++) {
        uint64_t v = mul32(t[8 + i], 977) + c;
        s[i] = (uint32_t)v;
        c = v >> 32;
    }
    s[8] = (uint32_t)c;

    // ... (Reduction Logic) ...
    c = 0;
    for (int i = 0; i < 8; i++) {
        uint64_t v = (uint64_t)s[i + 1] + t[8 + i] + c;
        s[i + 1] = (uint32_t)v;
        c = v >> 32;
    }
    uint32_t s_overflow = (uint32_t)c;

    c = 0;
    for (int i = 0; i < 8; i++) {
        uint64_t v = (uint64_t)t[i] + s[i] + c;
        r.v[i] = (uint32_t)v;
        c = v >> 32;
    }

    // Handle final carries and P subtraction
    uint64_t h2 = c + s[8] + ((uint64_t)s_overflow << 32);
    uint64_t term1 = h2 * 977;
    uint64_t term2 = h2;

    c = 0;
    uint64_t v = (uint64_t)r.v[0] + (uint32_t)term1;
    r.v[0] = (uint32_t)v;
    c = v >> 32;
    v = (uint64_t)r.v[1] + (uint32_t)(term1 >> 32) + c;
    r.v[1] = (uint32_t)v;
    c = v >> 32;
    for (int i = 2; i < 8; i++) {
        v = (uint64_t)r.v[i] + c;
        r.v[i] = (uint32_t)v;
        c = v >> 32;
    }

    uint64_t c2 = 0;
    v = (uint64_t)r.v[1] + (uint32_t)term2 + c2;
    r.v[1] = (uint32_t)v;
    c2 = v >> 32;
    v = (uint64_t)r.v[2] + (uint32_t)(term2 >> 32) + c2;
    r.v[2] = (uint32_t)v;
    c2 = v >> 32;
    for (int i = 3; i < 8; i++) {
        v = (uint64_t)r.v[i] + c2;
        r.v[i] = (uint32_t)v;
        c2 = v >> 32;
    }

    uint64_t final_overflow = c + c2;
    if (final_overflow > 0) {
        FieldInt correction;
        correction.set_zero();
        correction.v[0] = (uint32_t)(final_overflow * 977);
        correction.v[1] = (uint32_t)final_overflow;
        mod_add(r, r, correction);
    } else {
        if (gte(r, GET_P_PTR())) {
            sub_raw(r, r, GET_P_PTR());
        }
    }
}

// 模逆 (Fermat's Little Theorem: a^(p-2) = a^-1)
HOST_DEVICE void mod_inv(FieldInt& r, const FieldInt& a) {
    FieldInt base = a;
    r.set_int(1);
    FieldInt exp;
    const uint32_t* p = GET_P_PTR();
    LOOP_UNROLL
    for (int i = 0; i < 8; i++) {
        exp.v[i] = p[i];
    }
    exp.v[0] -= 2;  // P - 2

    // Square-and-Multiply
    for (int i = 255; i >= 0; --i) {
        mod_mul(r, r, r);
        int bit = (exp.v[i / 32] >> (i % 32)) & 1;
        if (bit) {
            mod_mul(r, r, base);
        }
    }
}

struct Point {
    FieldInt x, y, z;
};

// 点倍 (R = 2P)
HOST_DEVICE void point_double(Point& r, const Point& p) {
    FieldInt t1, t2, x2, y2, y4;
    mod_mul(x2, p.x, p.x);
    mod_mul(y2, p.y, p.y);
    mod_mul(y4, y2, y2);
    mod_mul(t1, p.x, y2);
    mod_add(t1, t1, t1);  // 2
    mod_add(t1, t1, t1);  // 4
    mod_add(t2, x2, x2);  // 2
    mod_add(t2, t2, x2);  // 3*x^2
    FieldInt rx, ry, rz;
    mod_mul(rx, t2, t2);
    mod_sub(rx, rx, t1);
    mod_sub(rx, rx, t1);
    FieldInt t3;
    mod_sub(t3, t1, rx);
    mod_mul(ry, t2, t3);
    mod_add(t1, y4, y4);
    mod_add(t1, t1, t1);
    mod_add(t1, t1, t1);  // 8*y^4
    mod_sub(ry, ry, t1);
    mod_mul(rz, p.y, p.z);
    mod_add(rz, rz, rz);
    r.x = rx;
    r.y = ry;
    r.z = rz;
}

// 混合点加 (R = P + Q, Q is affine)
// 用于 Windowed Method 查表相加
HOST_DEVICE void point_add_mixed(Point& r, const Point& p, const uint32_t* gx, const uint32_t* gy) {
    FieldInt qx, qy;
    for (int k = 0; k < 8; k++) {
        qx.v[k] = gx[k];
        qy.v[k] = gy[k];
    }
    // Check for point at infinity (Z=0)
    bool p_inf = true;
    for (int i = 0; i < 8; i++) {
        if (r.z.v[i]) {
            p_inf = false;
        }
    }
    if (p_inf) {
        r.x = qx;
        r.y = qy;
        r.z.set_int(1);
        return;
    }
    FieldInt z1z1, u2, s2;
    mod_mul(z1z1, r.z, r.z);
    mod_mul(u2, qx, z1z1);
    mod_mul(s2, r.z, z1z1);
    mod_mul(s2, s2, qy);
    FieldInt h, rr;
    mod_sub(h, u2, r.x);
    mod_sub(rr, s2, r.y);
    FieldInt hh, hhh, v;
    mod_mul(hh, h, h);
    mod_mul(hhh, hh, h);
    mod_mul(v, r.x, hh);
    FieldInt rx, ry, rz;
    mod_mul(rx, rr, rr);
    mod_sub(rx, rx, hhh);
    mod_sub(rx, rx, v);
    mod_sub(rx, rx, v);
    mod_sub(ry, v, rx);
    mod_mul(ry, ry, rr);
    FieldInt s1hhh;
    mod_mul(s1hhh, r.y, hhh);
    mod_sub(ry, ry, s1hhh);
    mod_mul(rz, r.z, h);
    r.x = rx;
    r.y = ry;
    r.z = rz;
}

namespace secp256k1 {

const int TABLE_WINDOWS = 64;  // 256 bits / 4 bits per window
const int TABLE_ENTRIES = 16;  // 2^4
const size_t TABLE_SIZE_BYTES = TABLE_WINDOWS * TABLE_ENTRIES * sizeof(SecpAffine);

// Host 端生成预计算表
void generate_table_host(SecpAffine* table) {
    const uint32_t* gx_ptr = GET_GX_PTR();
    const uint32_t* gy_ptr = GET_GY_PTR();
    Point base;
    for (int i = 0; i < 8; ++i) {
        base.x.v[i] = gx_ptr[i];
        base.y.v[i] = gy_ptr[i];
    }
    base.z.set_int(1);
    Point win_base = base;

    for (int w = 0; w < TABLE_WINDOWS; ++w) {
        Point p = win_base;
        // 计算 win_base 的 affine coordinates 用于混合加
        FieldInt wb_z_inv, wb_z2, wb_z3, wb_ax, wb_ay;
        mod_inv(wb_z_inv, win_base.z);
        mod_mul(wb_z2, wb_z_inv, wb_z_inv);
        mod_mul(wb_z3, wb_z2, wb_z_inv);
        mod_mul(wb_ax, win_base.x, wb_z2);
        mod_mul(wb_ay, win_base.y, wb_z3);

        for (int val = 1; val < 16; ++val) {
            // Convert current P to Affine and store
            FieldInt z_inv, z2, z3, ax, ay;
            mod_inv(z_inv, p.z);
            mod_mul(z2, z_inv, z_inv);
            mod_mul(z3, z2, z_inv);
            mod_mul(ax, p.x, z2);
            mod_mul(ay, p.y, z3);

            int idx = w * 16 + val;
            for (int k = 0; k < 8; ++k) {
                table[idx].x.v[k] = ax.v[k];
                table[idx].y.v[k] = ay.v[k];
            }

            if (val == 1) {
                point_double(p, p);
            } else {
                point_add_mixed(p, p, wb_ax.v, wb_ay.v);
            }
        }
        // Base ^ 16 for next window
        for (int k = 0; k < 4; ++k) {
            point_double(win_base, win_base);
        }
    }
}

void init() {
    SecpAffine* h_table = new SecpAffine[TABLE_WINDOWS * TABLE_ENTRIES];
    LOG_INFO("[Secp256k1] Generating Precomputed Table (64KB)...");
    generate_table_host(h_table);
    h_precomp_table_cpu = h_table;

#ifdef USE_CUDA
    // Allocate GPU memory for the table pointer
    cudaError_t err = cudaMalloc(&d_precomp_table, TABLE_SIZE_BYTES);
    if (err != cudaSuccess) {
        LOG_ERROR("CUDA Malloc Failed: %s", cudaGetErrorString(err));
        return;
    }
    // Allocate GPU memory for the data
    SecpAffine* dev_data_ptr;
    cudaMalloc(&dev_data_ptr, TABLE_SIZE_BYTES);

    // Copy data
    cudaMemcpy(dev_data_ptr, h_table, TABLE_SIZE_BYTES, cudaMemcpyHostToDevice);

    // Set the pointer in symbol
    cudaMemcpyToSymbol(d_precomp_table, &dev_data_ptr, sizeof(SecpAffine*));
    LOG_INFO("[Secp256k1] Table uploaded to GPU.");
#endif
}

void cleanup() {
    if (h_precomp_table_cpu) {
        delete[] h_precomp_table_cpu;
        h_precomp_table_cpu = nullptr;
    }
}

HOST_DEVICE void generate_public_key(const uint256_t& priv_key, secp256k1_point_t& pub_key) {
    FieldInt k;
    k.import_be(priv_key);
    Point r;
    r.x.set_zero();
    r.y.set_zero();
    r.z.set_zero();

    // 根据环境选择表指针
#ifdef __CUDA_ARCH__
    SecpAffine* table = d_precomp_table;
#else
    SecpAffine* table = h_precomp_table_cpu;
#endif

    // Windowed Scalar Multiplication
    for (int w = 0; w < 64; ++w) {
        int word_idx = w / 8;
        int bit_offset = (w * 4) % 32;
        int nibble = (k.v[word_idx] >> bit_offset) & 0xF;
        if (nibble > 0) {
            int idx = w * 16 + nibble;
            SecpAffine* p = &table[idx];
            point_add_mixed(r, r, p->x.v, p->y.v);
        }
    }

    // Convert to Affine
    FieldInt z_inv, z2, z3, ax, ay;
    mod_inv(z_inv, r.z);
    mod_mul(z2, z_inv, z_inv);
    mod_mul(z3, z2, z_inv);
    mod_mul(ax, r.x, z2);
    mod_mul(ay, r.y, z3);
    ax.export_be((uint8_t*)pub_key.x.v);
    ay.export_be((uint8_t*)pub_key.y.v);
}

HOST_DEVICE void serialize_pubkey_compressed(const secp256k1_point_t& pub, uint8_t* out) {
    uint8_t* y_bytes = (uint8_t*)pub.y.v;
    // 0x02 if Y is even, 0x03 if Y is odd
    out[0] = (y_bytes[31] & 1) ? 0x03 : 0x02;
    uint8_t* x_bytes = (uint8_t*)pub.x.v;
    LOOP_UNROLL
    for (int i = 0; i < 32; i++) {
        out[1 + i] = x_bytes[i];
    }
}

HOST_DEVICE void scalar_add(uint256_t& a, const uint256_t& b) {
    FieldInt fa, fb, r;
    fa.import_be(a);
    fb.import_be(b);
    // (a + b) mod N
    if (add_raw(r, fa, fb)) {
        FieldInt comp;
        const uint32_t* c_ptr = GET_COMP_N_PTR();
        LOOP_UNROLL
        for (int i = 0; i < 8; i++) {
            comp.v[i] = c_ptr[i];
        }
        add_raw(r, r, comp);
    } else if (gte(r, GET_N_PTR())) {
        sub_raw(r, r, GET_N_PTR());
    }
    r.export_be((uint8_t*)a.v);
}

HOST_DEVICE void negate_private_key(uint256_t& key) {
    FieldInt k;
    k.import_be(key);
    FieldInt n_field, res;
    const uint32_t* n_ptr = GET_N_PTR();
    LOOP_UNROLL
    for (int i = 0; i < 8; i++) {
        n_field.v[i] = n_ptr[i];
    }

    // res = N - k
    sub_raw(res, n_field, k.v);
    res.export_be((uint8_t*)key.v);
}

}  // namespace secp256k1
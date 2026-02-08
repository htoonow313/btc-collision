/**
 * @file Utils.cpp
 * @brief ETL 工具函数实现
 * @details 
 * 实现了跨平台内存统计、VarInt 解码以及与 LoggerDual 的集成。
 */

#include "etl/Utils.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <stdexcept>

#include "common/LoggerDual.h"
#include "crypto/sha256.h"

// --- 跨平台头文件处理 ---
#if defined(_WIN32)
    #include <windows.h>
    #include <psapi.h>
    // 告诉链接器链接 Psapi 库
    #pragma comment(lib, "psapi.lib")
#elif defined(__APPLE__)
    #include <mach/mach.h>
#else
    #include <unistd.h>
#endif

namespace btc::utils {

void init_logging(const std::string& log_dir) {
    // 复用 common/LoggerDual.cpp 中的初始化逻辑
    // 默认级别设为 INFO，应用名为 "btc_analyzer"
    InitLoggingDual(log_dir, "btc_analyzer", "info");
    LOG_INFO("ETL Logging Initialized in %s", log_dir.c_str());
}

std::string get_timestamp() {
    auto now = std::chrono::system_clock::now();
    std::time_t t = std::chrono::system_clock::to_time_t(now);
    char buf[32];
    struct tm tm_buf;
#if defined(_WIN32)
    localtime_s(&tm_buf, &t);
#else
    localtime_r(&t, &tm_buf);
#endif
    std::strftime(buf, sizeof(buf), "[%Y-%m-%d %H:%M:%S]", &tm_buf);
    return std::string(buf);
}

std::string to_hex(std::span<const uint8_t> data) {
    static const char* hex_chars = "0123456789abcdef";
    std::string res;
    res.reserve(data.size() * 2);
    for (uint8_t b : data) {
        res.push_back(hex_chars[b >> 4]);
        res.push_back(hex_chars[b & 0x0F]);
    }
    return res;
}

size_t get_memory_usage_rss() {
#if defined(_WIN32)
    // Windows 实现
    PROCESS_MEMORY_COUNTERS_EX pmc;
    if (GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&pmc, sizeof(pmc))) {
        return (size_t)pmc.WorkingSetSize;
    }
#elif defined(__APPLE__)
    // macOS 实现
    struct mach_task_basic_info info;
    mach_msg_type_number_t count = MACH_TASK_BASIC_INFO_COUNT;
    if (task_info(mach_task_self(), MACH_TASK_BASIC_INFO, (task_info_t)&info, &count) == KERN_SUCCESS) {
        return (size_t)info.resident_size;
    }
#else
    // Linux 实现
    long rss_pages = 0;
    std::ifstream stat_stream("/proc/self/stat", std::ios_base::in);
    if (stat_stream.is_open()) {
        std::string dummy;
        for (int i = 0; i < 23; ++i) { stat_stream >> dummy; }
        stat_stream >> rss_pages;
        stat_stream.close();
        return (size_t)rss_pages * sysconf(_SC_PAGESIZE);
    }
#endif
    return 0;
}

// --- UTXOKey Implementation ---

bool UTXOKey::operator==(const UTXOKey& other) const {
    return index == other.index && std::memcmp(hash, other.hash, 32) == 0;
}

std::string UTXOKey::to_db_key() const {
    std::string k;
    k.reserve(37);  // 'u' + 32 + 4
    k.push_back('u');
    k.append(reinterpret_cast<const char*>(hash), 32);
    k.append(reinterpret_cast<const char*>(&index), 4);
    return k;
}

// --- SpanReader Implementation ---

SpanReader::SpanReader(std::span<const uint8_t> data) : data_(data), pos_(0) {
}

size_t SpanReader::remaining() const {
    return data_.size() - pos_;
}
const uint8_t* SpanReader::current_ptr() const {
    return data_.data() + pos_;
}
size_t SpanReader::get_pos() const {
    return pos_;
}

void SpanReader::dump_hex(size_t len) const {
    size_t count = std::min(len, remaining());
    // 使用 LoggerDual 的二进制打印接口
    LOG_HEX_DEBUG("Hex Dump: ", (data_.data() + pos_), count);
}

bool SpanReader::seek_to_magic(uint32_t magic) {
    if (remaining() < 4) {
        return false;
    }
    // 构造字节序列 (Little Endian)
    uint8_t target[4];
    target[0] = static_cast<uint8_t>(magic & 0xFF);
    target[1] = static_cast<uint8_t>((magic >> 8) & 0xFF);
    target[2] = static_cast<uint8_t>((magic >> 16) & 0xFF);
    target[3] = static_cast<uint8_t>((magic >> 24) & 0xFF);

    // 搜索
    auto it = std::search(data_.begin() + pos_, data_.end(), target, target + 4);
    if (it == data_.end()) {
        pos_ = data_.size();
        return false;
    }
    pos_ = std::distance(data_.begin(), it);
    return true;
}

uint8_t SpanReader::peek() const {
    return remaining() > 0 ? data_[pos_] : 0;
}
void SpanReader::skip(size_t n) {
    pos_ = std::min(pos_ + n, data_.size());
}
void SpanReader::reset_pos(const uint8_t* p) {
    pos_ = p - data_.data();
}

std::span<const uint8_t> SpanReader::read_bytes(size_t n) {
    if (remaining() < n) {
        throw std::runtime_error("Buffer underrun");
    }
    auto s = data_.subspan(pos_, n);
    pos_ += n;
    return s;
}

uint64_t SpanReader::read_varint() {
    uint8_t p = read<uint8_t>();
    if (p < 0xFD) {
        return p;
    }
    if (p == 0xFD) {
        return read<uint16_t>();
    }
    if (p == 0xFE) {
        return read<uint32_t>();
    }
    return read<uint64_t>();
}

uint64_t SpanReader::read_varint_and_hash_size(Sha256* ctx) {
    const uint8_t* s = current_ptr();
    uint64_t v = read_varint();
    if (ctx) {
        // 计算刚刚读取的 VarInt 字节部分的哈希
        ctx->update(s, current_ptr() - s);
    }
    return v;
}

}  // namespace btc::utils
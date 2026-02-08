/**
 * @file BitcoinDataFormat.h
 * @brief ETL 导出的二进制文件格式定义
 * @details 
 * 定义了 Miner 和 Analyzer 之间交换数据的紧凑二进制格式。
 * 格式魔数: "BTCANA" + Version(0x01)
 * 
 * 为什么要用自定义二进制?
 * 1. 比 JSON/CSV 体积小 3-5 倍，减少 IO 瓶颈。
 * 2. 避免文本解析开销，支持 mmap 或直接 fread。
 * 3. 强制 Little-Endian 存储，跨平台兼容。
 *
 * @author htoonow
 */

#ifndef BITCOIN_DATA_FORMAT_H
#define BITCOIN_DATA_FORMAT_H

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace btc_export {

// 文件魔数: "BTCANA" + 0x01
static constexpr char MAGIC[] = "BTCANA";
static constexpr uint8_t VERSION = 1;

// 使用 1 字节对齐，确保结构体紧凑且跨编译器一致
#pragma pack(push, 1)

/**
 * @brief 单条地址记录 (定长 80 字节)
 * @details 
 * - address: 64字节，不足补0，C-String 风格。
 * - balance: 8字节，聪 (Satoshis)。
 * - timestamp: 8字节，最后活跃时间戳。
 */
struct Record {
    char address[64];    ///< 地址字符串 (Base58 or Bech32)
    uint64_t balance;    ///< 余额
    uint64_t timestamp;  ///< 最后活跃时间

    Record() : balance(0), timestamp(0) {
        std::memset(address, 0, sizeof(address));
    }

    Record(const std::string& addr, uint64_t bal, uint64_t time) {
        std::memset(address, 0, sizeof(address));
        // 安全拷贝，防止溢出
        std::strncpy(address, addr.c_str(), sizeof(address) - 1);
        balance = bal;
        timestamp = time;
    }
};
#pragma pack(pop)

// 字节序转换辅助 (确保磁盘存储始终为 Little Endian)
inline uint64_t swap_uint64(uint64_t val) {
    if constexpr (std::endian::native == std::endian::big) {
        val = ((val & 0x00000000FFFFFFFFULL) << 32) | ((val & 0xFFFFFFFF00000000ULL) >> 32);
        val = ((val & 0x0000FFFF0000FFFFULL) << 16) | ((val & 0xFFFF0000FFFF0000ULL) >> 16);
        val = ((val & 0x00FF00FF00FF00FFULL) << 8) | ((val & 0xFF00FF00FF00FF00ULL) >> 8);
    }
    return val;
}

/**
 * @brief 二进制写入器
 */
class Writer {
public:
    Writer(const std::string& filename) {
        ofs_.open(filename, std::ios::binary | std::ios::out | std::ios::trunc);
        if (!ofs_.is_open()) {
            throw std::runtime_error("Cannot open file for writing");
        }
        // 写入文件头
        ofs_.write(MAGIC, sizeof(MAGIC) - 1);
        ofs_.write(reinterpret_cast<const char*>(&VERSION), sizeof(VERSION));
    }
    ~Writer() {
        if (ofs_.is_open()) {
            ofs_.close();
        }
    }

    void append(const Record& rec) {
        Record out = rec;
        // 转换为小端序存储
        out.balance = swap_uint64(out.balance);
        out.timestamp = swap_uint64(out.timestamp);
        ofs_.write(reinterpret_cast<const char*>(&out), sizeof(Record));
    }
    void close() {
        ofs_.close();
    }

private:
    std::ofstream ofs_;
};

/**
 * @brief 二进制读取器
 */
class Reader {
public:
    Reader(const std::string& filename) {
        ifs_.open(filename, std::ios::binary);
        if (!ifs_.is_open()) {
            return;
        }

        // 验证文件头
        char magic[6];
        uint8_t ver;
        ifs_.read(magic, 6);
        ifs_.read(reinterpret_cast<char*>(&ver), 1);

        if (std::strncmp(magic, MAGIC, 6) != 0 || ver != VERSION) {
            ifs_.setstate(std::ios::failbit);  // 格式无效
        }
    }

    bool is_open() const {
        return ifs_.is_open() && !ifs_.fail();
    }

    bool next(Record& out_rec) {
        if (!ifs_.read(reinterpret_cast<char*>(&out_rec), sizeof(Record))) {
            return false;  // EOF or Error
        }
        // 转换回主机字节序
        out_rec.balance = swap_uint64(out_rec.balance);
        out_rec.timestamp = swap_uint64(out_rec.timestamp);
        return true;
    }

    void close() {
        ifs_.close();
    }

private:
    std::ifstream ifs_;
};

}  // namespace btc_export
#endif
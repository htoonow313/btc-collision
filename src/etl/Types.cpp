/**
 * @file Types.cpp
 * @brief ETL 数据结构序列化实现
 * @details 采用紧凑的二进制序列化格式以节省 RocksDB 空间。
 */

#include "etl/Types.h"

#include <cstring>

namespace btc {

// --- ProgressState ---

std::string ProgressState::serialize() const {
    std::string buf;
    // 4 + 8 + 4 + 32 = 48 bytes
    buf.resize(48);
    std::memcpy(buf.data(), &file_index, 4);
    std::memcpy(buf.data() + 4, &file_offset, 8);
    std::memcpy(buf.data() + 12, &block_height, 4);
    std::memcpy(buf.data() + 16, last_block_hash.data(), 32);
    return buf;
}

ProgressState ProgressState::deserialize(const std::string& data) {
    ProgressState s;
    if (data.size() < 16) {  // 至少包含基本偏移信息
        return s;
    }
    std::memcpy(&s.file_index, data.data(), 4);
    std::memcpy(&s.file_offset, data.data() + 4, 8);
    std::memcpy(&s.block_height, data.data() + 12, 4);
    if (data.size() >= 48) {
        std::memcpy(s.last_block_hash.data(), data.data() + 16, 32);
    }
    return s;
}

// --- AddressRecord ---

std::string AddressRecord::serialize() const {
    std::string buffer;
    // 8 + 8 + 4 + 1 = 21 bytes
    buffer.resize(21);
    char* ptr = buffer.data();
    std::memcpy(ptr, &balance, 8);
    std::memcpy(ptr + 8, &last_timestamp, 8);
    std::memcpy(ptr + 16, &block_height, 4);
    buffer[20] = is_pruned ? 0x01 : 0x00;
    return buffer;
}

AddressRecord AddressRecord::deserialize(const std::string_view& data) {
    AddressRecord record;
    if (data.size() < 21) {
        return record;
    }
    const char* ptr = data.data();
    std::memcpy(&record.balance, ptr, 8);
    std::memcpy(&record.last_timestamp, ptr + 8, 8);
    std::memcpy(&record.block_height, ptr + 16, 4);
    record.is_pruned = (data[20] == 0x01);
    return record;
}

namespace storage {

// --- UTXORecord ---

std::string UTXORecord::serialize() const {
    std::string buf;
    // Value(8) + Len(1) + Addr(N)
    buf.reserve(9 + address.size());
    buf.append(reinterpret_cast<const char*>(&value), 8);
    // 假设地址长度不超过 255
    buf.push_back(static_cast<uint8_t>(address.size()));
    buf.append(address);
    return buf;
}

std::optional<UTXORecord> UTXORecord::deserialize(const std::string& data) {
    if (data.size() < 9) {
        return std::nullopt;
    }
    UTXORecord rec;
    std::memcpy(&rec.value, data.data(), 8);
    uint8_t len = static_cast<uint8_t>(data[8]);

    // 边界检查
    if (data.size() < static_cast<size_t>(9 + len)) {
        return std::nullopt;
    }
    rec.address.assign(data.data() + 9, len);
    return rec;
}

}  // namespace storage
}  // namespace btc
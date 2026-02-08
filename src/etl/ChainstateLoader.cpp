/**
 * @file ChainstateLoader.cpp
 * @brief Chainstate 解析实现
 */

#include "etl/ChainstateLoader.h"

#include <leveldb/db.h>
#include <leveldb/iterator.h>
#include <leveldb/options.h>
#include <leveldb/slice.h>
#include <leveldb/status.h>

#include <algorithm>
#include <cstring>
#include <iostream>
#include <span>

#include "bip/encoding.h"  // base58_encode_check, bech32_encode
#include "common/LoggerDual.h"
#include "crypto/ripemd160.h"
#include "crypto/sha256.h"  // Hash计算
#include "etl/BitcoinCompression.h"
#include "etl/BitcoinDataFormat.h"
#include "etl/ScriptToAddress.h"

namespace btc::etl {

// 静态停止标志初始化
std::atomic<bool> ChainstateLoader::s_stop_requested{false};

ChainstateLoader::ChainstateLoader(const ChainstateConfig& config) : config_(config) {
}

ChainstateLoader::~ChainstateLoader() {
}

bool ChainstateLoader::load_obfuscate_key() {
    leveldb::Options options;
    options.create_if_missing = false;
    // Chainstate 通常比较大，打开可能需要一点时间

    leveldb::DB* db = nullptr;
    leveldb::Status status = leveldb::DB::Open(options, config_.db_path, &db);

    if (!status.ok()) {
        LOG_ERROR("Failed to open LevelDB at %s: %s", config_.db_path.c_str(), status.ToString().c_str());
        return false;
    }

    // 构造 Key: 0E 00 + "obfuscate_key"
    const char key_bytes[] = {0x0e, 0x00, 'o', 'b', 'f', 'u', 's', 'c', 'a', 't', 'e', '_', 'k', 'e', 'y'};
    leveldb::Slice key_slice(key_bytes, sizeof(key_bytes));

    std::string value;
    status = db->Get(leveldb::ReadOptions(), key_slice, &value);

    if (status.ok()) {
        // Value 格式: len(1 byte) + key_data(N bytes)
        if (value.size() > 1) {
            uint8_t len = static_cast<uint8_t>(value[0]);
            if (value.size() >= 1 + len) {
                obfuscate_key_.assign(value.begin() + 1, value.begin() + 1 + len);
                LOG_INFO("Obfuscate key loaded. Length: %zu", obfuscate_key_.size());
                LOG_HEX_DEBUG("Obfuscate Key: ", obfuscate_key_.data(), obfuscate_key_.size());
            }
        }
    } else if (status.IsNotFound()) {
        LOG_INFO("No obfuscate key found (Unobfuscated DB).");
        obfuscate_key_.clear();
    } else {
        LOG_ERROR("Error reading obfuscate key: %s", status.ToString().c_str());
        delete db;
        return false;
    }

    delete db;
    return true;
}

void ChainstateLoader::xor_decrypt(std::vector<uint8_t>& data) {
    if (obfuscate_key_.empty()) {
        return;
    }

    for (size_t i = 0; i < data.size(); ++i) {
        data[i] ^= obfuscate_key_[i % obfuscate_key_.size()];
    }
}

size_t ChainstateLoader::run_export() {
    // 1. 先读取混淆 Key (需要单独 Open/Close 一次，或者在主 Open 后读取)
    if (!load_obfuscate_key()) {
        return 0;
    }

    // 2. 打开 LevelDB 进行遍历
    leveldb::Options options;
    options.create_if_missing = false;
    options.max_open_files = 64;  // 防止打开文件过多
    // 使用较大的 Read Buffer 提高遍历速度

    leveldb::DB* db = nullptr;
    leveldb::Status status = leveldb::DB::Open(options, config_.db_path, &db);
    if (!status.ok()) {
        LOG_ERROR("Failed to open LevelDB for iteration: %s", status.ToString().c_str());
        return 0;
    }

    // 3. 准备输出文件 (Bin & JSON)
    std::unique_ptr<btc_export::Writer> bin_writer;
    std::unique_ptr<std::ofstream> json_writer;

    // Binary Output
    if (!config_.output_path.empty()) {
        try {
            bin_writer = std::make_unique<btc_export::Writer>(config_.output_path);
        } catch (const std::exception& e) {
            LOG_ERROR("Failed to open binary output: %s", e.what());
            delete db; return 0;
        }
    }

    // JSON Output
    if (!config_.json_output_path.empty()) {
        json_writer = std::make_unique<std::ofstream>(config_.json_output_path);
        if (!json_writer->is_open()) {
            LOG_ERROR("Failed to open JSON output: %s", config_.json_output_path.c_str());
            delete db; return 0;
        }
        *json_writer << "[\n"; // JSON Array Start
    }

    if (!bin_writer && !json_writer) {
        LOG_ERROR("No output format selected (neither --out nor --json).");
        delete db; return 0;
    }

    LOG_INFO("Start iterating Chainstate at %s...", config_.db_path.c_str());
    LOG_INFO("Exporting to %s (MinBalance=%llu)", config_.output_path.c_str(), (unsigned long long)config_.min_balance);

    std::unique_ptr<leveldb::Iterator> it(db->NewIterator(leveldb::ReadOptions()));

    size_t count = 0;
    size_t exported = 0;
    bool first_json_entry = true;

    // Key 'c' 是 0x63
    const char start_key[] = {'c'};
    leveldb::Slice start_slice(start_key, 1);

    for (it->Seek(start_slice); it->Valid() && !s_stop_requested; it->Next()) {
        leveldb::Slice key = it->key();

        // 检查 Key 前缀，只处理 'c' (Coin)
        if (key.size() < 1 || key[0] != 'c') {
            break;  // 已经超出了 'c' 的范围
        }

        // --- Value Parsing ---
        leveldb::Slice value = it->value();
        std::vector<uint8_t> val_bytes(value.data(), value.data() + value.size());

        // 1. 解混淆
        xor_decrypt(val_bytes);

        // 2. 解析
        try {
            std::span<const uint8_t> span(val_bytes.data(), val_bytes.size());

            // Read Code (VarInt) -> Height
            uint64_t code = DecodeVarInt(span);
            // Height = code >> 1;
            // IsCoinbase = code & 1;
            uint64_t height = code >> 1;

            // Read Amount (Compressed)
            uint64_t amount_val = DecodeVarInt(span);
            uint64_t satoshis = DecompressAmount(amount_val);

            // 过滤余额
            if (satoshis < config_.min_balance) {
                continue;
            }

            // Read Script (Compressed)
            std::vector<uint8_t> script = DecompressScript(span);

            // Derive Address
            std::string address = btc::etl::ScriptToAddress(script);

            if (!address.empty()) {
                // 估算时间戳：Genesis + Height * 10min (600s)
                // Genesis (2009-01-03) ~ 1231006505
                uint64_t timestamp = 1231006505ULL + (height * 600);

                // 导出 Binary
                if (bin_writer) {
                    btc_export::Record rec(address, satoshis, timestamp);
                    bin_writer->append(rec);
                }

                // 导出 JSON
                if (json_writer) {
                    if (!first_json_entry) {
                        *json_writer << ",\n";
                    }
                    // 手动拼接 JSON 字符串，比 JSON 库快且节省内存
                    // Format: {"address":"...","balance":123,"ts":123}
                    char json_buf[256];
                    snprintf(json_buf, sizeof(json_buf), 
                        "  {\"address\": \"%s\", \"balance\": %llu, \"height\": %llu, \"ts\": %llu}", 
                        address.c_str(), 
                        (unsigned long long)satoshis, 
                        (unsigned long long)height,
                        (unsigned long long)timestamp
                    );
                    *json_writer << json_buf;
                    first_json_entry = false;
                }

                exported++;
            }

        } catch (const std::exception& e) {
            // 解析失败通常是数据损坏或逻辑错误，跳过该条目
            // LOG_DEBUG("Parse error: %s", e.what());
            continue;
        }

        count++;
        if (count % 1000000 == 0) {
            LOG_INFO("Scanned %zu M entries, Exported %zu M records...", count / 1000000, exported / 1000000);
        }
    }

    // 收尾
    if (bin_writer) bin_writer->close();
    if (json_writer) {
        *json_writer << "\n]\n"; // JSON Array End
        json_writer->close();
    }
    delete db;

    LOG_INFO("Export Chainstate Done. Total Scanned: %zu, Exported: %zu", count, exported);
    return exported;
}

}  // namespace btc::etl
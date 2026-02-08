/**
 * @file BalanceLoader.cpp
 * @brief 余额数据加载器实现
 * @details 实现了高性能的二进制流读取和基于 SAX 的 JSON 解析，支持边读取边构建布隆过滤器。
 */

#include "data/BalanceLoader.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <nlohmann/json.hpp>
#include <vector>

#include "bip/address.h"
#include "common/Config.h"
#include "common/LoggerDual.h"
#include "common/Types.h"
#include "etl/BitcoinDataFormat.h"

// Crypto Helpers
#include "crypto/ripemd160.h"
#include "crypto/sha256.h"

namespace btc::data {

/**
 * @brief 辅助：通用记录处理器
 * @details 对单条地址记录进行解码、过滤、并插入 DB 和 BloomFilter。
 * 
 * @param address 地址字符串
 * @param balance 余额 (聪)
 * @param bf 布隆过滤器指针
 * @param db 余额数据库指针
 * @param buffer 临时缓冲区 (用于存储解码后的 Hash160)
 * @return true 处理成功
 */
static bool process_record_dual(const std::string& address, uint64_t balance, std::shared_ptr<BloomFilter> bf,
                                std::shared_ptr<BalanceDatabase> db, uint8_t* buffer) {
    // 日志级别过低会导致 IO 瓶颈，此处建议仅在 DEBUG 模式开启详细日志
    LOG_DEBUG("balance loader process, addr: %s, balance: %llu, min balance: %llu", address.c_str(),
              (unsigned long long)balance, (unsigned long long)g_config.data.min_balance_sats);

    // 1. 余额阈值过滤
    if (balance < g_config.data.min_balance_sats) {
        LOG_DEBUG("balance loader process ignore with too less balance, addr: %s", address.c_str());
        return false;
    }

    // 2. 地址解码 (Address -> Hash160)
    // 使用 AddressFactory 的统一接口，支持 P2PKH / P2WPKH / P2TR
    if (btc::bip::AddressFactory::decode_addr_to_hash160(address, buffer)) {
        LOG_HEX_DEBUG("balance loader hash160: ", buffer, 20);

        // 3. 插入数据
        if (bf) {
            bf->insert(buffer);
        }
        if (db) {
            db->add(buffer, balance);
        }
        return true;
    }

    LOG_DEBUG("balance loader process ignore with fail decode addr, addr: %s", address.c_str());
    return false;
}

LoadResult BalanceLoader::load_all(const std::string& data_file, const std::string& bloom_cache_file,
                                   size_t estimated_items, double fp_rate) {
    LoadResult result;
    result.bloom_filter = std::make_shared<BloomFilter>(estimated_items, fp_rate);
    result.balance_db = std::make_shared<BalanceDatabase>();

    // 预估大小以减少 realloc 开销
    result.balance_db->reserve(estimated_items);

    // 1. 尝试加载布隆过滤器缓存
    bool bloom_loaded_from_cache = false;
    if (std::filesystem::exists(bloom_cache_file)) {
        LOG_INFO("Loading BloomFilter from cache: %s", bloom_cache_file.c_str());
        if (result.bloom_filter->load_from_file(bloom_cache_file)) {
            bloom_loaded_from_cache = true;
        } else {
            LOG_WARN("Cache invalid, rebuilding...");
        }
    }

    // 2. 加载数据源构建数据库 (可能也需要重建 Bloom)
    if (!std::filesystem::exists(data_file)) {
        LOG_ERROR("Data file not found: %s", data_file.c_str());
        return result;  // Empty result
    }

    std::string ext = std::filesystem::path(data_file).extension().string();
    LOG_INFO("Building DB from source: %s (Bloom Cached: %d)", data_file.c_str(), bloom_loaded_from_cache);

    // 即使 Bloom 已加载，我们仍需调用 process_record_dual 来构建 BalanceDatabase。
    // 重复 insert 到已加载的 BloomFilter 是幂等的，虽然有一点 CPU 浪费，但简化了代码逻辑。
    if (ext == ".json") {
        build_from_json(data_file, result.bloom_filter, result.balance_db);
    } else {
        build_from_bin(data_file, result.bloom_filter, result.balance_db);
    }

    // 3. 排序 DB 以支持二分查找
    result.balance_db->finalize();

    // 4. 如果 Bloom 是新建的，保存缓存
    if (!bloom_loaded_from_cache && !bloom_cache_file.empty()) {
        LOG_INFO("Saving BloomFilter cache to: %s", bloom_cache_file.c_str());
        result.bloom_filter->save_to_file(bloom_cache_file);
    }

    return result;
}

void BalanceLoader::build_from_bin(const std::string& bin_file, std::shared_ptr<BloomFilter> bf,
                                   std::shared_ptr<BalanceDatabase> db) {
    // 使用新封装的 Reader (etl/BitcoinDataFormat.h)
    btc_export::Reader reader(bin_file);
    if (!reader.is_open()) {
        LOG_ERROR("Failed to open binary file or invalid format: %s", bin_file.c_str());
        return;
    }

    btc_export::Record rec;
    size_t total = 0;
    uint8_t buffer[32];  // Hash buffer

    while (reader.next(rec)) {
        // rec.address 是 char array，可能不含 \0，需转换
        std::string addr_str(rec.address, strnlen(rec.address, 64));
        process_record_dual(addr_str, rec.balance, bf, db, buffer);

        total++;
        if (total % 1000000 == 0) {
            LOG_INFO("Bin Scan: %zu items...", total);
        }
    }
    LOG_INFO("Bin Scan Completed: %zu items.", total);
}

void BalanceLoader::build_from_json(const std::string& json_file, std::shared_ptr<BloomFilter> bf,
                                    std::shared_ptr<BalanceDatabase> db) {
    std::ifstream ifs(json_file);
    if (!ifs) {
        LOG_ERROR("Cannot open JSON file: %s", json_file.c_str());
        return;
    }

    // SAX 解析器回调
    class ParserHandler : public nlohmann::json_sax<nlohmann::json> {
    public:
        ParserHandler(std::shared_ptr<BloomFilter> bf, std::shared_ptr<BalanceDatabase> db) : bf_(bf), db_(db) {
        }

        std::string current_key;
        std::string current_addr;
        uint64_t current_bal = 0;
        uint8_t buffer[32];
        size_t total = 0;

        bool key(string_t& val) override {
            current_key = val;
            return true;
        }
        bool string(string_t& val) override {
            if (current_key == "address") {
                current_addr = val;
            }
            return true;
        }
        bool number_unsigned(number_unsigned_t val) override {
            if (current_key == "balance") {
                current_bal = val;
            }
            return true;
        }
        bool number_integer(number_integer_t val) override {
            if (current_key == "balance") {
                current_bal = (uint64_t)val;
            }
            return true;
        }
        bool start_object(std::size_t) override {
            current_addr.clear();
            current_bal = 0;
            return true;
        }
        bool end_object() override {
            if (!current_addr.empty()) {
                process_record_dual(current_addr, current_bal, bf_, db_, buffer);
                total++;
                if (total % 100000 == 0) {
                    LOG_INFO("JSON Scan: %zu items...", total);
                }
            }
            return true;
        }
        // ... (其他 override 返回 true)
        bool null() override {
            return true;
        }
        bool boolean(bool) override {
            return true;
        }
        bool number_float(number_float_t, const string_t&) override {
            return true;
        }
        bool start_array(std::size_t) override {
            return true;
        }
        bool end_array() override {
            return true;
        }
        bool parse_error(std::size_t, const std::string&, const nlohmann::detail::exception&) override {
            return false;
        }
        bool binary(binary_t&) override {
            return true;
        }

    private:
        std::shared_ptr<BloomFilter> bf_;
        std::shared_ptr<BalanceDatabase> db_;
    };

    LOG_INFO("Starting SAX JSON Parse for %s (This may be slow for large files)...", json_file.c_str());

    ParserHandler handler(bf, db);
    if (!nlohmann::json::sax_parse(ifs, &handler)) {
        LOG_ERROR("JSON parsing aborted.");
    } else {
        LOG_INFO("JSON Build Done. Total: %zu", handler.total);
    }
}

}  // namespace btc::data
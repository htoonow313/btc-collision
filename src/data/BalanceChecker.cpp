/**
 * @file BalanceChecker.cpp
 * @brief 余额查询器实现
 * @details 负责地址解码和数据库查询调用。
 */

#include "data/BalanceChecker.h"

#include "bip/address.h"
#include "common/LoggerDual.h"

namespace btc::data {

BalanceChecker::BalanceChecker(std::shared_ptr<BalanceDatabase> db) : db_(db) {
}

BalanceResult BalanceChecker::check(const std::string& target_address) {
    if (!db_) {
        LOG_WARN("BalanceChecker called without DB initialized.");
        return {target_address, 0, false};
    }

    uint8_t hash[20];
    // 使用 AddressFactory 的统一解码逻辑 (Address -> Hash160)
    // 这一步会处理 Base58 / Bech32 / Bech32m 等编码细节
    if (!btc::bip::AddressFactory::decode_addr_to_hash160(target_address, hash)) {
        // 如果地址格式非法，直接返回未找到
        LOG_DEBUG("Invalid address format in checker: %s", target_address.c_str());
        return {target_address, 0, false};
    }

    // 查询内存数据库 (Hash160 -> Balance)
    auto result = db_->query(hash);
    if (result.has_value()) {
        return {target_address, *result, true};
    }

    return {target_address, 0, false};
}

}  // namespace btc::data
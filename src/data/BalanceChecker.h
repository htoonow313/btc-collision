/**
 * @file BalanceChecker.h
 * @brief 余额查询器接口
 * @details 对 BalanceDatabase 的高层封装，提供地址字符串到余额的查询功能。
 *
 * @author htoonow
 */

#pragma once
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "data/BalanceDatabase.h"

namespace btc::data {

struct BalanceResult {
    std::string address;
    uint64_t balance;
    bool found;
};

class BalanceChecker {
public:
    /**
     * @brief 构造函数
     * @param db 指向已初始化的余额数据库的指针
     */
    explicit BalanceChecker(std::shared_ptr<BalanceDatabase> db);

    /**
     * @brief 检查地址余额
     * @details 内部将地址字符串解码为 Hash160，然后以 O(log N) 查询内存数据库。
     * @param target_address 比特币地址字符串
     * @return BalanceResult 查询结果
     */
    BalanceResult check(const std::string& target_address);

private:
    std::shared_ptr<BalanceDatabase> db_;
};

}  // namespace btc::data
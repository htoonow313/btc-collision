/**
 * @file BlockParser.h
 * @brief 比特币区块解析器
 * @details 
 * 负责解析比特币核心 (Bitcoin Core) 存储在 `blocks/blk*.dat` 文件中的原始二进制数据。
 * 功能包括：
 * 1. XOR 解密 (Bitcoin Core 为了防止误报病毒，对落盘数据进行了简单的 XOR 混淆)。
 * 2. 区块头解析 (Header)。
 * 3. 交易解析 (Transactions, Inputs, Outputs)。
 * 4. 地址派生 (Script -> Address)。
 *
 * @author htoonow
 */

#pragma once
#include <array>
#include <span>
#include <string>
#include <vector>

#include "etl/Utils.h"

namespace btc::parser {

/**
 * @brief 解析后的交易结构
 */
struct ParsedTransaction {
    std::array<uint8_t, 32> txid;  ///< 交易哈希 (TxID)

    struct Input {
        std::array<uint8_t, 32> prev_hash;  ///< 引用前向交易的 Hash
        uint32_t prev_index;                ///< 引用前向交易的 Output Index
    };
    std::vector<Input> inputs;

    struct Output {
        uint64_t value;       ///< 金额 (Satoshis)
        std::string address;  ///< 派生出的地址字符串
    };
    std::vector<Output> outputs;
};

/**
 * @brief 解析后的完整区块
 */
struct ParsedBlock {
    std::array<uint8_t, 32> block_hash;
    std::array<uint8_t, 32> prev_hash;
    std::vector<ParsedTransaction> txs;
    uint32_t block_time = 0;
    bool valid = false;
};

class BlockParser {
public:
    /**
     * @brief 解密数据块 (XOR)
     * @details Bitcoin Core 使用文件偏移量相关的 Key 进行异或混淆。
     * @param data 数据缓冲区
     * @param file_offset 数据在文件中的绝对偏移量
     */
    static void decrypt_span(std::span<uint8_t> data, uint64_t file_offset);

    /**
     * @brief 从锁定脚本 (Locking Script) 派生地址
     * @details 支持 P2PKH, P2SH, P2WPKH, P2WSH, P2TR, P2PK。
     */
    static std::string derive_address(std::span<const uint8_t> script);

    /**
     * @brief 解析单个交易
     * @param reader 数据流读取器
     */
    static ParsedTransaction parse_transaction(utils::SpanReader& reader);

    /**
     * @brief 解析完整区块
     * @param data 区块原始数据 (包含 Header)
     * @param file_offset 文件偏移量 (用于解密)
     */
    static ParsedBlock parse_full_block(std::vector<uint8_t> data, uint64_t file_offset);

    /**
     * @brief 仅解析区块头
     * @details 用于快速构建索引。
     * @param data 数据缓冲区 (至少 80 字节)
     * @param file_offset 文件偏移量
     * @param hash [out] 当前区块哈希
     * @param prev [out] 前向区块哈希
     * @return true 解析成功
     */
    static bool parse_header_only(std::span<const uint8_t> data, uint64_t file_offset, std::array<uint8_t, 32>& hash,
                                  std::array<uint8_t, 32>& prev);
};
}  // namespace btc::parser
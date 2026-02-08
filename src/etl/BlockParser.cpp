/**
 * @file BlockParser.cpp
 * @brief 区块解析器实现
 * @details 
 * 实现了比特币协议的序列化格式解析。
 * 移除了 OpenSSL 依赖，使用内部 crypto 库进行 Hash 计算。
 */

#include "etl/BlockParser.h"

#include <algorithm>
#include <cstring>
#include <memory>

#include "bip/encoding.h"  // 通用编码库 (Base58, Bech32)
#include "common/LoggerDual.h"
#include "crypto/ripemd160.h"
#include "crypto/sha256.h"
#include "etl/ScriptToAddress.h"
#include "etl/Utils.h"

namespace btc::parser {

void BlockParser::decrypt_span(std::span<uint8_t> data, uint64_t file_offset) {
    // Bitcoin Core 的异或混淆 Key (参见 blockencap.h)
    static const uint8_t XOR_KEY[] = {0xA4, 0x01, 0x76, 0x50, 0xBF, 0x4D, 0x6F, 0xBE};
    for (size_t i = 0; i < data.size(); ++i) {
        data[i] ^= XOR_KEY[(file_offset + i) % 8];
    }
}

bool BlockParser::parse_header_only(std::span<const uint8_t> data, uint64_t file_offset, std::array<uint8_t, 32>& hash,
                                    std::array<uint8_t, 32>& prev) {
    if (data.size() < 80) {
        return false;
    }
    std::array<uint8_t, 80> header;
    std::memcpy(header.data(), data.data(), 80);

    // 解密 Header
    decrypt_span(header, file_offset);

    // 计算 Block Hash: Double SHA256(Header)
    uint8_t h_bytes[32];
    Sha256::double_hash(header.data(), 80, h_bytes);
    std::memcpy(hash.data(), h_bytes, 32);
    // 比特币 RPC 显示通常为 Little Endian (即反转后的 Hex)，内部存储也是反转的
    // 为了与浏览器一致，通常反转；但为了内部一致性，这里反转为 Big Endian 存储
    std::reverse(hash.begin(), hash.end());

    // 提取 Prev Hash
    std::memcpy(prev.data(), header.data() + 4, 32);
    std::reverse(prev.begin(), prev.end());

    return true;
}

std::string BlockParser::derive_address(std::span<const uint8_t> script) {
    std::string addr = btc::etl::ScriptToAddress(script);
    if (addr.empty()) {
        if (script.empty()) return "empty_script";
        return "unk_" + utils::to_hex(script);
    }
    return addr;
}

ParsedTransaction BlockParser::parse_transaction(utils::SpanReader& reader) {
    ParsedTransaction tx;

    // 初始化 Hash 计算上下文 (用于计算 TxID)
    Sha256 sha_ctx;
    sha_ctx.init();

    // 辅助 lambda: 将读取过的数据喂给 sha_ctx
    auto hash_consumed = [&](const uint8_t* start) {
        sha_ctx.update(start, reader.current_ptr() - start);
    };

    const uint8_t* p_ver = reader.current_ptr();
    reader.skip(4);  // Version
    hash_consumed(p_ver);

    // 检查 SegWit 标志 (Marker 0x00, Flag 0x01)
    bool is_segwit = false;
    if (reader.remaining() >= 2) {
        const uint8_t* p = reader.current_ptr();
        if (p[0] == 0x00 && p[1] == 0x01) {
            reader.skip(2);
            is_segwit = true;
            // SegWit Marker/Flag 不参与 Legacy TxID 计算 (BIP144)
            // 但如果我们需要 Witness TxID，则需要包含。
            // 这里我们只计算 Legacy TxID 用于索引 UTXO。
        }
    }

    // Inputs
    const uint8_t* p_inc = reader.current_ptr();
    uint64_t in_count = reader.read_varint();
    hash_consumed(p_inc);

    tx.inputs.reserve(in_count);
    for (uint64_t i = 0; i < in_count; ++i) {
        ParsedTransaction::Input in;
        const uint8_t* p_prev = reader.current_ptr();

        // Prev Hash
        std::memcpy(in.prev_hash.data(), reader.read_bytes(32).data(), 32);
        std::reverse(in.prev_hash.begin(), in.prev_hash.end());

        // Prev Index
        std::memcpy(&in.prev_index, reader.read_bytes(4).data(), 4);
        hash_consumed(p_prev);

        // Script Sig
        const uint8_t* p_script = reader.current_ptr();
        uint64_t s_len = reader.read_varint();
        reader.skip(s_len);
        hash_consumed(p_script);

        // Sequence
        const uint8_t* p_seq = reader.current_ptr();
        reader.skip(4);
        hash_consumed(p_seq);

        tx.inputs.push_back(in);
    }

    // Outputs
    const uint8_t* p_outc = reader.current_ptr();
    uint64_t out_count = reader.read_varint();
    hash_consumed(p_outc);

    tx.outputs.reserve(out_count);
    for (uint64_t i = 0; i < out_count; ++i) {
        ParsedTransaction::Output out;
        const uint8_t* p_val = reader.current_ptr();

        // Value
        std::memcpy(&out.value, reader.read_bytes(8).data(), 8);
        hash_consumed(p_val);

        // Script PubKey
        const uint8_t* p_script = reader.current_ptr();
        uint64_t s_len = reader.read_varint();
        auto s_bytes = reader.read_bytes(s_len);
        hash_consumed(p_script);

        // 解析地址
        out.address = derive_address(s_bytes);
        tx.outputs.push_back(out);
    }

    // Witness Data (如果存在，跳过)
    if (is_segwit) {
        for (uint64_t i = 0; i < in_count; ++i) {
            uint64_t items = reader.read_varint();
            for (uint64_t j = 0; j < items; ++j) {
                uint64_t item_len = reader.read_varint();
                reader.skip(item_len);
            }
        }
    }

    // Lock Time
    const uint8_t* p_lock = reader.current_ptr();
    reader.skip(4);
    hash_consumed(p_lock);

    // 计算 TxID: Double SHA256
    uint8_t h1[32], h2[32];
    sha_ctx.final(h1);
    Sha256::hash(h1, 32, h2);

    std::reverse(h2, h2 + 32);  // Reverse to match RPC format
    std::memcpy(tx.txid.data(), h2, 32);

    return tx;
}

ParsedBlock BlockParser::parse_full_block(std::vector<uint8_t> data, uint64_t file_offset) {
    std::span<uint8_t> data_span(data);
    decrypt_span(data_span, file_offset);

    ParsedBlock res;
    try {
        utils::SpanReader reader(data);
        const uint8_t* header_ptr = reader.current_ptr();

        uint32_t version = reader.read<uint32_t>();

        // Prev Hash
        std::memcpy(res.prev_hash.data(), reader.read_bytes(32).data(), 32);
        std::reverse(res.prev_hash.begin(), res.prev_hash.end());

        // Merkle Root
        std::array<uint8_t, 32> header_merkle;
        std::memcpy(header_merkle.data(), reader.read_bytes(32).data(), 32);

        // Time, Bits, Nonce
        res.block_time = reader.read<uint32_t>();
        uint32_t bits = reader.read<uint32_t>();
        reader.skip(4);  // Nonce

        // Block Hash
        uint8_t h_bytes[32];
        Sha256::double_hash(header_ptr, 80, h_bytes);
        std::memcpy(res.block_hash.data(), h_bytes, 32);
        std::reverse(res.block_hash.begin(), res.block_hash.end());

        // 简单校验
        if (version == 0 || res.block_time < 1230000000 || bits == 0) {
            res.valid = false;
            return res;
        }

        // Transactions
        uint64_t count = reader.read_varint();
        if (count == 0 || count > 1000000) {  // Sanity check
            res.valid = false;
            return res;
        }

        res.txs.reserve(count);
        for (uint64_t i = 0; i < count; ++i) {
            res.txs.push_back(parse_transaction(reader));
        }

        res.valid = true;
    } catch (...) {
        res.valid = false;
    }
    return res;
}
}  // namespace btc::parser
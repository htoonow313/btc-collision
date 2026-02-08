/**
 * @file ChainstateLoader.h
 * @brief Chainstate (LevelDB) 直接解析器
 * @details 
 * 直接读取 Bitcoin Core 的 chainstate 目录 (LevelDB)。
 * 支持：
 * 1. 读取 obfuscate_key 并自动解密 Value。
 * 2. 解析 UTXO 记录 (Coin Entry)。
 * 3. 流式导出到二进制文件。
 *
 * @author htoonow
 */

#pragma once
#include <atomic>
#include <cstdint>
#include <string>
#include <vector>

namespace btc::etl {

struct ChainstateConfig {
    std::string db_path;           ///< chainstate 目录路径
    std::string output_path;       ///< 输出 .bin 文件路径
    std::string json_output_path;  ///< 输出 .json 文件路径
    uint64_t min_balance = 0;      ///< 最小余额过滤 (Sats)
};

class ChainstateLoader {
public:
    ChainstateLoader(const ChainstateConfig& config);
    ~ChainstateLoader();

    /**
     * @brief 执行导出流程
     * @return 成功导出的记录数
     */
    size_t run_export();

    /**
     * @brief 停止标志 (用于优雅退出)
     */
    static std::atomic<bool> s_stop_requested;

private:
    /**
     * @brief 从 LevelDB 读取混淆密钥
     * @details Key: 0E00 + "obfuscate_key"
     */
    bool load_obfuscate_key();

    /**
     * @brief 对数据进行异或解密
     */
    void xor_decrypt(std::vector<uint8_t>& data);

private:
    ChainstateConfig config_;
    std::vector<uint8_t> obfuscate_key_;
};

}  // namespace btc::etl
/**
 * @file Config.h
 * @brief 应用程序全局配置定义
 * @details 定义所有通过 config.toml 加载的配置项结构体。
 */

#pragma once
#include <toml++/toml.h>

#include <map>
#include <string>
#include <vector>

#include "common/Base.h"

/**
 * @brief 熵生成模式
 */
enum class EntropyMode {
    FIXED = 0,   ///< 固定熵模式 (调试/复现用)
    LOCAL = 1,   ///< 本地随机模式 (std::random_device + Pool)
    NETWORK = 2  ///< 网络随机模式 (外部 API 获取)
};

/**
 * @brief 熵相关配置
 */
struct EntropyConfig {
    EntropyMode mode = EntropyMode::LOCAL;
    std::string fixed_start_hex;  ///< 固定熵模式下的起始 Hex 字符串
    std::string network_url;      ///< 网络随机数 API 地址

    // 助记词长度生成的比例配置 (Key: 长度 12/15/18/21/24, Value: 权重)
    // 例如: {12: 40.0, 24: 60.0} 表示 40% 生成 12 词，60% 生成 24 词
    std::map<int, double> length_ratios;
};

/**
 * @brief 数据源与过滤配置
 */
struct DataConfig {
    std::string balance_bin_path;   ///< 本地二进制余额库路径
    std::string bloom_filter_path;  ///< 布隆过滤器缓存文件路径
    uint64_t min_balance_sats = 0;  ///< 余额过滤阈值 (聪)，低于此值的地址不加载

    // OSS 相关 (用于自动下载余额文件)
    std::string oss_balance_key;  ///< OSS 上的余额文件名 (Key)
    bool auto_download = true;    ///< 本地缺失时是否尝试从 OSS 下载
};

/**
 * @brief 系统运行参数配置
 */
struct SystemConfig {
    int gpu_id = 0;                      ///< 指定使用的 GPU ID
    int mode = 1;                        ///< 运行模式: 0=Benchmark(不加载数据), 1=Production(生产)
    size_t batch_size = 1000000;         ///< Mini-Batch: 单次 GPU Kernel 处理的钱包数量
    size_t assignment_size = 100000000;  ///< Assignment: 单次向状态机申请的大区间大小
    uint32_t batch_interval_ms = 0;  ///< 批次间歇 (毫秒)，0表示全速运行

    std::string log_dir;
    std::string log_level;
};

/**
 * @brief 状态持久化配置
 */
struct StateConfig {
    std::string local_db_path;            ///< 本地 RocksDB 路径
    int rocksdb_sync_interval_sec = 600;  ///< RocksDB 自动 Checkpoint 间隔 (秒)
    int oss_sync_interval_sec = 3600;     ///< OSS 状态同步间隔 (秒)
};

/**
 * @brief 阿里云 OSS 配置
 */
struct OSSConfig {
    bool enabled = false;
    std::string endpoint;
    std::string bucket;
    std::string prefix;

    // 环境变量名配置 (配置文件中仅存储变量名，而非真实的 Key)
    std::string env_access_key = "BTC_OSS_AK";
    std::string env_secret_key = "BTC_OSS_SK";

    // 运行时加载的实际 Key (从环境变量读取，不序列化到文件)
    std::string runtime_access_key;
    std::string runtime_secret_key;
};

/**
 * @brief 企业微信应用配置 (Agent)
 */
struct WechatAppConfig {
    int agent_id = 0;
    std::string secret;
    std::string to_user;  ///< "@all" 或 UserID ("|"分隔)
};

/**
 * @brief 企业微信通知总配置
 */
struct WechatConfig {
    bool enabled = false;
    std::string corp_id;
    WechatAppConfig status_app;  ///< 通道 A: 状态汇报
    WechatAppConfig alert_app;   ///< 通道 B: 碰撞报警
};

/**
 * @brief 根配置结构体
 */
struct AppConfig {
    SystemConfig system;
    StateConfig state;
    EntropyConfig entropy;
    DataConfig data;
    OSSConfig oss;
    WechatConfig wechat;

    /**
     * @brief 从文件加载配置
     * @param config_path 配置文件路径 (如 config.toml)
     * @return 加载后的配置对象，若失败则返回默认值
     */
    static AppConfig load(const std::string& config_path);
};

// 全局配置实例声明
extern AppConfig g_config;
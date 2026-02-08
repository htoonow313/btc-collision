/**
 * @file Config.cpp
 * @brief 配置加载实现
 * @details 
 * 1. 使用 toml++ 解析配置文件。
 * 2. 处理环境变量读取 (getenv)。
 * 3. 适配 Windows/Linux 默认配置路径 (~/.btc_app/)。
 */

#include "common/Config.h"

#include <cstdlib>
#include <filesystem>
#include <iostream>

#include "common/LoggerDual.h"

// 全局配置实例定义
AppConfig g_config;

// 辅助：获取环境变量 (跨平台兼容)
static std::string get_env(const char* name, const std::string& default_val = "") {
#ifdef _WIN32
    // Windows 下建议使用 _dupenv_s 安全获取，这里为了简洁保持 getenv，
    // MSVC CRT 的 getenv 也是线程安全的 (TLS)。
    const char* val = std::getenv(name);
#else
    const char* val = std::getenv(name);
#endif
    return val ? std::string(val) : default_val;
}

// 获取跨平台的用户应用数据目录
// Windows: %USERPROFILE%/.btc_app/
// Linux:   $HOME/.btc_app/
static std::filesystem::path get_app_data_dir() {
    std::filesystem::path home_dir;

#ifdef _WIN32
    std::string user_profile = get_env("USERPROFILE");
    if (user_profile.empty()) {
        // Fallback mainly for some weird service execution environments
        user_profile = get_env("APPDATA");
    }
    if (!user_profile.empty()) {
        home_dir = std::filesystem::path(user_profile);
    }
#else
    std::string home = get_env("HOME");
    if (!home.empty()) {
        home_dir = std::filesystem::path(home);
    }
#endif

    if (home_dir.empty()) {
        // 无法获取主目录，回退到当前目录
        return std::filesystem::current_path();
    }

    return home_dir / ".btc_app";
}

AppConfig AppConfig::load(const std::string& config_path) {
    AppConfig config;
    toml::table tbl;
    std::filesystem::path final_path = config_path;

    // 1. 路径探测逻辑
    // 如果传入的是默认文件名 "config.toml" 且当前目录下不存在，
    // 则尝试去用户主目录查找。
    if (config_path == "config.toml" && !std::filesystem::exists(final_path)) {
        std::filesystem::path app_data = get_app_data_dir();
        std::filesystem::path user_config = app_data / "config.toml";

        if (std::filesystem::exists(user_config)) {
            final_path = user_config;
            std::cout << "[Config] Using user config: " << final_path.string() << std::endl;
        } else {
            // 如果都不存在，尝试创建目录结构，方便用户后续放置文件
            try {
                std::filesystem::create_directories(app_data);
            } catch (...) {
                // Ignore creation errors
            }
        }
    }

    // 2. 尝试解析文件
    try {
        if (std::filesystem::exists(final_path)) {
            tbl = toml::parse_file(final_path.string());
        } else {
            // 如果配置文件不存在，仅打印警告至 stderr
            std::cerr << "[Config] Warning: Config file not found: " << final_path.string() << ". Using defaults."
                      << std::endl;
        }
    } catch (const toml::parse_error& err) {
        std::cerr << "[Config] Error: Config parse error: " << err << std::endl;
    }

    // 3. 读取 [system] 节
    config.system.gpu_id = tbl["system"]["gpu_id"].value_or(0);
    config.system.mode = tbl["system"]["mode"].value_or(1);
    config.system.batch_size = tbl["system"]["batch_size"].value_or(1000000);  // 默认 100万
    // 如果配置文件没写 assignment_size，默认是 100 * batch_size
    config.system.assignment_size = tbl["system"]["assignment_size"].value_or(100000000);
    config.system.batch_interval_ms = tbl["system"]["batch_interval_ms"].value_or(0);
    config.system.log_dir = tbl["system"]["log_dir"].value_or("logs");
    config.system.log_level = tbl["system"]["log_level"].value_or("info");

    // 4. 读取 [entropy] 节
    config.entropy.mode = (EntropyMode)tbl["entropy"]["mode"].value_or(1);  // Default: Local
    config.entropy.fixed_start_hex = tbl["entropy"]["fixed_start"].value_or("");
    config.entropy.network_url = tbl["entropy"]["network_url"].value_or("");

    // 解析助记词长度比例
    auto ratios = tbl["entropy"]["ratios"].as_table();
    if (ratios) {
        for (const auto& [len_str, weight_node] : *ratios) {
            // Key 是字符串 "12", "24" 等
            int len = std::stoi(std::string(len_str));
            double w = weight_node.value_or(0.0);
            if (w > 0.0) {
                config.entropy.length_ratios[len] = w;
            }
        }
    }
    // 默认比例兜底 (100% 生成 24 词)
    if (config.entropy.length_ratios.empty()) {
        config.entropy.length_ratios[24] = 100.0;
    }

    // 5. 读取 [data] 节
    config.data.balance_bin_path = tbl["data"]["balance_path"].value_or("data/balance.bin");
    config.data.bloom_filter_path = tbl["data"]["bloom_path"].value_or("data/bloom.dat");
    config.data.min_balance_sats = tbl["data"]["min_balance"].value_or(0);
    config.data.oss_balance_key = tbl["data"]["oss_balance_key"].value_or("balance.bin");
    config.data.auto_download = tbl["data"]["auto_download"].value_or(true);

    // 6. 读取 [state] 节
    config.state.local_db_path = tbl["state"]["local_db_path"].value_or("btc_state.db");
    config.state.rocksdb_sync_interval_sec = tbl["state"]["rocksdb_interval"].value_or(600);
    config.state.oss_sync_interval_sec = tbl["state"]["oss_interval"].value_or(3600);

    // 7. 读取 [oss] 节
    config.oss.enabled = tbl["oss"]["enabled"].value_or(false);
    config.oss.endpoint = tbl["oss"]["endpoint"].value_or("");
    config.oss.bucket = tbl["oss"]["bucket"].value_or("");
    config.oss.prefix = tbl["oss"]["prefix"].value_or("");
    config.oss.env_access_key = tbl["oss"]["env_ak"].value_or("BTC_OSS_AK");
    config.oss.env_secret_key = tbl["oss"]["env_sk"].value_or("BTC_OSS_SK");

    // 从环境变量加载真实的 AccessKey / SecretKey
    config.oss.runtime_access_key = get_env(config.oss.env_access_key.c_str());
    config.oss.runtime_secret_key = get_env(config.oss.env_secret_key.c_str());

    // 8. 读取 [wechat] 节
    config.wechat.enabled = tbl["wechat"]["enabled"].value_or(false);
    config.wechat.corp_id = tbl["wechat"]["corp_id"].value_or("");

    // Status App
    config.wechat.status_app.agent_id = tbl["wechat"]["status_app"]["agent_id"].value_or(0);
    config.wechat.status_app.secret = tbl["wechat"]["status_app"]["secret"].value_or("");
    config.wechat.status_app.to_user = tbl["wechat"]["status_app"]["to_user"].value_or("@all");

    // Alert App
    config.wechat.alert_app.agent_id = tbl["wechat"]["alert_app"]["agent_id"].value_or(0);
    config.wechat.alert_app.secret = tbl["wechat"]["alert_app"]["secret"].value_or("");
    config.wechat.alert_app.to_user = tbl["wechat"]["alert_app"]["to_user"].value_or("@all");

    return config;
}
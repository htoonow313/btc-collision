/**
 * @file main.cpp
 * @brief BTC Miner 主程序入口
 * @details
 * 程序的生命周期管理：
 * 1. 配置加载与参数解析。
 * 2. 状态引擎 (StateEngine) 初始化。
 * 3. 数据同步 (DataSyncer) 与加载 (BalanceLoader)。
 * 4. 核心流水线 (PipelineController) 启动。
 * 5. 信号处理与优雅退出。
 *
 * @author htoonow
 */

#include <CLI/CLI.hpp>
#include <atomic>
#include <condition_variable>
#include <csignal>
#include <filesystem>
#include <iostream>
#include <vector>

#include "common/Config.h"
#include "common/LoggerDual.h"  // [Refactor] 替换 Logger.h
#include "common/Types.h"
#include "data/BalanceLoader.h"
#include "data/DataSyncer.h"
#include "device/launcher.h"
#include "notification/WechatNotifier.h"
#include "pipeline/PipelineController.h"
#include "state/StateEngine.h"

// 信号处理回调
void signal_handler(int signum) {
    LOG_INFO("Received signal %d, initiating graceful shutdown...", signum);
    g_stop_requested = true;
    g_stop_cv.notify_all();
}

int main(int argc, char** argv) {
    // 1. 参数解析 (CLI11)
    CLI::App app{"BTC High Performance Miner"};
    std::string config_path = "config.toml";
    app.add_option("-c,--config", config_path, "Path to configuration file")->default_val("config.toml");

    // 允许 CLI 覆盖部分配置
    int cli_gpu_id = -1;
    app.add_option("--gpu", cli_gpu_id, "Override GPU ID");
    bool benchmark_mode = false;
    app.add_flag("--bench", benchmark_mode, "Run in benchmark mode (skip loading big data)");

    CLI11_PARSE(app, argc, argv);

    // 2. 加载配置
    g_config = AppConfig::load(config_path);
    if (cli_gpu_id >= 0) {
        g_config.system.gpu_id = cli_gpu_id;
    }
    if (benchmark_mode) {
        g_config.system.mode = 0;  // Benchmark mode
    }

    // 3. 初始化日志系统 (Dual Mode)
    InitLoggingDual(g_config.system.log_dir, "app", g_config.system.log_level);

    LOG_INFO("=== BTC Miner Starting ===");
    LOG_INFO("Config: GPU=%d, Batch=%zu, Assignment=%zu, OSS=%s", g_config.system.gpu_id, g_config.system.batch_size,
             g_config.system.assignment_size, g_config.oss.enabled ? "ON" : "OFF");

    // 4. 注册信号处理 (Ctrl+C)
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    // 5. 初始化状态引擎 (包含 RocksDB 和 OSS 客户端初始化)
    auto state_engine = std::make_shared<btc::state::StateEngine>();
    if (!state_engine->init()) {
        LOG_CRITICAL("State Engine Init Failed! Aborting.");
        return 1;
    }

    // 5.1 数据同步 (如果需要，从 OSS 下载余额表)
    // 只有在生产模式下才需要加载真实的余额表
    if (g_config.system.mode != 0) {
        // 创建一个独立的 OSSSync 实例用于同步文件
        auto oss_for_sync = std::make_shared<btc::state::OSSSync>();
        oss_for_sync->init();

        btc::data::DataSyncer syncer(oss_for_sync);
        if (!syncer.sync_balance_file()) {
            LOG_CRITICAL("Failed to sync balance file. Check OSS config or network.");
            return 1;
        }
    }
    // LOG_INFO("State Engine Ready. Total Ranges Checked: %llu", (unsigned long long)state_engine->get_total_ranges());

    // 6. 初始化通知系统
    auto notifier = std::make_shared<btc::notification::WechatNotifier>(g_config.wechat);
    // 可选：发送启动通知
    // notifier->send(btc::notification::Channel::STATUS, "Miner Started");

    // 7. 加载核心数据 (Bloom Filter + Balance DB)
    std::shared_ptr<btc::data::BloomFilter> bloom_filter;
    std::shared_ptr<btc::data::BalanceDatabase> balance_db;

    if (g_config.system.mode == 0 || !std::filesystem::exists(g_config.data.balance_bin_path)) {
        // Benchmark / Empty mode: 创建一个空的过滤器
        LOG_WARN("Running in Benchmark Mode or Data Missing - Empty Filter Used.");
        bloom_filter = std::make_shared<btc::data::BloomFilter>(1000, 0.001);
        // db 保持 nullptr
    } else {
        LOG_INFO("Loading data from: %s", g_config.data.balance_bin_path.c_str());

        // 使用 Loader 一次性加载并构建内存结构
        // estimated_items: 预估 5000万地址
        // fp_rate: 0.0001 (万分之一误报率)
        auto result = btc::data::BalanceLoader::load_all(g_config.data.balance_bin_path,
                                                         g_config.data.bloom_filter_path, 50000000, 0.0001);
        bloom_filter = result.bloom_filter;
        balance_db = result.balance_db;
    }

    if (!bloom_filter) {
        LOG_CRITICAL("Failed to initialize Bloom Filter.");
        return 1;
    }

    // 7.1 上传 BloomFilter 到 GPU 显存
    LOG_INFO("Uploading Bloom Filter to GPU...");
    bloom_filter->to_device();

    // 8. 启动流水线控制器
    btc::pipeline::PipelineController::Config p_config;
    p_config.gpu_id = g_config.system.gpu_id;
    p_config.batch_size = g_config.system.batch_size;
    p_config.assignment_size = g_config.system.assignment_size;
    p_config.batch_interval_ms = g_config.system.batch_interval_ms;

    btc::pipeline::PipelineController pipeline(state_engine, notifier, p_config);
    pipeline.set_bloom_filter(bloom_filter);
    pipeline.set_balance_db(balance_db);  // 注入精确查询库

    pipeline.start();

    // 9. 主线程挂起，等待停止信号
    {
        std::unique_lock<std::mutex> lock(g_stop_mutex);
        g_stop_cv.wait(lock, [] {
            return g_stop_requested.load();
        });
    }

    // 10. 优雅退出流程
    LOG_INFO("Stopping pipeline...");
    pipeline.stop();

    // 强制同步一次 OSS，确保最后的状态被保存
    LOG_INFO("Pipeline: Performing final state synchronization to OSS...");
    int sync_res = state_engine->sync_to_oss();
    if (sync_res == 0) {
        LOG_INFO("Pipeline: Final sync successful.");
    } else {
        LOG_WARN("Pipeline: Final sync skipped or failed (code: %d).", sync_res);
    }

    LOG_INFO("Bye.");
    return 0;
}
/**
 * @file btc_analyzer.cpp
 * @brief 比特币数据分析工具入口
 * @details
 * 支持两种模式：
 * 1. Modern Mode (默认): 直接解析 Chainstate LevelDB，流式导出二进制余额表。
 * 2. Legacy Mode (可选): 解析原始 Block 文件，构建中间态 RocksDB 索引 (需 -DENABLE_LEGACY_ETL=ON)。
 *
 * @author htoonow
 */

#include <CLI/CLI.hpp>
#include <atomic>
#include <csignal>
#include <filesystem>
#include <iostream>
#include <thread>

#include "common/LoggerDual.h"
#include "etl/ChainstateLoader.h"
#include "etl/Utils.h"

// --- 条件编译：旧版 ETL 逻辑 ---
#ifdef ENABLE_LEGACY_ETL
#include "etl/ETL.h"
#include "etl/QueryEngine.h"
#include "etl/StorageEngine.h"
namespace btc::etl {
extern std::atomic<bool> g_stop_requested;  // 引用旧版全局停止信号
}
#endif

// 信号处理：同时触发新旧模块的停止标志
void signal_handler(int signal) {
    if (signal == SIGINT || signal == SIGTERM) {
        LOG_WARN("Received interrupt signal (%d). Stopping pipeline...", signal);

        // 停止 Modern Loader
        btc::etl::ChainstateLoader::s_stop_requested = true;

#ifdef ENABLE_LEGACY_ETL
        // 停止 Legacy Controller
        btc::etl::g_stop_requested = true;
#endif
    }
}

int main(int argc, char** argv) {
    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    CLI::App app{"Bitcoin Analyzer - High Performance ETL"};
    app.require_subcommand(1);

    // --- 全局选项 ---
    std::string log_dir = "logs";
    app.add_option("-l,--log-dir", log_dir, "Log Directory")->default_val("logs");

    // ==========================================
    // Command 1: Export Chainstate (Modern)
    // ==========================================
    auto* cmd_export = app.add_subcommand("export_chainstate", "Fast export from Bitcoin Core chainstate (LevelDB)");

    std::string cs_db_path;
    std::string cs_out_path;   // .bin output
    std::string cs_json_path;  // .json output
    uint64_t cs_min_balance = 0;

    cmd_export->add_option("-d,--db", cs_db_path, "Path to 'chainstate' directory")->required();
    cmd_export->add_option("-o,--out", cs_out_path, "Output binary file (.bin)");
    cmd_export->add_option("--json", cs_json_path, "Output JSON file (.json)");
    cmd_export->add_option("--min-balance", cs_min_balance, "Minimum balance in Satoshis")->default_val(0);

    // ==========================================
    // Command 2 & 3: Legacy ETL (Optional)
    // ==========================================
#ifdef ENABLE_LEGACY_ETL
    // Config vars for legacy
    std::string legacy_db_path = "btc_index.db";
    unsigned int threads = std::thread::hardware_concurrency();
    if (threads == 0) {
        threads = 4;
    }
    btc::etl::ETLConfig etl_config;

    // Legacy Global Options (attached to app root, affecting legacy subcommands)
    app.add_option("--legacy-db", legacy_db_path, "[Legacy] RocksDB Path")->default_val("btc_index.db");
    app.add_option("-j,--threads", threads, "[Legacy] Worker Threads");

    // Legacy ETL
    auto* cmd_etl = app.add_subcommand("legacy_etl", "[Legacy] Import blk*.dat files (Slow)");
    std::string blocks_dir;
    cmd_etl->add_option("-b,--blocks", blocks_dir, "Bitcoin blocks/ directory")->required();

    // Legacy Query
    auto* cmd_query = app.add_subcommand("legacy_query", "[Legacy] Query legacy RocksDB index");
    btc::query::QueryParams q_params;
    cmd_query->add_option("--min-balance", q_params.min_balance, "Min Balance (Sats)");
    cmd_query->add_option("--json", q_params.json_output_path, "Export JSON");
    cmd_query->add_option("--bin", q_params.bin_output_path, "Export Binary");
#endif

    CLI11_PARSE(app, argc, argv);

    // 初始化日志
    btc::utils::init_logging(log_dir);

    try {
        // --- 执行 Modern Logic ---
        if (cmd_export->parsed()) {
            LOG_INFO("Starting Chainstate Export Mode...");

            // 校验：至少指定一种输出
            if (cs_out_path.empty() && cs_json_path.empty()) {
                LOG_ERROR("Please specify at least one output: --out (.bin) or --json (.json)");
                return 1;
            }

            if (!std::filesystem::exists(cs_db_path)) {
                LOG_CRITICAL("Chainstate path does not exist: %s", cs_db_path.c_str());
                return 1;
            }

            btc::etl::ChainstateConfig config;
            config.db_path = cs_db_path;
            config.output_path = cs_out_path;        // 可能为空
            config.json_output_path = cs_json_path;  // 可能为空
            config.min_balance = cs_min_balance;

            btc::etl::ChainstateLoader loader(config);
            size_t count = loader.run_export();

            LOG_INFO("Export finished. %zu records written to %s", count, cs_out_path.c_str());
        }
        // --- 执行 Legacy Logic ---
#ifdef ENABLE_LEGACY_ETL
        else if (cmd_etl->parsed() || cmd_query->parsed()) {
            btc::storage::StorageConfig db_config;
            db_config.max_background_jobs = 4;
            db_config.write_buffer_size = 128 * 1024 * 1024;
            db_config.block_cache_size = 2LL * 1024 * 1024 * 1024;

            btc::storage::StorageEngine db;

            if (cmd_etl->parsed()) {
                LOG_INFO("Starting Legacy ETL Mode (Threads=%u)", threads);
                db.open(legacy_db_path, db_config);
                etl_config.worker_threads = threads;

                btc::etl::ETLController etl(db, etl_config);
                etl.run_import(blocks_dir);

                db.close();
            } else if (cmd_query->parsed()) {
                LOG_INFO("Starting Legacy Query Mode");
                db.open(legacy_db_path, db_config);
                btc::query::QueryEngine engine(db);
                engine.execute(q_params);
            }
        }
#endif

    } catch (const std::exception& e) {
        LOG_CRITICAL("Crash: %s", e.what());
        return 1;
    }

    return 0;
}
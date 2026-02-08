/**
 * @file DataSyncer.cpp
 * @brief 数据同步器实现
 * @details 实现余额文件的自动发现与下载逻辑。
 */

#include "data/DataSyncer.h"

#include <filesystem>

#include "common/Config.h"
#include "common/LoggerDual.h"

namespace btc::data {

DataSyncer::DataSyncer(std::shared_ptr<btc::state::OSSSync> oss) : oss_(oss) {
}

bool DataSyncer::sync_balance_file() {
    std::string local_path = g_config.data.balance_bin_path;

    // 1. 检查本地是否存在
    if (std::filesystem::exists(local_path)) {
        uintmax_t fsize = std::filesystem::file_size(local_path);
        if (fsize > 0) {
            LOG_INFO("Balance file found locally: %s (%.2f MB)", local_path.c_str(), (double)fsize / (1024 * 1024));
            return true;
        }
        LOG_WARN("Local balance file empty or invalid, attempting download...");
    }

    // 2. 检查是否允许自动下载
    if (!g_config.data.auto_download) {
        LOG_ERROR("Local balance file missing and auto_download is OFF.");
        return false;
    }

    if (!oss_) {
        LOG_ERROR("Cannot download balance file: OSS not initialized.");
        return false;
    }

    // 3. 准备下载目录
    std::filesystem::path p(local_path);
    if (p.has_parent_path()) {
        std::filesystem::create_directories(p.parent_path());
    }

    std::string oss_key = g_config.data.oss_balance_key;
    if (oss_key.empty()) {
        LOG_ERROR("Config data.oss_balance_key is empty!");
        return false;
    }

    // 4. 执行下载
    bool success = oss_->download_file(oss_key, local_path);

    if (success) {
        LOG_INFO("Balance file sync success.");
    } else {
        LOG_ERROR("Failed to download balance file from OSS.");
        // 下载失败时删除可能损坏的半成品文件，避免下次误读
        if (std::filesystem::exists(local_path)) {
            std::filesystem::remove(local_path);
        }
    }
    return success;
}

}  // namespace btc::data
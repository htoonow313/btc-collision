/**
 * @file DataSyncer.h
 * @brief 数据同步器
 * @details 
 * 负责在启动时检查并同步必要的数据文件（如余额数据库）。
 * 利用 OSSSync 组件进行文件下载。
 *
 * @author htoonow
 */

#pragma once
#include <memory>
#include <string>

#include "state/OSSSync.h"

namespace btc::data {

class DataSyncer {
public:
    explicit DataSyncer(std::shared_ptr<btc::state::OSSSync> oss);

    /**
     * @brief 检查并同步余额文件
     * @details 
     * 1. 检查本地是否存在。
     * 2. 若不存在且配置了 auto_download，则从 OSS 下载。
     * 3. 下载过程支持断点或全量（取决于 OSSSync 实现）。
     * 
     * @return true 准备就绪 (本地存在或下载成功)
     * @return false 失败
     */
    bool sync_balance_file();

private:
    std::shared_ptr<btc::state::OSSSync> oss_;
};

}  // namespace btc::data
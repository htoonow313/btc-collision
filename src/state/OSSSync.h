/**
 * @file OSSSync.h
 * @brief 阿里云 OSS 同步客户端
 * @details
 * 封装 AWS S3 C++ SDK (OSS 兼容 S3 协议) 提供的功能：
 * 1. 基础文件上传下载。
 * 2. 分布式锁 (TryLock) 实现。
 * 3. 原子重命名 (Rename = Copy + Delete)。
 *
 * @author htoonow
 */

#pragma once
#include <chrono>
#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "common/Config.h"

// Forward decl
namespace Aws {
namespace S3 {
class S3Client;
}
}  // namespace Aws

namespace btc::state {

class OSSSync {
public:
    OSSSync();
    virtual ~OSSSync();

    // 禁止拷贝
    OSSSync(const OSSSync&) = delete;
    OSSSync& operator=(const OSSSync&) = delete;

    /**
     * @brief 初始化 OSS 客户端
     * @details 读取配置，初始化 AWS SDK API。
     */
    virtual bool init();

    // --- 基础 IO ---
    virtual bool put_object(const std::string& object_key, const std::string& content);
    virtual std::optional<std::string> get_object(const std::string& object_key);
    virtual bool object_exists(const std::string& object_key);

    /**
     * @brief 流式下载文件到本地路径
     * @details 支持大文件下载（如余额表）。
     */
    virtual bool download_file(const std::string& object_key, const std::string& local_path);

    // --- 高级原子操作 ---

    /**
     * @brief 尝试获取分布式锁
     * @details 原理: PutObject with If-None-Match: * (仅当文件不存在时创建)
     *          如果文件已存在，检查是否过期 (TTL)，若过期则抢占。
     *
     * @param lock_key 锁文件路径
     * @param content 锁内容 (通常为 MachineID)
     * @param ttl_seconds 锁的有效期
     * @return true 成功获取锁
     */
    virtual bool try_lock(const std::string& lock_key, const std::string& content, long ttl_seconds);

    /**
     * @brief 释放锁
     * @details 原理: DeleteObject
     */
    virtual bool unlock(const std::string& lock_key);

    /**
     * @brief 获取对象的 ETag (用于一致性检查)
     */
    virtual std::string get_object_etag(const std::string& object_key);

    /**
     * @brief 原子重命名 (Copy + Delete)
     * @details 用于状态文件的安全更新：先上传到 .tmp，再重命名为正式文件。
     */
    virtual bool rename_object(const std::string& src_key, const std::string& dest_key);

    /**
     * @brief 删除对象
     */
    virtual bool delete_object(const std::string& object_key);

private:
    /**
     * @brief 将相对路径解析为包含前缀的绝对 OSS 路径
     * @param key 调用者提供的 Key (如 "state.json")
     * @return 最终的 OSS Key (如 "v1/state/state.json")
     */
    std::string resolve_key(const std::string& key) const;

    std::shared_ptr<Aws::S3::S3Client> client_;
    std::string prefix_;  // 从 g_config.oss.prefix 加载
    bool initialized_ = false;

    // 格式化 Endpoint (自动添加 https://)
    std::string format_endpoint(const std::string& original);

    // 检查对象是否过期 (基于 LastModified 时间)
    bool is_object_expired(const std::string& key, long ttl_seconds);
};

}  // namespace btc::state
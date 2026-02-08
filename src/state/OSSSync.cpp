/**
 * @file OSSSync.cpp
 * @brief OSS 同步客户端实现
 * @details 使用 AWS S3 C++ SDK 实现与 OSS 的交互。
 */

#include "state/OSSSync.h"

#include <aws/core/Aws.h>
#include <aws/core/auth/AWSCredentials.h>
#include <aws/core/client/ClientConfiguration.h>
#include <aws/core/client/DefaultRetryStrategy.h>
#include <aws/core/utils/Outcome.h>
#include <aws/core/utils/memory/stl/AWSStringStream.h>
#include <aws/s3/S3Client.h>
#include <aws/s3/S3Errors.h>
#include <aws/s3/model/CopyObjectRequest.h>
#include <aws/s3/model/DeleteObjectRequest.h>
#include <aws/s3/model/GetObjectRequest.h>
#include <aws/s3/model/HeadObjectRequest.h>
#include <aws/s3/model/PutObjectRequest.h>

#include <filesystem>
#include <fstream>
#include <iostream>

#include "common/LoggerDual.h"

namespace btc::state {

// AWS API 初始化守卫 (RAII)
class AwsApiGuard {
public:
    AwsApiGuard() {
        options_.loggingOptions.logLevel = Aws::Utils::Logging::LogLevel::Off;
        Aws::InitAPI(options_);
    }
    ~AwsApiGuard() {
        Aws::ShutdownAPI(options_);
    }

private:
    Aws::SDKOptions options_;
};

static void ensure_aws_api_initialized() {
    static AwsApiGuard guard;
}

OSSSync::OSSSync() {
}
OSSSync::~OSSSync() {
}

std::string OSSSync::format_endpoint(const std::string& original) {
    if (original.find("http") == std::string::npos) {
        return "https://" + original;
    }
    return original;
}

bool OSSSync::init() {
    // 设置全局前缀逻辑
    prefix_ = g_config.oss.prefix;
    // 规范化前缀：确保非空前缀以 '/' 结尾
    if (!prefix_.empty() && prefix_.back() != '/') {
        prefix_ += "/";
    }

    if (!g_config.oss.enabled) {
        LOG_WARN("OSS is disabled in config.");
        return false;
    }
    if (g_config.oss.runtime_access_key.empty() || g_config.oss.runtime_secret_key.empty()) {
        LOG_ERROR("OSS credentials missing!");
        return false;
    }
    ensure_aws_api_initialized();

    try {
        Aws::S3::S3ClientConfiguration clientConfig;
        clientConfig.endpointOverride = g_config.oss.endpoint;
        clientConfig.useVirtualAddressing = true;
        clientConfig.scheme = Aws::Http::Scheme::HTTPS;

        // 优化：仅在必要时计算 Checksum，减少 CPU 开销
        clientConfig.checksumConfig.requestChecksumCalculation = Aws::Client::RequestChecksumCalculation::WHEN_REQUIRED;
        clientConfig.checksumConfig.responseChecksumValidation = Aws::Client::ResponseChecksumValidation::WHEN_REQUIRED;

        clientConfig.connectTimeoutMs = 5000;
        clientConfig.requestTimeoutMs = 10000;
        clientConfig.retryStrategy = std::make_shared<Aws::Client::DefaultRetryStrategy>(3, 50);

        Aws::Auth::AWSCredentials credentials(g_config.oss.runtime_access_key, g_config.oss.runtime_secret_key);

        client_ = std::make_shared<Aws::S3::S3Client>(
            credentials, clientConfig,
            Aws::Client::AWSAuthV4Signer::PayloadSigningPolicy::Never,  // OSS 兼容模式通常不需要 Payload 签名
            true);

        initialized_ = true;
        LOG_INFO("OSS Client initialized. Bucket: %s", g_config.oss.bucket.c_str());
        return true;
    } catch (const std::exception& e) {
        LOG_ERROR("OSS Init failed: %s", e.what());
        return false;
    }
}

// --- Basic IO ---

std::string OSSSync::resolve_key(const std::string& key) const {
    // 如果 key 已经是绝对路径（以 / 开头），则不增加前缀
    if (key.empty()) {
        return prefix_;
    }
    if (key[0] == '/') {
        return key.substr(1);
    }
    return prefix_ + key;
}

bool OSSSync::put_object(const std::string& key, const std::string& content) {
    if (!initialized_) {
        return false;
    }
    std::string object_key = resolve_key(key);

    Aws::S3::Model::PutObjectRequest request;
    request.SetBucket(g_config.oss.bucket);
    request.SetKey(object_key);
    auto input_data = std::make_shared<std::stringstream>(content);
    request.SetBody(input_data);

    auto outcome = client_->PutObject(request);
    if (!outcome.IsSuccess()) {
        LOG_ERROR("PutObject failed: %s - %s", object_key.c_str(), outcome.GetError().GetMessage().c_str());
        return false;
    }
    return true;
}

std::optional<std::string> OSSSync::get_object(const std::string& key) {
    if (!initialized_) {
        return std::nullopt;
    }
    std::string object_key = resolve_key(key);

    Aws::S3::Model::GetObjectRequest request;
    request.SetBucket(g_config.oss.bucket);
    request.SetKey(object_key);

    auto outcome = client_->GetObject(request);
    if (!outcome.IsSuccess()) {
        // NO_SUCH_KEY 是正常现象 (首次运行时)
        if (outcome.GetError().GetErrorType() != Aws::S3::S3Errors::NO_SUCH_KEY) {
            LOG_WARN("GetObject failed: %s - %s", object_key.c_str(), outcome.GetError().GetMessage().c_str());
        }
        return std::nullopt;
    }
    auto& stream = outcome.GetResultWithOwnership().GetBody();
    std::stringstream ss;
    ss << stream.rdbuf();
    return ss.str();
}

bool OSSSync::object_exists(const std::string& key) {
    if (!initialized_) {
        return false;
    }
    std::string object_key = resolve_key(key);

    Aws::S3::Model::HeadObjectRequest request;
    request.SetBucket(g_config.oss.bucket);
    request.SetKey(object_key);
    auto outcome = client_->HeadObject(request);
    return outcome.IsSuccess();
}

bool OSSSync::download_file(const std::string& key, const std::string& local_path) {
    if (!initialized_) {
        return false;
    }
    std::string object_key = resolve_key(key);

    LOG_INFO("Downloading OSS: %s -> %s", object_key.c_str(), local_path.c_str());

    Aws::S3::Model::GetObjectRequest request;
    request.SetBucket(g_config.oss.bucket);
    request.SetKey(object_key);

    auto outcome = client_->GetObject(request);
    if (!outcome.IsSuccess()) {
        LOG_ERROR("Download failed: %s - %s", object_key.c_str(), outcome.GetError().GetMessage().c_str());
        return false;
    }

    auto& retrieved_file = outcome.GetResultWithOwnership().GetBody();
    std::ofstream output_file(local_path, std::ios::binary);
    if (!output_file.is_open()) {
        LOG_ERROR("Failed to open local file for writing: %s", local_path.c_str());
        return false;
    }

    output_file << retrieved_file.rdbuf();
    output_file.close();

    LOG_INFO("Download complete: %s", local_path.c_str());
    return true;
}

// --- Advanced Operations ---

bool OSSSync::try_lock(const std::string& key, const std::string& content, long ttl_seconds) {
    if (!initialized_) {
        return false;
    }
    std::string lock_key = resolve_key(key);

    Aws::S3::Model::PutObjectRequest request;
    request.SetBucket(g_config.oss.bucket);
    request.SetKey(lock_key);

    auto make_stream = [&]() {
        return std::make_shared<std::stringstream>(content);
    };

    // 1. 尝试原子创建 (If-None-Match: *)
    request.SetBody(make_stream());
    request.SetContentLength(static_cast<long long>(content.length()));
    // OSS 支持 x-oss-forbid-overwrite: true
    request.SetAdditionalCustomHeaderValue("x-oss-forbid-overwrite", "true");
    request.SetContentType("text/plain");

    auto outcome = client_->PutObject(request);

    if (outcome.IsSuccess()) {
        LOG_DEBUG("Lock acquired: %s", lock_key.c_str());
        return true;
    }

    const auto& error = outcome.GetError();

    // 2. 检查是否冲突 (文件已存在)
    if (error.GetResponseCode() == Aws::Http::HttpResponseCode::CONFLICT ||
        error.GetExceptionName() == "FileAlreadyExists") {
        // 3. 检查 TTL
        if (is_object_expired(key, ttl_seconds)) {
            LOG_WARN("Lock %s expired (TTL=%ld s). Preempting...", lock_key.c_str(), ttl_seconds);

            // 4. 强制删除并重试
            if (delete_object(key)) {
                request.SetBody(make_stream());
                auto retry_outcome = client_->PutObject(request);
                if (retry_outcome.IsSuccess()) {
                    LOG_INFO("Lock acquired after TTL expiration.");
                    return true;
                } else {
                    LOG_WARN("Failed to acquire lock after delete (Race condition?): %s",
                             retry_outcome.GetError().GetMessage().c_str());
                }
            }
        } else {
            LOG_DEBUG("Lock held by others and valid (not expired): %s", lock_key.c_str());
        }
        return false;
    }

    LOG_ERROR("TryLock error: %s - %s", error.GetExceptionName().c_str(), error.GetMessage().c_str());
    return false;
}

bool OSSSync::is_object_expired(const std::string& key_, long ttl_seconds) {
    std::string key = resolve_key(key_);

    Aws::S3::Model::HeadObjectRequest request;
    request.SetBucket(g_config.oss.bucket);
    request.SetKey(key);
    auto outcome = client_->HeadObject(request);

    if (outcome.IsSuccess()) {
        auto last_modified = outcome.GetResult().GetLastModified();
        auto now = Aws::Utils::DateTime::Now();
        auto diff_ms = now.Millis() - last_modified.Millis();
        return diff_ms > (ttl_seconds * 1000);
    }
    return false;
}

bool OSSSync::unlock(const std::string& lock_key) {
    return delete_object(lock_key);
}

bool OSSSync::delete_object(const std::string& key) {
    if (!initialized_) {
        return false;
    }
    std::string object_key = resolve_key(key);

    Aws::S3::Model::DeleteObjectRequest request;
    request.SetBucket(g_config.oss.bucket);
    request.SetKey(object_key);
    auto outcome = client_->DeleteObject(request);
    if (!outcome.IsSuccess()) {
        LOG_ERROR("DeleteObject failed: %s", outcome.GetError().GetMessage().c_str());
        return false;
    }
    return true;
}

bool OSSSync::rename_object(const std::string& src_key_, const std::string& dest_key_) {
    if (!initialized_) {
        return false;
    }
    std::string src_key = resolve_key(src_key_);
    std::string dest_key = resolve_key(dest_key_);

    // 1. Copy src -> dest
    Aws::S3::Model::CopyObjectRequest copy_req;
    copy_req.SetBucket(g_config.oss.bucket);
    copy_req.SetKey(dest_key);
    copy_req.SetCopySource(g_config.oss.bucket + "/" + src_key);

    auto copy_outcome = client_->CopyObject(copy_req);
    if (!copy_outcome.IsSuccess()) {
        LOG_ERROR("Rename(Copy) failed: %s", copy_outcome.GetError().GetMessage().c_str());
        return false;
    }

    // 2. Delete src
    return delete_object(src_key_);
}

std::string OSSSync::get_object_etag(const std::string& key) {
    if (!initialized_) {
        return "";
    }
    std::string object_key = resolve_key(key);

    Aws::S3::Model::HeadObjectRequest request;
    request.SetBucket(g_config.oss.bucket);
    request.SetKey(object_key);
    auto outcome = client_->HeadObject(request);
    if (outcome.IsSuccess()) {
        std::string etag = outcome.GetResult().GetETag();
        // Remove quotes if present
        if (etag.size() >= 2 && etag.front() == '"' && etag.back() == '"') {
            return etag.substr(1, etag.size() - 2);
        }
        return etag;
    }
    return "";
}

}  // namespace btc::state
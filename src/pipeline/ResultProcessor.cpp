/**
 * @file ResultProcessor.cpp
 * @brief 结果处理器实现
 * @details 
 * 实现了从 GPU 轻量级 Hit 信息恢复完整钱包信息的逻辑。
 * 集成了地址工厂 (AddressFactory) 和 HDWallet 逻辑。
 */

#include "pipeline/ResultProcessor.h"

#include <iomanip>
#include <sstream>

#include "bip/address.h"    // AddressFactory
#include "bip/hd_wallet.h"  // HDWallet
#include "bip/wordlist.h"
#include "common/LoggerDual.h"

namespace btc::pipeline {

// 静态资源管理 (BIP39 单词表缓存)
// 仅初始化一次，供 CPU 端助记词生成使用
static std::vector<char> g_cpu_wordlist;
static std::mutex g_wordlist_mutex;

static void ensure_wordlist_loaded() {
    std::lock_guard<std::mutex> lock(g_wordlist_mutex);
    if (!g_cpu_wordlist.empty()) {
        return;
    }
    g_cpu_wordlist.resize(BIP39_WORD_COUNT * BIP39_MAX_WORD_LEN);
    for (int i = 0; i < BIP39_WORD_COUNT; ++i) {
        // WordlistProvider 是 bip/wordlist.h 中定义的
        strcpy(&g_cpu_wordlist[i * BIP39_MAX_WORD_LEN], WordlistProvider::get(i));
    }
}

ResultProcessor::ResultProcessor(std::shared_ptr<notification::WechatNotifier> notifier,
                                 std::shared_ptr<data::BalanceDatabase> balance_db)
    : notifier_(notifier) {
    ensure_wordlist_loaded();
    balance_checker_ = nullptr;
    // 初始化 Checker (用于精确查询余额)
    if (balance_db) {
        balance_checker_ = std::make_unique<data::BalanceChecker>(balance_db);
    }
}

ResultProcessor::~ResultProcessor() {
    stop();
}

void ResultProcessor::start() {
    if (running_) {
        return;
    }
    running_ = true;
    worker_ = std::thread(&ResultProcessor::process_loop, this);
    LOG_INFO("ResultProcessor started.");
}

void ResultProcessor::stop() {
    if (!running_) {
        return;
    }
    running_ = false;
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
    LOG_INFO("ResultProcessor exited.");
}

void ResultProcessor::push_hits(const std::vector<KernelHit>& hits) {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        for (const auto& h : hits) {
            queue_.push(h);
        }
    }
    cv_.notify_one();
}

std::string ResultProcessor::format_address(const KernelHit& hit) {
    LOG_INFO("result processor, hit entropy: %s, wallet idx: %u, offset: %u", hit.seed_entropy.to_hex().c_str(),
             hit.wallet_idx, hit.offset);

    // 1. 将熵转为字节数组
    uint8_t ent_bytes[32];
    for (int i = 0; i < 8; ++i) {
        ent_bytes[i * 4 + 0] = hit.seed_entropy.v[i] >> 24;
        ent_bytes[i * 4 + 1] = hit.seed_entropy.v[i] >> 16;
        ent_bytes[i * 4 + 2] = hit.seed_entropy.v[i] >> 8;
        ent_bytes[i * 4 + 3] = hit.seed_entropy.v[i];
    }

    // 2. 派生 Master Key (CPU 端重计算)
    char mnemonic[256];
    int mn_len = 0;
    // 使用静态缓存的单词表
    bip::HDWallet::entropy_to_mnemonic(ent_bytes, 32, g_cpu_wordlist.data(), mnemonic, mn_len);

    uint8_t seed[64];
    bip::HDWallet::mnemonic_to_seed(mnemonic, mn_len, seed);

    uint256_t k, c;
    bip::HDWallet::get_master_key(seed, k, c);

    // 3. 根据类型计算路径并派生子私钥
    // KernelHit 中存储了 type 和 offset
    // BTC_TYPE_P2PKH(44), BTC_TYPE_SEGWIT(84), BTC_TYPE_TAPROOT(86)
    uint32_t purpose = hit.type;
    uint32_t path[] = {purpose | 0x80000000, 0x80000000, 0x80000000, 0, hit.offset};

    // 执行路径派生
    bip::HDWallet::derive_from_path(k, c, path, 5);

    // 4. 调用统一的 AddressFactory 生成地址字符串
    std::string address_str;
    std::string type_str;
    using Factory = bip::AddressFactory;

    if (hit.type == BTC_TYPE_TAPROOT) {
        address_str = Factory::to_p2tr(k);
        type_str = "P2TR (Taproot)";
    } else if (hit.type == BTC_TYPE_SEGWIT) {
        address_str = Factory::to_p2wpkh(k);
        type_str = "P2WPKH (SegWit)";
    } else {
        address_str = Factory::to_p2pkh(k);
        type_str = "P2PKH (Legacy)";
    }

    // 5. 二次校验 (Secondary Check via BalanceChecker)
    // 布隆过滤器有误报率，必须查精确数据库确认
    bool confirmed = false;
    uint64_t balance = 0;

    if (balance_checker_) {
        auto result = balance_checker_->check(address_str);
        if (result.found) {
            confirmed = true;
            balance = result.balance;
        } else {
            LOG_WARN("Bloom Filter False Positive: %s", address_str.c_str());
            return "";  // 返回空字符串表示误报
        }
    } else {
        // Benchmark 模式下没有 balance checker，默认视为真命中
        confirmed = true;
    }

    if (confirmed) {
        std::stringstream ss;
        double btc_val = balance / 100000000.0;
        ss << "🚨 COLLISION FOUND 🚨\n"
           << "Type: " << type_str << "\n"
           << "Addr: " << address_str << "\n"
           << "Bal : " << balance << " sats (" << std::fixed << std::setprecision(8) << btc_val << " BTC)\n"
           << "Mnemonic: " << mnemonic;
        return ss.str();
    }
    return "";
}

void ResultProcessor::process_loop() {
    while (true) {
        std::unique_lock<std::mutex> lock(mutex_);

        // 等待条件：队列不为空 OR 收到停止信号
        cv_.wait(lock, [this]() {
            return !queue_.empty() || !running_;
        });

        // 退出条件：既停止了，队列也空了 -> 彻底退出
        if (!running_ && queue_.empty()) {
            break;
        }

        // 处理队列中的所有数据
        while (!queue_.empty()) {
            KernelHit hit = queue_.front();
            queue_.pop();
            lock.unlock();  // 解锁进行耗时处理

            try {
                // CPU 密集型操作：派生并验证
                std::string alert_msg = format_address(hit);

                if (!alert_msg.empty()) {
                    // 使用 CRITICAL 级别确保即使在 Release 模式下也能看到
                    LOG_CRITICAL("%s", alert_msg.c_str());

                    // 持久化到本地 found.txt
                    std::ofstream ofs("found.txt", std::ios::app);
                    if (ofs) {
                        ofs << alert_msg << "\n--------------------\n" << std::endl;
                    }

                    // 微信通知
                    if (notifier_) {
                        LOG_INFO("Triggering WeChat Alert...");
                        notifier_->send(notification::Channel::ALERT, alert_msg);
                    }
                }
            } catch (const std::exception& e) {
                LOG_ERROR("Exception in ResultProcessor: %s", e.what());
            }

            lock.lock();  // 再次加锁以检查 queue
        }
    }
}

}  // namespace btc::pipeline
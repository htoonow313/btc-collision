/**
 * @file ResultProcessor.h
 * @brief 结果处理器接口
 * @details 
 * 负责接收 GPU 的命中结果 (KernelHit)，在 CPU 端进行二次校验。
 * 
 * 流程：
 * 1. 接收 KernelHit (包含熵偏移量)。
 * 2. 重新派生该熵对应的私钥和地址 (CPU 重计算)。
 * 3. 查询 BalanceDatabase 确认余额 (Double Check)。
 * 4. 如果确认命中，触发通知并写入文件。
 *
 * @author htoonow
 */

#pragma once
#include <atomic>
#include <condition_variable>
#include <fstream>
#include <mutex>
#include <queue>
#include <thread>
#include <vector>

#include "common/Types.h"
#include "data/BalanceChecker.h"
#include "notification/WechatNotifier.h"

namespace btc::pipeline {

class ResultProcessor {
public:
    ResultProcessor(std::shared_ptr<notification::WechatNotifier> notifier,
                    std::shared_ptr<data::BalanceDatabase> balance_db);
    ~ResultProcessor();

    /**
     * @brief 提交一批命中结果 (由 GPU Worker 线程调用)
     * @details 非阻塞，存入队列即返回，唤醒后台处理线程。
     */
    void push_hits(const std::vector<KernelHit>& hits);

    void start();
    void stop();

protected:
    /**
     * @brief 将命中信息恢复为可读的地址和助记词
     * @details 此函数包含完整的 BIP39/32/44 派生逻辑。
     *          设为 protected 以便单元测试 (Test Subclass) 访问。
     */
    std::string format_address(const KernelHit& hit);

private:
    /**
     * @brief 后台处理循环
     */
    void process_loop();

    // 依赖组件
    std::shared_ptr<notification::WechatNotifier> notifier_;
    std::unique_ptr<data::BalanceChecker> balance_checker_;

    // 任务队列
    std::queue<KernelHit> queue_;
    std::mutex mutex_;
    std::condition_variable cv_;

    // 线程控制
    std::thread worker_;
    std::atomic<bool> running_{false};
};

}  // namespace btc::pipeline
/**
 * @file EntropyPool.h
 * @brief 熵缓冲池
 * @details 
 * 实现了一个线程安全的阻塞队列，用于在 "生产者" (StateEngine) 和 "消费者" (GPU Worker) 之间
 * 缓冲 EntropyBatch 任务。
 * 
 * 作用：
 * 1. 平滑 GPU 负载：GPU 不必等待 CPU 生成随机数。
 * 2. 背压 (Backpressure)：当 GPU 处理慢时，池满会阻塞生产者，防止内存溢出。
 *
 * @author htoonow
 */

#pragma once
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <optional>
#include <queue>
#include <vector>

#include "common/Types.h"

namespace btc::pipeline {

/**
 * @brief 熵任务批次 (对应 GPU 的一次 Kernel Launch)
 */
struct EntropyBatch {
    uint256_t start_entropy;  ///< 批次起始熵
    uint64_t count;           ///< 批次包含的钱包数量
    int entropy_len;          ///< 熵的字节长度 (16, 20, 24, 28, 32)
};

class EntropyPool {
public:
    /**
     * @brief 构造函数
     * @param max_capacity 队列最大容量，超过此值 push 会阻塞
     */
    EntropyPool(size_t max_capacity = 100);
    ~EntropyPool();

    /**
     * @brief 生产者调用：放入一个批次
     * @details 如果队列已满，此函数会阻塞等待。
     */
    void push(const EntropyBatch& batch);

    /**
     * @brief 消费者调用：取出一个批次
     * @details 如果队列为空，此函数会阻塞等待。如果收到停止信号，返回 std::nullopt。
     */
    std::optional<EntropyBatch> pop();

    /**
     * @brief 停止队列
     * @details 唤醒所有阻塞的线程，清空队列，准备退出。
     */
    void stop();

    /**
     * @brief 获取当前排队数量 (线程安全)
     */
    size_t size();

private:
    std::queue<EntropyBatch> queue_;
    std::mutex mutex_;
    std::condition_variable not_empty_cv_;  ///< 等待非空 (消费者用)
    std::condition_variable not_full_cv_;   ///< 等待非满 (生产者用)
    size_t max_capacity_;
    std::atomic<bool> stopped_{false};
};

}  // namespace btc::pipeline
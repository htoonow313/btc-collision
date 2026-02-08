/**
 * @file EntropyPool.cpp
 * @brief 熵缓冲池实现
 * @details 标准的生产者-消费者模型实现。
 */

#include "pipeline/EntropyPool.h"

namespace btc::pipeline {

EntropyPool::EntropyPool(size_t max_capacity) : max_capacity_(max_capacity) {
}

EntropyPool::~EntropyPool() {
    stop();
}

void EntropyPool::push(const EntropyBatch& batch) {
    std::unique_lock<std::mutex> lock(mutex_);

    // 等待非满 或 停止信号
    not_full_cv_.wait(lock, [this]() {
        return stopped_ || queue_.size() < max_capacity_;
    });

    if (stopped_) {
        return;
    }

    queue_.push(batch);
    lock.unlock();  // 提早解锁，减小临界区
    not_empty_cv_.notify_one();
}

std::optional<EntropyBatch> EntropyPool::pop() {
    std::unique_lock<std::mutex> lock(mutex_);

    // 等待非空 或 停止信号
    not_empty_cv_.wait(lock, [this]() {
        return stopped_ || !queue_.empty();
    });

    // 如果停止且队列为空，返回结束信号
    if (queue_.empty() && stopped_) {
        return std::nullopt;
    }

    EntropyBatch batch = queue_.front();
    queue_.pop();

    lock.unlock();
    not_full_cv_.notify_one();

    return batch;
}

void EntropyPool::stop() {
    {
        std::lock_guard<std::mutex> lock(mutex_);
        stopped_ = true;

        // Ctrl+C 时，直接清空所有未领取的任务
        // 这样消费者下次 pop 时会立即得到 std::nullopt 并退出
        std::queue<EntropyBatch> empty;
        std::swap(queue_, empty);
    }

    // 唤醒所有等待的线程
    not_empty_cv_.notify_all();
    not_full_cv_.notify_all();
}

size_t EntropyPool::size() {
    std::lock_guard<std::mutex> lock(mutex_);
    return queue_.size();
}

}  // namespace btc::pipeline
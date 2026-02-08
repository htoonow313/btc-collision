#include <gtest/gtest.h>

#include <chrono>
#include <thread>
#include <vector>

#include "pipeline/EntropyPool.h"

using namespace btc::pipeline;

// 1. BasicPushPop
TEST(EntropyPoolTest, BasicPushPop) {
    EntropyPool pool;
    EntropyBatch b1;
    b1.count = 100;

    pool.push(b1);
    EXPECT_EQ(pool.size(), 1);

    auto res = pool.pop();
    ASSERT_TRUE(res.has_value());
    EXPECT_EQ(res->count, 100);
    EXPECT_EQ(pool.size(), 0);
}

// 2. BlockingBehavior
TEST(EntropyPoolTest, BlockingBehavior) {
    EntropyPool pool;

    auto start = std::chrono::steady_clock::now();

    std::thread consumer([&]() {
        auto res = pool.pop();  // Should block
        ASSERT_TRUE(res.has_value());
        EXPECT_EQ(res->count, 999);
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(200));
    EntropyBatch b;
    b.count = 999;
    pool.push(b);

    consumer.join();
    auto end = std::chrono::steady_clock::now();

    auto duration = std::chrono::duration_cast<std::chrono::milliseconds>(end - start).count();
    EXPECT_GE(duration, 150);  // Ensure it waited at least somewhat close to 200ms
}

// 3. ShutdownSignal
TEST(EntropyPoolTest, ShutdownSignal) {
    EntropyPool pool;

    std::thread consumer([&]() {
        auto res = pool.pop();  // Should block then return nullopt
        EXPECT_FALSE(res.has_value());
    });

    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    pool.stop();

    consumer.join();
}

// 4. MultiThreadedStress
TEST(EntropyPoolTest, MultiThreadedStress) {
    EntropyPool pool(50);  // Limited capacity to force wait
    const int PRODUCERS = 4;
    const int CONSUMERS = 4;
    const int ITEMS_PER_PRODUCER = 1000;

    std::vector<std::thread> threads;
    std::atomic<int> consumed_count{0};

    // Producers
    for (int i = 0; i < PRODUCERS; ++i) {
        threads.emplace_back([&]() {
            for (int j = 0; j < ITEMS_PER_PRODUCER; ++j) {
                EntropyBatch b;
                b.count = 1;
                pool.push(b);
            }
        });
    }

    // Consumers
    for (int i = 0; i < CONSUMERS; ++i) {
        threads.emplace_back([&]() {
            while (true) {
                auto res = pool.pop();
                if (!res.has_value()) {
                    break;
                }
                consumed_count++;
            }
        });
    }

    // Wait for producers
    for (int i = 0; i < PRODUCERS; ++i) {
        if (threads[i].joinable()) {
            threads[i].join();
        }
    }

    // Signal stop after production done
    // Wait a bit to ensure consumers drain the queue
    while (pool.size() > 0) {
        std::this_thread::sleep_for(std::chrono::milliseconds(10));
    }
    pool.stop();

    // Wait for consumers
    for (int i = PRODUCERS; i < PRODUCERS + CONSUMERS; ++i) {
        if (threads[i].joinable()) {
            threads[i].join();
        }
    }

    EXPECT_EQ(consumed_count.load(), PRODUCERS * ITEMS_PER_PRODUCER);
}
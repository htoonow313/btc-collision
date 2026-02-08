/**
 * @file StateEngine.cpp
 * @brief 核心状态机引擎实现
 */

#include "state/StateEngine.h"

#include <algorithm>
#include <chrono>
#include <sstream>
#include <string>

#include "common/Config.h"
#include "common/LoggerDual.h"
#include "crypto/sha256.h"

namespace btc::state {

StateEngine::StateEngine() {
    db_ = std::make_shared<RocksDBAdapter>(g_config.state.local_db_path);
    if (g_config.oss.enabled) {
        oss_ = std::make_shared<OSSSync>();
    }
}

StateEngine::StateEngine(std::shared_ptr<RocksDBAdapter> db, std::shared_ptr<OSSSync> oss) : db_(db), oss_(oss) {
}

StateEngine::~StateEngine() {
    stop_replenish_ = true;
    pool_cv_.notify_all();
    if (replenish_thread_.joinable()) {
        replenish_thread_.join();
    }
}

bool StateEngine::init() {
    if (!db_->open()) {
        return false;
    }

    init_hybrid_rng();
    init_length_distribution();

    std::uniform_int_distribution<uint64_t> dis;
    machine_id_ = "miner_" + std::to_string(dis(rng_engine_));

    // 1. 加载本地全量索引
    load_local_index();

    // 2. OSS 初始化与首次强同步
    if (oss_ && oss_->init()) {
        LOG_INFO("StateEngine: Performing initial OSS state synchronization...");
        auto remote_str = oss_->get_object(oss_state_file_);
        if (remote_str) {
            auto remote_ranges = parse_json_state(*remote_str);
            size_t merged = merge_remote_ranges(remote_ranges);
            last_synced_etag_ = oss_->get_object_etag(oss_state_file_);
            LOG_INFO("StateEngine: Initial sync success. Merged %zu remote ranges. ETag: %s", merged,
                     last_synced_etag_.c_str());
        }
    } else {
        oss_ = nullptr;
    }

    // 3. 启动后台熵补充线程 (非固定模式)
    if (g_config.entropy.mode != EntropyMode::FIXED) {
        replenish_thread_ = std::thread(&StateEngine::replenish_pool_loop, this);
    }

    return true;
}

void StateEngine::load_local_index() {
    std::lock_guard<std::mutex> lock(mutex_);
    intervals_.clear();
    incomplete_tasks_.clear();  // 清空旧任务队列

    // 1. 加载所有记录并重建内存区间树
    auto all_records = db_->load_all_intervals();
    for (const auto& r : all_records) {
        intervals_[r.entropy_len][r.start] = r;
    }

    uint64_t target_assignment = g_config.system.assignment_size;
    size_t incomplete_count = 0;

    // 2. 第二次遍历：识别未完成任务并计算精确的 Gap
    for (const auto& r : all_records) {
        // 只有当区间已做了一部分，但未达到目标 Assignment 大小时，才视为断点
        if (r.count > 0 && r.count < target_assignment) {
            // 基础目标：补齐到 target_assignment
            uint64_t needed = target_assignment - r.count;
            uint256_t start_point = r.end();  // 从上次结束的地方继续

            // 防撞墙检查 (Look Ahead)
            // 我们需要查看在这个 start_point 之后是否已经有别的区间存在
            auto& tree = intervals_[r.entropy_len];

            // upper_bound(key) 返回第一个 key > r.start 的元素
            // 由于 intervals_ 的 key 是 start_entropy，且不重叠
            // 所以 it 指向的一定是 r 之后的那个区间 (即后继)
            auto it = tree.upper_bound(r.start);

            if (it != tree.end()) {
                // 计算与下一个区间的距离：gap = next.start - current.end
                uint256_t next_start = it->first;

                // 注意：理论上 merge_and_commit 保证了 intervals_ 有序且不重叠，
                // 所以 next_start 一定 >= r.end()。
                if (next_start > start_point) {
                    uint256_t distance = next_start - start_point;

                    // 检查 distance 是否非常大 (超过 uint64 范围)
                    // 如果高位不为 0，说明距离极远，肯定够 needed 用
                    bool massive_gap = false;
                    for (int k = 0; k < 6; ++k) {  // 检查 v[0]...v[5]
                        if (distance.v[k] != 0) {
                            massive_gap = true;
                            break;
                        }
                    }

                    if (!massive_gap) {
                        // 距离在 uint64 范围内，进行精确比较
                        uint64_t dist_u64 = distance.to_u64();
                        if (dist_u64 < needed) {
                            // 缝隙不够大，只能填满缝隙
                            needed = dist_u64;
                        }
                    }
                } else {
                    // next_start == start_point，说明紧挨着，没有缝隙
                    needed = 0;
                }
            }

            // 只有当还有缝隙需要填补时，才生成任务
            if (needed > 0) {
                EntropyTask task;
                task.start_entropy = start_point;
                task.entropy_bytes = r.entropy_len;
                task.valid = true;
                task.should_stop = false;
                task.req_count = needed;  // [Critical] 设置精确限制，防止右移漂移

                incomplete_tasks_.push_back(task);
                incomplete_count++;
            }
        }
    }

    last_synced_etag_ = db_->get_meta("oss_etag");
    LOG_INFO("StateEngine: Local index loaded. Intervals: %zu. Resumable tasks: %zu", all_records.size(),
             incomplete_count);
}

void StateEngine::commit_range(const WorkRange& range) {
    merge_and_commit(range);
}

// --- 核心合并算法 (Interval Merging) ---
bool StateEngine::merge_and_commit(WorkRange new_range) {
    std::lock_guard<std::mutex> lock(mutex_);

    auto& tree = intervals_[new_range.entropy_len];
    DBChangeSet changes;

    // 1. 寻找可能发生重叠/邻接的起始点
    // upper_bound 找到第一个 start > new_range.start 的元素
    auto it = tree.upper_bound(new_range.start);

    // 检查前驱：如果前驱存在且其 end >= new_range.start，则需要从前驱开始合并
    if (it != tree.begin()) {
        auto prev = std::prev(it);
        if (prev->second.end() >= new_range.start) {
            it = prev;
        }
    }

    uint256_t merged_start = new_range.start;
    uint256_t merged_end = new_range.end();
    uint64_t max_ts = new_range.timestamp;

    // 2. 贪婪吞噬循环
    while (it != tree.end()) {
        // 如果当前区间起始点 > 合并后终点，说明不再重叠
        if (it->first > merged_end) {
            break;
        }

        WorkRange& existing = it->second;

        // [安全检查] 合并后大小是否会超过 uint64 限制 (1.8e19 keys)
        uint256_t potential_start = std::min(merged_start, existing.start);
        uint256_t potential_end = std::max(merged_end, existing.end());
        uint256_t diff = potential_end - potential_start;

        // 如果 diff 的高位非零，说明区间超大，需停止合并以防溢出
        if (diff.v[6] != 0 || diff.v[5] != 0) {
            LOG_WARN("StateEngine: Potential range size overflow for len %u. Breaking merge chain.",
                     new_range.entropy_len);
            break;
        }

        merged_start = potential_start;
        merged_end = potential_end;
        max_ts = std::max(max_ts, existing.timestamp);

        // 记录 DB 变更：删除旧区间
        changes.intervals_to_remove.push_back({existing.start, existing.entropy_len});
        // 从内存中移除
        it = tree.erase(it);
    }

    // 3. 构造合并后的最终区间
    WorkRange final_range;
    final_range.start = merged_start;
    final_range.count = (merged_end - merged_start).to_u64();
    final_range.timestamp = max_ts;
    final_range.entropy_len = new_range.entropy_len;

    // 4. 更新内存树并生成 ChangeSet
    tree[merged_start] = final_range;
    changes.intervals_to_put.push_back(final_range);

    // 5. 提交到 RocksDB
    db_->apply_change_set(changes);

    if (!changes.intervals_to_remove.empty()) {
        LOG_DEBUG("StateEngine: Swallowed %zu intervals for len %u into [%s, +%llu)",
                  changes.intervals_to_remove.size(), final_range.entropy_len, merged_start.to_hex().c_str(),
                  final_range.count);
    }
    return true;
}

// --- 任务生成逻辑 (Smart Fast-Forward) ---
EntropyTask StateEngine::get_next_entropy_batch(uint64_t batch_size) {
    // 1. 优先消费断点续算队列 (Priority Queue)
    // 使用 while 循环处理无效任务，避免递归导致的栈溢出风险
    while (true) {
        EntropyTask task;
        bool has_task = false;

        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!incomplete_tasks_.empty()) {
                task = incomplete_tasks_.front();
                incomplete_tasks_.pop_front();
                has_task = true;

                // 验证任务有效性 (Double Check)
                // 防止在多线程或同步过程中，该区域已经被新的区间覆盖
                auto& tree = intervals_[task.entropy_bytes];
                auto it = tree.upper_bound(task.start_entropy);

                // 检查 start_entropy 是否落在了某个现有区间内
                // upper_bound 返回的是 > start 的，所以我们需要检查 prev
                if (it != tree.begin()) {
                    auto prev = std::prev(it);
                    // 如果 prev 的结束点 > 任务起点，说明任务起点已被覆盖
                    if (prev->second.end() > task.start_entropy) {
                        LOG_INFO("StateEngine: Skipping redundant task [%s] (Covered by existing range)",
                                 task.start_entropy.to_hex().c_str());
                        // 任务无效，continue 循环取下一个
                        continue;
                    }
                }
            }
        }

        if (has_task) {
            LOG_INFO("StateEngine: Resuming incomplete task at [%s] (Limit: %llu)", task.start_entropy.to_hex().c_str(),
                     (unsigned long long)task.req_count);
            return task;
        } else {
            break;  // 队列为空，退出循环进入常规模式
        }
    }

    // 2. 固定熵模式 (Fixed Mode)
    if (g_config.entropy.mode == EntropyMode::FIXED) {
        std::lock_guard<std::mutex> lock(mutex_);

        // 检查生命周期限制
        if (fixed_batches_generated_ >= FIXED_BATCHES_LIMIT) {
            LOG_INFO("StateEngine: Fixed mode limit (%zu) reached. Stopping.", FIXED_BATCHES_LIMIT);
            return {fixed_cursor_, 32, false, true, 0};
        }

        if (!fixed_mode_initialized_) {
            std::string hex = g_config.entropy.fixed_start_hex;
            fixed_cursor_ = uint256_t::from_hex(hex);
            // 根据配置的 ratios 选取预期的长度，默认 32
            fixed_entropy_bytes_ = 32;
            if (!available_lengths_.empty()) {
                fixed_entropy_bytes_ = available_lengths_[0];
            }
            fixed_mode_initialized_ = true;
            LOG_INFO("StateEngine: Fixed mode init at [%s], target len: %u", fixed_cursor_.to_hex().c_str(),
                     fixed_entropy_bytes_);
        }

        const int MAX_JUMPS = 10000;  // 死循环安全阀
        int jumps = 0;

        while (true) {
            if (jumps++ > MAX_JUMPS) {
                LOG_CRITICAL("StateEngine: Fixed mode jump safety valve triggered (%d jumps). Check DB density.",
                             MAX_JUMPS);
                return {fixed_cursor_, (int)fixed_entropy_bytes_, false, true, 0};
            }

            uint256_t c_start = fixed_cursor_;
            uint256_t c_end = fixed_cursor_.add(batch_size);  // batch_size here means assignment_size

            // 溢出检查
            if (c_end < c_start) {
                LOG_CRITICAL("StateEngine: Entropy space exhausted.");
                return {fixed_cursor_, (int)fixed_entropy_bytes_, false, true, 0};
            }

            auto& tree = intervals_[fixed_entropy_bytes_];
            auto it = tree.upper_bound(c_start);

            // 前驱检查 (Start Collision)
            if (it != tree.begin()) {
                auto prev = std::prev(it);
                if (prev->second.end() > c_start) {
                    fixed_cursor_ = prev->second.end();  // Smart Jump
                    continue;
                }
            }

            // 后继检查 (Tail Collision)
            if (it != tree.end() && c_end > it->first) {
                fixed_cursor_ = it->second.end();  // Smart Jump
                continue;
            }

            // 成功：找到空白区域
            if (jumps > 1) {
                LOG_INFO("StateEngine: Smart jumped %d intervals to find available range at %s", jumps - 1,
                         fixed_cursor_.to_hex().c_str());
            }

            fixed_batches_generated_++;
            EntropyTask task = {fixed_cursor_, (int)fixed_entropy_bytes_, true, false, 0};
            fixed_cursor_ = c_end;
            return task;
        }
    }

    // 3. 随机模式 (Random Mode)
    std::unique_lock<std::mutex> lock(pool_mtx_);
    if (entropy_pool_.empty()) {
        lock.unlock();
        // 紧急情况直接生成，不等待 Pool
        return {generate_raw_entropy(), 32, true, false, 0};
    }

    auto pe = entropy_pool_.front();
    entropy_pool_.pop_front();
    lock.unlock();
    pool_cv_.notify_one();

    // 内存查重与碰撞策略 (Re-roll Strategy)
    {
        std::lock_guard<std::mutex> sl(mutex_);
        auto& tree = intervals_[pe.bytes];
        auto it = tree.upper_bound(pe.val);

        // 3.1 检查起点冲突 (Start Collision)
        // pe.val 落在 [prev.start, prev.end) 之间
        if (it != tree.begin()) {
            auto prev = std::prev(it);
            if (prev->second.end() > pe.val) {
                LOG_DEBUG("StateEngine: Random START collision. Re-rolling...");
                // 递归重试 (概率极低，安全)
                return get_next_entropy_batch(batch_size);
            }
        }

        // 3.2 检查终点冲突 (Tail Collision)
        // [pe.val, pe.val + batch_size) 的尾部撞到了后继区间
        // it 指向第一个 key > pe.val 的区间，即后继
        if (it != tree.end()) {
            uint256_t potential_end = pe.val.add(batch_size);
            if (it->first < potential_end) {
                LOG_DEBUG("StateEngine: Random TAIL collision. Re-rolling...");
                // 放弃截断 (Trim)，直接重随以保持完整性
                return get_next_entropy_batch(batch_size);
            }
        }
    }

    // 完美空位，无 req_count 限制
    return {pe.val, pe.bytes, true, false, 0};
}

// --- OSS 同步逻辑 (Distributed Consistency) ---
int StateEngine::sync_to_oss() {
    if (!oss_) {
        return 1;
    }
    auto start_ts = std::chrono::steady_clock::now();

    // 1. 获取分布式锁
    if (!oss_->try_lock(oss_lock_file_, machine_id_, 300)) {
        LOG_DEBUG("StateEngine: OSS sync skipped (lock held by another miner).");
        return 2;
    }

    try {
        // 2. 检查 ETag 变更
        std::string current_etag = oss_->get_object_etag(oss_state_file_);
        if (current_etag != last_synced_etag_ && !current_etag.empty()) {
            LOG_INFO("StateEngine: Remote state changed. Pulling for merge...");
            auto remote_str = oss_->get_object(oss_state_file_);
            if (remote_str) {
                merge_remote_ranges(parse_json_state(*remote_str));
            }
        }

        // 3. 准备上传
        std::string json_data = serialize_state_to_json();
        std::string tmp_key = oss_state_file_ + ".tmp";

        // 原子替换逻辑：Put .tmp -> Rename to formal
        if (!oss_->put_object(tmp_key, json_data) || !oss_->rename_object(tmp_key, oss_state_file_)) {
            throw std::runtime_error("Failed to commit state file to OSS");
        }

        // 4. 更新本地 ETag 缓存
        last_synced_etag_ = oss_->get_object_etag(oss_state_file_);
        db_->set_meta("oss_etag", last_synced_etag_);

        oss_->unlock(oss_lock_file_);
        auto dur =
            std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start_ts).count();
        LOG_INFO("StateEngine: OSS sync successful (%lldms). Total intervals across all lens: %zu", dur,
                 get_interval_count());
        return 0;

    } catch (const std::exception& e) {
        LOG_ERROR("StateEngine: OSS sync critical failure: %s", e.what());
        oss_->unlock(oss_lock_file_);
        return 3;
    }
}

// --- 辅助私有方法 ---

void StateEngine::init_hybrid_rng() {
    std::random_device rd;
    uint32_t seed_buf[8];
    for (int i = 0; i < 8; ++i) {
        seed_buf[i] = rd();
    }
    std::seed_seq seq(seed_buf, seed_buf + 8);
    rng_engine_.seed(seq);
}

void StateEngine::init_length_distribution() {
    std::lock_guard<std::mutex> lock(mutex_);
    available_lengths_.clear();
    std::vector<double> weights;

    for (auto const& [words, ratio] : g_config.entropy.length_ratios) {
        int bytes = (words == 12) ? 16 : (words == 15) ? 20 : (words == 18) ? 24 : (words == 21) ? 28 : 32;
        available_lengths_.push_back(bytes);
        weights.push_back(ratio);
        LOG_INFO("StateEngine: Entropy ratio registered: %d words (%d bytes) @ %.2f%%", words, bytes, ratio);
    }
    if (available_lengths_.empty()) {
        available_lengths_.push_back(32);
        weights.push_back(100.0);
    }
    length_dist_ = std::discrete_distribution<int>(weights.begin(), weights.end());
}

void StateEngine::replenish_pool_loop() {
    while (!stop_replenish_) {
        std::unique_lock<std::mutex> lock(pool_mtx_);
        pool_cv_.wait_for(lock, std::chrono::seconds(1), [this] {
            return stop_replenish_ || entropy_pool_.size() < POOL_TARGET_SIZE / 2;
        });

        if (stop_replenish_) {
            break;
        }
        lock.unlock();

        // 批量生成随机熵
        for (int i = 0; i < 200; ++i) {
            int len_idx = length_dist_(rng_engine_);
            int len_bytes = available_lengths_[len_idx];

            uint256_t e = generate_raw_entropy();
            // 清除超出长度的高位字节
            if (len_bytes < 32) {
                int words_to_clear = (32 - len_bytes) / 4;
                for (int j = 0; j < words_to_clear; ++j) {
                    e.v[j] = 0;
                }
            }

            lock.lock();
            entropy_pool_.push_back({e, len_bytes});
            lock.unlock();
        }
        pool_cv_.notify_one();
    }
}

uint256_t StateEngine::generate_raw_entropy() {
    uint256_t e;
    for (int i = 0; i < 4; ++i) {
        ((uint64_t*)e.v)[i] = rng_engine_();
    }
    return e;
}

size_t StateEngine::merge_remote_ranges(const std::vector<WorkRange>& remote_ranges) {
    size_t count = 0;
    for (const auto& r : remote_ranges) {
        if (merge_and_commit(r)) {
            count++;
        }
    }
    return count;
}

std::string StateEngine::serialize_state_to_json() {
    std::lock_guard<std::mutex> lock(mutex_);
    nlohmann::json j = nlohmann::json::array();
    for (const auto& [len, tree] : intervals_) {
        for (const auto& [start, range] : tree) {
            j.push_back(range.to_json());
        }
    }
    return j.dump();
}

std::vector<WorkRange> StateEngine::parse_json_state(const std::string& json_str) {
    std::vector<WorkRange> res;
    try {
        auto j = nlohmann::json::parse(json_str);
        if (j.is_array()) {
            for (const auto& item : j) {
                res.push_back(WorkRange::from_json(item));
            }
        }
    } catch (...) {
        LOG_ERROR("StateEngine: Remote JSON parsing failed. Object may be malformed.");
    }
    return res;
}

size_t StateEngine::get_interval_count() const {
    std::lock_guard<std::mutex> lock(mutex_);
    size_t total = 0;
    for (const auto& [len, tree] : intervals_) {
        total += tree.size();
    }
    return total;
}

uint64_t StateEngine::get_total_keys_covered() const {
    std::lock_guard<std::mutex> lock(mutex_);
    uint64_t total = 0;
    for (const auto& [len, tree] : intervals_) {
        for (const auto& [start, range] : tree) {
            total += range.count;
        }
    }
    return total;
}

}  // namespace btc::state
/**
 * @file ETL.cpp
 * @brief ETL 核心逻辑实现
 * @details 
 * 实现了两阶段处理：
 * 1. 索引构建：扫描所有 blk 文件头，构建内存中的 Block Tree，找出最长链。
 * 2. 状态同步：按顺序解析最长链上的区块，更新 UTXO 集和地址余额。
 */

#include "etl/ETL.h"

#include <algorithm>
#include <chrono>
#include <cstring>
#include <fstream>
#include <iostream>
#include <numeric>
#include <stack>
#include <unordered_set>

#include "common/LoggerDual.h"
#include "etl/Utils.h"

namespace btc::etl {

// 全局停止标志定义
std::atomic<bool> g_stop_requested{false};

// 重点关注的地址 (Watchlist) - 仅作调试用途
static const std::unordered_set<std::string> WATCH_ADDRS = {"1zjRPnUzmk4Qf7AzRoJ41Nm4r4oEFArjg",
                                                            "1zkdRNACw6MqpiydyNrCaWGQHUZZpCDyi"};

// --- OrphanValue Serialization ---
std::string OrphanValue::serialize() const {
    std::string s(8, 0);
    std::memcpy(s.data(), &height, 4);
    std::memcpy(s.data() + 4, &time, 4);
    return s;
}

OrphanValue OrphanValue::deserialize(const std::string& s) {
    OrphanValue v{0, 0};
    if (s.size() >= 8) {
        std::memcpy(&v.height, s.data(), 4);
        std::memcpy(&v.time, s.data() + 4, 4);
    }
    return v;
}

// --- ETLController Implementation ---

ETLController::ETLController(storage::StorageEngine& db, const ETLConfig& config)
    : db_(db), thread_pool_(config.worker_threads), config_(config) {
    // 初始化 64 个分片
    for (int i = 0; i < 64; ++i) {
        shards_.push_back(std::make_unique<Shard>());
    }
}

void ETLController::build_block_index(const std::vector<fs::path>& files) {
    LOG_INFO("Pass 1: Scanning block headers...");
    auto start = std::chrono::steady_clock::now();

    std::mutex map_mtx;
    std::atomic<size_t> total_blocks_scanned{0};

    // 1. 并行扫描所有文件
    std::vector<std::future<void>> scan_futures;
    for (const auto& p : files) {
        scan_futures.push_back(thread_pool_.enqueue([&, p]() {
            std::ifstream f(p, std::ios::binary | std::ios::ate);
            if (!f) {
                return;
            }

            size_t fileSize = f.tellg();
            std::vector<uint8_t> buf(fileSize);
            f.seekg(0);
            f.read(reinterpret_cast<char*>(buf.data()), fileSize);

            utils::SpanReader reader(buf);
            const uint32_t MAGIC = 0xD9B4BEF9;  // Mainnet Magic

            while (reader.remaining() >= 88) {  // Header(80) + Magic(4) + Len(4)
                uint64_t pos = reader.get_pos();

                // 读取 Magic
                std::array<uint8_t, 4> magic_bytes;
                std::memcpy(magic_bytes.data(), reader.current_ptr(), 4);
                parser::BlockParser::decrypt_span(magic_bytes, pos);
                uint32_t current_magic;
                std::memcpy(&current_magic, magic_bytes.data(), 4);

                if (current_magic != MAGIC) {
                    reader.skip(1);  // 寻找下一个 Magic
                    continue;
                }

                reader.skip(4);

                // 读取 Length
                std::array<uint8_t, 4> len_bytes;
                std::memcpy(len_bytes.data(), reader.current_ptr(), 4);
                parser::BlockParser::decrypt_span(len_bytes, pos + 4);

                uint32_t blen = 0;
                std::memcpy(&blen, len_bytes.data(), 4);
                reader.skip(4);

                if (reader.remaining() < blen || blen < 80) {
                    continue;
                }

                // 解析 Header
                std::array<uint8_t, 32> hash, prev;
                auto header_span = reader.read_bytes(80);

                if (parser::BlockParser::parse_header_only(header_span, pos + 8, hash, prev)) {
                    // 文件名通常是 blk00123.dat -> file_idx=123
                    std::string fname = p.filename().string();
                    uint32_t f_idx = std::stoi(fname.substr(3, 5));

                    std::lock_guard<std::mutex> lock(map_mtx);
                    block_registry_[hash] = {prev, f_idx, pos + 8, blen};
                    total_blocks_scanned++;

                    reader.skip(blen - 80);  // 跳过 Header 后剩余的 Body
                }
            }
        }));
    }

    for (auto& fut : scan_futures) {
        fut.get();
    }
    LOG_INFO("Pass 1 Done. Scanned blocks: %zu", total_blocks_scanned.load());

    // 2. 寻找创世区块
    std::array<uint8_t, 32> zeros{0};
    std::array<uint8_t, 32> genesis_hash{0};
    bool found_genesis = false;

    for (const auto& [hash, meta] : block_registry_) {
        if (meta.prev_hash == zeros) {
            genesis_hash = hash;
            found_genesis = true;
            break;
        }
    }
    if (!found_genesis) {
        LOG_ERROR("Genesis block not found!");
        return;
    }

    // 3. 构建区块树并寻找最长链 (Longest Chain Rule)
    std::unordered_map<std::array<uint8_t, 32>, std::vector<std::array<uint8_t, 32>>, BlockHashHasher> tree;
    for (const auto& [hash, meta] : block_registry_) {
        tree[meta.prev_hash].push_back(hash);
    }

    // DFS 寻找最深节点
    struct Node {
        std::array<uint8_t, 32> hash;
        size_t depth;
    };
    std::stack<Node> s;
    s.push({genesis_hash, 1});
    std::unordered_map<std::array<uint8_t, 32>, std::array<uint8_t, 32>, BlockHashHasher> best_prev;
    std::array<uint8_t, 32> tip_hash = genesis_hash;
    size_t max_depth = 1;

    while (!s.empty()) {
        Node curr = s.top();
        s.pop();
        if (curr.depth > max_depth) {
            max_depth = curr.depth;
            tip_hash = curr.hash;
        }
        if (tree.count(curr.hash)) {
            for (const auto& child : tree[curr.hash]) {
                best_prev[child] = curr.hash;
                s.push({child, curr.depth + 1});
            }
        }
    }

    // 回溯路径
    std::vector<ChainLink> reversed_chain;
    std::array<uint8_t, 32> it = tip_hash;
    while (true) {
        reversed_chain.push_back({it, block_registry_[it]});
        if (it == genesis_hash) {
            break;
        }
        it = best_prev[it];
    }
    std::reverse(reversed_chain.begin(), reversed_chain.end());
    linear_chain_ = std::move(reversed_chain);

    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::steady_clock::now() - start).count();
    LOG_INFO("Chain build complete. Height: %zu. Time: %lldms", linear_chain_.size(), (long long)ms);
}

void ETLController::run_import(const std::string& blocks_dir) {
    // 收集文件
    std::vector<fs::path> files;
    for (const auto& p : fs::directory_iterator(blocks_dir)) {
        if (p.path().filename().string().starts_with("blk") && p.path().extension() == ".dat") {
            files.push_back(p.path());
        }
    }
    std::sort(files.begin(), files.end());

    // Pass 1
    build_block_index(files);
    if (linear_chain_.empty()) {
        return;
    }

    // 断点恢复
    ProgressState prog = db_.get_progress();
    uint32_t start_height = prog.block_height;
    if (start_height >= linear_chain_.size()) {
        start_height = 0;
    }

    LOG_INFO("Pass 2: Syncing. Height %u -> %zu", start_height, linear_chain_.size() - 1);

    utils::ProgressTracker tracker(linear_chain_.size(), 0.05);

    // Pass 2: 顺序解析并应用状态
    for (uint32_t h = start_height; h < linear_chain_.size(); ++h) {
        if (g_stop_requested) {
            break;
        }

        const auto& item = linear_chain_[h];

        // 格式化文件名 blk00123.dat
        char fname[32];
        snprintf(fname, sizeof(fname), "blk%05d.dat", item.meta.file_idx);
        fs::path p = fs::path(blocks_dir) / fname;

        std::ifstream f(p, std::ios::binary);
        f.seekg(item.meta.offset);
        std::vector<uint8_t> buf(item.meta.size);
        f.read(reinterpret_cast<char*>(buf.data()), item.meta.size);

        auto b = parser::BlockParser::parse_full_block(std::move(buf), item.meta.offset);

        if (b.valid) {
            apply_block_parallel(b, h, b.block_time);

            tracker.update(item.meta.size + 8, b.txs.size());
            tracker.update_block_time(b.block_time);
            if (h % 1000 == 0) {
                tracker.maybe_print_status(h);
            }

            // 检查 Flush 阈值
            if (pending_count_ > config_.cache_threshold) {
                db_.stage_progress({item.meta.file_idx, item.meta.offset, h + 1, b.block_hash});
                flush_with_progress(h);
            }
        } else {
            LOG_ERROR("Block parse failed at height %u", h);
        }
    }
    final_flush(linear_chain_.size());
}

void ETLController::apply_block_parallel(const parser::ParsedBlock& b, uint32_t h, uint32_t t) {
    for (size_t tx_idx = 0; tx_idx < b.txs.size(); ++tx_idx) {
        const auto& tx = b.txs[tx_idx];

        // 1. 处理 Input (Spending UTXOs)
        if (tx_idx > 0 || !tx.inputs.empty()) {  // Coinbase 没有 input
            for (const auto& in : tx.inputs) {
                if (in.prev_hash == std::array<uint8_t, 32>{0}) {
                    continue;
                }

                utils::UTXOKey k;
                std::memcpy(k.hash, in.prev_hash.data(), 32);
                k.index = in.prev_index;

                // Shard Hash
                size_t s_idx = std::hash<utils::UTXOKey>{}(k) % shards_.size();

                std::string addr;
                uint64_t val = 0;
                bool found = false;

                // 查找 UTXO
                {
                    std::lock_guard<std::mutex> lock(shards_[s_idx]->mtx);
                    auto it = shards_[s_idx]->utxo_map.find(k);
                    if (it != shards_[s_idx]->utxo_map.end()) {
                        addr = it->second.record.address;
                        val = it->second.record.value;
                        found = true;

                        // 从缓存移除
                        if (it->second.is_dirty) {
                            shards_[s_idx]->utxo_dirty_keys.erase(k);
                            pending_count_--;
                        }
                        shards_[s_idx]->utxo_lru.erase(it->second.lru_it);
                        shards_[s_idx]->utxo_map.erase(it);

                        db_.stage_remove_utxo(k.to_db_key());
                        pending_count_++;
                    }
                }
                if (!found) {
                    auto db_u = db_.get_utxo(k.to_db_key());
                    if (db_u) {
                        addr = db_u->address;
                        val = db_u->value;
                        found = true;
                        db_.stage_remove_utxo(k.to_db_key());
                        pending_count_++;
                    }
                }

                if (found) {
                    if (WATCH_ADDRS.count(addr)) {
                        LOG_INFO("[WATCH] H=%u | Spend: Addr=%s Val=%llu", h, addr.c_str(), (unsigned long long)val);
                    }
                    update_balance_safe(addr, -static_cast<int64_t>(val), h, t);
                } else {
                    // Orphan input (UTXO not found yet, maybe out of order block file)
                    std::unique_lock lock(orphan_pool_mtx_);
                    if (orphan_pool_.size() >= config_.max_orphan_cache_size) {
                        auto tail = orphan_lru_.back();
                        orphan_pool_.erase(tail);
                        orphan_lru_.pop_back();
                    }
                    orphan_lru_.push_front(k);
                    OrphanValue ov{h, t};
                    orphan_pool_[k] = {ov, orphan_lru_.begin()};
                    db_.stage_orphan(k.to_db_key(), ov.serialize());
                    pending_count_++;
                }
            }
        }

        // 2. 处理 Output (Creating UTXOs)
        for (uint32_t i = 0; i < tx.outputs.size(); ++i) {
            const auto& out = tx.outputs[i];

            if (WATCH_ADDRS.count(out.address)) {
                LOG_INFO("[WATCH] H=%u | Recv: Addr=%s Val=%llu", h, out.address.c_str(),
                         (unsigned long long)out.value);
            }

            utils::UTXOKey k;
            std::memcpy(k.hash, tx.txid.data(), 32);
            k.index = i;

            // 检查是否有 Orphan 在等待这个 Output
            bool resolved = false;
            OrphanValue ov;
            {
                std::unique_lock lock(orphan_pool_mtx_);
                auto o_it = orphan_pool_.find(k);
                if (o_it != orphan_pool_.end()) {
                    resolved = true;
                    ov = o_it->second.value;
                    orphan_lru_.erase(o_it->second.lru_it);
                    orphan_pool_.erase(o_it);
                }
            }
            if (!resolved) {
                // Check disk orphan
                auto disk_o = db_.get_orphan(k.to_db_key());
                if (disk_o) {
                    resolved = true;
                    ov = OrphanValue::deserialize(*disk_o);
                }
            }

            if (resolved) {
                // 这个 Output 立刻被消费了 (Resolved Orphan)
                db_.stage_remove_orphan(k.to_db_key());
                update_balance_safe(out.address, out.value, h, t);                                       // 加钱
                update_balance_safe(out.address, -static_cast<int64_t>(out.value), ov.height, ov.time);  // 减钱
                resolved_count_++;
                pending_count_++;
            } else {
                // 新的 UTXO，存起来
                update_balance_safe(out.address, out.value, h, t);

                size_t s_idx = std::hash<utils::UTXOKey>{}(k) % shards_.size();
                std::lock_guard<std::mutex> lock(shards_[s_idx]->mtx);

                // LRU Eviction
                if (shards_[s_idx]->utxo_map.size() >= config_.max_total_items / 64) {
                    auto tail = shards_[s_idx]->utxo_lru.back();
                    if (!shards_[s_idx]->utxo_map[tail].is_dirty) {
                        shards_[s_idx]->utxo_map.erase(tail);
                        shards_[s_idx]->utxo_lru.pop_back();
                    }
                }

                shards_[s_idx]->utxo_lru.push_front(k);
                shards_[s_idx]->utxo_map[k] = {{out.value, out.address}, true, shards_[s_idx]->utxo_lru.begin()};
                shards_[s_idx]->utxo_dirty_keys.insert(k);
                pending_count_++;
            }
        }
    }
}

void ETLController::update_balance_safe(const std::string& a, int64_t d, uint32_t h, uint32_t t) {
    if (a == "empty_script") {
        return;
    }

    size_t s_idx = std::hash<std::string>{}(a) % shards_.size();
    std::lock_guard<std::mutex> lock(shards_[s_idx]->mtx);

    auto it = shards_[s_idx]->addr_map.find(a);
    if (it == shards_[s_idx]->addr_map.end()) {
        // Load from DB or create new
        if (shards_[s_idx]->addr_map.size() >= config_.max_total_items / 128) {
            auto tail = shards_[s_idx]->addr_lru.back();
            if (!shards_[s_idx]->addr_map[tail].is_dirty) {
                shards_[s_idx]->addr_map.erase(tail);
                shards_[s_idx]->addr_lru.pop_back();
            }
        }
        auto db_r = db_.get_address(a);
        shards_[s_idx]->addr_lru.push_front(a);
        it = shards_[s_idx]
                 ->addr_map
                 .emplace(
                     a, Shard::AddrEntry{db_r ? *db_r : btc::AddressRecord{}, false, shards_[s_idx]->addr_lru.begin()})
                 .first;
    } else {
        // Update LRU
        shards_[s_idx]->addr_lru.splice(shards_[s_idx]->addr_lru.begin(), shards_[s_idx]->addr_lru, it->second.lru_it);
    }

    auto& entry = it->second;
    // uint64_t old_bal = entry.record.balance;

    if (d < 0) {
        uint64_t v = (uint64_t)(-d);
        entry.record.balance = (entry.record.balance < v) ? 0 : entry.record.balance - v;
    } else {
        entry.record.balance += d;
    }

    if (t >= entry.record.last_timestamp) {
        entry.record.block_height = h;
        entry.record.last_timestamp = t;
    }
    if (!entry.is_dirty) {
        entry.is_dirty = true;
        shards_[s_idx]->addr_dirty_keys.insert(a);
        pending_count_++;
    }
}

void ETLController::flush_with_progress(uint32_t height) {
    auto start = std::chrono::high_resolution_clock::now();

    for (size_t i = 0; i < shards_.size(); ++i) {
        std::lock_guard<std::mutex> lock(shards_[i]->mtx);

        // Flush Addresses
        for (const auto& a : shards_[i]->addr_dirty_keys) {
            db_.stage_address(a, shards_[i]->addr_map[a].record);
            shards_[i]->addr_map[a].is_dirty = false;
            if (db_.batch_count() >= 50000) {
                db_.commit_batch();
            }
        }
        shards_[i]->addr_dirty_keys.clear();

        // Flush UTXOs
        for (const auto& k : shards_[i]->utxo_dirty_keys) {
            db_.stage_utxo(k.to_db_key(), shards_[i]->utxo_map[k].record);
            shards_[i]->utxo_map[k].is_dirty = false;
            if (db_.batch_count() >= 50000) {
                db_.commit_batch();
            }
        }
        shards_[i]->utxo_dirty_keys.clear();
    }
    db_.commit_batch();
    pending_count_ = 0;

    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::high_resolution_clock::now() - start)
                  .count();
    LOG_INFO("Flush H=%u: %lldms | Orphans: %zu", height, (long long)ms, orphan_pool_.size());
}

void ETLController::final_flush(uint32_t h) {
    flush_with_progress(h);
}
}  // namespace btc::etl
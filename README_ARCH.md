
# HPC Bitcoin Collision System Architecture

## 1. 核心设计哲学 (Core Philosophies)

1.  **CPU 与 GPU 彻底解耦 (Decoupling)**: CPU 只负责“划地盘(生成大段任务区间)”和“后处理校验”，GPU `__global__` 内核负责包揽从随机数到最终地址匹配的所有脏活累活。
2.  **消除 PCIe 带宽瓶颈 (Zero-Transfer Filtering)**: 不将亿级公钥传回主机，而是将全网有余额地址的 Bloom Filter (仅几十MB) 常驻 VRAM，在 GPU 端拦截 99.99% 的无用地址。
3.  **状态自愈与分布式防碰撞 (Self-Healing & Distributed)**: 各个节点互不通信，通过在 OSS 上的文件锁和 JSON 状态表，实现去中心化的进度合并。

## 2. 全景架构交互图 (System Architecture Diagram)

```text
                               +-------------------------------------------------+
                               |              Cloud / Distributed                |
                               |  [ Aliyun OSS (AWS S3 SDK) ]                    |
                               |  - global_state.json (ETag Tracked)             |
                               |  - global_state.lock (TTL Preemption)           |
                               +-----------------------+-------------------------+
                                                       | (Distributed Sync)
+------------------------------------------------------v-----------------------------------------------------+
|                              [ Pipeline Controller (The Conductor) ]                                       |
|                                                                                                            |
|  +------------------------+          (Entropy Batch)           +----------------------------------------+  |
|  |[ Producer ]            | ---------------------------------> |            [ GPU Worker ]              |  |
|  | 1. Request Assignment  |                                    | 1. Pull Batch from Pool                |  |
|  | 2. Smart Jump Logic    |       +--------------------+       | 2. Launch CUDA Kernel                  |  |
|  | 3. Slice to Mini-Batch | ----> |   Entropy Pool     | ----> | 3. Wait for Execution                  |  |
|  |                        |       | (Blocking Queue &  |       | 4. Commit Range to State Engine        |  |
|  +-----------^------------+       |   Backpressure)    |       | 5. Forward Hits to Result Processor    |  |
|              |                    +--------------------+       +-------------------+--------------------+  |
|      (Request Range)                                                               | (Hits: Entropy + Type)|
|              |                                                                     v                       |
|  +-----------v------------+       +--------------------+       +-------------------+--------------------+  |
|  |    [ State Engine ]    |       |[ Sync / Report ]   |       |        [ Result Processor ]            |  |
|  | - Interval Merging     | <---- | - Jitter Sync      |       | 1. Re-derive PrivKey/Address on CPU    |  |
|  | - Fragment Swallowing  |       | - Hashrate Calc    |       | 2. Double check with Balance DB        |  |
|  |                        |       | - WeChat Telemetry |       | 3. Trigger WeChat Alert on True Hit    |  |
|  +-----------+------------+       +---------+----------+       +-------------------+--------------------+  |
|              | (WriteBatch)                 |                                      |                       |
|  +-----------v------------+                 |                          +-----------v------------+          |
|  | [ RocksDB Adapter ]    | <---------------+                          |  [ WeChat Webhook ]    |          |
|  | - Local WAL            |     (Periodic status report)               |  - Alert Channel       |          |
|  | - Interval Persistence |                                            +------------------------+          |
|  +------------------------+                                                                                |
+------------------------------------------------------------------------------------------------------------+

      ====== Data Preparation (ETL) ======                    ====== GPU VRAM (Execution) ======
+-----------------------+    +-------------------+        +--------------------------------------------------+
|[ Bitcoin Core ]       |    | [ BalanceLoader ] |        | [ CUDA Kernel: launcher.cu ]                     |
| chainstate (LevelDB)  | -> | JSON/Binary Parse |        |                                                  |
+-----------------------+    +---------+---------+        | 1. apply_index_to_entropy()                      |
                                       |                  | 2. BIP39: entropy_to_mnemonic()                  |
                                       v                  | 3. BIP39: mnemonic_to_seed()  [PBKDF2]           |
                         +-------------+-------------+    | 4. BIP32: get_master_key()                       |
                         |     Balance Data          |    | 5. BIP44/84/86: derive_from_path()               |
                         | 1. BalanceDatabase (RAM)  |    | 6. SECP256K1: generate_public_key() [Win Table]  |
                         | 2. Bloom Filter (VRAM) ->----->| 7. Bloom Check -> atomicAdd(&d_hit_count)        |
                         +---------------------------+    +--------------------------------------------------+
```

## 3. 核心子系统剖析 (Subsystem Deep Dive)

### 3.1 状态机引擎 (`StateEngine` & `RocksDBAdapter`)
系统将“计算过的熵”视为一条不断增长的贪吃蛇。因为可能存在数万台机器或者反复的启停，这条蛇会有很多“碎片”。
*   **数据结构**：`std::map<uint32_t, std::map<uint256_t, WorkRange>>`。第一层是熵的长度（16到32字节），第二层是起始熵的哈希。
*   **合并算法**：每当一个 Batch 完成，引擎使用 `upper_bound` 查找左右邻居，如果发生重叠，则将它们吞并为一个巨大的 `WorkRange`，并通过 `RocksDB WriteBatch` 原子删除旧区间、写入新区间。

### 3.2 CUDA 执行管线 (`launcher.cu` & `crypto/`)
这是整个系统的性能心脏。
*   **单线程完整全链路**：不同于传统的先算完所有公钥再算哈希的流水线写法，本项目让 GPU 上的**单个线程**走完 `Entropy -> 助记词 -> Seed -> 私钥 -> 公钥 -> Hash160 -> 布隆过滤` 的全部流程。虽然增加了寄存器压力（PBKDF2 的上下文很重），但省去了极大的 Global Memory 读写带宽消耗。
*   **Secp256k1 预计算表**：在 `secp256k1::init()` 中，CPU 会生成一张 64KB 的 Affine 坐标查表，传到 GPU。这使得标量乘法 (Scalar Multiplication) 的速度提升了十倍以上。

### 3.3 数据加载与双重验证 (`BalanceLoader` & `ResultProcessor`)
布隆过滤器 (Bloom Filter) 存在误报率 (False Positive)。
*   **Device 端 (过滤)**：GPU 上只有布隆过滤器，对生成的 Hash160 快速查询，不匹配直接丢弃。
*   **Host 端 (确核)**：GPU 命中后，只回传少量的 `KernelHit` 结构体（包含基础熵和偏移量）。CPU 中的 `ResultProcessor` 接管，重新派生出该地址，并在 `BalanceDatabase`（基于内存的排序哈希数组，精确无误报）中进行 $O(\log N)$ 的二分查找。如果再次命中，则是真碰撞。

### 3.4 交互与监控 (`GuiEngine` & `SessionMonitor`)
对于 Windows 矿机环境的极致优化：
*   采用了底层 Hook 手段 (`common::StdOutCapture`) 截取了由 `printf` 在 CUDA Kernel 中输出的底层信息，将其推送到 ImGui 的渲染日志中。
*   调用 `WTSRegisterSessionNotification`，一旦监测到用户锁屏 (`WTS_SESSION_LOCK`)，触发 Pipeline 唤醒；用户一旦输入密码解锁，立刻 `pause()` 暂停显卡运算，做到“深藏功与名”。


# HPC Bitcoin Collision Research Framework (Ada Lovelace Edition)

![C++20](https://img.shields.io/badge/C%2B%2B-20-blue.svg) ![CUDA](https://img.shields.io/badge/CUDA-Highly%20Optimized-76B900.svg) ![RocksDB](https://img.shields.io/badge/RocksDB-State%20Storage-red.svg) ![ImGui](https://img.shields.io/badge/GUI-ImGui%2BDX11-purple.svg)

这是一个**工业级、极高性能、支持多机分布式协同**的比特币地址空间探索与碰撞研究平台。项目完全基于 C++20 编写，抛弃了慢速的 OpenSSL 和 libsecp256k1，原生手写了底层的密码学原语，并在 NVIDIA GPU 上进行了深度的 PTX 级指令优化。

> **⚠️ 安全免责声明 (Security Disclaimer)**
> 本项目属于**概念验证 (Proof of Concept)**，仅供学术研究、安全审计与高性能计算(HPC)学习使用。请勿用于非法扫描或盗取他人资产。作者不对任何滥用行为负责。

## ✨ 核心特性 (Key Features)

### 🚀 极限 GPU 性能 (Extreme GPU Performance)
*   **全手写密码学内核**：纯 CUDA 实现的 SHA256, SHA512, RIPEMD160，包含针对 `bswap` 和 `rotr` 的 PTX 内联汇编级优化。
*   **高速椭圆曲线**：Secp256k1 采用 Windowed Method 预计算表 (64KB) 驻留显存，实现极速的 Point Addition 与 Point Doubling。
*   **On-Device 过滤**：VRAM 级的并行布隆过滤器 (Bloom Filter)，在 GPU 端直接完成地址拦截，仅将 Hit(命中) 结果回传 CPU，打破 PCIe 带宽瓶颈。

### 🌐 分布式协同与容灾 (Distributed State Machine)
*   **区间合并算法**：内存级 $O(\log N)$ 的多维区间树 (WorkRange)，支持 16~32 字节熵空间的物理隔离。
*   **断点续传与防撞车**：基于 Aliyun OSS (AWS S3 SDK) 的分布式文件锁与 ETag 状态同步。数百台机器可共享同一套 `config.toml` 并自动切割未探索的熵空间 (Smart Fast-Forward)。
*   **RocksDB WAL**：本地状态实时下刷 RocksDB，哪怕机器突然断电，重启后也能精准恢复到上次计算的熵索引。

### 🏭 现代比特币协议全覆盖 (Full BIP Stack)
*   **BIP39 & BIP32**：高度并行的 PBKDF2-HMAC-SHA512 种子派生及分层确定性推导。
*   **多地址类型**：同时支持 **P2PKH** (Legacy 1...), **P2WPKH** (Native SegWit bc1q...)，以及最前沿的 **BIP-86 Taproot P2TR** (Bech32m bc1p...)，内置完整的 Even-Y Tweak 计算。

### 📊 超大规模数据处理 (Data & ETL)
*   **双擎 ETL 解析器**：
    *   *Modern Mode*: 直接解析 Bitcoin Core `chainstate` (LevelDB)，秒级导出全网 UTXO。包含变长整数(VarInt)和金额/脚本的解压缩算法。
    *   *Legacy Mode*: 多线程并发解析原始 `blk*.dat` 区块文件，自建 UTXO 生命周期树。
*   **零开销内存库**：采用 SoA (Structure of Arrays) 布局的内存二分查找树，亿级地址余额加载仅需极低内存。

### 🖥️ Windows 桌面级体验 (Smart GUI)
*   **DX11 + ImGui Frontend**：提供完整的可视化仪表盘 (Hashrate, Uptime, Coverage)。
*   **锁屏感知 (Session Monitor)**：通过 Windows API 监听会话状态，人在使用电脑时自动暂停保护 GPU 算力，锁屏离开时自动全速开挖。
*   **底层劫持 (StdOut Capture)**：截获 CUDA Kernel 内的 `printf`，将其无缝重定向至日志文件与 GUI 界面。

## 📂 工程结构 (Architecture Directory)

```text
.
├── src/
│   ├── bip/          # 比特币协议层 (HDWallet, Base58, Bech32)
│   ├── common/       # 基础类型, 双路日志系统, 配置解析
│   ├── crypto/       # CUDA 优化的 Hash 与 Secp256k1 算法
│   ├── data/         # 余额数据加载, 内存数据库, GPU 布隆过滤器
│   ├── device/       # CUDA Launcher 与 Kernel 入口
│   ├── etl/          # 区块链数据清洗 (LevelDB 解析, 脚本转地址)
│   ├── gui/          # ImGui 渲染层与 Windows 会话监控
│   ├── notification/ # 异步企业微信 Webhook 报警
│   ├── pipeline/     # 生产者-消费者流水线 (池化管理, 二次校验)
│   └── state/        # 区间合并状态机与 OSS/RocksDB 分布式同步
├── tools/            # 辅助工具 (Hex/助记词互转)
└── tests/            # 覆盖全链路的 GTest 单元测试与测试向量
```

## 🛠️ 构建与编译 (Build & Configuration)

本项目使用 CMake 构建系统，并深度集成了 `vcpkg` 依赖管理。

### 1. 前置要求
*   **CMake**: >= 3.20
*   **CUDA Toolkit**: >= 11.0 (仅 GPU 模式需要)
*   **vcpkg**: 必须安装并设置 `VCPKG_ROOT` 环境变量
*   **编译器**: MSVC 2022 (Windows) 或 GCC 11+ (Linux)

### 2. 条件编译选项 (Feature Flags)
你可以通过 `cmake -D选项=ON/OFF` 来定制二进制文件的功能：

| 选项 | 描述 | 默认值 |
| :--- | :--- | :--- |
| `USE_CUDA` | 启用 NVIDIA GPU 加速内核。关闭则回退至纯 CPU 模式。 | `ON` (macOS除外) |
| `ENABLE_GUI` | 构建基于 ImGui + DX11 的图形化界面 (仅 Windows)。 | `ON` |
| `ENABLE_LEGACY_ETL` | 启用传统的区块解析逻辑 (需 RocksDB 中间层)。 | `OFF` |
| `GPU_LOG_LEVEL` | 控制编译进 GPU 内核的日志级别 (0-Trace, 2-Info, 6-Off)。 | `2 (Info)` |

### 3. 编译指令示例

#### A. 生产环境全功能编译 (Windows + GPU + GUI)
最适合 RTX 4090/3090 等高端显卡。
```bash
cmake --preset vs \
      -DUSE_CUDA=ON \
      -DENABLE_GUI=ON \
      -DCMAKE_CUDA_ARCHITECTURES=89
cmake --build build --config Release
```
*(注：`89` 对应 Ada Lovelace 架构/40系卡, `86` 对应 Ampere 架构/30系卡)*

#### B. 高性能 ETL 解析模式 (Linux 服务器)
启用旧版区块解析逻辑，用于深度分析 `blk*.dat` 文件。
```bash
cmake -B build \
      -DCMAKE_TOOLCHAIN_FILE=$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake \
      -DENABLE_LEGACY_ETL=ON \
      -DENABLE_GUI=OFF
cmake --build build --config Release
```

#### C. 开发与调试模式 (CPU Only)
无需显卡，适合在 macOS 或 Linux 笔记本上进行逻辑开发。
```bash
cmake -B build \
      -DCMAKE_TOOLCHAIN_FILE=$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake \
      -DUSE_CUDA=OFF
cmake --build build --config Debug
```

### 4. 运行组件
*   **地址分析工具**: `./build/bin/btc_analyzer` (支持 `export_chainstate` 和 `legacy_etl`)
*   **矿机命令行版**: `./build/bin/btc_miner`
*   **矿机图形化版**: `./build/bin/btc_miner_gui.exe` (Windows 推荐)
*   **验证助手**: `./build/bin/btc_helper` (用于 Hex <-> 助记词 <-> 地址的快速互转)

## 结果验证参考
* https://bitaps.com/mnemonic
* https://iancoleman.io/bip39/

## 📄 许可证

MIT License. 欢迎 Fork 和 PR！

---
*Powered by C++20 & NVIDIA CUDA. Authored by htoonow.*


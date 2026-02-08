/**
 * @file main_gui.cpp
 * @brief Windows GUI 入口主文件 (完整业务逻辑版)
 * @details 
* 组装所有模块：
 * 1. GuiEngine: 负责窗口和渲染循环。
 * 2. PipelineController: 负责挖矿业务逻辑。
 * 3. SessionMonitor: 负责监听锁屏/解锁。
 * 4. StdOutCapture & LoggerDual: 负责日志显示。
 * 
 * 1. 严格复刻 CLI 版本的业务启动流程：OSS 同步 -> 余额库加载 -> GPU 上传。
 * 2. 实现“点叉最小化”与“CLOSE 按钮完全退出”。
 * 3. 完善状态显示面板，包含 Uptime、算力和全量 Key 计数。
 * 
 */

#ifdef _WIN32
// --- 严格的 Windows 头文件顺序 ---
#include <windows.h>
#include <shellapi.h>
#include <tchar.h>
#include <wtsapi32.h>

// --- 第三方库 ---
#include <imgui.h>
#include <atomic>
#include <chrono>
#include <deque>
#include <filesystem>
#include <format>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// --- 核心业务逻辑 ---
#include "common/Config.h"
#include "common/LoggerDual.h"
#include "common/StdOutCapture.h"
#include "data/BalanceLoader.h"
#include "data/DataSyncer.h"
#include "gui/GuiEngine.h"
#include "gui/SessionMonitor.h"
#include "notification/WechatNotifier.h"
#include "pipeline/PipelineController.h"
#include "state/StateEngine.h"

using namespace btc;

// --- 全局应用状态 ---
struct AppState {
    std::shared_ptr<pipeline::PipelineController> pipeline;
    std::shared_ptr<state::StateEngine> state_engine;
    
    // 加载状态
    std::atomic<bool> is_loading{true};
    std::string loading_status = "Initializing...";
    float loading_progress = 0.0f;
    
    // 逻辑控制位
    std::atomic<bool> manual_paused{false}; // 用户手动点击了暂停
    std::atomic<bool> auto_mode{true};      // 锁屏自动运行开关
    std::atomic<bool> session_locked{false};// 当前 Windows 是否处于锁屏状态

    // 日志缓冲区 (Ring Buffer)
    std::deque<std::string> host_logs;
    std::mutex log_mutex;
    
    // 统计数据缓存
    pipeline::PipelineStats stats_cache;
    std::chrono::steady_clock::time_point app_start_time;

    AppState() : app_start_time(std::chrono::steady_clock::now()) {}
};

static AppState g_app;

// --- 格式化辅助 ---
std::string format_duration(uint32_t total_sec) {
    uint32_t h = total_sec / 3600;
    uint32_t m = (total_sec % 3600) / 60;
    uint32_t s = total_sec % 60;
    return std::format("{:02d}:{:02d}:{:02d}", h, m, s);
}

// --- 日志分发 ---
void gui_log_sink(int level, const std::string& msg) {
    std::lock_guard<std::mutex> lock(g_app.log_mutex);
    g_app.host_logs.push_back(msg);
    if (g_app.host_logs.size() > 800) g_app.host_logs.pop_front();
}

// --- 核心业务：自动/手动状态协调 ---
void process_automation_logic() {
    if (!g_app.pipeline) return;

    // 手动暂停具有最高优先级，覆盖一切自动逻辑
    if (g_app.manual_paused) {
        if (!g_app.pipeline->is_paused()) {
            g_app.pipeline->pause();
        }
        return;
    }

    // 自动模式逻辑：仅当用户没点手动暂停时生效
    if (g_app.auto_mode) {
        if (g_app.session_locked) {
            // 锁屏状态：确保运行
            if (g_app.pipeline->is_paused()) g_app.pipeline->resume();
        } else {
            // 解锁状态：确保暂停 (保护 GPU 资源用于桌面交互)
            if (!g_app.pipeline->is_paused()) g_app.pipeline->pause();
        }
    } else {
        // 非自动模式：只要没点手动暂停，就一直跑
        if (g_app.pipeline->is_paused()) g_app.pipeline->resume();
    }
}

// --- 核心业务：完整初始化流程 (搬迁自 CLI main.cpp) ---
void async_business_init() {
    try {
        LOG_INFO("MainGUI: Starting full business initialization sequence...");

        // 1. 初始化状态引擎
        g_app.loading_status = "Initializing State Engine (RocksDB)...";
        g_app.loading_progress = 0.1f;
        g_app.state_engine = std::make_shared<state::StateEngine>();
        if (!g_app.state_engine->init()) {
            throw std::runtime_error("State Engine initialization failed. Check btc_state.db access.");
        }

        // 2. 数据同步 (OSS 下载)
        if (g_config.system.mode != 0) {
            g_app.loading_status = "Syncing balance files from OSS...";
            g_app.loading_progress = 0.2f;
            auto oss_for_sync = std::make_shared<state::OSSSync>();
            if (oss_for_sync->init()) {
                data::DataSyncer syncer(oss_for_sync);
                if (!syncer.sync_balance_file()) {
                    LOG_WARN("Data sync failed, will try to use local files if they exist.");
                }
            }
        }

        // 3. 加载二进制余额库与布隆过滤器 (最耗时、耗内存操作)
        g_app.loading_status = "Loading Balance Database & Bloom Filter...";
        g_app.loading_progress = 0.4f;
        
        std::shared_ptr<data::BloomFilter> bloom_filter;
        std::shared_ptr<data::BalanceDatabase> balance_db;

        if (g_config.system.mode == 0) {
            // Benchmark 模式，仅创建空过滤器
            LOG_INFO("Running in Benchmark Mode, skipping data load.");
            bloom_filter = std::make_shared<data::BloomFilter>(1000, 0.001);
        } else {
            // 生产模式：加载真实数据
            if (!std::filesystem::exists(g_config.data.balance_bin_path)) {
                throw std::runtime_error("Balance file missing: " + g_config.data.balance_bin_path);
            }
            
            // 使用原有的 BalanceLoader
            auto result = data::BalanceLoader::load_all(
                g_config.data.balance_bin_path,
                g_config.data.bloom_filter_path,
                50000000, 0.0001
            );
            bloom_filter = result.bloom_filter;
            balance_db = result.balance_db;
        }

        if (!bloom_filter) throw std::runtime_error("Failed to create BloomFilter.");

        // 4. GPU 显存同步
        g_app.loading_status = "Uploading Filter Data to GPU VRAM...";
        g_app.loading_progress = 0.8f;
        bloom_filter->to_device();

        // 5. 初始化流水线控制器
        g_app.loading_status = "Starting Pipeline Controller...";
        g_app.loading_progress = 0.9f;

        auto notifier = std::make_shared<notification::WechatNotifier>(g_config.wechat);
        pipeline::PipelineController::Config p_config;
        p_config.gpu_id = g_config.system.gpu_id;
        p_config.batch_size = g_config.system.batch_size;
        p_config.assignment_size = g_config.system.assignment_size;
        p_config.batch_interval_ms = g_config.system.batch_interval_ms;

        g_app.pipeline = std::make_shared<pipeline::PipelineController>(
            g_app.state_engine, notifier, p_config
        );
        g_app.pipeline->set_bloom_filter(bloom_filter);
        g_app.pipeline->set_balance_db(balance_db);

        // 正式启动线程
        g_app.pipeline->start();
        
        // 如果是 GUI 启动，初始设为暂停，由 automation 逻辑根据锁屏状态唤醒
        g_app.pipeline->pause();

        g_app.loading_progress = 1.0f;
        g_app.is_loading = false;
        LOG_INFO("MainGUI: All business modules ready.");

    } catch (const std::exception& e) {
        LOG_CRITICAL("MainGUI: Fatal initialization error: %s", e.what());
        g_app.loading_status = std::string("CRITICAL ERROR: ") + e.what();
        // 保持 is_loading = true，使用家会在 Loading 界面看到报错
    }
}

// --- UI 渲染逻辑 ---
void draw_ui_frame() {
    if (g_app.is_loading) {
        ImGui::SetNextWindowPos({0, 0});
        ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
        ImGui::Begin("LoadingScreen", nullptr, ImGuiWindowFlags_NoDecoration);
        
        float win_w = ImGui::GetWindowWidth();
        float win_h = ImGui::GetWindowHeight();
        
        ImGui::SetCursorPos({win_w * 0.1f, win_h * 0.4f});
        ImGui::Text("BTC Miner HPC - Ada Lovelace Edition");
        
        ImGui::SetCursorPos({win_w * 0.1f, win_h * 0.5f});
        ImGui::ProgressBar(g_app.loading_progress, {win_w * 0.8f, 30});
        
        ImGui::SetCursorPos({win_w * 0.1f, win_h * 0.6f});
        ImGui::TextColored({0.7f, 0.7f, 0.7f, 1.0f}, "%s", g_app.loading_status.c_str());
        
        ImGui::End();
        return;
    }

    // 核心自动化逻辑更新
    process_automation_logic();

    // 绘制主面板
    ImGui::SetNextWindowPos({0, 0});
    ImGui::SetNextWindowSize(ImGui::GetIO().DisplaySize);
    ImGui::Begin("MainPanel", nullptr, ImGuiWindowFlags_NoDecoration);

    if (g_app.pipeline) g_app.stats_cache = g_app.pipeline->get_stats();

    // --- 1. 状态指示器 ---
    ImGui::Text("System Status:"); ImGui::SameLine();
    if (g_app.stats_cache.is_paused) ImGui::TextColored({1, 1, 0, 1}, "PAUSED");
    else if (g_app.stats_cache.is_running) ImGui::TextColored({0, 1, 0, 1}, "RUNNING");
    else ImGui::TextColored({0.5, 0.5, 0.5, 1}, "IDLE");

    ImGui::Separator();

    // --- 2. 信息面板 (Dashboard) ---
    ImGui::Columns(2, "stats_cols", false);
    ImGui::SetColumnWidth(0, ImGui::GetWindowWidth() * 0.4f);

    ImGui::Text("App Uptime:"); ImGui::NextColumn(); 
    ImGui::Text("%s", format_duration(g_app.stats_cache.app_uptime_sec).c_str()); ImGui::NextColumn();

    ImGui::Text("Mining Uptime:"); ImGui::NextColumn(); 
    ImGui::Text("%s", format_duration(g_app.stats_cache.mining_uptime_sec).c_str()); ImGui::NextColumn();

    ImGui::Text("Current Hashrate:"); ImGui::NextColumn(); 
    ImGui::Text("%.2f MH/s", g_app.stats_cache.current_hashrate / 1e6); ImGui::NextColumn();

    ImGui::Text("Session Average:"); ImGui::NextColumn(); 
    ImGui::Text("%.2f MH/s", g_app.stats_cache.average_hashrate / 1e6); ImGui::NextColumn();

    ImGui::Text("Total Keys Checked:"); ImGui::NextColumn(); 
    ImGui::Text("%llu M", g_app.stats_cache.total_keys_checked / 1000000); ImGui::NextColumn();

    ImGui::Columns(1);
    ImGui::Separator();

    // --- 3. 交互控制区 ---
    ImGui::Checkbox("Auto-Mining when Windows Locked", (bool*)&g_app.auto_mode);
    if (ImGui::IsItemHovered()) ImGui::SetTooltip("When ON, computation pauses when you are active to protect GPU performance.");

    float btn_w = 140.0f;
    if (ImGui::Button(g_app.manual_paused ? "RESUME (Manual)" : "PAUSE (Manual)", {btn_w, 40})) {
        g_app.manual_paused = !g_app.manual_paused;
        LOG_INFO("UI: Manual state flipped to %s", g_app.manual_paused ? "PAUSE" : "RESUME");
    }

    ImGui::SameLine(ImGui::GetWindowWidth() - btn_w - 15);
    ImGui::PushStyleColor(ImGuiCol_Button, {0.8f, 0.1f, 0.1f, 1.0f});
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, {1.0f, 0.2f, 0.2f, 1.0f});
    if (ImGui::Button("CLOSE MINER", {btn_w, 40})) {
        LOG_INFO("UI: Close requested via button.");
        ::PostQuitMessage(0);
    }
    ImGui::PopStyleColor(2);

    // --- 4. 混合日志区 ---
    ImGui::Spacing();
    ImGui::Text("Activity Logs:");
    ImGui::BeginChild("LogScroll", {0, 0}, true);
    
    // Host 消息
    {
        std::lock_guard<std::mutex> lock(g_app.log_mutex);
        for (const auto& log : g_app.host_logs) {
            ImGui::TextUnformatted(log.c_str());
        }
    }
    
    // 捕获的 Stdout (Kernel) 消息
    auto kernel_lines = common::StdOutCapture::instance().get_recent_lines();
    for (const auto& k : kernel_lines) {
        ImGui::TextColored({0.4f, 0.9f, 0.4f, 1.0f}, "[Kernel] %s", k.c_str());
    }

    if (ImGui::GetScrollY() >= ImGui::GetScrollMaxY()) ImGui::SetScrollHereY(1.0f);
    ImGui::EndChild();

    ImGui::End();
}

// --- Windows 程序入口 ---
int APIENTRY WinMain(HINSTANCE hInst, HINSTANCE hPrev, LPSTR lpCmd, int nShow) {
    // 1. 启动底层管道捕获 (针对 CUDA printf)
    common::StdOutCapture::instance().start();

    // 2. 环境初始化
    g_config = AppConfig::load("config.toml");
    InitLoggingDual(g_config.system.log_dir, "gui_app", g_config.system.log_level);
    RegisterGuiLogger(gui_log_sink);

    LOG_INFO("===============================================");
    LOG_INFO("   BTC Miner GUI - Windows Desktop Edition     ");
    LOG_INFO("===============================================");

    // 3. 启动异步业务加载线程
    std::thread(async_business_init).detach();

    // 4. 启动图形引擎 (DX11)
    gui::GuiEngine gui_engine;
    if (!gui_engine.init_gui("BTC High Performance Miner (RTX 4090)", 900, 700)) {
        return -1;
    }

    // 5. 注册会话监听 (锁屏自动控制)
    gui::SessionMonitor monitor;
    monitor.init(gui_engine.get_hwnd(), [](bool locked) {
        g_app.session_locked = locked;
        LOG_INFO("Session: Windows state changed -> %s", locked ? "LOCKED" : "UNLOCKED");
    });

    // 6. 进入阻塞主循环
    // 第二个 lambda 用于处理点叉操作：返回 true 则退出消息循环，返回 false 则只是隐藏窗口
    gui_engine.run(draw_ui_frame, []() -> bool {
        LOG_INFO("UI: Close window button clicked. Minimizing to tray...");
        // 实际上 GuiEngine 的 wnd_proc 已经处理了 SW_HIDE，这里直接返回 false 阻止销毁进程
        return false; 
    });

    // 7. 优雅退出序列
    LOG_INFO("MainGUI: Initiating graceful shutdown...");
    if (g_app.pipeline) {
        g_app.pipeline->stop();
    }
    
    monitor.shutdown();
    common::StdOutCapture::instance().stop();
    
    LOG_INFO("MainGUI: Shutdown complete. Final key covered: %llu", 
             g_app.state_engine ? g_app.state_engine->get_total_keys_covered() : 0);

    // 强制终止，防止后台线程僵死导致进程不下线
    ExitProcess(0);
    return 0;
}
#endif
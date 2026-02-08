#include "common/Logger.h"

#include <spdlog/sinks/hourly_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>

#include <filesystem>
#include <vector>

namespace btc::log {

void init(const std::string& log_dir, bool debug_mode) {
    namespace fs = std::filesystem;
    if (!fs::exists(log_dir)) {
        fs::create_directories(log_dir);
    }

    // Console Sink
    auto console_sink = std::make_shared<spdlog::sinks::stdout_color_sink_mt>();
    console_sink->set_pattern("[%H:%M:%S] [%^%l%$] %v");

    // File Sink (Hourly)
    std::string log_path = (fs::path(log_dir) / "miner.log").string();
    auto file_sink = std::make_shared<spdlog::sinks::hourly_file_sink_mt>(log_path, 0, 0);
    file_sink->set_pattern("[%Y-%m-%d %H:%M:%S.%e] [%l] %v");

    std::vector<spdlog::sink_ptr> sinks{console_sink, file_sink};
    auto logger = std::make_shared<spdlog::logger>("main", sinks.begin(), sinks.end());

    if (debug_mode) {
        logger->set_level(spdlog::level::debug);
        logger->flush_on(spdlog::level::debug);
    } else {
        logger->set_level(spdlog::level::info);
        logger->flush_on(spdlog::level::warn);
    }

    spdlog::set_default_logger(logger);
}

}  // namespace btc::log
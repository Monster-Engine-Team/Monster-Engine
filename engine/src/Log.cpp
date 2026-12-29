
#include <engine/Log.h>
#include "engine/core/Project.h"
#include <spdlog/sinks/rotating_file_sink.h>
#include <spdlog/sinks/stdout_color_sinks.h>

namespace se {
static std::shared_ptr<spdlog::logger> g_logger;

void LogInit(bool toFile) {
    std::vector<spdlog::sink_ptr> sinks;
    sinks.push_back(std::make_shared<spdlog::sinks::stdout_color_sink_mt>());

    if (toFile) {
        sinks.push_back(std::make_shared<spdlog::sinks::rotating_file_sink_mt>((Project::SavedDir() / "logs/engine.log").string(),
                                                                               1024 * 1024 * 5, 3));
    }

    g_logger = std::make_shared<spdlog::logger>("engine", begin(sinks), end(sinks));
    spdlog::register_logger(g_logger);
#ifdef DEBUG
    g_logger->set_level(spdlog::level::debug);
#else
    g_logger->set_level(spdlog::level::info);
#endif
    // Flush on every info message to ensure logs are written before crash
    g_logger->flush_on(spdlog::level::info);
}

std::shared_ptr<spdlog::logger>& Logger() {
    return g_logger;
}
}  // namespace se

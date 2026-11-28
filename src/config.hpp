#pragma once

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <thread>

namespace tornado {

struct Config {
    std::string host = "0.0.0.0";
    int port = 7000;
    unsigned int workers = 0;
    unsigned int segments = 8;
    std::filesystem::path download_dir = "/data/downloads";
    std::filesystem::path web_dir = "/app/web";
    int ttl_minutes = 60;
    uint64_t max_file_mb = 4096;

    static Config from_env() {
        Config cfg;
        if (const char* v = std::getenv("TORNADO_HOST"); v && *v) {
            cfg.host = v;
        }
        if (const char* v = std::getenv("PORT"); v && *v) {
            cfg.port = std::clamp(std::atoi(v), 1, 65535);
        }
        if (const char* v = std::getenv("TORNADO_WORKERS"); v && *v) {
            int parsed = std::atoi(v);
            if (parsed > 0) {
                cfg.workers = static_cast<unsigned int>(std::min(parsed, 128));
            }
        }
        if (cfg.workers == 0) {
            unsigned int hw = std::thread::hardware_concurrency();
            cfg.workers = std::max(2u, hw);
        }
        if (const char* v = std::getenv("TORNADO_SEGMENTS"); v && *v) {
            cfg.segments = static_cast<unsigned int>(std::clamp(std::atoi(v), 1, 16));
        }
        if (const char* v = std::getenv("TORNADO_DOWNLOAD_DIR"); v && *v) {
            cfg.download_dir = v;
        }
        if (const char* v = std::getenv("TORNADO_WEB_DIR"); v && *v) {
            cfg.web_dir = v;
        }
        if (const char* v = std::getenv("TORNADO_TTL_MINUTES"); v && *v) {
            cfg.ttl_minutes = std::max(5, std::atoi(v));
        }
        if (const char* v = std::getenv("TORNADO_MAX_FILE_MB"); v && *v) {
            long long mb = std::atoll(v);
            if (mb > 0) {
                cfg.max_file_mb = static_cast<uint64_t>(mb);
            }
        }
        return cfg;
    }
};

}  // namespace tornado

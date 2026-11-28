#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

#include "thread_pool.hpp"

namespace tornado {

struct SegmentHeader {
    std::string key;
    std::string value;
};

struct SegmentedDownloadRequest {
    std::string url;
    std::string output_path;
    std::vector<SegmentHeader> headers;
    unsigned int segments = 8;
    uint64_t max_bytes = 0;
};

struct SegmentedDownloadProgress {
    uint64_t downloaded_bytes = 0;
    uint64_t total_bytes = 0;
    double speed_bps = 0.0;
};

struct SegmentedDownloadResult {
    bool ok = false;
    bool cancelled = false;
    bool range_unsupported = false;
    uint64_t bytes_written = 0;
    std::string error;
};

using ProgressCallback = std::function<void(const SegmentedDownloadProgress&)>;

SegmentedDownloadResult download_segmented_http(
    const SegmentedDownloadRequest& req,
    ThreadPool& pool,
    const std::atomic<bool>& cancel_flag,
    const ProgressCallback& on_progress = nullptr
);

}  // namespace tornado

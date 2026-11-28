#pragma once

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

#include <nlohmann/json.hpp>

#include "config.hpp"
#include "probe_cache.hpp"
#include "thread_pool.hpp"

namespace tornado {

enum class JobStatus {
    Queued,
    Probing,
    Downloading,
    Muxing,
    Completed,
    Failed,
    Cancelled
};

inline std::string status_to_string(JobStatus s) {
    switch (s) {
        case JobStatus::Queued: return "queued";
        case JobStatus::Probing: return "probing";
        case JobStatus::Downloading: return "downloading";
        case JobStatus::Muxing: return "muxing";
        case JobStatus::Completed: return "completed";
        case JobStatus::Failed: return "failed";
        case JobStatus::Cancelled: return "cancelled";
    }
    return "unknown";
}

struct DownloadRequest {
    std::string url;
    std::string preset_id = "best";
    unsigned int segments = 8;
};

struct JobSnapshot {
    std::string id;
    std::string url;
    std::string platform;
    std::string title;
    std::string thumbnail;
    std::string preset_id;
    std::string preset_label;
    std::string engine;
    JobStatus status = JobStatus::Queued;
    double progress_pct = 0.0;
    uint64_t downloaded_bytes = 0;
    uint64_t total_bytes = 0;
    double speed_bps = 0.0;
    int eta_sec = -1;
    std::string filename;
    std::string file_path;
    std::string mime_type;
    std::string error;
    int64_t created_at = 0;
    int64_t updated_at = 0;

    nlohmann::json to_json() const;
};

struct JobEntry {
    JobSnapshot snap;
    unsigned int segments = 8;
    std::atomic<bool> cancel_flag{false};
    std::mutex mu;
};

class JobManager {
public:
    explicit JobManager(Config cfg);
    ~JobManager();

    JobManager(const JobManager&) = delete;
    JobManager& operator=(const JobManager&) = delete;

    nlohmann::json probe_url(const std::string& raw_url, std::string& out_error, int& out_status);
    std::optional<JobSnapshot> enqueue(const DownloadRequest& req, std::string& out_error);
    std::vector<JobSnapshot> list_jobs() const;
    std::optional<JobSnapshot> get_job(const std::string& id) const;
    bool cancel_or_remove(const std::string& id, bool& out_was_active);
    std::optional<JobSnapshot> retry_job(const std::string& id, std::string& out_error);
    size_t clear_completed();

    nlohmann::json get_system_telemetry() const;

    uint64_t event_version() const noexcept { return event_seq_.load(std::memory_order_acquire); }
    bool wait_for_event(uint64_t last_seen, std::chrono::milliseconds timeout) const;
    void notify_shutdown();

private:
    void execute_job(const std::shared_ptr<JobEntry>& entry);
    void update_job(const std::shared_ptr<JobEntry>& entry, const std::function<void(JobSnapshot&)>& fn);
    void janitor_loop();
    void emit_event();
    std::string generate_id();
    nlohmann::json build_probe_payload(const nlohmann::json& raw, const std::string& url, const std::string& platform);

    Config cfg_;
    ThreadPool pool_;
    ProbeCache probe_cache_;
    std::chrono::steady_clock::time_point started_at_;

    mutable std::mutex jobs_mu_;
    std::vector<std::string> job_order_;
    std::unordered_map<std::string, std::shared_ptr<JobEntry>> jobs_;
    std::atomic<uint64_t> id_counter_{0};

    std::atomic<uint64_t> event_seq_{1};
    mutable std::mutex event_mu_;
    mutable std::condition_variable event_cv_;

    std::atomic<bool> shutdown_{false};
    std::thread janitor_thread_;
};

}  // namespace tornado

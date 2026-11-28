#include "server.hpp"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

#include <httplib.h>
#include <nlohmann/json.hpp>

namespace fs = std::filesystem;

namespace tornado {

namespace {

std::atomic<bool> g_stop_requested{false};
httplib::Server* g_server_ptr = nullptr;

void signal_handler(int) {
    g_stop_requested.store(true, std::memory_order_release);
    if (g_server_ptr) {
        g_server_ptr->stop();
    }
}

void send_json(httplib::Response& res, int status, const nlohmann::json& body) {
    res.status = status;
    res.set_content(body.dump(), "application/json; charset=utf-8");
}

std::string build_jobs_event_payload(const JobManager& manager) {
    nlohmann::json jobs_json = nlohmann::json::array();
    for (const auto& j : manager.list_jobs()) {
        jobs_json.push_back(j.to_json());
    }
    nlohmann::json payload{
        {"jobs", jobs_json},
        {"system", manager.get_system_telemetry()}
    };
    return "event: state\ndata: " + payload.dump() + "\n\n";
}

}  // namespace

int run_server(const Config& cfg, JobManager& manager) {
    httplib::Server svr;
    g_server_ptr = &svr;

    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);
    std::signal(SIGPIPE, SIG_IGN);

    svr.set_read_timeout(30, 0);
    svr.set_write_timeout(300, 0);
    svr.set_payload_max_length(1024 * 1024);

    svr.Get("/api/health", [&](const httplib::Request&, httplib::Response& res) {
        send_json(res, 200, {
            {"status", "ok"},
            {"service", "tornado"},
            {"cores", std::max(1u, std::thread::hardware_concurrency())}
        });
    });

    svr.Get("/api/system", [&](const httplib::Request&, httplib::Response& res) {
        send_json(res, 200, manager.get_system_telemetry());
    });

    svr.Post("/api/probe", [&](const httplib::Request& req, httplib::Response& res) {
        nlohmann::json body;
        try {
            body = nlohmann::json::parse(req.body);
        } catch (...) {
            send_json(res, 400, {{"error", "Invalid JSON body."}});
            return;
        }

        std::string url = (body.is_object() && body.contains("url") && body["url"].is_string())
            ? body["url"].get<std::string>()
            : "";
        std::string err;
        int status = 500;
        nlohmann::json result = manager.probe_url(url, err, status);
        if (!err.empty()) {
            send_json(res, status, {{"error", err}});
            return;
        }
        send_json(res, 200, result);
    });

    svr.Post("/api/download", [&](const httplib::Request& req, httplib::Response& res) {
        nlohmann::json body;
        try {
            body = nlohmann::json::parse(req.body);
        } catch (...) {
            send_json(res, 400, {{"error", "Invalid JSON body."}});
            return;
        }

        std::string preset_id = (body.is_object() && body.contains("preset_id") && body["preset_id"].is_string())
            ? body["preset_id"].get<std::string>()
            : "best";
        unsigned int segments = (body.is_object() && body.contains("segments") && body["segments"].is_number_integer())
            ? static_cast<unsigned int>(std::max(1, body["segments"].get<int>()))
            : cfg.segments;
        std::vector<std::string> urls;

        if (body.contains("urls") && body["urls"].is_array()) {
            for (const auto& item : body["urls"]) {
                if (item.is_string()) {
                    urls.push_back(item.get<std::string>());
                }
            }
        } else if (body.contains("url") && body["url"].is_string()) {
            urls.push_back(body["url"].get<std::string>());
        }

        if (urls.empty()) {
            send_json(res, 400, {{"error", "At least one URL is required."}});
            return;
        }
        if (urls.size() > 25) {
            send_json(res, 400, {{"error", "Maximum 25 URLs per batch request."}});
            return;
        }

        nlohmann::json created = nlohmann::json::array();
        nlohmann::json errors = nlohmann::json::array();
        for (const auto& u : urls) {
            std::string err;
            auto job = manager.enqueue(DownloadRequest{u, preset_id, segments}, err);
            if (job.has_value()) {
                created.push_back(job->to_json());
            } else {
                errors.push_back({{"url", u}, {"error", err}});
            }
        }

        if (created.empty()) {
            send_json(res, 400, {{"error", errors[0]["error"]}, {"errors", errors}});
            return;
        }
        send_json(res, 202, {{"jobs", created}, {"errors", errors}});
    });

    svr.Get("/api/jobs", [&](const httplib::Request&, httplib::Response& res) {
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& j : manager.list_jobs()) {
            arr.push_back(j.to_json());
        }
        send_json(res, 200, {{"jobs", arr}});
    });

    svr.Get(R"(/api/jobs/([A-Za-z0-9_-]+))", [&](const httplib::Request& req, httplib::Response& res) {
        auto job = manager.get_job(req.matches[1].str());
        if (!job.has_value()) {
            send_json(res, 404, {{"error", "Job not found."}});
            return;
        }
        send_json(res, 200, job->to_json());
    });

    svr.Delete(R"(/api/jobs/([A-Za-z0-9_-]+))", [&](const httplib::Request& req, httplib::Response& res) {
        bool was_active = false;
        if (!manager.cancel_or_remove(req.matches[1].str(), was_active)) {
            send_json(res, 404, {{"error", "Job not found."}});
            return;
        }
        send_json(res, 200, {{"status", was_active ? "cancelling" : "removed"}});
    });

    svr.Post(R"(/api/jobs/([A-Za-z0-9_-]+)/retry)", [&](const httplib::Request& req, httplib::Response& res) {
        std::string err;
        auto job = manager.retry_job(req.matches[1].str(), err);
        if (!job.has_value()) {
            send_json(res, 400, {{"error", err}});
            return;
        }
        send_json(res, 202, job->to_json());
    });

    svr.Post("/api/jobs/clear-completed", [&](const httplib::Request&, httplib::Response& res) {
        size_t removed = manager.clear_completed();
        send_json(res, 200, {{"removed", removed}});
    });

    svr.Get("/api/events", [&](const httplib::Request&, httplib::Response& res) {
        res.set_header("Cache-Control", "no-cache");
        res.set_header("X-Accel-Buffering", "no");

        struct SseState {
            bool sent_initial = false;
            uint64_t last_seq = 0;
        };
        auto state = std::make_shared<SseState>();

        res.set_chunked_content_provider(
            "text/event-stream",
            [&manager, state](size_t, httplib::DataSink& sink) {
                if (g_stop_requested.load(std::memory_order_acquire)) {
                    sink.done();
                    return false;
                }
                if (!state->sent_initial) {
                    state->last_seq = manager.event_version();
                    std::string initial = build_jobs_event_payload(manager);
                    if (!sink.write(initial.data(), initial.size())) {
                        return false;
                    }
                    state->sent_initial = true;
                    return true;
                }

                bool changed = manager.wait_for_event(state->last_seq, std::chrono::seconds(15));
                if (g_stop_requested.load(std::memory_order_acquire)) {
                    sink.done();
                    return false;
                }

                if (changed) {
                    state->last_seq = manager.event_version();
                    std::string msg = build_jobs_event_payload(manager);
                    return sink.write(msg.data(), msg.size());
                }

                const std::string ping = ": heartbeat\n\n";
                return sink.write(ping.data(), ping.size());
            }
        );
    });

    svr.Get(R"(/api/files/([A-Za-z0-9_-]+))", [&](const httplib::Request& req, httplib::Response& res) {
        auto job = manager.get_job(req.matches[1].str());
        if (!job.has_value() || job->status != JobStatus::Completed || job->file_path.empty()) {
            send_json(res, 404, {{"error", "File is not available."}});
            return;
        }

        std::error_code ec;
        if (!fs::exists(job->file_path, ec)) {
            send_json(res, 404, {{"error", "File has expired or been removed."}});
            return;
        }

        uint64_t total_size = fs::file_size(job->file_path, ec);
        if (ec || total_size == 0) {
            send_json(res, 500, {{"error", "Failed to read file metadata."}});
            return;
        }

        uint64_t start = 0;
        uint64_t end = total_size - 1;
        bool is_range = false;

        if (req.has_header("Range")) {
            std::string rh = req.get_header_value("Range");
            if (rh.rfind("bytes=", 0) == 0) {
                std::string spec = rh.substr(6);
                size_t dash = spec.find('-');
                if (dash != std::string::npos) {
                    std::string s_part = spec.substr(0, dash);
                    std::string e_part = spec.substr(dash + 1);
                    try {
                        if (!s_part.empty()) {
                            start = std::stoull(s_part);
                            if (!e_part.empty()) {
                                end = std::min<uint64_t>(total_size - 1, static_cast<uint64_t>(std::stoull(e_part)));
                            }
                            is_range = true;
                        } else if (!e_part.empty()) {
                            uint64_t suffix = std::stoull(e_part);
                            start = suffix >= total_size ? 0 : total_size - suffix;
                            is_range = true;
                        }
                    } catch (...) {
                        is_range = false;
                    }
                }
            }
        }

        if (start > end || start >= total_size) {
            res.status = 416;
            res.set_header("Content-Range", "bytes */" + std::to_string(total_size));
            return;
        }

        uint64_t content_len = (end - start) + 1;
        std::string safe_name = job->filename.empty() ? ("tornado_media." + job->id) : job->filename;
        res.set_header("Accept-Ranges", "bytes");
        res.set_header("Content-Disposition", "attachment; filename=\"" + safe_name + "\"");
        if (is_range) {
            res.status = 206;
            res.set_header(
                "Content-Range",
                "bytes " + std::to_string(start) + "-" + std::to_string(end) + "/" + std::to_string(total_size)
            );
        } else {
            res.status = 200;
        }

        auto fp = std::make_shared<std::ifstream>(job->file_path, std::ios::binary);
        if (!fp->is_open()) {
            send_json(res, 500, {{"error", "Failed to open media file."}});
            return;
        }
        res.set_content_provider(
            static_cast<size_t>(content_len),
            job->mime_type.empty() ? "application/octet-stream" : job->mime_type,
            [fp, start](size_t offset, size_t length, httplib::DataSink& sink) {
                fp->clear();
                fp->seekg(static_cast<std::streamoff>(start + offset));
                std::vector<char> buf(std::min<size_t>(length, 262144));
                fp->read(buf.data(), static_cast<std::streamsize>(buf.size()));
                std::streamsize got = fp->gcount();
                if (got <= 0) {
                    return false;
                }
                return sink.write(buf.data(), static_cast<size_t>(got));
            }
        );
    });

    if (fs::exists(cfg.web_dir)) {
        svr.set_mount_point("/", cfg.web_dir.string());
    }

    std::cout << "Tornado listening on " << cfg.host << ":" << cfg.port
              << " with " << cfg.workers << " worker threads\n";

    bool ok = svr.listen(cfg.host, cfg.port);
    manager.notify_shutdown();
    g_server_ptr = nullptr;
    return ok || g_stop_requested.load(std::memory_order_acquire) ? 0 : 1;
}

}  // namespace tornado

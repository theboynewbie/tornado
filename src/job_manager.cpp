#include "job_manager.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <future>
#include <memory>
#include <sstream>
#include <string_view>
#include <thread>

#include "platform.hpp"
#include "process_runner.hpp"
#include "segmented_downloader.hpp"

namespace fs = std::filesystem;

namespace tornado {

namespace {

std::string json_str(const nlohmann::json& obj, const char* key, const std::string& fallback = "") {
    if (!obj.is_object() || !obj.contains(key)) {
        return fallback;
    }
    const auto& val = obj[key];
    return val.is_string() ? val.get<std::string>() : fallback;
}

int json_int(const nlohmann::json& obj, const char* key, int fallback = 0) {
    if (!obj.is_object() || !obj.contains(key)) {
        return fallback;
    }
    const auto& val = obj[key];
    if (val.is_number_integer()) return val.get<int>();
    if (val.is_number_float()) return static_cast<int>(val.get<double>());
    return fallback;
}

double json_dbl(const nlohmann::json& obj, const char* key, double fallback = 0.0) {
    if (!obj.is_object() || !obj.contains(key)) {
        return fallback;
    }
    const auto& val = obj[key];
    return val.is_number() ? val.get<double>() : fallback;
}

int64_t unix_now() {
    return std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()
    ).count();
}

std::string sanitize_filename(std::string_view input, const std::string& fallback) {
    std::string out;
    out.reserve(std::min<size_t>(input.size(), 96));
    for (unsigned char c : input) {
        if (out.size() >= 90) {
            break;
        }
        if (std::isalnum(c) || c == '-' || c == '_' || c == ' ') {
            out.push_back(static_cast<char>(c));
        }
    }
    while (!out.empty() && out.back() == ' ') {
        out.pop_back();
    }
    size_t start = 0;
    while (start < out.size() && out[start] == ' ') {
        ++start;
    }
    out = out.substr(start);
    return out.empty() ? fallback : out;
}

std::string mime_for_ext(const std::string& ext) {
    std::string lower = to_lower_ascii(ext);
    if (lower == "mp4") return "video/mp4";
    if (lower == "webm") return "video/webm";
    if (lower == "mkv") return "video/x-matroska";
    if (lower == "mp3") return "audio/mpeg";
    if (lower == "m4a") return "audio/mp4";
    if (lower == "opus") return "audio/opus";
    return "application/octet-stream";
}

bool is_manifest_or_segmented_url(const std::string& url, const std::string& proto) {
    std::string p = to_lower_ascii(proto);
    if (p.find("m3u8") != std::string::npos || p.find("dash") != std::string::npos) {
        return true;
    }
    std::string u = to_lower_ascii(url);
    return u.find(".m3u8") != std::string::npos || u.find(".mpd") != std::string::npos;
}

std::vector<SegmentHeader> extract_headers(const nlohmann::json& fmt) {
    std::vector<SegmentHeader> out;
    if (fmt.contains("http_headers") && fmt["http_headers"].is_object()) {
        for (auto it = fmt["http_headers"].begin(); it != fmt["http_headers"].end(); ++it) {
            if (it.value().is_string()) {
                out.push_back(SegmentHeader{it.key(), it.value().get<std::string>()});
            }
        }
    }
    return out;
}

struct FormatPick {
    bool can_use_native_segmented = false;
    bool is_audio_only = false;
    bool needs_mux = false;
    std::string preset_label;
    std::string target_ext = "mp4";
    std::string ytdlp_format_expr = "bestvideo+bestaudio/best";
    std::string video_url;
    std::string audio_url;
    std::vector<SegmentHeader> video_headers;
    std::vector<SegmentHeader> audio_headers;
};

int preset_target_height(const std::string& preset_id) {
    if (preset_id == "2160p") return 2160;
    if (preset_id == "1440p") return 1440;
    if (preset_id == "1080p") return 1080;
    if (preset_id == "720p") return 720;
    if (preset_id == "480p") return 480;
    if (preset_id == "360p") return 360;
    return 0;
}

FormatPick resolve_format_pick(const nlohmann::json& raw, const std::string& preset_id) {
    FormatPick pick;
    if (preset_id == "mp3_320" || preset_id == "m4a_best" || preset_id == "opus_best") {
        pick.is_audio_only = true;
        if (preset_id == "mp3_320") {
            pick.preset_label = "MP3 320 kbps";
            pick.target_ext = "mp3";
        } else if (preset_id == "m4a_best") {
            pick.preset_label = "M4A Audio";
            pick.target_ext = "m4a";
        } else {
            pick.preset_label = "OPUS Audio";
            pick.target_ext = "opus";
        }
        pick.ytdlp_format_expr = "bestaudio/best";

        if (raw.contains("formats") && raw["formats"].is_array()) {
            const nlohmann::json* best_a = nullptr;
            double best_abr = -1.0;
            for (const auto& f : raw["formats"]) {
                std::string vcodec = json_str(f, "vcodec", "none");
                std::string acodec = json_str(f, "acodec", "none");
                std::string url = json_str(f, "url", "");
                std::string proto = json_str(f, "protocol", "");
                if (url.empty() || is_manifest_or_segmented_url(url, proto)) {
                    continue;
                }
                if (vcodec == "none" && acodec != "none") {
                    double abr = json_dbl(f, "abr", 0.0);
                    if (!best_a || abr > best_abr) {
                        best_a = &f;
                        best_abr = abr;
                    }
                }
            }
            if (best_a) {
                pick.can_use_native_segmented = true;
                pick.audio_url = json_str(*best_a, "url", "");
                pick.audio_headers = extract_headers(*best_a);
            }
        }
        return pick;
    }

    int target_h = preset_target_height(preset_id);
    if (target_h > 0) {
        pick.preset_label = std::to_string(target_h) + "p MP4";
        pick.ytdlp_format_expr = "bestvideo[height<=" + std::to_string(target_h) +
            "][ext=mp4]+bestaudio[ext=m4a]/bestvideo[height<=" + std::to_string(target_h) +
            "]+bestaudio/best[height<=" + std::to_string(target_h) + "]";
    } else {
        pick.preset_label = "Best Original";
        pick.ytdlp_format_expr = "bestvideo+bestaudio/best";
    }

    if (!raw.contains("formats") || !raw["formats"].is_array()) {
        return pick;
    }

    // Check if there is a direct muxed stream matching target_h (common on TikTok/IG/Threads/YT 720p).
    const nlohmann::json* best_muxed = nullptr;
    int best_muxed_h = -1;
    const nlohmann::json* best_video = nullptr;
    int best_video_h = -1;
    double best_video_tbr = -1.0;
    const nlohmann::json* best_audio = nullptr;
    double best_audio_abr = -1.0;

    for (const auto& f : raw["formats"]) {
        std::string url = json_str(f, "url", "");
        std::string proto = json_str(f, "protocol", "");
        if (url.empty() || is_manifest_or_segmented_url(url, proto)) {
            continue;
        }
        std::string vcodec = json_str(f, "vcodec", "none");
        std::string acodec = json_str(f, "acodec", "none");
        int h = json_int(f, "height", 0);

        if (vcodec != "none" && acodec != "none") {
            if (target_h == 0 || h <= target_h) {
                if (!best_muxed || h > best_muxed_h) {
                    best_muxed = &f;
                    best_muxed_h = h;
                }
            }
        } else if (vcodec != "none" && acodec == "none") {
            if (target_h == 0 || h <= target_h) {
                double tbr = json_dbl(f, "tbr", 0.0);
                if (!best_video || h > best_video_h || (h == best_video_h && tbr > best_video_tbr)) {
                    best_video = &f;
                    best_video_h = h;
                    best_video_tbr = tbr;
                }
            }
        } else if (vcodec == "none" && acodec != "none") {
            double abr = json_dbl(f, "abr", 0.0);
            if (!best_audio || abr > best_audio_abr) {
                best_audio = &f;
                best_audio_abr = abr;
            }
        }
    }

    // Prefer separate high-res video+audio if video height exceeds best muxed height.
    if (best_video && best_audio && (!best_muxed || best_video_h > best_muxed_h)) {
        pick.can_use_native_segmented = true;
        pick.needs_mux = true;
        pick.video_url = json_str(*best_video, "url", "");
        pick.audio_url = json_str(*best_audio, "url", "");
        pick.video_headers = extract_headers(*best_video);
        pick.audio_headers = extract_headers(*best_audio);
        std::string vext = json_str(*best_video, "ext", "mp4");
        pick.target_ext = (vext == "webm" && preset_id == "best") ? "mkv" : "mp4";
    } else if (best_muxed) {
        pick.can_use_native_segmented = true;
        pick.needs_mux = false;
        pick.video_url = json_str(*best_muxed, "url", "");
        pick.video_headers = extract_headers(*best_muxed);
        pick.target_ext = json_str(*best_muxed, "ext", "mp4");
    }

    return pick;
}

}  // namespace

nlohmann::json JobSnapshot::to_json() const {
    return nlohmann::json{
        {"id", id},
        {"url", url},
        {"platform", platform},
        {"title", title},
        {"thumbnail", thumbnail},
        {"preset_id", preset_id},
        {"preset_label", preset_label},
        {"engine", engine},
        {"status", status_to_string(status)},
        {"progress_pct", progress_pct},
        {"downloaded_bytes", downloaded_bytes},
        {"total_bytes", total_bytes},
        {"speed_bps", speed_bps},
        {"eta_sec", eta_sec},
        {"filename", filename},
        {"mime_type", mime_type},
        {"error", error},
        {"created_at", created_at},
        {"updated_at", updated_at}
    };
}

JobManager::JobManager(Config cfg)
    : cfg_(std::move(cfg)),
      pool_(cfg_.workers),
      started_at_(std::chrono::steady_clock::now()) {
    std::error_code ec;
    fs::create_directories(cfg_.download_dir, ec);
    janitor_thread_ = std::thread([this] { janitor_loop(); });
}

JobManager::~JobManager() {
    notify_shutdown();
    if (janitor_thread_.joinable()) {
        janitor_thread_.join();
    }
    pool_.shutdown();
}

void JobManager::notify_shutdown() {
    shutdown_.store(true, std::memory_order_release);
    {
        std::lock_guard<std::mutex> lock(jobs_mu_);
        for (auto& [_, entry] : jobs_) {
            entry->cancel_flag.store(true, std::memory_order_relaxed);
        }
    }
    emit_event();
}

void JobManager::emit_event() {
    event_seq_.fetch_add(1, std::memory_order_release);
    event_cv_.notify_all();
}

bool JobManager::wait_for_event(uint64_t last_seen, std::chrono::milliseconds timeout) const {
    std::unique_lock<std::mutex> lock(event_mu_);
    return event_cv_.wait_for(lock, timeout, [&] {
        return shutdown_.load(std::memory_order_acquire) ||
               event_seq_.load(std::memory_order_acquire) != last_seen;
    });
}

std::string JobManager::generate_id() {
    uint64_t n = id_counter_.fetch_add(1, std::memory_order_relaxed) + 1;
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()
    ).count();
    std::ostringstream oss;
    oss << "trn-" << ms << "-" << n;
    return oss.str();
}

nlohmann::json JobManager::build_probe_payload(
    const nlohmann::json& raw,
    const std::string& url,
    const std::string& platform
) {
    std::string title = json_str(raw, "title", "Untitled Media");
    std::string uploader = json_str(raw, "uploader", json_str(raw, "channel", ""));
    std::string thumbnail = json_str(raw, "thumbnail", "");
    int duration = json_int(raw, "duration", 0);

    std::vector<int> heights;
    if (raw.contains("formats") && raw["formats"].is_array()) {
        for (const auto& f : raw["formats"]) {
            std::string vcodec = json_str(f, "vcodec", "none");
            if (vcodec != "none") {
                int h = json_int(f, "height", 0);
                if (h >= 240) {
                    heights.push_back(h);
                }
            }
        }
    }
    int max_h = heights.empty() ? 0 : *std::max_element(heights.begin(), heights.end());

    nlohmann::json formats = nlohmann::json::array();
    formats.push_back({
        {"id", "best"},
        {"label", "Best Original"},
        {"category", "original"},
        {"resolution", max_h > 0 ? (std::to_string(max_h) + "p") : "Source"},
        {"ext", "mp4"}
    });

    for (int preset_h : {2160, 1440, 1080, 720, 480, 360}) {
        if (max_h == 0 && preset_h != 1080 && preset_h != 720) {
            continue;
        }
        if (max_h > 0 && preset_h > max_h) {
            continue;
        }
        formats.push_back({
            {"id", std::to_string(preset_h) + "p"},
            {"label", std::to_string(preset_h) + "p MP4"},
            {"category", "video_audio"},
            {"resolution", std::to_string(preset_h) + "p"},
            {"ext", "mp4"}
        });
    }

    formats.push_back({{"id", "mp3_320"}, {"label", "MP3 320 kbps"}, {"category", "audio"}, {"resolution", "Audio"}, {"ext", "mp3"}});
    formats.push_back({{"id", "m4a_best"}, {"label", "M4A Best"}, {"category", "audio"}, {"resolution", "Audio"}, {"ext", "m4a"}});
    formats.push_back({{"id", "opus_best"}, {"label", "OPUS Best"}, {"category", "audio"}, {"resolution", "Audio"}, {"ext", "opus"}});

    return nlohmann::json{
        {"url", url},
        {"platform", platform},
        {"title", title},
        {"uploader", uploader},
        {"duration_sec", duration},
        {"thumbnail", thumbnail},
        {"formats", formats}
    };
}

nlohmann::json JobManager::probe_url(const std::string& raw_url, std::string& out_error, int& out_status) {
    UrlCheckResult check = validate_media_url(raw_url);
    if (!check.valid) {
        out_status = 400;
        out_error = check.error;
        return {};
    }

    if (auto cached = probe_cache_.get(check.normalized_url); cached.has_value()) {
        return build_probe_payload(*cached, check.normalized_url, check.platform_name);
    }

    std::atomic<bool> never_cancel{false};
    ProcessResult proc = run_process(
        {
            "yt-dlp",
            "--dump-single-json",
            "--no-playlist",
            "--no-warnings",
            "--skip-download",
            "--socket-timeout", "15",
            check.normalized_url
        },
        never_cancel
    );

    if (proc.exit_code != 0 || proc.stdout_text.empty()) {
        out_status = 422;
        std::string err = trim_whitespace(proc.stderr_text);
        if (err.size() > 240) {
            err = err.substr(0, 240) + "...";
        }
        out_error = err.empty() ? "Failed to inspect media metadata." : err;
        return {};
    }

    try {
        nlohmann::json parsed = nlohmann::json::parse(proc.stdout_text);
        probe_cache_.put(check.normalized_url, parsed);
        return build_probe_payload(parsed, check.normalized_url, check.platform_name);
    } catch (const std::exception& ex) {
        out_status = 502;
        out_error = std::string("Failed to parse media metadata: ") + ex.what();
        return {};
    }
}

std::optional<JobSnapshot> JobManager::enqueue(const DownloadRequest& req, std::string& out_error) {
    UrlCheckResult check = validate_media_url(req.url);
    if (!check.valid) {
        out_error = check.error;
        return std::nullopt;
    }

    auto entry = std::make_shared<JobEntry>();
    entry->segments = std::clamp(req.segments, 1u, 16u);
    entry->snap.id = generate_id();
    entry->snap.url = check.normalized_url;
    entry->snap.platform = check.platform_name;
    entry->snap.title = check.normalized_url;
    entry->snap.preset_id = req.preset_id.empty() ? "best" : req.preset_id;
    entry->snap.preset_label = entry->snap.preset_id;
    entry->snap.engine = "cpp-multicore";
    entry->snap.status = JobStatus::Queued;
    entry->snap.created_at = unix_now();
    entry->snap.updated_at = entry->snap.created_at;

    {
        std::lock_guard<std::mutex> lock(jobs_mu_);
        job_order_.insert(job_order_.begin(), entry->snap.id);
        jobs_[entry->snap.id] = entry;
    }

    emit_event();
    JobSnapshot snap_copy = entry->snap;
    pool_.enqueue([this, entry] { execute_job(entry); });
    return snap_copy;
}

void JobManager::update_job(const std::shared_ptr<JobEntry>& entry, const std::function<void(JobSnapshot&)>& fn) {
    {
        std::lock_guard<std::mutex> lock(entry->mu);
        fn(entry->snap);
        entry->snap.updated_at = unix_now();
    }
    emit_event();
}

void JobManager::execute_job(const std::shared_ptr<JobEntry>& entry) {
    if (entry->cancel_flag.load(std::memory_order_relaxed) || shutdown_.load(std::memory_order_relaxed)) {
        update_job(entry, [](JobSnapshot& s) { s.status = JobStatus::Cancelled; });
        return;
    }

    update_job(entry, [](JobSnapshot& s) {
        s.status = JobStatus::Probing;
        s.progress_pct = 0.0;
        s.error.clear();
    });

    std::string url;
    std::string preset_id;
    unsigned int segments = 8;
    std::string job_id;
    {
        std::lock_guard<std::mutex> lock(entry->mu);
        url = entry->snap.url;
        preset_id = entry->snap.preset_id;
        segments = entry->segments;
        job_id = entry->snap.id;
    }

    nlohmann::json raw_meta;
    if (auto cached = probe_cache_.get(url); cached.has_value()) {
        raw_meta = *cached;
    } else {
        ProcessResult probe_proc = run_process(
            {
                "yt-dlp",
                "--dump-single-json",
                "--no-playlist",
                "--no-warnings",
                "--skip-download",
                "--socket-timeout", "15",
                url
            },
            entry->cancel_flag
        );
        if (probe_proc.cancelled || entry->cancel_flag.load(std::memory_order_relaxed)) {
            update_job(entry, [](JobSnapshot& s) { s.status = JobStatus::Cancelled; });
            return;
        }
        if (probe_proc.exit_code == 0 && !probe_proc.stdout_text.empty()) {
            try {
                raw_meta = nlohmann::json::parse(probe_proc.stdout_text);
                probe_cache_.put(url, raw_meta);
            } catch (...) {
            }
        }
    }

    std::string title = json_str(raw_meta, "title", "tornado_media");
    std::string thumb = json_str(raw_meta, "thumbnail", "");
    std::string safe_base = sanitize_filename(title, job_id);

    FormatPick pick = raw_meta.is_object() ? resolve_format_pick(raw_meta, preset_id) : FormatPick{};
    if (pick.preset_label.empty()) {
        pick.preset_label = preset_id;
    }

    update_job(entry, [&](JobSnapshot& s) {
        s.title = title;
        s.thumbnail = thumb;
        s.preset_label = pick.preset_label;
        s.status = JobStatus::Downloading;
    });

    fs::path work_dir = cfg_.download_dir;
    std::error_code ec;
    fs::create_directories(work_dir, ec);

    std::string final_filename = safe_base + "." + pick.target_ext;
    fs::path final_path = work_dir / (job_id + "_" + final_filename);
    uint64_t max_bytes = cfg_.max_file_mb * 1024ULL * 1024ULL;

    bool native_succeeded = false;

    // Path A: Native C++ multicore HTTP Range segmented transfer.
    if (pick.can_use_native_segmented) {
        if (pick.is_audio_only && !pick.audio_url.empty()) {
            fs::path raw_audio = work_dir / (job_id + "_raw_audio.bin");
            SegmentedDownloadRequest sreq{pick.audio_url, raw_audio.string(), pick.audio_headers, segments, max_bytes};
            auto sres = download_segmented_http(sreq, pool_, entry->cancel_flag, [&](const SegmentedDownloadProgress& p) {
                double pct = p.total_bytes > 0 ? (100.0 * static_cast<double>(p.downloaded_bytes) / static_cast<double>(p.total_bytes)) : 0.0;
                int eta = (p.speed_bps > 1.0 && p.total_bytes > p.downloaded_bytes)
                    ? static_cast<int>(static_cast<double>(p.total_bytes - p.downloaded_bytes) / p.speed_bps)
                    : -1;
                update_job(entry, [&](JobSnapshot& s) {
                    s.engine = "cpp-segmented-x" + std::to_string(segments);
                    s.downloaded_bytes = p.downloaded_bytes;
                    s.total_bytes = p.total_bytes;
                    s.progress_pct = std::min(95.0, pct * 0.95);
                    s.speed_bps = p.speed_bps;
                    s.eta_sec = eta;
                });
            });

            if (sres.cancelled) {
                fs::remove(raw_audio, ec);
                update_job(entry, [](JobSnapshot& s) { s.status = JobStatus::Cancelled; });
                return;
            }
            if (sres.ok) {
                update_job(entry, [](JobSnapshot& s) {
                    s.status = JobStatus::Muxing;
                    s.progress_pct = 96.0;
                });
                std::vector<std::string> ff_args = {"ffmpeg", "-y", "-threads", "0", "-i", raw_audio.string(), "-vn"};
                if (pick.target_ext == "mp3") {
                    ff_args.insert(ff_args.end(), {"-c:a", "libmp3lame", "-b:a", "320k", final_path.string()});
                } else if (pick.target_ext == "m4a") {
                    ff_args.insert(ff_args.end(), {"-c:a", "aac", "-b:a", "256k", final_path.string()});
                } else {
                    ff_args.insert(ff_args.end(), {"-c:a", "libopus", "-b:a", "192k", final_path.string()});
                }
                ProcessResult ff = run_process(ff_args, entry->cancel_flag, nullptr, false);
                fs::remove(raw_audio, ec);
                if (ff.cancelled) {
                    fs::remove(final_path, ec);
                    update_job(entry, [](JobSnapshot& s) { s.status = JobStatus::Cancelled; });
                    return;
                }
                if (ff.exit_code == 0 && fs::exists(final_path, ec)) {
                    native_succeeded = true;
                }
            }
        } else if (pick.needs_mux && !pick.video_url.empty() && !pick.audio_url.empty()) {
            fs::path vpart = work_dir / (job_id + "_video.part");
            fs::path apart = work_dir / (job_id + "_audio.part");

            std::atomic<uint64_t> v_dl{0}, v_tot{0}, a_dl{0}, a_tot{0};
            std::atomic<double> v_spd{0.0}, a_spd{0.0};

            auto push_mux_progress = [&] {
                uint64_t dl = v_dl.load(std::memory_order_relaxed) + a_dl.load(std::memory_order_relaxed);
                uint64_t tot = v_tot.load(std::memory_order_relaxed) + a_tot.load(std::memory_order_relaxed);
                double spd = v_spd.load(std::memory_order_relaxed) + a_spd.load(std::memory_order_relaxed);
                double pct = tot > 0 ? (100.0 * static_cast<double>(dl) / static_cast<double>(tot)) : 0.0;
                int eta = (spd > 1.0 && tot > dl) ? static_cast<int>(static_cast<double>(tot - dl) / spd) : -1;
                update_job(entry, [&](JobSnapshot& s) {
                    s.engine = "cpp-segmented-x" + std::to_string(segments);
                    s.downloaded_bytes = dl;
                    s.total_bytes = tot;
                    s.progress_pct = std::min(95.0, pct * 0.95);
                    s.speed_bps = spd;
                    s.eta_sec = eta;
                });
            };

            auto fut_v = pool_.enqueue([&] {
                SegmentedDownloadRequest r{pick.video_url, vpart.string(), pick.video_headers, segments, max_bytes};
                return download_segmented_http(r, pool_, entry->cancel_flag, [&](const SegmentedDownloadProgress& p) {
                    v_dl.store(p.downloaded_bytes, std::memory_order_relaxed);
                    v_tot.store(p.total_bytes, std::memory_order_relaxed);
                    v_spd.store(p.speed_bps, std::memory_order_relaxed);
                    push_mux_progress();
                });
            });

            auto fut_a = pool_.enqueue([&] {
                SegmentedDownloadRequest r{pick.audio_url, apart.string(), pick.audio_headers, std::min(4u, segments), max_bytes};
                return download_segmented_http(r, pool_, entry->cancel_flag, [&](const SegmentedDownloadProgress& p) {
                    a_dl.store(p.downloaded_bytes, std::memory_order_relaxed);
                    a_tot.store(p.total_bytes, std::memory_order_relaxed);
                    a_spd.store(p.speed_bps, std::memory_order_relaxed);
                    push_mux_progress();
                });
            });

            auto res_v = fut_v.get();
            auto res_a = fut_a.get();

            if (res_v.cancelled || res_a.cancelled) {
                fs::remove(vpart, ec);
                fs::remove(apart, ec);
                update_job(entry, [](JobSnapshot& s) { s.status = JobStatus::Cancelled; });
                return;
            }
            if (res_v.ok && res_a.ok) {
                update_job(entry, [](JobSnapshot& s) {
                    s.status = JobStatus::Muxing;
                    s.progress_pct = 96.0;
                });
                ProcessResult ff = run_process(
                    {
                        "ffmpeg", "-y", "-threads", "0",
                        "-i", vpart.string(),
                        "-i", apart.string(),
                        "-c", "copy",
                        "-movflags", "+faststart",
                        final_path.string()
                    },
                    entry->cancel_flag,
                    nullptr,
                    false
                );
                fs::remove(vpart, ec);
                fs::remove(apart, ec);
                if (ff.cancelled) {
                    fs::remove(final_path, ec);
                    update_job(entry, [](JobSnapshot& s) { s.status = JobStatus::Cancelled; });
                    return;
                }
                if (ff.exit_code == 0 && fs::exists(final_path, ec)) {
                    native_succeeded = true;
                }
            } else {
                fs::remove(vpart, ec);
                fs::remove(apart, ec);
            }
        } else if (!pick.video_url.empty()) {
            SegmentedDownloadRequest sreq{pick.video_url, final_path.string(), pick.video_headers, segments, max_bytes};
            auto sres = download_segmented_http(sreq, pool_, entry->cancel_flag, [&](const SegmentedDownloadProgress& p) {
                double pct = p.total_bytes > 0 ? (100.0 * static_cast<double>(p.downloaded_bytes) / static_cast<double>(p.total_bytes)) : 0.0;
                int eta = (p.speed_bps > 1.0 && p.total_bytes > p.downloaded_bytes)
                    ? static_cast<int>(static_cast<double>(p.total_bytes - p.downloaded_bytes) / p.speed_bps)
                    : -1;
                update_job(entry, [&](JobSnapshot& s) {
                    s.engine = "cpp-segmented-x" + std::to_string(segments);
                    s.downloaded_bytes = p.downloaded_bytes;
                    s.total_bytes = p.total_bytes;
                    s.progress_pct = std::min(99.5, pct);
                    s.speed_bps = p.speed_bps;
                    s.eta_sec = eta;
                });
            });
            if (sres.cancelled) {
                fs::remove(final_path, ec);
                update_job(entry, [](JobSnapshot& s) { s.status = JobStatus::Cancelled; });
                return;
            }
            if (sres.ok && fs::exists(final_path, ec)) {
                native_succeeded = true;
            }
        }
    }

    // Path B: Fallback to yt-dlp multicore fragment downloader (HLS/DASH/protected CDNs).
    if (!native_succeeded) {
        update_job(entry, [&](JobSnapshot& s) {
            s.engine = "ytdlp-fragments-x" + std::to_string(segments);
            s.status = JobStatus::Downloading;
        });

        std::string out_tmpl = (work_dir / (job_id + "_" + safe_base + ".%(ext)s")).string();
        std::vector<std::string> args = {
            "yt-dlp",
            "--no-playlist",
            "--no-warnings",
            "--newline",
            "--concurrent-fragments", std::to_string(segments),
            "--progress-template", "download:TORNADO|%(progress.downloaded_bytes)s|%(progress.total_bytes)s|%(progress.total_bytes_estimate)s|%(progress.speed)s|%(progress.eta)s",
            "-o", out_tmpl
        };

        if (pick.is_audio_only) {
            args.insert(args.end(), {"-f", "bestaudio/best", "-x", "--audio-format", pick.target_ext});
            if (pick.target_ext == "mp3") {
                args.insert(args.end(), {"--audio-quality", "320K"});
            }
        } else {
            args.insert(args.end(), {"-f", pick.ytdlp_format_expr, "--merge-output-format", "mp4"});
        }
        args.push_back(url);

        ProcessResult dl = run_process(args, entry->cancel_flag, [&](const std::string& line) {
            if (line.rfind("TORNADO|", 0) != 0) {
                if (line.find("[Merger]") != std::string::npos || line.find("[ExtractAudio]") != std::string::npos) {
                    update_job(entry, [](JobSnapshot& s) {
                        s.status = JobStatus::Muxing;
                        s.progress_pct = 96.0;
                    });
                }
                return;
            }
            std::vector<std::string> parts;
            std::stringstream ss(line);
            std::string item;
            while (std::getline(ss, item, '|')) {
                parts.push_back(item);
            }
            if (parts.size() >= 6) {
                auto parse_u64 = [](const std::string& v) -> uint64_t {
                    try { return (v == "NA" || v.empty()) ? 0ULL : std::stoull(v); } catch (...) { return 0ULL; }
                };
                auto parse_dbl = [](const std::string& v) -> double {
                    try { return (v == "NA" || v.empty()) ? 0.0 : std::stod(v); } catch (...) { return 0.0; }
                };
                auto parse_int = [](const std::string& v) -> int {
                    try { return (v == "NA" || v.empty()) ? -1 : std::stoi(v); } catch (...) { return -1; }
                };
                uint64_t dlb = parse_u64(parts[1]);
                uint64_t tot = parse_u64(parts[2]);
                if (tot == 0) tot = parse_u64(parts[3]);
                double spd = parse_dbl(parts[4]);
                int eta = parse_int(parts[5]);
                double pct = tot > 0 ? std::min(95.0, (100.0 * static_cast<double>(dlb) / static_cast<double>(tot)) * 0.95) : 0.0;
                update_job(entry, [&](JobSnapshot& s) {
                    s.downloaded_bytes = dlb;
                    s.total_bytes = tot;
                    s.speed_bps = spd;
                    s.eta_sec = eta;
                    s.progress_pct = pct;
                });
            }
        });

        if (dl.cancelled || entry->cancel_flag.load(std::memory_order_relaxed)) {
            for (const auto& p : fs::directory_iterator(work_dir, ec)) {
                if (p.path().filename().string().rfind(job_id + "_", 0) == 0) {
                    fs::remove(p.path(), ec);
                }
            }
            update_job(entry, [](JobSnapshot& s) { s.status = JobStatus::Cancelled; });
            return;
        }

        if (dl.exit_code != 0) {
            std::string err = trim_whitespace(dl.stderr_text);
            if (err.size() > 280) {
                err = err.substr(0, 280) + "...";
            }
            update_job(entry, [&](JobSnapshot& s) {
                s.status = JobStatus::Failed;
                s.error = err.empty() ? "Download process failed." : err;
            });
            return;
        }

        // Locate output file produced by yt-dlp for this job_id.
        bool found = false;
        for (const auto& p : fs::directory_iterator(work_dir, ec)) {
            std::string fname = p.path().filename().string();
            if (fname.rfind(job_id + "_", 0) == 0 && p.is_regular_file(ec)) {
                final_path = p.path();
                final_filename = fname.substr(job_id.size() + 1);
                found = true;
                break;
            }
        }
        if (!found) {
            update_job(entry, [](JobSnapshot& s) {
                s.status = JobStatus::Failed;
                s.error = "Output media file was not produced.";
            });
            return;
        }
    }

    uint64_t final_size = fs::file_size(final_path, ec);
    std::string ext = final_path.extension().string();
    if (!ext.empty() && ext[0] == '.') {
        ext.erase(0, 1);
    }

    update_job(entry, [&](JobSnapshot& s) {
        s.status = JobStatus::Completed;
        s.progress_pct = 100.0;
        s.downloaded_bytes = final_size;
        s.total_bytes = final_size;
        s.eta_sec = 0;
        s.filename = final_filename;
        s.file_path = final_path.string();
        s.mime_type = mime_for_ext(ext);
    });
}

std::vector<JobSnapshot> JobManager::list_jobs() const {
    std::vector<std::shared_ptr<JobEntry>> ordered;
    {
        std::lock_guard<std::mutex> lock(jobs_mu_);
        ordered.reserve(job_order_.size());
        for (const auto& id : job_order_) {
            if (auto it = jobs_.find(id); it != jobs_.end()) {
                ordered.push_back(it->second);
            }
        }
    }

    std::vector<JobSnapshot> out;
    out.reserve(ordered.size());
    for (const auto& entry : ordered) {
        std::lock_guard<std::mutex> lock(entry->mu);
        out.push_back(entry->snap);
    }
    return out;
}

std::optional<JobSnapshot> JobManager::get_job(const std::string& id) const {
    std::shared_ptr<JobEntry> entry;
    {
        std::lock_guard<std::mutex> lock(jobs_mu_);
        auto it = jobs_.find(id);
        if (it == jobs_.end()) {
            return std::nullopt;
        }
        entry = it->second;
    }
    std::lock_guard<std::mutex> lock(entry->mu);
    return entry->snap;
}

bool JobManager::cancel_or_remove(const std::string& id, bool& out_was_active) {
    std::shared_ptr<JobEntry> entry;
    {
        std::lock_guard<std::mutex> lock(jobs_mu_);
        auto it = jobs_.find(id);
        if (it == jobs_.end()) {
            return false;
        }
        entry = it->second;
    }

    JobStatus st;
    std::string fpath;
    {
        std::lock_guard<std::mutex> lock(entry->mu);
        st = entry->snap.status;
        fpath = entry->snap.file_path;
    }

    if (st == JobStatus::Queued || st == JobStatus::Probing || st == JobStatus::Downloading || st == JobStatus::Muxing) {
        out_was_active = true;
        entry->cancel_flag.store(true, std::memory_order_relaxed);
        if (st == JobStatus::Queued) {
            update_job(entry, [](JobSnapshot& s) { s.status = JobStatus::Cancelled; });
        }
        return true;
    }

    out_was_active = false;
    if (!fpath.empty()) {
        std::error_code ec;
        fs::remove(fpath, ec);
    }
    {
        std::lock_guard<std::mutex> lock(jobs_mu_);
        jobs_.erase(id);
        job_order_.erase(std::remove(job_order_.begin(), job_order_.end(), id), job_order_.end());
    }
    emit_event();
    return true;
}

std::optional<JobSnapshot> JobManager::retry_job(const std::string& id, std::string& out_error) {
    std::shared_ptr<JobEntry> entry;
    {
        std::lock_guard<std::mutex> lock(jobs_mu_);
        auto it = jobs_.find(id);
        if (it == jobs_.end()) {
            out_error = "Job not found.";
            return std::nullopt;
        }
        entry = it->second;
    }

    JobSnapshot snap_copy;
    {
        std::lock_guard<std::mutex> lock(entry->mu);
        if (entry->snap.status != JobStatus::Failed && entry->snap.status != JobStatus::Cancelled) {
            out_error = "Only failed or cancelled jobs can be retried.";
            return std::nullopt;
        }
        entry->cancel_flag.store(false, std::memory_order_relaxed);
        entry->snap.status = JobStatus::Queued;
        entry->snap.progress_pct = 0.0;
        entry->snap.downloaded_bytes = 0;
        entry->snap.total_bytes = 0;
        entry->snap.speed_bps = 0.0;
        entry->snap.eta_sec = -1;
        entry->snap.error.clear();
        entry->snap.updated_at = unix_now();
        snap_copy = entry->snap;
    }

    emit_event();
    pool_.enqueue([this, entry] { execute_job(entry); });
    return snap_copy;
}

size_t JobManager::clear_completed() {
    std::vector<std::string> to_remove;
    std::vector<std::string> files_to_delete;
    {
        std::lock_guard<std::mutex> lock(jobs_mu_);
        for (const auto& [id, entry] : jobs_) {
            std::lock_guard<std::mutex> elock(entry->mu);
            if (entry->snap.status == JobStatus::Completed ||
                entry->snap.status == JobStatus::Failed ||
                entry->snap.status == JobStatus::Cancelled) {
                to_remove.push_back(id);
                if (!entry->snap.file_path.empty()) {
                    files_to_delete.push_back(entry->snap.file_path);
                }
            }
        }
        for (const auto& id : to_remove) {
            jobs_.erase(id);
            job_order_.erase(std::remove(job_order_.begin(), job_order_.end(), id), job_order_.end());
        }
    }

    std::error_code ec;
    for (const auto& f : files_to_delete) {
        fs::remove(f, ec);
    }
    if (!to_remove.empty()) {
        emit_event();
    }
    return to_remove.size();
}

nlohmann::json JobManager::get_system_telemetry() const {
    std::error_code ec;
    auto sp = fs::space(cfg_.download_dir, ec);
    uint64_t free_bytes = ec ? 0 : static_cast<uint64_t>(sp.available);
    int64_t uptime_sec = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::steady_clock::now() - started_at_
    ).count();

    return nlohmann::json{
        {"cpu_cores", std::max(1u, std::thread::hardware_concurrency())},
        {"worker_threads", pool_.thread_count()},
        {"active_workers", pool_.active_workers()},
        {"queued_tasks", pool_.queued_tasks()},
        {"default_segments", cfg_.segments},
        {"disk_free_bytes", free_bytes},
        {"ttl_minutes", cfg_.ttl_minutes},
        {"uptime_sec", uptime_sec}
    };
}

void JobManager::janitor_loop() {
    while (!shutdown_.load(std::memory_order_acquire)) {
        for (int i = 0; i < 60 && !shutdown_.load(std::memory_order_acquire); ++i) {
            std::this_thread::sleep_for(std::chrono::seconds(5));
        }
        if (shutdown_.load(std::memory_order_acquire)) {
            break;
        }

        int64_t cutoff = unix_now() - static_cast<int64_t>(cfg_.ttl_minutes) * 60;
        std::vector<std::string> expired_ids;
        std::vector<std::string> expired_files;
        {
            std::lock_guard<std::mutex> lock(jobs_mu_);
            for (const auto& [id, entry] : jobs_) {
                std::lock_guard<std::mutex> elock(entry->mu);
                if ((entry->snap.status == JobStatus::Completed ||
                     entry->snap.status == JobStatus::Failed ||
                     entry->snap.status == JobStatus::Cancelled) &&
                    entry->snap.updated_at < cutoff) {
                    expired_ids.push_back(id);
                    if (!entry->snap.file_path.empty()) {
                        expired_files.push_back(entry->snap.file_path);
                    }
                }
            }
            for (const auto& id : expired_ids) {
                jobs_.erase(id);
                job_order_.erase(std::remove(job_order_.begin(), job_order_.end(), id), job_order_.end());
            }
        }

        std::error_code ec;
        for (const auto& f : expired_files) {
            fs::remove(f, ec);
        }
        if (!expired_ids.empty()) {
            emit_event();
        }
    }
}

}  // namespace tornado

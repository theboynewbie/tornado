#include "segmented_downloader.hpp"

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <fcntl.h>
#include <future>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>
#include <unistd.h>
#include <vector>

#include <curl/curl.h>

namespace tornado {

namespace {

struct ProbeInfo {
    bool ok = false;
    bool accepts_ranges = false;
    uint64_t total_bytes = 0;
    long http_code = 0;
    std::string error;
};

struct HeaderContext {
    bool has_content_range = false;
    bool has_accept_ranges_bytes = false;
    uint64_t content_range_total = 0;
    uint64_t content_length = 0;
};

std::string trim_header(std::string_view sv) {
    size_t s = 0;
    while (s < sv.size() && (sv[s] == ' ' || sv[s] == '\t' || sv[s] == '\r' || sv[s] == '\n')) {
        ++s;
    }
    size_t e = sv.size();
    while (e > s && (sv[e - 1] == ' ' || sv[e - 1] == '\t' || sv[e - 1] == '\r' || sv[e - 1] == '\n')) {
        --e;
    }
    return std::string(sv.substr(s, e - s));
}

size_t probe_header_cb(char* buffer, size_t size, size_t nitems, void* userdata) {
    size_t total = size * nitems;
    auto* ctx = static_cast<HeaderContext*>(userdata);
    std::string_view line(buffer, total);
    size_t colon = line.find(':');
    if (colon == std::string_view::npos) {
        return total;
    }
    std::string key = trim_header(line.substr(0, colon));
    std::string val = trim_header(line.substr(colon + 1));
    for (char& c : key) {
        if (c >= 'A' && c <= 'Z') {
            c = static_cast<char>(c - 'A' + 'a');
        }
    }

    if (key == "accept-ranges") {
        std::string lower = val;
        for (char& c : lower) {
            if (c >= 'A' && c <= 'Z') {
                c = static_cast<char>(c - 'A' + 'a');
            }
        }
        if (lower.find("bytes") != std::string::npos) {
            ctx->has_accept_ranges_bytes = true;
        }
    } else if (key == "content-range") {
        // Format: bytes 0-0/123456
        size_t slash = val.find('/');
        if (slash != std::string::npos) {
            std::string total_str = trim_header(std::string_view(val).substr(slash + 1));
            if (total_str != "*") {
                try {
                    ctx->content_range_total = std::stoull(total_str);
                    ctx->has_content_range = true;
                } catch (...) {
                }
            }
        }
    } else if (key == "content-length") {
        try {
            ctx->content_length = std::stoull(val);
        } catch (...) {
        }
    }
    return total;
}

size_t discard_write_cb(char*, size_t size, size_t nmemb, void*) {
    return size * nmemb;
}

struct curl_slist* build_header_list(const std::vector<SegmentHeader>& headers) {
    struct curl_slist* list = nullptr;
    for (const auto& h : headers) {
        if (!h.key.empty()) {
            std::string line = h.key + ": " + h.value;
            list = curl_slist_append(list, line.c_str());
        }
    }
    return list;
}

void configure_common_curl(CURL* curl, const std::string& url, struct curl_slist* hdrs) {
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
    curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 8L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 15L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, 1024L);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, 30L);
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, CURL_HTTP_VERSION_2TLS);
    curl_easy_setopt(curl, CURLOPT_USERAGENT, "Mozilla/5.0 (X11; Linux x86_64) AppleWebKit/537.36");
    if (hdrs) {
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, hdrs);
    }
}

ProbeInfo probe_range_support(const SegmentedDownloadRequest& req) {
    ProbeInfo info;
    CURL* curl = curl_easy_init();
    if (!curl) {
        info.error = "curl_easy_init failed.";
        return info;
    }

    HeaderContext hdr_ctx;
    struct curl_slist* hdrs = build_header_list(req.headers);
    configure_common_curl(curl, req.url, hdrs);
    curl_easy_setopt(curl, CURLOPT_RANGE, "0-0");
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, probe_header_cb);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &hdr_ctx);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, discard_write_cb);

    CURLcode res = curl_easy_perform(curl);
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &info.http_code);
    if (hdrs) {
        curl_slist_free_all(hdrs);
    }
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) {
        info.error = curl_easy_strerror(res);
        return info;
    }
    if (info.http_code >= 400) {
        info.error = "HTTP status " + std::to_string(info.http_code);
        return info;
    }

    info.ok = true;
    if (info.http_code == 206 && hdr_ctx.has_content_range && hdr_ctx.content_range_total > 0) {
        info.accepts_ranges = true;
        info.total_bytes = hdr_ctx.content_range_total;
    } else if (hdr_ctx.has_accept_ranges_bytes && hdr_ctx.content_length > 1) {
        info.accepts_ranges = true;
        info.total_bytes = hdr_ctx.content_length;
    } else {
        info.accepts_ranges = false;
        info.total_bytes = hdr_ctx.content_length;
    }
    return info;
}

struct SegmentWriteCtx {
    int fd = -1;
    uint64_t offset = 0;
    std::atomic<uint64_t>* total_downloaded = nullptr;
    const std::atomic<bool>* cancel_flag = nullptr;
    bool io_error = false;
};

size_t pwrite_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* ctx = static_cast<SegmentWriteCtx*>(userdata);
    if (ctx->cancel_flag && ctx->cancel_flag->load(std::memory_order_relaxed)) {
        return 0;
    }
    size_t bytes = size * nmemb;
    size_t written = 0;
    while (written < bytes) {
        ssize_t n = pwrite(ctx->fd, ptr + written, bytes - written, static_cast<off_t>(ctx->offset + written));
        if (n < 0) {
            ctx->io_error = true;
            return 0;
        }
        written += static_cast<size_t>(n);
    }
    ctx->offset += written;
    if (ctx->total_downloaded) {
        ctx->total_downloaded->fetch_add(written, std::memory_order_relaxed);
    }
    return written;
}

int xfer_progress_cb(void* clientp, curl_off_t, curl_off_t, curl_off_t, curl_off_t) {
    auto* cancel_flag = static_cast<const std::atomic<bool>*>(clientp);
    if (cancel_flag && cancel_flag->load(std::memory_order_relaxed)) {
        return 1;
    }
    return 0;
}

struct SingleStreamCtx {
    FILE* fp = nullptr;
    std::atomic<uint64_t>* total_downloaded = nullptr;
    std::atomic<uint64_t>* total_expected = nullptr;
    const std::atomic<bool>* cancel_flag = nullptr;
    uint64_t max_bytes = 0;
};

size_t single_write_cb(char* ptr, size_t size, size_t nmemb, void* userdata) {
    auto* ctx = static_cast<SingleStreamCtx*>(userdata);
    if (ctx->cancel_flag && ctx->cancel_flag->load(std::memory_order_relaxed)) {
        return 0;
    }
    size_t bytes = size * nmemb;
    uint64_t next_total = ctx->total_downloaded->load(std::memory_order_relaxed) + bytes;
    if (ctx->max_bytes > 0 && next_total > ctx->max_bytes) {
        return 0;
    }
    size_t written = std::fwrite(ptr, 1, bytes, ctx->fp);
    ctx->total_downloaded->fetch_add(written, std::memory_order_relaxed);
    return written;
}

int single_xfer_cb(void* clientp, curl_off_t dltotal, curl_off_t, curl_off_t, curl_off_t) {
    auto* ctx = static_cast<SingleStreamCtx*>(clientp);
    if (ctx->cancel_flag && ctx->cancel_flag->load(std::memory_order_relaxed)) {
        return 1;
    }
    if (dltotal > 0 && ctx->total_expected) {
        ctx->total_expected->store(static_cast<uint64_t>(dltotal), std::memory_order_relaxed);
    }
    return 0;
}

}  // namespace

SegmentedDownloadResult download_segmented_http(
    const SegmentedDownloadRequest& req,
    ThreadPool& pool,
    const std::atomic<bool>& cancel_flag,
    const ProgressCallback& on_progress
) {
    SegmentedDownloadResult result;

    ProbeInfo probe = probe_range_support(req);
    if (!probe.ok) {
        result.error = probe.error.empty() ? "Failed to probe remote stream." : probe.error;
        return result;
    }

    if (req.max_bytes > 0 && probe.total_bytes > req.max_bytes) {
        result.error = "Remote file exceeds configured maximum size.";
        return result;
    }

    constexpr uint64_t kMinSegmentedSize = 2ULL * 1024ULL * 1024ULL;
    unsigned int num_segments = std::clamp(req.segments, 1u, 16u);

    std::atomic<uint64_t> downloaded{0};
    std::atomic<uint64_t> total_expected{probe.total_bytes};
    std::atomic<bool> monitor_stop{false};

    std::thread reporter;
    if (on_progress) {
        reporter = std::thread([&] {
            auto last_time = std::chrono::steady_clock::now();
            uint64_t last_bytes = 0;
            double ewma_speed = 0.0;

            while (!monitor_stop.load(std::memory_order_relaxed)) {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                auto now = std::chrono::steady_clock::now();
                double dt = std::chrono::duration<double>(now - last_time).count();
                uint64_t cur = downloaded.load(std::memory_order_relaxed);
                if (dt > 0.05) {
                    double inst = static_cast<double>(cur - last_bytes) / dt;
                    ewma_speed = ewma_speed <= 0.0 ? inst : (0.35 * inst + 0.65 * ewma_speed);
                    last_bytes = cur;
                    last_time = now;
                }
                SegmentedDownloadProgress prog;
                prog.downloaded_bytes = cur;
                prog.total_bytes = total_expected.load(std::memory_order_relaxed);
                prog.speed_bps = ewma_speed;
                on_progress(prog);
            }
        });
    }

    auto stop_reporter = [&] {
        monitor_stop.store(true, std::memory_order_relaxed);
        if (reporter.joinable()) {
            reporter.join();
        }
    };

    if (probe.accepts_ranges && probe.total_bytes >= kMinSegmentedSize && num_segments > 1) {
        int fd = open(req.output_path.c_str(), O_CREAT | O_WRONLY | O_TRUNC, 0644);
        if (fd < 0) {
            stop_reporter();
            result.error = "Failed to open output file for segmented write.";
            return result;
        }
        if (ftruncate(fd, static_cast<off_t>(probe.total_bytes)) != 0) {
            close(fd);
            stop_reporter();
            result.error = "Failed to pre-allocate output file.";
            return result;
        }

        uint64_t chunk_size = probe.total_bytes / num_segments;
        std::vector<std::future<std::string>> futures;
        futures.reserve(num_segments);

        for (unsigned int i = 0; i < num_segments; ++i) {
            uint64_t start = static_cast<uint64_t>(i) * chunk_size;
            uint64_t end = (i + 1 == num_segments) ? (probe.total_bytes - 1) : ((static_cast<uint64_t>(i + 1) * chunk_size) - 1);

            futures.push_back(pool.enqueue([&, fd, start, end]() -> std::string {
                for (int attempt = 0; attempt < 2; ++attempt) {
                    if (cancel_flag.load(std::memory_order_relaxed)) {
                        return "cancelled";
                    }

                    CURL* curl = curl_easy_init();
                    if (!curl) {
                        return "curl_easy_init failed";
                    }

                    SegmentWriteCtx ctx;
                    ctx.fd = fd;
                    ctx.offset = start;
                    ctx.total_downloaded = &downloaded;
                    ctx.cancel_flag = &cancel_flag;

                    std::string range_hdr = std::to_string(start) + "-" + std::to_string(end);
                    struct curl_slist* hdrs = build_header_list(req.headers);
                    configure_common_curl(curl, req.url, hdrs);
                    curl_easy_setopt(curl, CURLOPT_RANGE, range_hdr.c_str());
                    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, pwrite_cb);
                    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &ctx);
                    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
                    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, xfer_progress_cb);
                    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, const_cast<std::atomic<bool>*>(&cancel_flag));

                    CURLcode rc = curl_easy_perform(curl);
                    long http_code = 0;
                    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
                    if (hdrs) {
                        curl_slist_free_all(hdrs);
                    }
                    curl_easy_cleanup(curl);

                    if (cancel_flag.load(std::memory_order_relaxed)) {
                        return "cancelled";
                    }
                    if (rc == CURLE_OK && (http_code == 206 || http_code == 200) && !ctx.io_error) {
                        return "";
                    }
                    if (attempt == 1) {
                        return rc != CURLE_OK
                            ? std::string(curl_easy_strerror(rc))
                            : "Segment HTTP status " + std::to_string(http_code);
                    }
                    // Roll back offset progress for clean retry of this segment.
                    uint64_t written_here = ctx.offset - start;
                    if (written_here > 0) {
                        downloaded.fetch_sub(written_here, std::memory_order_relaxed);
                    }
                }
                return "Segment download failed";
            }));
        }

        std::string first_error;
        for (auto& fut : futures) {
            std::string err = fut.get();
            if (!err.empty() && first_error.empty()) {
                first_error = std::move(err);
            }
        }

        close(fd);
        stop_reporter();

        if (cancel_flag.load(std::memory_order_relaxed) || first_error == "cancelled") {
            std::remove(req.output_path.c_str());
            result.cancelled = true;
            result.error = "Cancelled by user.";
            return result;
        }
        if (!first_error.empty()) {
            std::remove(req.output_path.c_str());
            result.error = first_error;
            return result;
        }

        result.ok = true;
        result.bytes_written = probe.total_bytes;
        return result;
    }

    // Fallback: single-stream libcurl transfer when server does not support HTTP Range.
    FILE* fp = std::fopen(req.output_path.c_str(), "wb");
    if (!fp) {
        stop_reporter();
        result.error = "Failed to open output file.";
        return result;
    }

    CURL* curl = curl_easy_init();
    if (!curl) {
        std::fclose(fp);
        stop_reporter();
        result.error = "curl_easy_init failed.";
        return result;
    }

    SingleStreamCtx sctx;
    sctx.fp = fp;
    sctx.total_downloaded = &downloaded;
    sctx.total_expected = &total_expected;
    sctx.cancel_flag = &cancel_flag;
    sctx.max_bytes = req.max_bytes;

    struct curl_slist* hdrs = build_header_list(req.headers);
    configure_common_curl(curl, req.url, hdrs);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, single_write_cb);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &sctx);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, single_xfer_cb);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &sctx);

    CURLcode rc = curl_easy_perform(curl);
    long http_code = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &http_code);
    if (hdrs) {
        curl_slist_free_all(hdrs);
    }
    curl_easy_cleanup(curl);
    std::fclose(fp);
    stop_reporter();

    if (cancel_flag.load(std::memory_order_relaxed)) {
        std::remove(req.output_path.c_str());
        result.cancelled = true;
        result.error = "Cancelled by user.";
        return result;
    }
    if (rc != CURLE_OK || http_code >= 400) {
        std::remove(req.output_path.c_str());
        result.error = rc != CURLE_OK
            ? std::string(curl_easy_strerror(rc))
            : "HTTP status " + std::to_string(http_code);
        return result;
    }

    result.ok = true;
    result.bytes_written = downloaded.load(std::memory_order_relaxed);
    return result;
}

}  // namespace tornado

#pragma once

#include <algorithm>
#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>

namespace tornado {

enum class Platform {
    YouTube,
    Instagram,
    TikTok,
    Threads,
    Unsupported
};

struct UrlCheckResult {
    bool valid = false;
    Platform platform = Platform::Unsupported;
    std::string platform_name;
    std::string normalized_url;
    std::string error;
};

inline std::string to_lower_ascii(std::string_view input) {
    std::string out(input);
    std::transform(out.begin(), out.end(), out.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    return out;
}

inline std::string trim_whitespace(std::string_view input) {
    size_t start = 0;
    while (start < input.size() && std::isspace(static_cast<unsigned char>(input[start]))) {
        ++start;
    }
    size_t end = input.size();
    while (end > start && std::isspace(static_cast<unsigned char>(input[end - 1]))) {
        --end;
    }
    return std::string(input.substr(start, end - start));
}

inline bool host_matches(std::string_view host, std::string_view root) {
    if (host == root) {
        return true;
    }
    if (host.size() > root.size() + 1) {
        size_t offset = host.size() - root.size();
        return host[offset - 1] == '.' && host.substr(offset) == root;
    }
    return false;
}

inline UrlCheckResult validate_media_url(std::string_view raw) {
    UrlCheckResult res;
    std::string url = trim_whitespace(raw);
    if (url.empty()) {
        res.error = "URL is empty.";
        return res;
    }
    if (url.size() > 2048) {
        res.error = "URL exceeds maximum length.";
        return res;
    }

    for (unsigned char c : url) {
        if (c < 0x20 || c == 0x7f || c == '"' || c == '\'' || c == '`' || c == '<' || c == '>') {
            res.error = "URL contains invalid characters.";
            return res;
        }
    }

    std::string lower = to_lower_ascii(url);
    size_t scheme_len = 0;
    if (lower.rfind("https://", 0) == 0) {
        scheme_len = 8;
    } else if (lower.rfind("http://", 0) == 0) {
        scheme_len = 7;
    } else {
        res.error = "URL must start with https:// or http://.";
        return res;
    }

    size_t host_end = url.find_first_of("/?#", scheme_len);
    std::string host = to_lower_ascii(
        host_end == std::string::npos
            ? std::string_view(url).substr(scheme_len)
            : std::string_view(url).substr(scheme_len, host_end - scheme_len)
    );

    if (auto at_pos = host.find('@'); at_pos != std::string::npos) {
        res.error = "Credentials in URL are not allowed.";
        return res;
    }
    if (auto colon_pos = host.find(':'); colon_pos != std::string::npos) {
        host = host.substr(0, colon_pos);
    }
    if (host.empty()) {
        res.error = "URL host is missing.";
        return res;
    }

    if (host_matches(host, "youtube.com") || host_matches(host, "youtu.be")) {
        res.platform = Platform::YouTube;
        res.platform_name = "youtube";
    } else if (host_matches(host, "instagram.com") || host_matches(host, "instagr.am")) {
        res.platform = Platform::Instagram;
        res.platform_name = "instagram";
    } else if (host_matches(host, "tiktok.com")) {
        res.platform = Platform::TikTok;
        res.platform_name = "tiktok";
    } else if (host_matches(host, "threads.net") || host_matches(host, "threads.com")) {
        res.platform = Platform::Threads;
        res.platform_name = "threads";
    } else {
        res.error = "Unsupported host. Supported platforms: YouTube, Instagram, TikTok, Threads.";
        return res;
    }

    res.valid = true;
    res.normalized_url = std::move(url);
    return res;
}

}  // namespace tornado

#pragma once

#include <chrono>
#include <cstddef>
#include <list>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>

#include <nlohmann/json.hpp>

namespace tornado {

class ProbeCache {
public:
    explicit ProbeCache(std::chrono::seconds ttl = std::chrono::minutes(10), size_t max_entries = 256)
        : ttl_(ttl), max_entries_(max_entries) {}

    std::optional<nlohmann::json> get(const std::string& key) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = map_.find(key);
        if (it == map_.end()) {
            return std::nullopt;
        }

        auto now = std::chrono::steady_clock::now();
        if (now - it->second->inserted_at > ttl_) {
            lru_.erase(it->second);
            map_.erase(it);
            return std::nullopt;
        }

        lru_.splice(lru_.begin(), lru_, it->second);
        return it->second->payload;
    }

    void put(const std::string& key, nlohmann::json payload) {
        std::lock_guard<std::mutex> lock(mutex_);
        auto now = std::chrono::steady_clock::now();
        if (auto it = map_.find(key); it != map_.end()) {
            it->second->payload = std::move(payload);
            it->second->inserted_at = now;
            lru_.splice(lru_.begin(), lru_, it->second);
            return;
        }

        if (lru_.size() >= max_entries_ && !lru_.empty()) {
            const std::string& oldest_key = lru_.back().key;
            map_.erase(oldest_key);
            lru_.pop_back();
        }

        lru_.push_front(Entry{key, std::move(payload), now});
        map_[key] = lru_.begin();
    }

private:
    struct Entry {
        std::string key;
        nlohmann::json payload;
        std::chrono::steady_clock::time_point inserted_at;
    };

    std::chrono::seconds ttl_;
    size_t max_entries_;
    std::list<Entry> lru_;
    std::unordered_map<std::string, std::list<Entry>::iterator> map_;
    std::mutex mutex_;
};

}  // namespace tornado

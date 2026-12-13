// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <condition_variable>
#include <deque>
#include <functional>
#include <list>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <utility>
#include <vector>

#include <borealis.hpp>

namespace newpipe {

// Normalizes protocol-relative URLs (//...) and builds ordered thumbnail
// candidates (for ytimg/img.youtube.com video thumbnails: mqdefault -> hqdefault -> 0.jpg).
std::string normalize_image_url(const std::string& url);
std::vector<std::string> build_image_candidate_urls(const std::string& url);
bool is_supported_image_bytes(const std::string& data);
bool is_webp_bytes(const std::string& data);
// Decodes WebP bytes into a PNG buffer readable by stb_image/nanovg (when KAITUBE_HAS_WEBP is enabled).
bool decode_webp_to_png(const std::string& webp_data, std::string* out_png);

class ImageLoader {
public:
    static ImageLoader& instance();

    void start();
    void stop();
    void load(const std::string& url, brls::Image* target);
    std::string cached_image(const std::string& url);

private:
    using Callback = std::function<void(const std::string&, size_t)>;

    ImageLoader() = default;
    ~ImageLoader();

    void worker();
    bool tryGetCached(const std::string& url, std::string* out);
    void putCache(const std::string& url, const std::string& data);

    static constexpr size_t kWorkerCount = 4;
    static constexpr size_t kMaxCacheBytes = 16 * 1024 * 1024;

    std::vector<std::thread> threads_;
    std::mutex mutex_;
    std::condition_variable cv_;
    std::deque<std::string> queue_;
    std::unordered_map<std::string, std::vector<Callback>> in_flight_;
    std::atomic<bool> running_{false};
    std::atomic_bool cancelled_{false};

    std::mutex cache_mutex_;
    using LruList = std::list<std::pair<std::string, std::string>>;
    LruList lru_list_;
    std::unordered_map<std::string, LruList::iterator> cache_index_;
    size_t cache_bytes_ = 0;
};

}  // namespace newpipe

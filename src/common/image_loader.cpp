// SPDX-License-Identifier: GPL-3.0-or-later
#include "newpipe/image_loader.hpp"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <regex>
#include <utility>
#include <vector>

#include "newpipe/disk_cache.hpp"
#include "newpipe/http_client.hpp"
#include "newpipe/log.hpp"

#if defined(KAITUBE_HAS_WEBP)
#include <webp/decode.h>
#include <zlib.h>
#endif

namespace newpipe {

namespace {

std::string trim_url(std::string value) {
    auto not_space = [](unsigned char ch) { return !std::isspace(ch); };
    value.erase(value.begin(), std::find_if(value.begin(), value.end(), not_space));
    value.erase(std::find_if(value.rbegin(), value.rend(), not_space).base(), value.end());
    return value;
}

#if defined(KAITUBE_HAS_WEBP)
void append_be32(std::string& out, uint32_t v) {
    out.push_back(static_cast<char>((v >> 24) & 0xFF));
    out.push_back(static_cast<char>((v >> 16) & 0xFF));
    out.push_back(static_cast<char>((v >> 8) & 0xFF));
    out.push_back(static_cast<char>(v & 0xFF));
}

void append_png_chunk(std::string& out, const char type[4], const uint8_t* payload, size_t len) {
    append_be32(out, static_cast<uint32_t>(len));
    out.append(type, 4);
    if (len > 0 && payload != nullptr) {
        out.append(reinterpret_cast<const char*>(payload), len);
    }
    uLong crc = crc32(0L, Z_NULL, 0);
    crc = crc32(crc, reinterpret_cast<const Bytef*>(type), 4);
    if (len > 0 && payload != nullptr) {
        crc = crc32(crc, reinterpret_cast<const Bytef*>(payload), static_cast<uInt>(len));
    }
    append_be32(out, static_cast<uint32_t>(crc));
}

bool encode_rgba_to_png(const uint8_t* rgba, int width, int height, std::string* out_png) {
    if (!rgba || !out_png || width <= 0 || height <= 0 || width > 4096 || height > 4096) {
        return false;
    }

    const size_t row_bytes = static_cast<size_t>(width) * 4;
    const size_t raw_size = static_cast<size_t>(height) * (row_bytes + 1);
    std::vector<uint8_t> raw(raw_size);
    for (int y = 0; y < height; ++y) {
        uint8_t* dst = raw.data() + static_cast<size_t>(y) * (row_bytes + 1);
        dst[0] = 0;  // PNG filter type 0 (None)
        std::memcpy(dst + 1, rgba + static_cast<size_t>(y) * row_bytes, row_bytes);
    }

    uLongf compressed_bound = compressBound(static_cast<uLong>(raw_size));
    std::vector<uint8_t> compressed(compressed_bound);
    if (compress2(compressed.data(), &compressed_bound,
                  raw.data(), static_cast<uLong>(raw_size),
                  Z_BEST_SPEED) != Z_OK) {
        return false;
    }

    std::string png;
    png.reserve(64 + compressed_bound);
    static constexpr uint8_t kPngSig[8] = {0x89, 'P', 'N', 'G', 0x0D, 0x0A, 0x1A, 0x0A};
    png.append(reinterpret_cast<const char*>(kPngSig), 8);

    uint8_t ihdr[13];
    ihdr[0] = static_cast<uint8_t>((width >> 24) & 0xFF);
    ihdr[1] = static_cast<uint8_t>((width >> 16) & 0xFF);
    ihdr[2] = static_cast<uint8_t>((width >> 8) & 0xFF);
    ihdr[3] = static_cast<uint8_t>(width & 0xFF);
    ihdr[4] = static_cast<uint8_t>((height >> 24) & 0xFF);
    ihdr[5] = static_cast<uint8_t>((height >> 16) & 0xFF);
    ihdr[6] = static_cast<uint8_t>((height >> 8) & 0xFF);
    ihdr[7] = static_cast<uint8_t>(height & 0xFF);
    ihdr[8] = 8;  // 8-bit per channel
    ihdr[9] = 6;  // RGBA
    ihdr[10] = 0; // deflate
    ihdr[11] = 0; // standard filter
    ihdr[12] = 0; // non-interlaced
    append_png_chunk(png, "IHDR", ihdr, sizeof(ihdr));
    append_png_chunk(png, "IDAT", compressed.data(), compressed_bound);
    append_png_chunk(png, "IEND", nullptr, 0);

    *out_png = std::move(png);
    return true;
}
#endif

}  // namespace

std::string normalize_image_url(const std::string& url) {
    std::string cleaned = trim_url(url);
    if (cleaned.empty()) {
        return {};
    }
    if (cleaned.rfind("//", 0) == 0) {
        cleaned = "https:" + cleaned;
    }
    return cleaned;
}

std::vector<std::string> build_image_candidate_urls(const std::string& url) {
    const std::string normalized = normalize_image_url(url);
    if (normalized.empty()) {
        return {};
    }

    // Rewrite all YouTube video thumbnail hosts (i.ytimg.com, i1..i9.ytimg.com,
    // img.youtube.com, vi/ and vi_webp/, with or without ?sqp=...) to a reliable
    // JPEG fallback chain: mqdefault.jpg -> hqdefault.jpg -> 0.jpg.
    static const std::regex kYtThumbRegex(
        R"(^https?://(?:i\d*\.ytimg\.com|img\.youtube\.com)/vi(?:_webp)?/([A-Za-z0-9_-]{11})/)",
        std::regex::icase);
    std::smatch match;
    if (std::regex_search(normalized, match, kYtThumbRegex)) {
        const std::string vid = match[1].str();
        return {
            "https://i.ytimg.com/vi/" + vid + "/mqdefault.jpg",
            "https://i.ytimg.com/vi/" + vid + "/hqdefault.jpg",
            "https://i.ytimg.com/vi/" + vid + "/0.jpg",
        };
    }

    std::vector<std::string> candidates;
    candidates.push_back(normalized);

    // Fallback for non-standard vi_webp URLs without an 11-char ID match.
    std::string jpg_fallback = normalized;
    const auto webp_path_pos = jpg_fallback.find("/vi_webp/");
    if (webp_path_pos != std::string::npos) {
        jpg_fallback.replace(webp_path_pos, 9, "/vi/");
    }
    const auto webp_ext_pos = jpg_fallback.rfind(".webp");
    if (webp_ext_pos != std::string::npos) {
        const size_t after_ext = webp_ext_pos + 5;
        if (after_ext == jpg_fallback.size() || jpg_fallback[after_ext] == '?') {
            jpg_fallback.replace(webp_ext_pos, 5, ".jpg");
        }
    }
    if (jpg_fallback != normalized) {
        candidates.push_back(std::move(jpg_fallback));
    }

    return candidates;
}

bool is_webp_bytes(const std::string& data) {
    return data.size() >= 12
        && std::memcmp(data.data(), "RIFF", 4) == 0
        && std::memcmp(data.data() + 8, "WEBP", 4) == 0;
}

bool is_supported_image_bytes(const std::string& data) {
    if (data.size() < 4) {
        return false;
    }
    const auto* b = reinterpret_cast<const uint8_t*>(data.data());
    // JPEG: FF D8 FF
    if (b[0] == 0xFF && b[1] == 0xD8 && b[2] == 0xFF) {
        return true;
    }
    // PNG: 89 50 4E 47 0D 0A 1A 0A
    if (data.size() >= 8
        && b[0] == 0x89 && b[1] == 0x50 && b[2] == 0x4E && b[3] == 0x47
        && b[4] == 0x0D && b[5] == 0x0A && b[6] == 0x1A && b[7] == 0x0A) {
        return true;
    }
    // GIF: GIF87a / GIF89a
    if (data.size() >= 6
        && (std::memcmp(data.data(), "GIF87a", 6) == 0 || std::memcmp(data.data(), "GIF89a", 6) == 0)) {
        return true;
    }
    // BMP: BM
    if (b[0] == 'B' && b[1] == 'M' && data.size() >= 26) {
        return true;
    }
    return false;
}

bool decode_webp_to_png(const std::string& webp_data, std::string* out_png) {
#if defined(KAITUBE_HAS_WEBP)
    if (!is_webp_bytes(webp_data) || !out_png) {
        return false;
    }
    int width = 0;
    int height = 0;
    uint8_t* rgba = WebPDecodeRGBA(
        reinterpret_cast<const uint8_t*>(webp_data.data()),
        webp_data.size(),
        &width,
        &height);
    if (!rgba) {
        return false;
    }
    const bool ok = encode_rgba_to_png(rgba, width, height, out_png);
    WebPFree(rgba);
    return ok;
#else
    (void)webp_data;
    (void)out_png;
    return false;
#endif
}

ImageLoader& ImageLoader::instance() {
    static ImageLoader loader;
    return loader;
}

ImageLoader::~ImageLoader() {
    stop();
}

void ImageLoader::start() {
    if (running_.exchange(true)) {
        return;
    }

    cancelled_.store(false);
    logf("image: start worker pool count=%zu", kWorkerCount);
    threads_.reserve(kWorkerCount);
    for (size_t i = 0; i < kWorkerCount; ++i) {
        threads_.emplace_back([this]() { worker(); });
    }
}

void ImageLoader::stop() {
    cancelled_.store(true);
    const bool was_running = running_.exchange(false);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        queue_.clear();
        in_flight_.clear();
    }
    cv_.notify_all();
    for (auto& thread : threads_) {
        if (thread.joinable()) {
            thread.join();
        }
    }
    threads_.clear();
    if (was_running) {
        log_line("image: stop worker pool");
    }
}

std::string ImageLoader::cached_image(const std::string& url) {
    const auto candidates = build_image_candidate_urls(url);
    if (candidates.empty()) {
        return {};
    }
    std::string bytes;
    tryGetCached(candidates.front(), &bytes);
    return bytes;
}

void ImageLoader::load(const std::string& url, brls::Image* target) {
    if (!target || url.empty()) {
        return;
    }

    const auto candidates = build_image_candidate_urls(url);
    if (candidates.empty()) {
        return;
    }
    const std::string primary_url = candidates.front();

    target->setImageAsync([primary_url, this](Callback cb) {
        std::string cached;
        if (tryGetCached(primary_url, &cached)) {
            logf_debug("image: cache hit %s bytes=%zu", primary_url.c_str(), cached.size());
            cb(cached, cached.size());
            return;
        }
        bool should_notify = false;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            if (!running_.load()) {
                return;
            }
            auto& waiters = in_flight_[primary_url];
            if (waiters.empty()) {
                // LIFO priority: newest visible cards load before stale off-screen ones.
                queue_.push_front(primary_url);
                should_notify = true;
                logf_debug("image: queue %s", primary_url.c_str());
            } else {
                logf_debug("image: dedup in-flight %s waiters=%zu", primary_url.c_str(), waiters.size() + 1);
            }
            waiters.push_back(std::move(cb));
        }
        if (should_notify) {
            cv_.notify_one();
        }
    });
}

bool ImageLoader::tryGetCached(const std::string& url, std::string* out) {
    std::lock_guard<std::mutex> lock(cache_mutex_);
    auto it = cache_index_.find(url);
    if (it == cache_index_.end()) {
        return false;
    }
    lru_list_.splice(lru_list_.begin(), lru_list_, it->second);
    if (out) {
        *out = it->second->second;
    }
    return true;
}

void ImageLoader::putCache(const std::string& url, const std::string& data) {
    if (data.empty() || data.size() > kMaxCacheBytes || !is_supported_image_bytes(data)) {
        return;
    }
    std::lock_guard<std::mutex> lock(cache_mutex_);
    auto existing = cache_index_.find(url);
    if (existing != cache_index_.end()) {
        cache_bytes_ -= existing->second->second.size();
        existing->second->second = data;
        cache_bytes_ += data.size();
        lru_list_.splice(lru_list_.begin(), lru_list_, existing->second);
    } else {
        lru_list_.emplace_front(url, data);
        cache_index_[url] = lru_list_.begin();
        cache_bytes_ += data.size();
    }

    while (cache_bytes_ > kMaxCacheBytes && lru_list_.size() > 1) {
        const auto& oldest = lru_list_.back();
        cache_bytes_ -= oldest.second.size();
        cache_index_.erase(oldest.first);
        lru_list_.pop_back();
    }
}

void ImageLoader::worker() {
    HttpCancelScope cancel_scope(&cancelled_);
    ThreadHttpClientGuard http_guard;
    HttpsHttpClient client;
    logf_debug("image: worker entered");

    while (true) {
        std::string url;
        {
            std::unique_lock<std::mutex> lock(mutex_);
            if (!cv_.wait_for(lock, std::chrono::seconds(10),
                              [this]() { return !running_.load() || !queue_.empty(); })) {
                // Release idle keep-alive sockets so Switch 2 BSD socket pool stays lean.
                lock.unlock();
                cleanup_thread_http_client();
                continue;
            }
            if (!running_.load()) {
                break;
            }
            url = std::move(queue_.front());
            queue_.pop_front();
        }

        if (url.empty()) {
            continue;
        }

        std::string result_bytes;
        if (tryGetCached(url, &result_bytes)) {
            logf_debug("image: cache hit (worker) %s bytes=%zu", url.c_str(), result_bytes.size());
        } else if (auto disk_bytes = disk_cache_get("thumb", url, 7ULL * 86400ULL);
                   disk_bytes.has_value() && is_supported_image_bytes(*disk_bytes)) {
            logf_debug("image: disk cache hit %s bytes=%zu", url.c_str(), disk_bytes->size());
            putCache(url, *disk_bytes);
            result_bytes = std::move(*disk_bytes);
        } else {
            const auto candidates = build_image_candidate_urls(url);
            for (const auto& candidate : candidates) {
                if (cancelled_.load() || !running_.load()) {
                    break;
                }
                auto data = client.get(candidate);
                if (!data.has_value() || data->empty()) {
                    logf_debug("image: candidate failed %s", candidate.c_str());
                    continue;
                }

                std::string usable;
                if (is_webp_bytes(*data)) {
                    if (!decode_webp_to_png(*data, &usable)) {
                        logf_debug("image: webp decode failed %s", candidate.c_str());
                        continue;
                    }
                } else if (is_supported_image_bytes(*data)) {
                    usable = std::move(*data);
                } else {
                    logf_debug("image: unsupported image bytes %s size=%zu", candidate.c_str(), data->size());
                    continue;
                }

                if (!cancelled_.load() && running_.load() && !usable.empty()) {
                    logf_debug("image: fetched %s bytes=%zu", candidate.c_str(), usable.size());
                    putCache(url, usable);
                    disk_cache_put("thumb", url, usable);
                    result_bytes = std::move(usable);
                }
                break;
            }
        }

        std::vector<Callback> callbacks;
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = in_flight_.find(url);
            if (it != in_flight_.end()) {
                callbacks = std::move(it->second);
                in_flight_.erase(it);
            }
        }

        if (cancelled_.load() || !running_.load()) {
            continue;
        }
        for (auto& cb : callbacks) {
            if (cb) {
                cb(result_bytes, result_bytes.size());
            }
        }
    }

    cleanup_thread_http_client();
    logf_debug("image: worker exit");
}

}  // namespace newpipe

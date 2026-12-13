// SPDX-License-Identifier: GPL-3.0-or-later
#include "newpipe/disk_cache.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <cstring>
#include <ctime>
#include <dirent.h>
#include <fstream>
#include <iterator>
#include <mutex>
#include <sys/stat.h>
#include <unordered_map>
#include <vector>

#ifndef __SWITCH__
#include <utime.h>
#endif

#include "newpipe/log.hpp"

namespace newpipe {
namespace {

struct DiskCacheState {
    std::mutex mutex;
    std::string dir_override;
    uint64_t max_bytes = kDefaultDiskCacheMaxBytes;
    uint64_t access_counter = 0;
    std::unordered_map<std::string, uint64_t> access_ticks;
};

DiskCacheState& cache_state() {
    static DiskCacheState state;
    return state;
}

std::string active_cache_dir_locked(const DiskCacheState& state) {
    if (!state.dir_override.empty()) {
        return state.dir_override;
    }
    return default_disk_cache_dir();
}

bool ensure_directory_recursive(const std::string& path) {
    if (path.empty()) {
        return false;
    }

    std::string normalized = path;
    while (normalized.size() > 1 && normalized.back() == '/') {
        normalized.pop_back();
    }

    size_t pos = 0;
    // Preserve Switch device prefix like "sdmc:/"
    const size_t colon_slash = normalized.find(":/");
    if (colon_slash != std::string::npos) {
        pos = colon_slash + 2;
    } else if (!normalized.empty() && normalized[0] == '/') {
        pos = 1;
    }

    while (pos <= normalized.size()) {
        const size_t next = normalized.find('/', pos);
        const std::string prefix = (next == std::string::npos)
            ? normalized
            : normalized.substr(0, next);
        if (!prefix.empty()) {
            if (::mkdir(prefix.c_str(), 0777) != 0 && errno != EEXIST) {
                struct stat st {};
                if (::stat(prefix.c_str(), &st) != 0 || !S_ISDIR(st.st_mode)) {
                    return false;
                }
            }
        }
        if (next == std::string::npos) {
            break;
        }
        pos = next + 1;
    }
    return true;
}

std::string sanitize_category(const std::string& category) {
    std::string out;
    out.reserve(category.size());
    for (unsigned char ch : category) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z')
            || (ch >= '0' && ch <= '9') || ch == '_' || ch == '-') {
            out.push_back(static_cast<char>(ch));
        }
    }
    return out.empty() ? "misc" : out;
}

std::string entry_filename(const std::string& category, const std::string& key) {
    return sanitize_category(category) + "_" + disk_cache_hash_key(category, key) + ".bin";
}

bool ends_with(const std::string& str, const char* suffix) {
    const size_t slen = std::strlen(suffix);
    return str.size() >= slen && str.compare(str.size() - slen, slen, suffix) == 0;
}

struct DiskEntryInfo {
    std::string name;
    std::string full_path;
    uint64_t size = 0;
    uint64_t access_tick = 0;
    time_t mtime = 0;
};

std::vector<DiskEntryInfo> list_cache_entries_locked(
    const std::string& dir,
    const DiskCacheState& state,
    uint64_t* out_total_bytes = nullptr) {
    std::vector<DiskEntryInfo> entries;
    uint64_t total = 0;
    DIR* d = ::opendir(dir.c_str());
    if (!d) {
        if (out_total_bytes) {
            *out_total_bytes = 0;
        }
        return entries;
    }

    while (struct dirent* ent = ::readdir(d)) {
        const std::string name = ent->d_name;
        if (name == "." || name == "..") {
            continue;
        }
        if (!ends_with(name, ".bin")) {
            continue;
        }
        const std::string full_path = dir + "/" + name;
        struct stat st {};
        if (::stat(full_path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
            continue;
        }
        DiskEntryInfo info;
        info.name = name;
        info.full_path = full_path;
        info.size = st.st_size > 0 ? static_cast<uint64_t>(st.st_size) : 0ULL;
        info.mtime = st.st_mtime;
        auto it = state.access_ticks.find(name);
        info.access_tick = (it != state.access_ticks.end()) ? it->second : 0ULL;
        total += info.size;
        entries.push_back(std::move(info));
    }
    ::closedir(d);

    if (out_total_bytes) {
        *out_total_bytes = total;
    }
    return entries;
}

void evict_if_over_cap_locked(const std::string& dir, DiskCacheState& state, const std::string& protect_name) {
    uint64_t total_bytes = 0;
    auto entries = list_cache_entries_locked(dir, state, &total_bytes);
    if (total_bytes <= state.max_bytes) {
        return;
    }

    // Sort oldest first: lowest mtime, then lowest in-memory access tick, then name.
    // Entries touched in-process have a positive access_tick; sort by access_tick if
    // mtimes are equal (which happens frequently within the same 1-second tick!).
    std::sort(entries.begin(), entries.end(), [](const DiskEntryInfo& a, const DiskEntryInfo& b) {
        if (a.mtime != b.mtime) {
            return a.mtime < b.mtime;
        }
        if (a.access_tick != b.access_tick) {
            return a.access_tick < b.access_tick;
        }
        return a.name < b.name;
    });

    for (const auto& entry : entries) {
        if (total_bytes <= state.max_bytes) {
            break;
        }
        if (entry.name == protect_name && entries.size() > 1) {
            continue;
        }
        if (std::remove(entry.full_path.c_str()) == 0) {
            total_bytes = (total_bytes >= entry.size) ? (total_bytes - entry.size) : 0;
            state.access_ticks.erase(entry.name);
        }
    }
}

}  // namespace

std::string default_disk_cache_dir() {
#ifdef __SWITCH__
    return "sdmc:/switch/KaiTube-Native/cache";
#else
    return "/tmp/kaitube_cache";
#endif
}

void set_disk_cache_dir_override(const std::string& dir) {
    auto& state = cache_state();
    std::lock_guard<std::mutex> lock(state.mutex);
    state.dir_override = dir;
    state.access_ticks.clear();
}

void set_disk_cache_max_bytes(uint64_t max_bytes) {
    auto& state = cache_state();
    std::lock_guard<std::mutex> lock(state.mutex);
    state.max_bytes = max_bytes > 0 ? max_bytes : kDefaultDiskCacheMaxBytes;
}

std::string disk_cache_hash_key(const std::string& category, const std::string& key) {
    // Dual 64-bit FNV-1a with distinct seeds for a 128-bit (32-hex-char) collision-free filename.
    uint64_t h1 = 14695981039346656037ULL;
    uint64_t h2 = 0x6c62272e07bb0142ULL;
    auto feed = [&](const std::string& s) {
        for (unsigned char ch : s) {
            h1 ^= ch;
            h1 *= 1099511628211ULL;
            h2 ^= static_cast<uint64_t>(ch) + 0x9e3779b97f4a7c15ULL;
            h2 *= 1099511628211ULL;
        }
    };
    feed(category);
    feed("|");
    feed(key);

    char hex[33];
    std::snprintf(hex, sizeof(hex), "%016llx%016llx",
                  static_cast<unsigned long long>(h1),
                  static_cast<unsigned long long>(h2));
    return std::string(hex, 32);
}

std::optional<std::string> disk_cache_get(
    const std::string& category,
    const std::string& key,
    uint64_t max_age_seconds) {
    if (key.empty()) {
        return std::nullopt;
    }

    auto& state = cache_state();
    std::lock_guard<std::mutex> lock(state.mutex);
    const std::string dir = active_cache_dir_locked(state);
    const std::string name = entry_filename(category, key);
    const std::string full_path = dir + "/" + name;

    struct stat st {};
    if (::stat(full_path.c_str(), &st) != 0 || !S_ISREG(st.st_mode)) {
        return std::nullopt;
    }

    if (max_age_seconds > 0) {
        const time_t now = std::time(nullptr);
        if (now > st.st_mtime && static_cast<uint64_t>(now - st.st_mtime) > max_age_seconds) {
            std::remove(full_path.c_str());
            state.access_ticks.erase(name);
            return std::nullopt;
        }
    }

    std::ifstream in(full_path, std::ios::binary);
    if (!in.good()) {
        return std::nullopt;
    }
    std::string payload((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
    if (in.bad()) {
        return std::nullopt;
    }

    state.access_ticks[name] = ++state.access_counter;
#ifndef __SWITCH__
    (void)::utime(full_path.c_str(), nullptr);
#endif
    return payload;
}

bool disk_cache_put(
    const std::string& category,
    const std::string& key,
    const std::string& data) {
    if (key.empty() || data.empty()) {
        return false;
    }

    auto& state = cache_state();
    std::lock_guard<std::mutex> lock(state.mutex);
    if (data.size() > state.max_bytes) {
        return false;
    }

    const std::string dir = active_cache_dir_locked(state);
    if (!ensure_directory_recursive(dir)) {
        return false;
    }

    const std::string name = entry_filename(category, key);
    const std::string full_path = dir + "/" + name;
    const std::string temp_path = full_path + ".tmp";

    {
        std::ofstream out(temp_path, std::ios::binary | std::ios::trunc);
        if (!out.good()) {
            return false;
        }
        out.write(data.data(), static_cast<std::streamsize>(data.size()));
        out.flush();
        if (!out.good()) {
            out.close();
            std::remove(temp_path.c_str());
            return false;
        }
    }

    if (std::rename(temp_path.c_str(), full_path.c_str()) != 0) {
        std::remove(full_path.c_str());
        if (std::rename(temp_path.c_str(), full_path.c_str()) != 0) {
            std::remove(temp_path.c_str());
            return false;
        }
    }

    state.access_ticks[name] = ++state.access_counter;
    evict_if_over_cap_locked(dir, state, name);
    return true;
}

void disk_cache_remove(const std::string& category, const std::string& key) {
    if (key.empty()) {
        return;
    }
    auto& state = cache_state();
    std::lock_guard<std::mutex> lock(state.mutex);
    const std::string dir = active_cache_dir_locked(state);
    const std::string name = entry_filename(category, key);
    const std::string full_path = dir + "/" + name;
    std::remove(full_path.c_str());
    state.access_ticks.erase(name);
}

uint64_t disk_cache_size_bytes() {
    auto& state = cache_state();
    std::lock_guard<std::mutex> lock(state.mutex);
    const std::string dir = active_cache_dir_locked(state);
    uint64_t total_bytes = 0;
    (void)list_cache_entries_locked(dir, state, &total_bytes);
    return total_bytes;
}

bool clear_disk_cache(std::string* err) {
    auto& state = cache_state();
    std::lock_guard<std::mutex> lock(state.mutex);
    const std::string dir = active_cache_dir_locked(state);
    DIR* d = ::opendir(dir.c_str());
    if (!d) {
        state.access_ticks.clear();
        if (err) {
            err->clear();
        }
        return true;
    }

    bool all_ok = true;
    while (struct dirent* ent = ::readdir(d)) {
        const std::string name = ent->d_name;
        if (name == "." || name == "..") {
            continue;
        }
        if (!ends_with(name, ".bin") && !ends_with(name, ".tmp")) {
            continue;
        }
        const std::string full_path = dir + "/" + name;
        if (std::remove(full_path.c_str()) != 0 && errno != ENOENT) {
            all_ok = false;
        }
    }
    ::closedir(d);
    state.access_ticks.clear();

    if (!all_ok && err) {
        *err = "failed to remove one or more disk cache files";
    } else if (err) {
        err->clear();
    }
    logf("disk_cache: cleared dir=%s ok=%d", dir.c_str(), all_ok ? 1 : 0);
    return all_ok;
}

}  // namespace newpipe

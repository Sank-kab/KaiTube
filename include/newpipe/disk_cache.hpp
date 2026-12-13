// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace newpipe {

constexpr uint64_t kDefaultDiskCacheMaxBytes = 64ULL * 1024ULL * 1024ULL;

std::string default_disk_cache_dir();

// Overrides cache root/cap (used by host tests to isolate temporary directories).
void set_disk_cache_dir_override(const std::string& dir);
void set_disk_cache_max_bytes(uint64_t max_bytes);

// Deterministic hex hash filename for (category, key).
std::string disk_cache_hash_key(const std::string& category, const std::string& key);

// Reads cached payload if present and (when max_age_seconds > 0) not expired.
std::optional<std::string> disk_cache_get(
    const std::string& category,
    const std::string& key,
    uint64_t max_age_seconds = 0);

// Atomically writes payload and evicts oldest entries if total size exceeds cap.
bool disk_cache_put(
    const std::string& category,
    const std::string& key,
    const std::string& data);

void disk_cache_remove(const std::string& category, const std::string& key);

uint64_t disk_cache_size_bytes();
bool clear_disk_cache(std::string* err = nullptr);

}  // namespace newpipe

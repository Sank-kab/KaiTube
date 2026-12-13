// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>

#include "newpipe/http_client.hpp"

namespace newpipe {

struct UpdateInfo {
    std::string current_version;
    std::string latest_version;
    std::string tag_name;
    std::string release_notes;
    std::string html_url;
    std::string nro_download_url;
    std::string nro_filename;
    uint64_t nro_size_bytes = 0;
    std::string sha256sums_url;
    bool update_available = false;
};

using UpdateProgressCallback =
    std::function<void(uint64_t downloaded_bytes, uint64_t total_bytes, const std::string& stage)>;

// Compares semantic versions (handles optional leading 'v'/'V', e.g. "v1.1.0" vs "1.0.1").
// Returns <0 if a < b, 0 if equal, >0 if a > b.
int compare_semver(const std::string& a, const std::string& b);

std::optional<UpdateInfo> parse_github_release_json(
    const std::string& json_body,
    const std::string& current_version,
    std::string* err = nullptr);

std::optional<UpdateInfo> check_for_github_update(
    HttpClient* client,
    const std::string& current_version,
    std::string* err = nullptr);

bool compute_file_sha256_hex(
    const std::string& path,
    std::string& out_hex,
    std::string* err = nullptr);

std::optional<std::string> extract_sha256_for_filename(
    const std::string& sha256sums_body,
    const std::string& filename);

bool validate_nro_file(
    const std::string& path,
    uint64_t expected_min_size = 4096,
    std::string* err = nullptr);

bool atomic_replace_nro_file(
    const std::string& staged_nro_path,
    const std::string& target_nro_path,
    std::string* err = nullptr);

bool download_and_apply_nro_update(
    const UpdateInfo& info,
    const std::string& target_nro_path,
    UpdateProgressCallback on_progress = {},
    const std::atomic<bool>* cancel_flag = nullptr,
    std::string* err = nullptr);

void set_running_nro_path(const std::string& argv0_path);
std::string running_nro_path();

}  // namespace newpipe

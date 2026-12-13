// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "newpipe/http_client.hpp"

namespace newpipe {

struct TvOAuthClientConfig {
    std::string client_id;
    std::string client_secret;
    std::string source;

    bool valid() const { return !client_id.empty() && !client_secret.empty(); }
};

struct TvDeviceCode {
    std::string device_code;
    std::string user_code;
    std::string verification_url;
    int interval_seconds = 5;
    int expires_in_seconds = 1800;
    TvOAuthClientConfig client;
};

enum class TvTokenPollStatus {
    AUTHORIZED,
    PENDING,
    SLOW_DOWN,
    EXPIRED,
    DENIED,
    ERROR,
};

struct TvOAuthTokens {
    std::string access_token;
    std::string refresh_token;
    std::string token_type = "Bearer";
    int64_t expires_at = 0;
};

struct TvTokenPollResult {
    TvTokenPollStatus status = TvTokenPollStatus::ERROR;
    TvOAuthTokens tokens;
    int next_interval_seconds = 5;
    std::string error_message;
};

std::string default_oauth_client_path();

std::optional<TvOAuthClientConfig> load_custom_oauth_client_file(
    const std::string& file_path = {});

bool save_custom_oauth_client_file(
    const TvOAuthClientConfig& config,
    std::string* error_message = nullptr);

// Parses a YouTube TV public web bundle for its OAuth client configuration.
std::optional<TvOAuthClientConfig> extract_tv_oauth_client_from_bundle(
    const std::string& bundle_text);

// Dynamically discovers the YouTube TV public web OAuth client config from
// https://www.youtube.com/tv, falling back to default_oauth_client_path().
std::optional<TvOAuthClientConfig> discover_tv_oauth_client(
    HttpClient* client,
    std::string* error_message = nullptr);

std::optional<TvDeviceCode> request_tv_device_code(
    HttpClient* client,
    const TvOAuthClientConfig& config,
    std::string* error_message = nullptr);

TvTokenPollResult poll_tv_device_token(
    HttpClient* client,
    const TvDeviceCode& device_code);

std::optional<TvOAuthTokens> refresh_tv_access_token(
    HttpClient* client,
    const std::string& client_id,
    const std::string& client_secret,
    const std::string& refresh_token,
    std::string* error_message = nullptr);

}  // namespace newpipe

// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdint>
#include <mutex>
#include <string>
#include <vector>

#include "newpipe/http_client.hpp"
#include "newpipe/tv_oauth.hpp"

namespace newpipe {

struct AuthSession {
    std::string mode;  // "tv_oauth" or "cookie"
    std::string cookie_header;
    std::string sapisid;
    std::string source_label;
    std::string source_path;
    std::string display_name;

    // TV OAuth session fields
    std::string access_token;
    std::string refresh_token;
    int64_t expires_at = 0;
    std::string client_id;
    std::string client_secret;
    std::string account_label;

    bool is_tv_oauth() const {
        return mode == "tv_oauth" && (!refresh_token.empty() || !access_token.empty());
    }

    bool is_cookie() const {
        return !is_tv_oauth() && !cookie_header.empty() && !sapisid.empty();
    }

    bool authenticated() const { return is_tv_oauth() || is_cookie(); }
};

std::string default_auth_import_path();
std::string default_auth_session_path();

class AuthStore {
public:
    static AuthStore& instance();

    bool load(std::string* error_message = nullptr);
    bool reload(std::string* error_message = nullptr);

    AuthSession session() const;
    bool has_session() const;
    bool is_tv_oauth() const;

    bool update_from_cookie_header(
        const std::string& cookie_header,
        const std::string& source_label,
        std::string* error_message = nullptr);
    bool import_from_file(
        const std::string& file_path = {},
        std::string* error_message = nullptr);
    bool save_tv_oauth_session(
        const TvOAuthTokens& tokens,
        const TvOAuthClientConfig& client,
        const std::string& account_label = {},
        std::string* error_message = nullptr);
    bool update_tv_oauth_tokens(
        const TvOAuthTokens& tokens,
        std::string* error_message = nullptr);
    bool ensure_fresh_access_token(
        HttpClient* client,
        std::string* out_access_token = nullptr,
        std::string* error_message = nullptr);
    std::vector<HttpHeader> build_tv_oauth_headers(
        HttpClient* client,
        std::string* error_message = nullptr);
    bool clear(std::string* error_message = nullptr);

    std::vector<HttpHeader> build_youtube_headers(
        const std::string& origin,
        const std::string& referer,
        std::string* error_message = nullptr) const;

private:
    AuthStore() = default;

    bool persist_session(std::string* error_message);

    mutable std::mutex mutex_;
    bool loaded_ = false;
    AuthSession session_;
};

}  // namespace newpipe

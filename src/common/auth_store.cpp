// SPDX-License-Identifier: GPL-3.0-or-later
#include "newpipe/auth_store.hpp"


#include <algorithm>
#include <array>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

#include "nlohmann/json.hpp"
#include "newpipe/log.hpp"

#ifdef __SWITCH__
#include <mbedtls/version.h>
#include <mbedtls/sha1.h>
#else
#include <openssl/evp.h>
#endif

namespace newpipe {
namespace {

using nlohmann::json;

std::string trim(std::string value) {
    auto not_space = [](unsigned char ch) { return !std::isspace(ch); };
    value.erase(value.begin(), std::find_if(value.begin(), value.end(), not_space));
    value.erase(std::find_if(value.rbegin(), value.rend(), not_space).base(), value.end());
    return value;
}

bool read_text_file(const std::string& path, std::string& out) {
    std::ifstream input(path, std::ios::binary);
    if (!input.good()) {
        return false;
    }

    out.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    return true;
}

// Some SD backends reject rename over an existing destination. Keep the old
// file as a recoverable backup until the temporary file has been committed.
bool write_text_file(const std::string& path, const std::string& contents,
                     int (*rename_file)(const char*, const char*) = std::rename) {
    const std::string temporary = path + ".tmp";
    const std::string backup = path + ".bak";
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    if (!output.good()) { logf("auth-save: open temporary failed errno=%d", errno); return false; }
    output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    output.flush();
    bool ok = output.good();
    output.close();
    ok = ok && !output.fail();
    if (!ok) {
        logf("auth-save: write/close failed errno=%d", errno);
        std::remove(temporary.c_str());
        return false;
    }
    if (rename_file(temporary.c_str(), path.c_str()) == 0) {
        std::remove(backup.c_str());
        return true;
    }
    const int first_error = errno;
    std::string old_contents;
    if (!read_text_file(path, old_contents)) {
        logf("auth-save: commit failed errno=%d", first_error);
        std::remove(temporary.c_str());
        return false;
    }
    // Only remove an obsolete backup while the original still exists.
    if (std::remove(backup.c_str()) != 0 && errno != ENOENT) {
        logf("auth-save: stale backup removal failed errno=%d", errno);
        std::remove(temporary.c_str());
        return false;
    }
    if (rename_file(path.c_str(), backup.c_str()) != 0) {
        logf("auth-save: backup rename failed errno=%d", errno);
        std::remove(temporary.c_str());
        return false;
    }
    if (rename_file(temporary.c_str(), path.c_str()) != 0) {
        const int commit_error = errno;
        const int rollback = rename_file(backup.c_str(), path.c_str());
        logf("auth-save: replacement failed errno=%d rollback=%d", commit_error, rollback);
        std::remove(temporary.c_str());
        return false;
    }
    std::remove(backup.c_str());
    log_line("auth-save: session committed with SD replacement fallback");
    return true;
}

std::unordered_map<std::string, std::string> parse_cookie_header(const std::string& raw_header) {
    std::unordered_map<std::string, std::string> cookies;
    std::stringstream stream(raw_header);
    std::string token;
    while (std::getline(stream, token, ';')) {
        token = trim(token);
        if (token.empty()) {
            continue;
        }

        const size_t sep = token.find('=');
        if (sep == std::string::npos || sep == 0) {
            continue;
        }

        const std::string name = trim(token.substr(0, sep));
        const std::string value = trim(token.substr(sep + 1));
        if (!name.empty() && !value.empty()) {
            cookies[name] = value;
        }
    }

    return cookies;
}

std::string build_cookie_header_from_map(
    const std::unordered_map<std::string, std::string>& cookies,
    const std::vector<std::string>& order) {
    std::string header;
    bool first = true;
    for (const auto& name : order) {
        const auto it = cookies.find(name);
        if (it == cookies.end() || it->second.empty()) {
            continue;
        }

        if (!first) {
            header += "; ";
        }
        header += name + "=" + it->second;
        first = false;
    }
    return header;
}

bool is_google_cookie_domain(const std::string& domain) {
    std::string host = domain;
    std::transform(host.begin(), host.end(), host.begin(), [](unsigned char c) { return std::tolower(c); });
    for (const std::string base : {"youtube.com", "google.com", "googleusercontent.com"}) {
        if (host == base || (host.size() > base.size() &&
            host.compare(host.size() - base.size() - 1, base.size() + 1, "." + base) == 0)) return true;
    }
    return false;
}

std::optional<std::string> parse_netscape_cookie_file(const std::string& raw) {
    std::unordered_map<std::string, std::string> cookies;
    std::vector<std::string> order;

    std::stringstream stream(raw);
    std::string line;
    while (std::getline(stream, line)) {
        line = trim(line);
        if (line.rfind("#HttpOnly_", 0) == 0) line.erase(0, 10);
        if (line.empty() || line[0] == '#') {
            continue;
        }

        std::vector<std::string> fields;
        std::stringstream line_stream(line);
        std::string field;
        while (std::getline(line_stream, field, '\t')) {
            fields.push_back(field);
        }

        if (fields.size() < 7) {
            continue;
        }

        const std::string& domain = fields[0];
        const std::string& name = fields[5];
        const std::string& value = fields[6];
        if (!is_google_cookie_domain(domain) || name.empty() || value.empty()) {
            continue;
        }

        if (cookies.find(name) == cookies.end()) {
            order.push_back(name);
        }
        cookies[name] = value;
    }

    const std::string header = build_cookie_header_from_map(cookies, order);
    if (header.empty()) {
        return std::nullopt;
    }

    return header;
}

std::optional<std::string> parse_cookie_array(const json& cookies_node) {
    if (!cookies_node.is_array()) {
        return std::nullopt;
    }

    std::unordered_map<std::string, std::string> cookies;
    std::vector<std::string> order;
    for (const auto& node : cookies_node) {
        if (!node.is_object()) {
            continue;
        }

        if (node.contains("domain") && node.at("domain").is_string()) {
            const std::string domain = node.at("domain").get<std::string>();
            if (!domain.empty() && !is_google_cookie_domain(domain)) {
                continue;
            }
        }

        const auto name_it = node.find("name");
        const auto value_it = node.find("value");
        if (name_it == node.end() || value_it == node.end()
            || !name_it->is_string() || !value_it->is_string()) {
            continue;
        }

        const std::string name = name_it->get<std::string>();
        const std::string value = value_it->get<std::string>();
        if (name.empty() || value.empty()) {
            continue;
        }

        if (cookies.find(name) == cookies.end()) {
            order.push_back(name);
        }
        cookies[name] = value;
    }

    const std::string header = build_cookie_header_from_map(cookies, order);
    if (header.empty()) {
        return std::nullopt;
    }

    return header;
}

std::optional<AuthSession> parse_auth_source(
    const std::string& raw,
    const std::string& source_label,
    const std::string& source_path,
    std::string* error_message) {
    std::string cookie_header;
    std::string display_name;
    const std::string trimmed = trim(raw);
    if (trimmed.empty()) {
        if (error_message) {
            *error_message = "Authentication file is empty";
        }
        return std::nullopt;
    }

    if (trimmed[0] == '{' || trimmed[0] == '[') {
        const json root = json::parse(trimmed, nullptr, false);
        if (root.is_array()) {
            const auto header = parse_cookie_array(root);
            if (header) cookie_header = *header;
        }
        if (!root.is_discarded() && root.is_object()) {
            const std::string mode = (root.contains("mode") && root.at("mode").is_string())
                ? root.at("mode").get<std::string>()
                : std::string{};
            if (mode == "tv_oauth"
                || (root.contains("refresh_token") && root.at("refresh_token").is_string()
                    && !root.at("refresh_token").get<std::string>().empty())) {
                AuthSession tv_session;
                tv_session.mode = "tv_oauth";
                if (root.contains("access_token") && root.at("access_token").is_string()) {
                    tv_session.access_token = root.at("access_token").get<std::string>();
                }
                if (root.contains("refresh_token") && root.at("refresh_token").is_string()) {
                    tv_session.refresh_token = root.at("refresh_token").get<std::string>();
                }
                if (root.contains("expires_at") && root.at("expires_at").is_number_integer()) {
                    tv_session.expires_at = root.at("expires_at").get<int64_t>();
                }
                if (root.contains("client_id") && root.at("client_id").is_string()) {
                    tv_session.client_id = root.at("client_id").get<std::string>();
                }
                if (root.contains("client_secret") && root.at("client_secret").is_string()) {
                    tv_session.client_secret = root.at("client_secret").get<std::string>();
                }
                if (root.contains("account_label") && root.at("account_label").is_string()) {
                    tv_session.account_label = root.at("account_label").get<std::string>();
                }
                if (root.contains("display_name") && root.at("display_name").is_string()) {
                    tv_session.display_name = root.at("display_name").get<std::string>();
                }
                if (tv_session.display_name.empty()) {
                    tv_session.display_name = tv_session.account_label;
                }
                tv_session.source_label = (root.contains("source_label") && root.at("source_label").is_string())
                    ? root.at("source_label").get<std::string>()
                    : source_label;
                tv_session.source_path = source_path;
                if (tv_session.is_tv_oauth()) {
                    return tv_session;
                }
            }

            if (root.contains("cookie_header") && root.at("cookie_header").is_string()) {
                cookie_header = root.at("cookie_header").get<std::string>();
            } else if (root.contains("cookie") && root.at("cookie").is_string()) {
                cookie_header = root.at("cookie").get<std::string>();
            } else if (root.contains("cookies")) {
                const auto header = parse_cookie_array(root.at("cookies"));
                if (header.has_value()) {
                    cookie_header = *header;
                }
            }

            if (root.contains("display_name") && root.at("display_name").is_string()) {
                display_name = root.at("display_name").get<std::string>();
            } else if (root.contains("account_name") && root.at("account_name").is_string()) {
                display_name = root.at("account_name").get<std::string>();
            }
        }
    }

    if (cookie_header.empty()) {
        const auto netscape_header = parse_netscape_cookie_file(trimmed);
        if (netscape_header.has_value()) {
            cookie_header = *netscape_header;
        }
    }

    if (cookie_header.empty()) {
        cookie_header = trimmed;
        if (cookie_header.rfind("Cookie:", 0) == 0) {
            cookie_header = trim(cookie_header.substr(7));
        }
    }

    if (cookie_header.find_first_of("\r\n") != std::string::npos || cookie_header.find('\0') != std::string::npos) {
        if (error_message) *error_message = "Invalid cookie header: unexpected line break or NUL.";
        return std::nullopt;
    }
    const auto cookies = parse_cookie_header(cookie_header);
    std::string sapisid;
    for (const char* name : {"SAPISID", "__Secure-3PAPISID", "APISID", "__Secure-1PAPISID"}) {
        const auto it = cookies.find(name);
        if (it != cookies.end() && !it->second.empty()) {
            sapisid = it->second;
            break;
        }
    }

    if (cookie_header.empty() || sapisid.empty()) {
        if (error_message) {
            *error_message = "Missing SAPISID cookie: export cookies from your signed-in YouTube account";
        }
        return std::nullopt;
    }

    AuthSession session;
    session.mode = "cookie";
    session.cookie_header = cookie_header;
    session.sapisid = sapisid;
    session.source_label = source_label;
    session.source_path = source_path;
    session.display_name = display_name;
    return session;
}

std::string sha1_hex(const std::string& input) {
    std::array<unsigned char, 20> digest{};
#ifdef __SWITCH__
#if defined(MBEDTLS_VERSION_MAJOR) && MBEDTLS_VERSION_MAJOR >= 3
    mbedtls_sha1(
        reinterpret_cast<const unsigned char*>(input.data()),
        input.size(),
        digest.data());
#else
    mbedtls_sha1_ret(
        reinterpret_cast<const unsigned char*>(input.data()),
        input.size(),
        digest.data());
#endif
#else
    unsigned int digest_len = 0;
    EVP_Digest(
        reinterpret_cast<const unsigned char*>(input.data()),
        input.size(),
        digest.data(),
        &digest_len,
        EVP_sha1(),
        nullptr);
#endif

    std::ostringstream stream;
    stream << std::hex << std::setfill('0');
    for (unsigned char byte : digest) {
        stream << std::setw(2) << static_cast<int>(byte);
    }
    return stream.str();
}

std::string build_sapisid_hash_scheme(
    const char* scheme,
    const std::string& timestamp,
    const std::string& cookie_value,
    const std::string& origin) {
    const std::string input = timestamp + " " + cookie_value + " " + origin;
    return std::string(scheme) + " " + timestamp + "_" + sha1_hex(input);
}

[[maybe_unused]] std::string build_sapisid_hash(const std::string& sapisid, const std::string& origin) {
    const auto now = std::chrono::system_clock::now();
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
    const std::string timestamp = std::to_string(seconds);
    return build_sapisid_hash_scheme("SAPISIDHASH", timestamp, sapisid, origin);
}

std::string build_youtube_authorization_header(
    const AuthSession& session,
    const std::string& origin) {
    const auto now = std::chrono::system_clock::now();
    const auto seconds = std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
    const std::string timestamp = std::to_string(seconds);

    const auto cookies = parse_cookie_header(session.cookie_header);
    std::vector<std::string> parts;

    const auto sapisid_it = cookies.find("SAPISID");
    if (sapisid_it != cookies.end() && !sapisid_it->second.empty()) {
        parts.push_back(build_sapisid_hash_scheme("SAPISIDHASH", timestamp, sapisid_it->second, origin));
    } else if (!session.sapisid.empty()) {
        parts.push_back(build_sapisid_hash_scheme("SAPISIDHASH", timestamp, session.sapisid, origin));
    }

    const auto sapisid1p_it = cookies.find("__Secure-1PAPISID");
    if (sapisid1p_it != cookies.end() && !sapisid1p_it->second.empty()) {
        parts.push_back(build_sapisid_hash_scheme("SAPISID1PHASH", timestamp, sapisid1p_it->second, origin));
    }

    const auto sapisid3p_it = cookies.find("__Secure-3PAPISID");
    if (sapisid3p_it != cookies.end() && !sapisid3p_it->second.empty()) {
        parts.push_back(build_sapisid_hash_scheme("SAPISID3PHASH", timestamp, sapisid3p_it->second, origin));
    }

    std::string header;
    for (size_t i = 0; i < parts.size(); ++i) {
        if (i > 0) {
            header += ' ';
        }
        header += parts[i];
    }
    return header;
}

}  // namespace

std::string default_auth_import_path() {
#ifdef __SWITCH__
    return "sdmc:/switch/kaitube_native_auth.txt";
#else
    return "switch_newpipe_auth.txt";
#endif
}

std::string default_auth_session_path() {
#ifdef __SWITCH__
    return "sdmc:/switch/kaitube_native_session.json";
#else
    return "switch_newpipe_session.json";
#endif
}

AuthStore& AuthStore::instance() {
    static AuthStore store;
    return store;
}

bool AuthStore::load(std::string* error_message) {
    std::lock_guard<std::mutex> lock(this->mutex_);
    if (this->loaded_) {
        if (error_message) {
            error_message->clear();
        }
        return true;
    }

    std::string raw;
    if (!read_text_file(default_auth_session_path(), raw) &&
        !read_text_file(default_auth_session_path() + ".bak", raw)) {
        this->loaded_ = true;
        this->session_ = {};
        if (error_message) {
            error_message->clear();
        }
        return true;
    }

    std::string parse_error;
    const auto session = parse_auth_source(raw, "saved session", default_auth_session_path(), &parse_error);
    if (!session.has_value()) {
        if (error_message) {
            *error_message = parse_error.empty() ? "Invalid saved session" : parse_error;
        }
        return false;
    }

    this->session_ = *session;
    this->loaded_ = true;
    if (error_message) {
        error_message->clear();
    }
    logf("auth: loaded session source=%s", this->session_.source_label.c_str());
    return true;
}

bool AuthStore::reload(std::string* error_message) {
    std::lock_guard<std::mutex> lock(this->mutex_);
    this->loaded_ = false;
    this->session_ = {};
    if (error_message) {
        error_message->clear();
    }
    return true;
}

AuthSession AuthStore::session() const {
    std::lock_guard<std::mutex> lock(this->mutex_);
    return this->session_;
}

bool AuthStore::has_session() const {
    std::lock_guard<std::mutex> lock(this->mutex_);
    return this->session_.authenticated();
}

bool AuthStore::is_tv_oauth() const {
    std::lock_guard<std::mutex> lock(this->mutex_);
    return this->session_.is_tv_oauth();
}

bool AuthStore::save_tv_oauth_session(
    const TvOAuthTokens& tokens,
    const TvOAuthClientConfig& client,
    const std::string& account_label,
    std::string* error_message) {
    if ((tokens.access_token.empty() && tokens.refresh_token.empty()) || !client.valid()) {
        if (error_message) {
            *error_message = "Invalid TV OAuth session";
        }
        return false;
    }

    AuthSession next;
    next.mode = "tv_oauth";
    next.access_token = tokens.access_token;
    next.refresh_token = tokens.refresh_token;
    next.expires_at = tokens.expires_at;
    next.client_id = client.client_id;
    next.client_secret = client.client_secret;
    next.account_label = account_label.empty() ? "YouTube TV" : account_label;
    next.display_name = next.account_label;
    next.source_label = "tv_oauth";
    next.source_path = default_auth_session_path();

    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        const auto previous = this->session_;
        this->session_ = next;
        if (!this->persist_session(error_message)) {
            this->session_ = previous;
            return false;
        }
        this->loaded_ = true;
    }

    log_line("auth: saved tv_oauth session");
    if (error_message) {
        error_message->clear();
    }
    return true;
}

bool AuthStore::update_tv_oauth_tokens(
    const TvOAuthTokens& tokens,
    std::string* error_message) {
    std::lock_guard<std::mutex> lock(this->mutex_);
    if (!this->session_.is_tv_oauth()) {
        if (error_message) {
            *error_message = "No active TV OAuth session";
        }
        return false;
    }

    const auto previous = this->session_;
    if (!tokens.access_token.empty()) {
        this->session_.access_token = tokens.access_token;
    }
    if (!tokens.refresh_token.empty()) {
        this->session_.refresh_token = tokens.refresh_token;
    }
    if (tokens.expires_at > 0) {
        this->session_.expires_at = tokens.expires_at;
    }
    if (!this->persist_session(error_message)) {
        this->session_ = previous;
        return false;
    }
    return true;
}

bool AuthStore::update_from_cookie_header(
    const std::string& cookie_header,
    const std::string& source_label,
    std::string* error_message) {
    std::string parse_error;
    const auto session = parse_auth_source(cookie_header, source_label, {}, &parse_error);
    if (!session.has_value()) {
        if (error_message) {
            *error_message = parse_error.empty() ? "Invalid cookies" : parse_error;
        }
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        const auto previous = this->session_;
        this->session_ = *session;
        if (!this->persist_session(error_message)) {
            this->session_ = previous;
            return false;
        }
        this->loaded_ = true;
    }

    logf("auth: updated session source=%s", source_label.c_str());
    if (error_message) {
        error_message->clear();
    }
    return true;
}

bool AuthStore::import_from_file(const std::string& file_path, std::string* error_message) {
    const std::string resolved_path = file_path.empty() ? default_auth_import_path() : file_path;

    std::string raw;
    if (!read_text_file(resolved_path, raw)) {
        if (error_message) {
            *error_message = "Cannot open authentication file: " + resolved_path;
        }
        return false;
    }

    std::string parse_error;
    const auto session = parse_auth_source(raw, "imported file", resolved_path, &parse_error);
    if (!session.has_value()) {
        if (error_message) {
            *error_message = parse_error.empty() ? "Invalid authentication file" : parse_error;
        }
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        const auto previous = this->session_;
        this->session_ = *session;
        if (!this->persist_session(error_message)) {
            this->session_ = previous;
            return false;
        }
        this->loaded_ = true;
    }

    logf("auth: imported session path=%s", resolved_path.c_str());
    if (error_message) {
        error_message->clear();
    }
    return true;
}

bool AuthStore::clear(std::string* error_message) {
    std::lock_guard<std::mutex> lock(this->mutex_);
    // Remove recovery copies first, otherwise the next load could restore login.
    for (const auto& suffix : {".bak", ".tmp"}) {
        if (std::remove((default_auth_session_path() + suffix).c_str()) != 0 && errno != ENOENT) {
            if (error_message) *error_message = "Cannot remove session recovery file";
            return false;
        }
    }
    const int rc = std::remove(default_auth_session_path().c_str());
    if (rc != 0) {
        std::ifstream existing(default_auth_session_path());
        if (existing.good()) {
            if (error_message) {
                *error_message = "Cannot delete saved session";
            }
            return false;
        }
    }

    this->session_ = {};
    this->loaded_ = true;
    if (error_message) {
        error_message->clear();
    }
    log_line("auth: cleared session");
    return true;
}

std::vector<HttpHeader> AuthStore::build_youtube_headers(
    const std::string& origin,
    const std::string& referer,
    std::string* error_message) const {
    AuthSession session_copy;
    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        session_copy = this->session_;
    }

    if (!session_copy.is_cookie()) {
        if (error_message) {
            *error_message = "Import YouTube cookies first";
        }
        return {};
    }

    if (error_message) {
        error_message->clear();
    }

    return {
        {"Cookie", session_copy.cookie_header},
        {"Authorization", build_youtube_authorization_header(session_copy, origin)},
        {"Origin", origin},
        {"X-Origin", origin},
        {"Referer", referer},
        {"X-Goog-AuthUser", "0"},
        {"X-Youtube-Bootstrap-Logged-In", "true"},
    };
}

bool AuthStore::persist_session(std::string* error_message) {
    // Caller holds mutex_ throughout the write and commit.
    const AuthSession& session_copy = this->session_;

    json root;
    if (session_copy.is_tv_oauth()) {
        root = {
            {"mode", "tv_oauth"},
            {"access_token", session_copy.access_token},
            {"refresh_token", session_copy.refresh_token},
            {"expires_at", session_copy.expires_at},
            {"client_id", session_copy.client_id},
            {"client_secret", session_copy.client_secret},
            {"account_label", session_copy.account_label},
            {"source_label", session_copy.source_label},
            {"display_name", session_copy.display_name},
        };
    } else {
        root = {
            {"mode", "cookie"},
            {"cookie_header", session_copy.cookie_header},
            {"source_label", session_copy.source_label},
            {"source_path", session_copy.source_path},
            {"display_name", session_copy.display_name},
        };
    }

    if (!write_text_file(default_auth_session_path(), root.dump(2))) {
        if (error_message) {
            *error_message = "Cannot save session. Check auth-save diagnostics in app.log";
        }
        return false;
    }

    if (error_message) {
        error_message->clear();
    }
    return true;
}

}  // namespace newpipe

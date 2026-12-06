#include "newpipe/tv_oauth.hpp"
#include "newpipe/auth_store.hpp"
#include "newpipe/log.hpp"
#include "newpipe/ui_text.hpp"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <chrono>
#include <cstdio>
#include <fstream>
#include <iomanip>
#include <iterator>
#include <mutex>
#include <regex>
#include <sstream>
#include <string>
#include <vector>

#include "nlohmann/json.hpp"

#ifdef __SWITCH__
#include <sys/stat.h>
#endif

namespace newpipe {
namespace {

using nlohmann::json;

constexpr const char* kTvHomeUrl = "https://www.youtube.com/tv";
constexpr const char* kDeviceCodeUrl = "https://oauth2.googleapis.com/device/code";
constexpr const char* kTokenUrl = "https://oauth2.googleapis.com/token";
constexpr const char* kYoutubeOAuthScope = "https://www.googleapis.com/auth/youtube";
constexpr const char* kTvUserAgent =
    "Mozilla/5.0 (ChromiumStylePlatform) Cobalt/Version";
constexpr const char* kTvClientVersion = "7.20261115.10.00";

int64_t current_unix_seconds() {
    const auto now = std::chrono::system_clock::now();
    return std::chrono::duration_cast<std::chrono::seconds>(now.time_since_epoch()).count();
}

std::string trim_copy(std::string value) {
    auto not_space = [](unsigned char ch) { return !std::isspace(ch); };
    value.erase(value.begin(), std::find_if(value.begin(), value.end(), not_space));
    value.erase(std::find_if(value.rbegin(), value.rend(), not_space).base(), value.end());
    return value;
}

std::string url_encode(const std::string& input) {
    std::ostringstream out;
    out << std::uppercase << std::hex << std::setfill('0');
    for (unsigned char ch : input) {
        if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            out << static_cast<char>(ch);
        } else {
            out << '%' << std::setw(2) << static_cast<int>(ch);
        }
    }
    return out.str();
}

std::string get_string(const json& node, const char* key) {
    if (!node.is_object() || !node.contains(key) || !node.at(key).is_string()) {
        return {};
    }
    return node.at(key).get<std::string>();
}

bool read_file_bytes(const std::string& path, std::string& out) {
    std::ifstream input(path, std::ios::binary);
    if (!input.good()) {
        return false;
    }
    out.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    return true;
}

bool write_file_atomic(const std::string& path, const std::string& contents) {
#ifdef __SWITCH__
    mkdir("sdmc:/switch", 0777);
#endif
    const std::string temporary = path + ".tmp";
    const std::string backup = path + ".bak";
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    if (!output.good()) {
        return false;
    }
    output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    output.flush();
    bool ok = output.good();
    output.close();
    ok = ok && !output.fail();
    if (!ok) {
        std::remove(temporary.c_str());
        return false;
    }
    if (std::rename(temporary.c_str(), path.c_str()) == 0) {
        std::remove(backup.c_str());
        return true;
    }
    std::string old_contents;
    if (!read_file_bytes(path, old_contents)) {
        std::remove(temporary.c_str());
        return false;
    }
    if (std::remove(backup.c_str()) != 0 && errno != ENOENT) {
        std::remove(temporary.c_str());
        return false;
    }
    if (std::rename(path.c_str(), backup.c_str()) != 0) {
        std::remove(temporary.c_str());
        return false;
    }
    if (std::rename(temporary.c_str(), path.c_str()) != 0) {
        std::rename(backup.c_str(), path.c_str());
        std::remove(temporary.c_str());
        return false;
    }
    std::remove(backup.c_str());
    return true;
}

bool looks_like_oauth_client_id(const std::string& candidate) {
    if (candidate.size() < 24 || candidate.size() > 128) {
        return false;
    }
    const size_t dash = candidate.find('-');
    if (dash < 6 || dash > 16) {
        return false;
    }
    for (size_t i = 0; i < dash; ++i) {
        if (!std::isdigit(static_cast<unsigned char>(candidate[i]))) {
            return false;
        }
    }
    return candidate.find(".apps.") != std::string::npos
        && candidate.find(".com") != std::string::npos;
}

bool looks_like_oauth_secret(const std::string& candidate) {
    if (candidate.size() < 16 || candidate.size() > 64) {
        return false;
    }
    if (candidate.find("://") != std::string::npos
        || candidate.find('/') != std::string::npos
        || candidate.find('.') != std::string::npos
        || candidate.find(' ') != std::string::npos) {
        return false;
    }
    bool has_alpha = false;
    for (unsigned char ch : candidate) {
        if (!std::isalnum(ch) && ch != '_' && ch != '-') {
            return false;
        }
        if (std::isalpha(ch)) {
            has_alpha = true;
        }
    }
    return has_alpha;
}

std::vector<std::string> extract_tv_script_urls(const std::string& html) {
    std::vector<std::string> urls;
    static const std::regex kScriptRegex(
        R"xxx((?:src|href)\s*=\s*["']((?:https://www\.youtube\.com)?/s/tv/[^"']+\.js)["'])xxx");
    auto begin = std::sregex_iterator(html.begin(), html.end(), kScriptRegex);
    auto end = std::sregex_iterator();
    for (auto it = begin; it != end; ++it) {
        std::string url = (*it)[1].str();
        if (!url.empty() && url[0] == '/') {
            url = "https://www.youtube.com" + url;
        }
        if (std::find(urls.begin(), urls.end(), url) == urls.end()) {
            urls.push_back(std::move(url));
        }
    }

    // Prioritize main TV player/app bundles first.
    std::stable_sort(urls.begin(), urls.end(), [](const std::string& a, const std::string& b) {
        auto score = [](const std::string& u) {
            if (u.find("tv-player") != std::string::npos || u.find("cobalt") != std::string::npos) return 0;
            if (u.find("app") != std::string::npos || u.find("main") != std::string::npos) return 1;
            return 2;
        };
        return score(a) < score(b);
    });
    return urls;
}

}  // namespace

std::string default_oauth_client_path() {
#ifdef __SWITCH__
    return "sdmc:/switch/kaitube_oauth_client.json";
#else
    return "kaitube_oauth_client.json";
#endif
}

std::optional<TvOAuthClientConfig> load_custom_oauth_client_file(const std::string& file_path) {
    const std::string resolved = file_path.empty() ? default_oauth_client_path() : file_path;
    std::string raw;
    if (!read_file_bytes(resolved, raw) && !read_file_bytes(resolved + ".bak", raw)) {
        return std::nullopt;
    }

    const json root = json::parse(raw, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return std::nullopt;
    }

    const json& node = (root.contains("installed") && root.at("installed").is_object())
        ? root.at("installed")
        : root;

    TvOAuthClientConfig config;
    config.client_id = trim_copy(get_string(node, "client_id"));
    if (config.client_id.empty()) {
        config.client_id = trim_copy(get_string(node, "clientId"));
    }
    config.client_secret = trim_copy(get_string(node, "client_secret"));
    if (config.client_secret.empty()) {
        config.client_secret = trim_copy(get_string(node, "clientSecret"));
    }
    config.source = "custom";
    if (!config.valid()) {
        return std::nullopt;
    }
    return config;
}

bool save_custom_oauth_client_file(
    const TvOAuthClientConfig& config,
    std::string* error_message) {
    const std::string id = trim_copy(config.client_id);
    const std::string secret = trim_copy(config.client_secret);
    if (id.empty() || secret.empty()) {
        if (error_message) {
            *error_message = newpipe::ui("Invalid OAuth client credentials");
        }
        return false;
    }

    json root = {
        {"client_id", id},
        {"client_secret", secret},
    };
    if (!write_file_atomic(default_oauth_client_path(), root.dump(2))) {
        if (error_message) {
            *error_message = newpipe::ui("Failed to save OAuth client credentials");
        }
        return false;
    }

    if (error_message) {
        error_message->clear();
    }
    return true;
}

std::optional<TvOAuthClientConfig> extract_tv_oauth_client_from_bundle(
    const std::string& bundle_text) {
    if (bundle_text.empty()) {
        return std::nullopt;
    }

    // Strategy 1: Explicit client_id / clientId paired with client_secret / clientSecret
    // in either order within the same object/expression window.
    {
        static const std::regex kIdKeyRegex(
            R"xxx((?:"client_id"|'client_id'|client_id|"clientId"|'clientId'|clientId)\s*[:=]\s*["']([^"'\r\n]{16,128})["'])xxx");
        static const std::regex kSecretKeyRegex(
            R"xxx((?:"client_secret"|'client_secret'|client_secret|"clientSecret"|'clientSecret'|clientSecret)\s*[:=]\s*["']([^"'\r\n]{12,80})["'])xxx");
        auto begin = std::sregex_iterator(bundle_text.begin(), bundle_text.end(), kIdKeyRegex);
        auto end = std::sregex_iterator();
        for (auto it = begin; it != end; ++it) {
            const std::string id = (*it)[1].str();
            const size_t pos = static_cast<size_t>(it->position());
            const size_t win_start = pos > 256 ? pos - 256 : 0;
            const size_t win_end = std::min(bundle_text.size(), pos + static_cast<size_t>(it->length()) + 384);
            const std::string window = bundle_text.substr(win_start, win_end - win_start);
            std::smatch sm;
            if (std::regex_search(window, sm, kSecretKeyRegex)) {
                TvOAuthClientConfig cfg;
                cfg.client_id = id;
                cfg.client_secret = sm[1].str();
                cfg.source = "tv_discovery";
                if (cfg.valid()) {
                    return cfg;
                }
            }
        }
    }

    // Strategy 2: Minified YouTube TV JS bundle pattern — find a numeric-prefixed
    // OAuth client host string and pair it with the adjacent quoted secret string.
    {
        static const std::regex kMinifiedIdRegex(
            R"xxx(["']([0-9]{8,16}-[a-zA-Z0-9_-]{16,64}\.apps\.[a-zA-Z0-9.-]+\.com)["'])xxx");
        static const std::regex kQuotedTokenRegex(
            R"xxx(["']([a-zA-Z0-9_-]{16,64})["'])xxx");
        auto begin = std::sregex_iterator(bundle_text.begin(), bundle_text.end(), kMinifiedIdRegex);
        auto end = std::sregex_iterator();
        for (auto it = begin; it != end; ++it) {
            const std::string id = (*it)[1].str();
            if (!looks_like_oauth_client_id(id)) {
                continue;
            }
            const size_t match_end = static_cast<size_t>(it->position() + it->length());
            const size_t win_start = static_cast<size_t>(it->position()) > 160
                ? static_cast<size_t>(it->position()) - 160
                : 0;
            const size_t win_end = std::min(bundle_text.size(), match_end + 256);
            const std::string after = bundle_text.substr(match_end, win_end - match_end);
            auto tok_begin = std::sregex_iterator(after.begin(), after.end(), kQuotedTokenRegex);
            auto tok_end = std::sregex_iterator();
            for (auto tit = tok_begin; tit != tok_end; ++tit) {
                const std::string candidate = (*tit)[1].str();
                if (candidate != id && looks_like_oauth_secret(candidate)) {
                    TvOAuthClientConfig cfg;
                    cfg.client_id = id;
                    cfg.client_secret = candidate;
                    cfg.source = "tv_discovery";
                    return cfg;
                }
            }
            const std::string before = bundle_text.substr(win_start, static_cast<size_t>(it->position()) - win_start);
            auto b_begin = std::sregex_iterator(before.begin(), before.end(), kQuotedTokenRegex);
            auto b_end = std::sregex_iterator();
            for (auto bit = b_begin; bit != b_end; ++bit) {
                const std::string candidate = (*bit)[1].str();
                if (candidate != id && looks_like_oauth_secret(candidate)) {
                    TvOAuthClientConfig cfg;
                    cfg.client_id = id;
                    cfg.client_secret = candidate;
                    cfg.source = "tv_discovery";
                    return cfg;
                }
            }
        }
    }

    return std::nullopt;
}

std::optional<TvOAuthClientConfig> discover_tv_oauth_client(
    HttpClient* client,
    std::string* error_message) {
    HttpsHttpClient fallback_client;
    HttpClient* http = client ? client : &fallback_client;

    const auto tv_html = http->get(
        kTvHomeUrl,
        {
            {"User-Agent", kTvUserAgent},
            {"Accept-Language", "en-US,en;q=0.9"},
        });
    if (tv_html.has_value() && !tv_html->empty()) {
        if (auto inline_cfg = extract_tv_oauth_client_from_bundle(*tv_html); inline_cfg.has_value()) {
            log_line("tv-oauth: discovered client config from TV page");
            if (error_message) error_message->clear();
            return inline_cfg;
        }

        const auto script_urls = extract_tv_script_urls(*tv_html);
        size_t checked = 0;
        for (const auto& script_url : script_urls) {
            if (checked >= 3) {
                break;
            }
            ++checked;
            const auto bundle = http->get(script_url, {{"User-Agent", kTvUserAgent}});
            if (!bundle.has_value() || bundle->empty()) {
                continue;
            }
            if (auto cfg = extract_tv_oauth_client_from_bundle(*bundle); cfg.has_value()) {
                logf("tv-oauth: discovered client config from TV bundle #%zu", checked);
                if (error_message) error_message->clear();
                return cfg;
            }
        }
    }

    if (auto custom = load_custom_oauth_client_file(); custom.has_value()) {
        log_line("tv-oauth: using custom OAuth client config file");
        if (error_message) error_message->clear();
        return custom;
    }

    log_line("tv-oauth: runtime discovery and custom client file unavailable");
    if (error_message) {
        *error_message = newpipe::ui("Could not discover YouTube TV OAuth client. Add custom OAuth credentials in Account settings.");
    }
    return std::nullopt;
}

std::optional<TvDeviceCode> request_tv_device_code(
    HttpClient* client,
    const TvOAuthClientConfig& config,
    std::string* error_message) {
    if (!config.valid()) {
        if (error_message) {
            *error_message = newpipe::ui("Invalid OAuth client credentials");
        }
        return std::nullopt;
    }

    HttpsHttpClient fallback_client;
    HttpClient* http = client ? client : &fallback_client;

    const std::string form_body =
        "client_id=" + url_encode(config.client_id)
        + "&scope=" + url_encode(kYoutubeOAuthScope);

    const HttpResponse response = http->post_raw(
        kDeviceCodeUrl,
        form_body,
        {
            {"Content-Type", "application/x-www-form-urlencoded"},
            {"User-Agent", kTvUserAgent},
        });

    if (!response.transport_ok || response.body.empty()) {
        if (error_message) {
            *error_message = newpipe::ui("Failed to request YouTube TV login code");
        }
        return std::nullopt;
    }

    const json root = json::parse(response.body, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        if (error_message) {
            *error_message = newpipe::ui("Failed to request YouTube TV login code");
        }
        return std::nullopt;
    }

    if (response.status_code < 200 || response.status_code >= 300 || root.contains("error")) {
        const std::string desc = get_string(root, "error_description");
        const std::string err = get_string(root, "error");
        logf("tv-oauth: device code request failed status=%ld err=%s", response.status_code, err.c_str());
        if (error_message) {
            *error_message = !desc.empty() ? desc
                : (!err.empty() ? err : newpipe::ui("Failed to request YouTube TV login code"));
        }
        return std::nullopt;
    }

    TvDeviceCode out;
    out.device_code = get_string(root, "device_code");
    out.user_code = get_string(root, "user_code");
    out.verification_url = get_string(root, "verification_url");
    if (out.verification_url.empty()) {
        out.verification_url = get_string(root, "verification_uri");
    }
    if (out.verification_url.empty()) {
        out.verification_url = "https://www.google.com/device";
    }
    out.interval_seconds = std::max(2, root.value("interval", 5));
    out.expires_in_seconds = std::max(60, root.value("expires_in", 1800));
    out.client = config;

    if (out.device_code.empty() || out.user_code.empty()) {
        if (error_message) {
            *error_message = newpipe::ui("Failed to request YouTube TV login code");
        }
        return std::nullopt;
    }

    if (error_message) {
        error_message->clear();
    }
    logf("tv-oauth: device code issued interval=%ds expires_in=%ds",
         out.interval_seconds, out.expires_in_seconds);
    return out;
}

TvTokenPollResult poll_tv_device_token(
    HttpClient* client,
    const TvDeviceCode& device_code) {
    TvTokenPollResult result;
    result.next_interval_seconds = std::max(2, device_code.interval_seconds);

    if (device_code.device_code.empty() || !device_code.client.valid()) {
        result.status = TvTokenPollStatus::ERROR;
        result.error_message = newpipe::ui("Invalid OAuth client credentials");
        return result;
    }

    HttpsHttpClient fallback_client;
    HttpClient* http = client ? client : &fallback_client;

    const std::string form_body =
        "client_id=" + url_encode(device_code.client.client_id)
        + "&client_secret=" + url_encode(device_code.client.client_secret)
        + "&device_code=" + url_encode(device_code.device_code)
        + "&grant_type=" + url_encode("urn:ietf:params:oauth:grant-type:device_code");

    const HttpResponse response = http->post_raw(
        kTokenUrl,
        form_body,
        {
            {"Content-Type", "application/x-www-form-urlencoded"},
            {"User-Agent", kTvUserAgent},
        });

    if (!response.transport_ok || response.body.empty()) {
        result.status = TvTokenPollStatus::PENDING;
        return result;
    }

    const json root = json::parse(response.body, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        result.status = TvTokenPollStatus::ERROR;
        result.error_message = newpipe::ui("Failed to request YouTube TV login code");
        return result;
    }

    const std::string access_token = get_string(root, "access_token");
    if (response.status_code >= 200 && response.status_code < 300 && !access_token.empty()) {
        result.status = TvTokenPollStatus::AUTHORIZED;
        result.tokens.access_token = access_token;
        result.tokens.refresh_token = get_string(root, "refresh_token");
        result.tokens.token_type = get_string(root, "token_type");
        if (result.tokens.token_type.empty()) {
            result.tokens.token_type = "Bearer";
        }
        const int expires_in = std::max(60, root.value("expires_in", 3600));
        result.tokens.expires_at = current_unix_seconds() + expires_in;
        log_line("tv-oauth: device authorization granted");
        return result;
    }

    const std::string error_code = get_string(root, "error");
    if (error_code == "authorization_pending") {
        result.status = TvTokenPollStatus::PENDING;
        return result;
    }
    if (error_code == "slow_down") {
        result.status = TvTokenPollStatus::SLOW_DOWN;
        result.next_interval_seconds = std::max(2, device_code.interval_seconds) + 5;
        return result;
    }
    if (error_code == "expired_token") {
        result.status = TvTokenPollStatus::EXPIRED;
        result.error_message = newpipe::ui("YouTube TV login code expired. Please try again.");
        return result;
    }
    if (error_code == "access_denied") {
        result.status = TvTokenPollStatus::DENIED;
        result.error_message = newpipe::ui("YouTube TV sign-in was cancelled");
        return result;
    }

    result.status = TvTokenPollStatus::ERROR;
    const std::string desc = get_string(root, "error_description");
    result.error_message = !desc.empty() ? desc
        : (!error_code.empty() ? error_code : newpipe::ui("Failed to request YouTube TV login code"));
    return result;
}

std::optional<TvOAuthTokens> refresh_tv_access_token(
    HttpClient* client,
    const std::string& client_id,
    const std::string& client_secret,
    const std::string& refresh_token,
    std::string* error_message) {
    if (client_id.empty() || client_secret.empty() || refresh_token.empty()) {
        if (error_message) {
            *error_message = newpipe::ui("YouTube TV session expired. Please sign in again.");
        }
        return std::nullopt;
    }

    HttpsHttpClient fallback_client;
    HttpClient* http = client ? client : &fallback_client;

    const std::string form_body =
        "client_id=" + url_encode(client_id)
        + "&client_secret=" + url_encode(client_secret)
        + "&refresh_token=" + url_encode(refresh_token)
        + "&grant_type=refresh_token";

    const HttpResponse response = http->post_raw(
        kTokenUrl,
        form_body,
        {
            {"Content-Type", "application/x-www-form-urlencoded"},
            {"User-Agent", kTvUserAgent},
        });

    if (!response.transport_ok || response.body.empty()) {
        if (error_message) {
            *error_message = newpipe::ui("YouTube TV session expired. Please sign in again.");
        }
        return std::nullopt;
    }

    const json root = json::parse(response.body, nullptr, false);
    if (root.is_discarded() || !root.is_object()
        || response.status_code < 200 || response.status_code >= 300) {
        logf("tv-oauth: token refresh failed status=%ld", response.status_code);
        if (error_message) {
            *error_message = newpipe::ui("YouTube TV session expired. Please sign in again.");
        }
        return std::nullopt;
    }

    const std::string access_token = get_string(root, "access_token");
    if (access_token.empty()) {
        if (error_message) {
            *error_message = newpipe::ui("YouTube TV session expired. Please sign in again.");
        }
        return std::nullopt;
    }

    TvOAuthTokens tokens;
    tokens.access_token = access_token;
    tokens.refresh_token = get_string(root, "refresh_token");
    if (tokens.refresh_token.empty()) {
        tokens.refresh_token = refresh_token;
    }
    tokens.token_type = get_string(root, "token_type");
    if (tokens.token_type.empty()) {
        tokens.token_type = "Bearer";
    }
    const int expires_in = std::max(60, root.value("expires_in", 3600));
    tokens.expires_at = current_unix_seconds() + expires_in;

    if (error_message) {
        error_message->clear();
    }
    log_line("tv-oauth: refreshed access token");
    return tokens;
}

bool AuthStore::ensure_fresh_access_token(
    HttpClient* client,
    std::string* out_access_token,
    std::string* error_message) {
    auto try_cached = [&]() -> bool {
        const AuthSession snapshot = this->session();
        if (!snapshot.is_tv_oauth()) {
            return false;
        }
        const int64_t now = current_unix_seconds();
        if (!snapshot.access_token.empty() && snapshot.expires_at > now + 120) {
            if (out_access_token) {
                *out_access_token = snapshot.access_token;
            }
            if (error_message) {
                error_message->clear();
            }
            return true;
        }
        return false;
    };

    if (try_cached()) {
        return true;
    }

    // Serialize concurrent token refreshes across parallel ui_job threads.
    static std::mutex g_refresh_mutex;
    std::lock_guard<std::mutex> refresh_lock(g_refresh_mutex);

    if (try_cached()) {
        return true;
    }

    const AuthSession snapshot = this->session();
    if (!snapshot.is_tv_oauth()) {
        if (error_message) {
            *error_message = newpipe::ui("YouTube TV session expired. Please sign in again.");
        }
        return false;
    }

    auto refreshed = refresh_tv_access_token(
        client,
        snapshot.client_id,
        snapshot.client_secret,
        snapshot.refresh_token,
        error_message);
    if (!refreshed.has_value()) {
        return false;
    }

    std::string save_err;
    if (!this->update_tv_oauth_tokens(*refreshed, &save_err)) {
        logf("tv-oauth: token refreshed in memory but save failed: %s", save_err.c_str());
    }

    if (out_access_token) {
        *out_access_token = refreshed->access_token;
    }
    if (error_message) {
        error_message->clear();
    }
    return true;
}

std::vector<HttpHeader> AuthStore::build_tv_oauth_headers(
    HttpClient* client,
    std::string* error_message) {
    std::string token;
    if (!this->ensure_fresh_access_token(client, &token, error_message)) {
        return {};
    }

    return {
        {"Authorization", "Bearer " + token},
        {"Content-Type", "application/json"},
        {"User-Agent", kTvUserAgent},
        {"Origin", "https://www.youtube.com"},
        {"X-Origin", "https://www.youtube.com"},
        {"X-Youtube-Client-Name", "7"},
        {"X-Youtube-Client-Version", kTvClientVersion},
    };
}

}  // namespace newpipe

// SPDX-License-Identifier: GPL-3.0-or-later
#include "newpipe/http_client.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <optional>
#include <regex>
#include <string>
#include <thread>

#include "newpipe/log.hpp"
#if defined(__SWITCH__) || defined(KAITUBE_HOST_CURL)
#include <curl/curl.h>
#else
#define CPPHTTPLIB_OPENSSL_SUPPORT
#include "httplib/httplib.h"
#endif

namespace newpipe {
namespace {

#if !defined(__SWITCH__) && !defined(KAITUBE_HOST_CURL)
struct ParsedUrl {
    std::string scheme;
    std::string host;
    std::string path_and_query;
    int port = 443;
};

std::optional<ParsedUrl> parse_url(const std::string& url) {
    static const std::regex kPattern(R"(^(https?)://([^/:?#]+)(?::(\d+))?([^#]*)$)");
    std::smatch match;
    if (!std::regex_match(url, match, kPattern)) {
        return std::nullopt;
    }

    ParsedUrl parsed;
    parsed.scheme = match[1].str();
    parsed.host = match[2].str();
    parsed.port = match[3].matched ? std::stoi(match[3].str())
                                   : (parsed.scheme == "https" ? 443 : 80);
    parsed.path_and_query = match[4].str().empty() ? "/" : match[4].str();
    return parsed;
}
#endif

#if defined(__SWITCH__) || defined(KAITUBE_HOST_CURL)
std::atomic<bool> g_http_shutting_down{false};
std::atomic<int> g_active_curl_calls{0};
std::atomic<bool> g_curl_global_cleaned{false};

bool is_http_cancelled() {
    return g_http_shutting_down.load(std::memory_order_acquire)
        || (http_cancel != nullptr && http_cancel->load(std::memory_order_acquire));
}

struct ActiveCurlGuard {
    ActiveCurlGuard() { g_active_curl_calls.fetch_add(1, std::memory_order_acq_rel); }
    ~ActiveCurlGuard() { g_active_curl_calls.fetch_sub(1, std::memory_order_acq_rel); }
};

struct ThreadCurlHandle {
    CURL* handle = nullptr;

    CURL* acquire() {
        if (!handle) {
            handle = curl_easy_init();
        } else {
            curl_easy_reset(handle);
        }
        return handle;
    }

    CURL* reset_connection() {
        close();
        handle = curl_easy_init();
        return handle;
    }

    void close() {
        if (handle) {
            if (!g_curl_global_cleaned.load(std::memory_order_acquire)) {
                curl_easy_cleanup(handle);
            }
            handle = nullptr;
        }
    }

    ~ThreadCurlHandle() {
        close();
    }
};

thread_local ThreadCurlHandle g_thread_curl;

bool is_transient_curl_error(CURLcode code) {
    switch (code) {
        case CURLE_COULDNT_CONNECT:
        case CURLE_HTTP2:
        case CURLE_PARTIAL_FILE:
        case CURLE_OPERATION_TIMEDOUT:
        case CURLE_SSL_CONNECT_ERROR:
        case CURLE_SSL_SHUTDOWN_FAILED:
        case CURLE_GOT_NOTHING:
        case CURLE_SEND_ERROR:
        case CURLE_RECV_ERROR:
#ifdef CURLE_HTTP2_STREAM
        case CURLE_HTTP2_STREAM:
#endif
            return true;
        default:
            return false;
    }
}

void interruptible_backoff_ms(int total_ms) {
    constexpr int kStepMs = 25;
    for (int elapsed = 0; elapsed < total_ms && !is_http_cancelled(); elapsed += kStepMs) {
        std::this_thread::sleep_for(std::chrono::milliseconds(std::min(kStepMs, total_ms - elapsed)));
    }
}

size_t write_callback(void* contents, size_t size, size_t nmemb, void* userp) {
    const size_t total_size = size * nmemb;
    auto* output = static_cast<std::string*>(userp);
    output->append(static_cast<const char*>(contents), total_size);
    return total_size;
}

HttpResponse perform_curl_raw(
    const char* method,
    const std::string& url,
    const std::string* post_body,
    const std::vector<HttpHeader>& headers) {
    HttpResponse out;
    if (is_http_cancelled()) {
        return out;
    }

    ActiveCurlGuard active_guard;
    constexpr int kMaxAttempts = 3;
    bool force_http11 = false;

    for (int attempt = 0; attempt < kMaxAttempts; ++attempt) {
        if (is_http_cancelled()) {
            return HttpResponse{};
        }

        CURL* curl = (attempt == 0) ? g_thread_curl.acquire() : g_thread_curl.reset_connection();
        if (!curl) {
            log_line("http: curl_easy_init failed");
            return HttpResponse{};
        }

        std::string response_body;
        struct curl_slist* header_list = nullptr;
        for (const auto& header : headers) {
            const std::string line = header.name + ": " + header.value;
            header_list = curl_slist_append(header_list, line.c_str());
        }

        curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
        curl_easy_setopt(curl, CURLOPT_HTTPHEADER, header_list);
        if (post_body != nullptr) {
            curl_easy_setopt(curl, CURLOPT_POST, 1L);
            curl_easy_setopt(curl, CURLOPT_POSTFIELDS, post_body->c_str());
            curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE, static_cast<long>(post_body->size()));
        }
        curl_easy_setopt(curl, CURLOPT_FOLLOWLOCATION, 1L);
        curl_easy_setopt(curl, CURLOPT_MAXREDIRS, 10L);
        curl_easy_setopt(curl, CURLOPT_USERAGENT, "Mozilla/5.0 (Nintendo Switch 2; KaiTube/1.1.0)");
        curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
        curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
        curl_easy_setopt(curl, CURLOPT_TCP_NODELAY, 1L);
        curl_easy_setopt(curl, CURLOPT_BUFFERSIZE, 65536L);
        curl_easy_setopt(curl, CURLOPT_DNS_CACHE_TIMEOUT, 300L);
        if (force_http11) {
            curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, static_cast<long>(CURL_HTTP_VERSION_1_1));
        } else {
#ifdef CURL_HTTP_VERSION_2TLS
            curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, static_cast<long>(CURL_HTTP_VERSION_2TLS));
#endif
        }
        // Keep per-thread connection cache tight so Switch 2 Horizon OS BSD socket
        // FDs (~32-64 process-wide) are never exhausted across worker threads.
        curl_easy_setopt(curl, CURLOPT_MAXCONNECTS, 2L);
#ifdef CURLOPT_MAXAGE_CONN
        curl_easy_setopt(curl, CURLOPT_MAXAGE_CONN, 30L);
#endif
#ifdef __SWITCH__
        curl_easy_setopt(curl, CURLOPT_CAINFO, "romfs:/certs/cacert.pem");
#endif
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
        curl_easy_setopt(curl, CURLOPT_SSL_VERIFYHOST, 2L);
        curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, 8L);
        curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);
        curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION,
            +[](void*, curl_off_t, curl_off_t, curl_off_t, curl_off_t) -> int {
                return is_http_cancelled() ? 1 : 0;
            });
        curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
        curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response_body);

        const CURLcode result = curl_easy_perform(curl);
        long status_code = 0;
        curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status_code);
        curl_slist_free_all(header_list);

        if (result == CURLE_OK) {
            const bool retryable_http = (status_code == 429 || status_code >= 500);
            if (retryable_http) {
                // Always reset the handle after 429/5xx so a wedged HTTP/2 stream never persists.
                g_thread_curl.close();
                if (attempt + 1 < kMaxAttempts && !is_http_cancelled()) {
                    force_http11 = true;
                    logf("http: %s status=%ld retry=%d url=%s",
                         method,
                         status_code,
                         attempt + 1,
                         url.substr(0, url.find_first_of("?#")).c_str());
                    interruptible_backoff_ms(attempt == 0 ? 150 : 300);
                    continue;
                }
            }
            out.transport_ok = true;
            out.status_code = status_code;
            out.body = std::move(response_body);
            return out;
        }

        // Always close the thread-local handle on ANY CURL error so wedged TLS/HTTP2
        // connections can never poison subsequent requests on this thread.
        g_thread_curl.close();

        if (result == CURLE_ABORTED_BY_CALLBACK || is_http_cancelled()) {
            return HttpResponse{};
        }

        if (attempt + 1 < kMaxAttempts && is_transient_curl_error(result)) {
            force_http11 = true;
            logf("http: %s transient curl=%d retry=%d url=%s",
                 method,
                 static_cast<int>(result),
                 attempt + 1,
                 url.substr(0, url.find_first_of("?#")).c_str());
            interruptible_backoff_ms(attempt == 0 ? 150 : 300);
            continue;
        }

        logf("http: %s failed url=%s curl=%d status=%ld",
             method,
             url.substr(0, url.find_first_of("?#")).c_str(),
             static_cast<int>(result),
             status_code);
        return HttpResponse{};
    }

    return out;
}

std::optional<std::string> perform_curl_request(
    const char* method,
    const std::string& url,
    const std::string* post_body,
    const std::vector<HttpHeader>& headers) {
    HttpResponse res = perform_curl_raw(method, url, post_body, headers);
    if (!res.transport_ok || res.status_code < 200 || res.status_code >= 300) {
        if (res.transport_ok) {
            logf("http: %s failed url=%s status=%ld",
                 method,
                 url.substr(0, url.find_first_of("?#")).c_str(),
                 res.status_code);
        }
        return std::nullopt;
    }

    logf_debug("http: %s ok url=%s bytes=%zu",
               method,
               url.substr(0, url.find_first_of("?#")).c_str(),
               res.body.size());
    return std::move(res.body);
}
#endif

#if !defined(__SWITCH__) && !defined(KAITUBE_HOST_CURL)
httplib::Headers to_headers(const std::vector<HttpHeader>& headers) {
    httplib::Headers out;
    for (const auto& header : headers) {
        out.insert({header.name, header.value});
    }
    return out;
}

std::string find_content_type(const std::vector<HttpHeader>& headers) {
    for (const auto& h : headers) {
        std::string lower = h.name;
        std::transform(lower.begin(), lower.end(), lower.begin(),
                       [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
        if (lower == "content-type" && !h.value.empty()) {
            return h.value;
        }
    }
    return "application/json";
}
#endif

}  // namespace

std::optional<std::string> HttpsHttpClient::get(
    const std::string& url,
    const std::vector<HttpHeader>& headers) {
#if defined(__SWITCH__) || defined(KAITUBE_HOST_CURL)
    return perform_curl_request("GET", url, nullptr, headers);
#else
    const auto parsed = parse_url(url);
    if (!parsed.has_value()) {
        return std::nullopt;
    }

    const auto request_headers = to_headers(headers);
    if (parsed->scheme == "https") {
        httplib::SSLClient client(parsed->host, parsed->port);
        client.set_follow_location(true);
        client.set_connection_timeout(5);
        client.set_read_timeout(15);
        client.enable_server_certificate_verification(true);

        const auto response = client.Get(parsed->path_and_query.c_str(), request_headers);
        if (!response || response->status < 200 || response->status >= 300) {
            return std::nullopt;
        }
        return response->body;
    }

    httplib::Client client(parsed->host, parsed->port);
    client.set_follow_location(true);
    client.set_connection_timeout(5);
    client.set_read_timeout(15);

    const auto response = client.Get(parsed->path_and_query.c_str(), request_headers);
    if (!response || response->status < 200 || response->status >= 300) {
        return std::nullopt;
    }
    return response->body;
#endif
}

std::optional<std::string> HttpsHttpClient::post(
    const std::string& url,
    const std::string& body,
    const std::vector<HttpHeader>& headers) {
#if defined(__SWITCH__) || defined(KAITUBE_HOST_CURL)
    return perform_curl_request("POST", url, &body, headers);
#else
    HttpResponse res = post_raw(url, body, headers);
    if (!res.transport_ok || res.status_code < 200 || res.status_code >= 300) {
        return std::nullopt;
    }
    return std::move(res.body);
#endif
}

HttpResponse HttpsHttpClient::post_raw(
    const std::string& url,
    const std::string& body,
    const std::vector<HttpHeader>& headers) {
#if defined(__SWITCH__) || defined(KAITUBE_HOST_CURL)
    return perform_curl_raw("POST", url, &body, headers);
#else
    const auto parsed = parse_url(url);
    if (!parsed.has_value()) {
        return HttpResponse{};
    }

    const auto request_headers = to_headers(headers);
    const std::string content_type = find_content_type(headers);
    if (parsed->scheme == "https") {
        httplib::SSLClient client(parsed->host, parsed->port);
        client.set_follow_location(true);
        client.set_connection_timeout(5);
        client.set_read_timeout(30);
        client.enable_server_certificate_verification(true);

        const auto response = client.Post(parsed->path_and_query.c_str(), request_headers, body, content_type);
        if (!response) {
            return HttpResponse{};
        }
        return HttpResponse{response->status, response->body, true};
    }

    httplib::Client client(parsed->host, parsed->port);
    client.set_follow_location(true);
    client.set_connection_timeout(5);
    client.set_read_timeout(30);

    const auto response = client.Post(parsed->path_and_query.c_str(), request_headers, body, content_type);
    if (!response) {
        return HttpResponse{};
    }
    return HttpResponse{response->status, response->body, true};
#endif
}

void cleanup_thread_http_client() {
#if defined(__SWITCH__) || defined(KAITUBE_HOST_CURL)
    g_thread_curl.close();
#endif
}

void shutdown_http_client() {
    ui_requests_cancel.store(true, std::memory_order_release);
#if defined(__SWITCH__) || defined(KAITUBE_HOST_CURL)
    g_http_shutting_down.store(true, std::memory_order_release);
    g_thread_curl.close();

    // Wait briefly for any in-flight worker curl calls to abort via XFERINFOFUNCTION
    // before tearing down global libcurl state (must finish before socketExit()).
    for (int i = 0; i < 100 && g_active_curl_calls.load(std::memory_order_acquire) > 0; ++i) {
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }

    if (g_active_curl_calls.load(std::memory_order_acquire) == 0
        && !g_curl_global_cleaned.exchange(true, std::memory_order_acq_rel)) {
        curl_global_cleanup();
        log_line("http: shutdown complete (curl_global_cleanup)");
    } else {
        logf("http: shutdown skipped global cleanup active=%d",
             g_active_curl_calls.load(std::memory_order_acquire));
    }
#endif
}

}  // namespace newpipe

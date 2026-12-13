// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <optional>
#include <atomic>
#include <string>
#include <vector>

namespace newpipe {

inline std::atomic_bool ui_requests_cancel{false};
inline thread_local const std::atomic_bool* http_cancel = nullptr;
struct HttpCancelScope {
 const std::atomic_bool* previous;
 explicit HttpCancelScope(const std::atomic_bool* flag):previous(http_cancel){http_cancel=flag;}
 ~HttpCancelScope(){http_cancel=previous;}
};

struct HttpHeader {
    std::string name;
    std::string value;
};

struct HttpResponse {
    long status_code = 0;
    std::string body;
    bool transport_ok = false;
};

class HttpClient {
public:
    virtual ~HttpClient() = default;

    virtual std::optional<std::string> get(
        const std::string& url,
        const std::vector<HttpHeader>& headers = {}) = 0;

    virtual std::optional<std::string> post(
        const std::string& url,
        const std::string& body,
        const std::vector<HttpHeader>& headers = {}) = 0;

    virtual HttpResponse post_raw(
        const std::string& url,
        const std::string& body,
        const std::vector<HttpHeader>& headers = {}) {
        auto result = post(url, body, headers);
        if (result.has_value()) {
            return HttpResponse{200, std::move(*result), true};
        }
        return HttpResponse{0, {}, false};
    }
};

class HttpsHttpClient final : public HttpClient {
public:
    std::optional<std::string> get(
        const std::string& url,
        const std::vector<HttpHeader>& headers = {}) override;

    std::optional<std::string> post(
        const std::string& url,
        const std::string& body,
        const std::vector<HttpHeader>& headers = {}) override;

    HttpResponse post_raw(
        const std::string& url,
        const std::string& body,
        const std::vector<HttpHeader>& headers = {}) override;
};

// Explicitly closes the calling thread's pooled CURL handle.
void cleanup_thread_http_client();

// RAII guard ensuring transient worker threads release their thread-local CURL
// handle and BSD sockets before exiting.
struct ThreadHttpClientGuard {
    ThreadHttpClientGuard() = default;
    ~ThreadHttpClientGuard() { cleanup_thread_http_client(); }
    ThreadHttpClientGuard(const ThreadHttpClientGuard&) = delete;
    ThreadHttpClientGuard& operator=(const ThreadHttpClientGuard&) = delete;
};

// Cancels in-flight HTTP requests, closes the calling thread's pooled CURL
// handle, and cleans up global libcurl state before process/socketExit teardown.
void shutdown_http_client();

}  // namespace newpipe

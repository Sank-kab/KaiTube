// SPDX-License-Identifier: GPL-3.0-or-later
#include "newpipe/runtime.hpp"
#include "newpipe/http_client.hpp"

#include <mutex>
#include <optional>
#include <utility>
#include <vector>

namespace newpipe {
namespace {

std::mutex g_runtime_mutex;
std::optional<PlaybackRequest> g_pending_playback;
std::vector<StreamItem> g_autoplay_queue;
size_t g_autoplay_index = 0;
std::string g_last_playback_error;

}  // namespace

void queue_playback(PlaybackRequest request) {
    ui_requests_cancel = true;
    std::lock_guard<std::mutex> lock(g_runtime_mutex);
    g_pending_playback = std::move(request);
}

std::optional<PlaybackRequest> take_pending_playback() {
    std::lock_guard<std::mutex> lock(g_runtime_mutex);
    std::optional<PlaybackRequest> request = std::move(g_pending_playback);
    g_pending_playback.reset();
    return request;
}

void clear_pending_playback() {
    std::lock_guard<std::mutex> lock(g_runtime_mutex);
    g_pending_playback.reset();
}

void set_autoplay_queue(std::vector<StreamItem> items, size_t next_index) {
    std::lock_guard<std::mutex> lock(g_runtime_mutex);
    g_autoplay_queue = std::move(items);
    g_autoplay_index = next_index;
}

std::optional<StreamItem> peek_next_autoplay_item() {
    std::lock_guard<std::mutex> lock(g_runtime_mutex);
    for (size_t i = g_autoplay_index; i < g_autoplay_queue.size(); ++i) {
        if (!g_autoplay_queue[i].url.empty()) {
            return g_autoplay_queue[i];
        }
    }
    return std::nullopt;
}

std::optional<StreamItem> take_next_autoplay_item() {
    std::lock_guard<std::mutex> lock(g_runtime_mutex);
    while (g_autoplay_index < g_autoplay_queue.size()) {
        StreamItem next = g_autoplay_queue[g_autoplay_index++];
        if (!next.url.empty()) {
            return next;
        }
    }
    return std::nullopt;
}

void clear_autoplay_queue() {
    std::lock_guard<std::mutex> lock(g_runtime_mutex);
    g_autoplay_queue.clear();
    g_autoplay_index = 0;
}

void set_last_playback_error(std::string error_message) {
    std::lock_guard<std::mutex> lock(g_runtime_mutex);
    g_last_playback_error = std::move(error_message);
}

std::string take_last_playback_error() {
    std::lock_guard<std::mutex> lock(g_runtime_mutex);
    std::string error = std::move(g_last_playback_error);
    g_last_playback_error.clear();
    return error;
}

}  // namespace newpipe

// SPDX-License-Identifier: GPL-3.0-or-later
#include "newpipe/log.hpp"
#include "newpipe/log_paths.h"

#include <atomic>
#include <cctype>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>

namespace newpipe {
namespace {

std::mutex g_log_mutex;
FILE* g_log_file = nullptr;
std::atomic<bool> g_debug_logging{false};
int g_unflushed_lines = 0;
constexpr int kFlushIntervalLines = 32;

const char* log_path() {
#ifdef __SWITCH__
    return KAITUBE_APP_LOG;
#else
    return "switch_newpipe.log";
#endif
}

bool contains_ci(const char* haystack, const char* needle) {
    if (!haystack || !needle || !*needle) {
        return false;
    }
    const size_t needle_len = std::strlen(needle);
    for (const char* p = haystack; *p; ++p) {
        size_t i = 0;
        while (i < needle_len && p[i]
               && std::tolower(static_cast<unsigned char>(p[i]))
                   == std::tolower(static_cast<unsigned char>(needle[i]))) {
            ++i;
        }
        if (i == needle_len) {
            return true;
        }
    }
    return false;
}

bool is_urgent_log_message(const char* text) {
    return contains_ci(text, "fail")
        || contains_ci(text, "error")
        || contains_ci(text, "abort")
        || contains_ci(text, "crash")
        || contains_ci(text, "fatal")
        || contains_ci(text, "exception")
        || contains_ci(text, "auth-save")
        || contains_ci(text, "warn");
}

void maybe_flush_locked(const char* text) {
    if (!g_log_file) {
        return;
    }
    ++g_unflushed_lines;
    if (g_debug_logging.load(std::memory_order_relaxed)
        || g_unflushed_lines >= kFlushIntervalLines
        || is_urgent_log_message(text)) {
        std::fflush(g_log_file);
        g_unflushed_lines = 0;
    }
}

}  // namespace

void init_log() {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_log_file) {
        return;
    }

#ifdef __SWITCH__
    kaitubeEnsureLogDirectory();
#endif
    g_log_file = std::fopen(log_path(), "w");
    if (!g_log_file) {
        return;
    }

    std::fprintf(g_log_file, "=== KaiTube 1.1.0 log start ===\n");
    std::fflush(g_log_file);
    g_unflushed_lines = 0;
}

void shutdown_log() {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (!g_log_file) {
        return;
    }

    std::fprintf(g_log_file, "=== KaiTube 1.1.0 log end ===\n");
    std::fflush(g_log_file);
    std::fclose(g_log_file);
    g_log_file = nullptr;
    g_unflushed_lines = 0;
}

void set_debug_logging(bool enabled) {
    const bool previous = g_debug_logging.exchange(enabled, std::memory_order_relaxed);
    if (previous != enabled) {
        std::lock_guard<std::mutex> lock(g_log_mutex);
        if (g_log_file) {
            std::fprintf(g_log_file, "log: debug_logging=%d\n", enabled ? 1 : 0);
            std::fflush(g_log_file);
            g_unflushed_lines = 0;
        }
    }
}

bool is_debug_logging() {
    return g_debug_logging.load(std::memory_order_relaxed);
}

void flush_log() {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (g_log_file) {
        std::fflush(g_log_file);
        g_unflushed_lines = 0;
    }
}

void log_line(const std::string& message) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (!g_log_file) {
        return;
    }

    std::fprintf(g_log_file, "%s\n", message.c_str());
    maybe_flush_locked(message.c_str());
}

void logf(const char* format, ...) {
    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (!g_log_file) {
        return;
    }

    char stack_buf[512];
    va_list args;
    va_start(args, format);
    va_list args_copy;
    va_copy(args_copy, args);
    const int needed = std::vsnprintf(stack_buf, sizeof(stack_buf), format, args);
    va_end(args);

    if (needed >= 0 && static_cast<size_t>(needed) < sizeof(stack_buf)) {
        std::fprintf(g_log_file, "%s\n", stack_buf);
        maybe_flush_locked(stack_buf);
    } else {
        std::vfprintf(g_log_file, format, args_copy);
        std::fputc('\n', g_log_file);
        maybe_flush_locked(format);
    }
    va_end(args_copy);
}

void log_debug(const std::string& message) {
    if (!g_debug_logging.load(std::memory_order_relaxed)) {
        return;
    }
    log_line(message);
}

void logf_debug(const char* format, ...) {
    if (!g_debug_logging.load(std::memory_order_relaxed)) {
        return;
    }

    std::lock_guard<std::mutex> lock(g_log_mutex);
    if (!g_log_file) {
        return;
    }

    va_list args;
    va_start(args, format);
    std::vfprintf(g_log_file, format, args);
    va_end(args);
    std::fputc('\n', g_log_file);
    std::fflush(g_log_file);
    g_unflushed_lines = 0;
}

}  // namespace newpipe

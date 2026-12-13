// SPDX-License-Identifier: GPL-3.0-or-later
#include "newpipe/throttling_decrypter.hpp"

#include <cctype>
#include <mutex>
#include <regex>
#include <string>

extern "C" {
#include <quickjs.h>
}

#include "newpipe/log.hpp"

namespace newpipe {
namespace {

constexpr const char* kBrowserUserAgent =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/142.0.0.0 Safari/537.36";

struct GlobalThrottleCache {
    std::mutex mutex;
    std::string player_js_url;
    std::string function_body;
};

GlobalThrottleCache& global_cache() {
    static GlobalThrottleCache cache;
    return cache;
}

std::optional<std::string> find_query_value(const std::string& url, const std::string& key) {
    const std::string pattern = key + "=";
    size_t search_from = 0;
    while (true) {
        const size_t pos = url.find(pattern, search_from);
        if (pos == std::string::npos) {
            return std::nullopt;
        }
        if (pos == 0 || url[pos - 1] == '?' || url[pos - 1] == '&') {
            const size_t value_start = pos + pattern.size();
            const size_t value_end = url.find_first_of("&#", value_start);
            return url.substr(value_start,
                value_end == std::string::npos ? std::string::npos : value_end - value_start);
        }
        search_from = pos + 1;
    }
}

std::string replace_query_value(const std::string& url, const std::string& key, const std::string& new_value) {
    const std::string pattern = key + "=";
    size_t search_from = 0;
    while (true) {
        const size_t pos = url.find(pattern, search_from);
        if (pos == std::string::npos) {
            return url;
        }
        if (pos == 0 || url[pos - 1] == '?' || url[pos - 1] == '&') {
            const size_t value_start = pos + pattern.size();
            const size_t value_end = url.find_first_of("&#", value_start);
            const size_t len = value_end == std::string::npos
                ? std::string::npos
                : value_end - value_start;
            std::string result = url;
            result.replace(value_start, len, new_value);
            return result;
        }
        search_from = pos + 1;
    }
}

std::string escape_regex_ident(const std::string& ident) {
    std::string out;
    out.reserve(ident.size() + 4);
    for (char ch : ident) {
        if (ch == '$' || ch == '\\' || ch == '.' || ch == '+' || ch == '*'
            || ch == '?' || ch == '(' || ch == ')' || ch == '[' || ch == ']'
            || ch == '{' || ch == '}' || ch == '^' || ch == '|') {
            out.push_back('\\');
        }
        out.push_back(ch);
    }
    return out;
}

bool can_precede_regex(const std::string& js, size_t slash_pos) {
    size_t i = slash_pos;
    while (i > 0 && std::isspace(static_cast<unsigned char>(js[i - 1]))) {
        --i;
    }
    if (i == 0) {
        return true;
    }
    const char prev = js[i - 1];
    switch (prev) {
        case '(': case '[': case '{': case ',': case ';': case '=':
        case ':': case '!': case '?': case '&': case '|': case '~':
        case '+': case '-': case '*': case '%': case '^': case '<':
        case '>':
            return true;
        default:
            break;
    }
    // Check keywords like "return", "typeof", "case", "throw", "in", "of"
    if (std::isalpha(static_cast<unsigned char>(prev))) {
        size_t start = i;
        while (start > 0 && (std::isalnum(static_cast<unsigned char>(js[start - 1])) || js[start - 1] == '_')) {
            --start;
        }
        const std::string word = js.substr(start, i - start);
        return word == "return" || word == "typeof" || word == "case"
            || word == "throw" || word == "in" || word == "of"
            || word == "else" || word == "do" || word == "new" || word == "void";
    }
    return false;
}

// String-, escape-, comment-, and regex-aware matching of '{' ... '}'.
// Returns the index one past the closing '}', or std::string::npos on failure.
size_t find_matching_brace(const std::string& js, size_t open_brace) {
    if (open_brace >= js.size() || js[open_brace] != '{') {
        return std::string::npos;
    }

    int depth = 1;
    size_t pos = open_brace + 1;
    while (pos < js.size() && depth > 0) {
        const char ch = js[pos];

        // Single-quoted, double-quoted, or template string literals
        if (ch == '\'' || ch == '"' || ch == '`') {
            const char quote = ch;
            ++pos;
            while (pos < js.size()) {
                if (js[pos] == '\\') {
                    pos += 2;
                    continue;
                }
                if (js[pos] == quote) {
                    ++pos;
                    break;
                }
                ++pos;
            }
            continue;
        }

        // Line comments, block comments, or regex literals
        if (ch == '/' && pos + 1 < js.size()) {
            const char next = js[pos + 1];
            if (next == '/') {
                pos += 2;
                while (pos < js.size() && js[pos] != '\n') {
                    ++pos;
                }
                continue;
            }
            if (next == '*') {
                pos += 2;
                while (pos + 1 < js.size() && !(js[pos] == '*' && js[pos + 1] == '/')) {
                    ++pos;
                }
                pos = (pos + 1 < js.size()) ? pos + 2 : js.size();
                continue;
            }
            if (can_precede_regex(js, pos)) {
                ++pos;
                bool in_char_class = false;
                while (pos < js.size()) {
                    if (js[pos] == '\\') {
                        pos += 2;
                        continue;
                    }
                    if (js[pos] == '[') {
                        in_char_class = true;
                    } else if (js[pos] == ']') {
                        in_char_class = false;
                    } else if (js[pos] == '/' && !in_char_class) {
                        ++pos;
                        while (pos < js.size() && std::isalpha(static_cast<unsigned char>(js[pos]))) {
                            ++pos;
                        }
                        break;
                    } else if (js[pos] == '\n') {
                        break;
                    }
                    ++pos;
                }
                continue;
            }
        }

        if (ch == '{') {
            ++depth;
        } else if (ch == '}') {
            --depth;
        }
        ++pos;
    }

    return depth == 0 ? pos : std::string::npos;
}

std::optional<std::string> extract_function_by_name(
    const std::string& player_js,
    const std::string& func_name) {
    if (func_name.empty()) {
        return std::nullopt;
    }

    const std::string escaped = escape_regex_ident(func_name);
    // Pattern 1: FUNCNAME = function(a) { ... }
    {
        const std::regex body_pattern(
            escaped + R"(\s*=\s*function\s*\(\s*[a-zA-Z0-9_$]+\s*\)\s*\{)");
        std::smatch match;
        if (std::regex_search(player_js, match, body_pattern)) {
            const size_t func_keyword = player_js.find("function", match.position());
            if (func_keyword != std::string::npos) {
                const size_t open_brace = player_js.find('{', func_keyword);
                const size_t end_pos = find_matching_brace(player_js, open_brace);
                if (end_pos != std::string::npos) {
                    return player_js.substr(func_keyword, end_pos - func_keyword);
                }
            }
        }
    }

    // Pattern 2: function FUNCNAME(a) { ... }
    {
        const std::regex decl_pattern(
            R"(\bfunction\s+)" + escaped + R"(\s*\(\s*[a-zA-Z0-9_$]+\s*\)\s*\{)");
        std::smatch match;
        if (std::regex_search(player_js, match, decl_pattern)) {
            const size_t open_brace = player_js.find('{', match.position());
            const size_t end_pos = find_matching_brace(player_js, open_brace);
            if (end_pos != std::string::npos) {
                const size_t param_start = player_js.find('(', match.position());
                if (param_start != std::string::npos && param_start < open_brace) {
                    return "function" + player_js.substr(param_start, end_pos - param_start);
                }
            }
        }
    }

    return std::nullopt;
}

}  // namespace

ThrottlingDecrypter::ThrottlingDecrypter(HttpClient* client)
    : client_(client ? client : &owned_client_) {
}

std::string ThrottlingDecrypter::apply(const std::string& url) {
    const auto n_value = find_query_value(url, "n");
    if (!n_value.has_value() || n_value->empty()) {
        return url;
    }

    const auto video_id = find_query_value(url, "id");
    const std::string vid = video_id.value_or("");

    if (!ensure_function_loaded(vid)) {
        logf("throttle: failed to load n transform function for video=%s", vid.c_str());
        return url;
    }

    const auto transformed = transform_n(*n_value);
    if (!transformed.has_value() || transformed->empty()) {
        logf("throttle: n transform failed for n=%s", n_value->c_str());
        return url;
    }

    if (*transformed == *n_value) {
        return url;
    }

    logf_debug("throttle: n transformed %s -> %s", n_value->c_str(), transformed->c_str());
    return replace_query_value(url, "n", *transformed);
}

void ThrottlingDecrypter::invalidate() {
    cached_player_js_url_.clear();
    cached_function_body_.clear();
    auto& cache = global_cache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    cache.player_js_url.clear();
    cache.function_body.clear();
}

bool ThrottlingDecrypter::ensure_function_loaded(const std::string& video_id) {
    if (!cached_function_body_.empty()) {
        return true;
    }

    {
        auto& cache = global_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        if (!cache.function_body.empty()) {
            cached_player_js_url_ = cache.player_js_url;
            cached_function_body_ = cache.function_body;
            return true;
        }
    }

    const auto player_js_url = fetch_player_js_url(video_id);
    if (!player_js_url.has_value()) {
        log_line("throttle: failed to get player JS URL");
        return false;
    }

    {
        auto& cache = global_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        if (*player_js_url == cache.player_js_url && !cache.function_body.empty()) {
            cached_player_js_url_ = cache.player_js_url;
            cached_function_body_ = cache.function_body;
            return true;
        }
    }

    const auto player_js = fetch_player_js(*player_js_url);
    if (!player_js.has_value()) {
        log_line("throttle: failed to fetch player JS");
        return false;
    }

    const auto func_body = extract_throttle_function(*player_js);
    if (!func_body.has_value()) {
        log_line("throttle: failed to extract throttle function from player JS");
        return false;
    }

    cached_player_js_url_ = *player_js_url;
    cached_function_body_ = *func_body;
    {
        auto& cache = global_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        cache.player_js_url = *player_js_url;
        cache.function_body = *func_body;
    }
    logf("throttle: extracted n transform function (%zu bytes) from %s",
         cached_function_body_.size(), player_js_url->c_str());
    return true;
}

std::optional<std::string> ThrottlingDecrypter::transform_n(const std::string& n_value) {
    if (cached_function_body_.empty()) {
        return std::nullopt;
    }

    JSRuntime* rt = JS_NewRuntime();
    if (!rt) {
        return std::nullopt;
    }

    JS_SetMemoryLimit(rt, 64 * 1024 * 1024);
    JS_SetMaxStackSize(rt, 1024 * 1024);

    JSContext* ctx = JS_NewContext(rt);
    if (!ctx) {
        JS_FreeRuntime(rt);
        return std::nullopt;
    }

    const std::string fn_expr = "(" + cached_function_body_ + ")";
    JSValue fn = JS_Eval(ctx, fn_expr.c_str(), fn_expr.size(),
                         "<throttle>", JS_EVAL_TYPE_GLOBAL);

    std::optional<std::string> output;
    if (JS_IsException(fn)) {
        JSValue exception = JS_GetException(ctx);
        const char* err_str = JS_ToCString(ctx, exception);
        if (err_str) {
            logf("throttle: JS compile exception: %s", err_str);
            JS_FreeCString(ctx, err_str);
        }
        JS_FreeValue(ctx, exception);
    } else if (JS_IsFunction(ctx, fn)) {
        JSValue arg = JS_NewStringLen(ctx, n_value.data(), n_value.size());
        JSValue result = JS_Call(ctx, fn, JS_UNDEFINED, 1, &arg);
        JS_FreeValue(ctx, arg);

        if (JS_IsException(result)) {
            JSValue exception = JS_GetException(ctx);
            const char* err_str = JS_ToCString(ctx, exception);
            if (err_str) {
                logf("throttle: JS call exception: %s", err_str);
                JS_FreeCString(ctx, err_str);
            }
            JS_FreeValue(ctx, exception);
        } else if (!JS_IsUndefined(result) && !JS_IsNull(result)) {
            const char* str = JS_ToCString(ctx, result);
            if (str) {
                output = std::string(str);
                JS_FreeCString(ctx, str);
            }
        }
        JS_FreeValue(ctx, result);
    } else {
        log_line("throttle: evaluated expression is not a function");
    }

    JS_FreeValue(ctx, fn);
    JS_FreeContext(ctx);
    JS_FreeRuntime(rt);
    return output;
}

std::optional<std::string> ThrottlingDecrypter::fetch_player_js_url(const std::string& video_id) {
    const std::string embed_url = "https://www.youtube.com/embed/" + video_id;
    const auto page = client_->get(embed_url, {
        {"User-Agent", kBrowserUserAgent},
    });
    if (!page.has_value()) {
        log_line("throttle: failed to fetch embed page");
        return std::nullopt;
    }

    static const std::regex kPlayerJsPattern(R"xxx("jsUrl"\s*:\s*"(/s/player/[^"]+/base\.js)")xxx");
    std::smatch match;
    if (!std::regex_search(*page, match, kPlayerJsPattern)) {
        static const std::regex kPlayerJsPattern2(R"xxx(src="(/s/player/[^"]+/base\.js)")xxx");
        if (!std::regex_search(*page, match, kPlayerJsPattern2)) {
            log_line("throttle: player JS URL not found in embed page");
            return std::nullopt;
        }
    }

    return "https://www.youtube.com" + match[1].str();
}

std::optional<std::string> ThrottlingDecrypter::fetch_player_js(const std::string& player_js_url) {
    return client_->get(player_js_url, {
        {"User-Agent", kBrowserUserAgent},
    });
}

std::optional<std::string> ThrottlingDecrypter::extract_throttle_function(const std::string& player_js) {
    // Pattern A: Caller lookup (2024-2026)
    // Matches e.g.: &&(b=a.get("n"))&&(b=FUNCNAME[0](b),a.set("n",b))
    {
        static const std::regex kCallerPattern(
            R"(\.get\("n"\)\)\s*&&\s*\([a-zA-Z0-9$_]+\s*=\s*([a-zA-Z0-9$_]+)(?:\[(\d+)\])?\([a-zA-Z0-9$_]+\))");
        std::smatch caller_match;
        if (std::regex_search(player_js, caller_match, kCallerPattern)) {
            std::string func_name = caller_match[1].str();

            if (caller_match[2].matched) {
                const std::string array_pattern_str =
                    R"((?:var\s+)?)" + escape_regex_ident(func_name) +
                    R"(\s*=\s*\[([a-zA-Z0-9$_]+(?:\s*,\s*[a-zA-Z0-9$_]+)*)\])";
                std::regex array_pattern(array_pattern_str);
                std::smatch array_match;
                if (std::regex_search(player_js, array_match, array_pattern)) {
                    const int index = std::stoi(caller_match[2].str());
                    const std::string elements = array_match[1].str();
                    int current = 0;
                    size_t pos = 0;
                    while (current < index) {
                        pos = elements.find(',', pos);
                        if (pos == std::string::npos) break;
                        ++pos;
                        ++current;
                    }
                    if (current == index && pos < elements.size()) {
                        size_t end = elements.find(',', pos);
                        func_name = elements.substr(pos,
                            end == std::string::npos ? std::string::npos : end - pos);
                        const size_t first = func_name.find_first_not_of(" \t\r\n");
                        const size_t last = func_name.find_last_not_of(" \t\r\n");
                        if (first != std::string::npos && last != std::string::npos) {
                            func_name = func_name.substr(first, last - first + 1);
                        }
                    }
                }
            }

            logf("throttle: found n-transform function name: %s", func_name.c_str());
            if (auto body = extract_function_by_name(player_js, func_name); body.has_value()) {
                logf("throttle: extracted function body (%zu bytes)", body->size());
                return body;
            }
        }
    }

    // Pattern B: Enhanced exception marker (modern YouTube base.js)
    {
        const size_t marker = player_js.find("enhanced_except_");
        if (marker != std::string::npos) {
            const size_t window_start = marker > 24576 ? marker - 24576 : 0;
            size_t search_pos = marker;
            while (search_pos > window_start) {
                const size_t fn_pos = player_js.rfind("=function(", search_pos);
                if (fn_pos == std::string::npos || fn_pos < window_start) {
                    break;
                }
                const size_t open_brace = player_js.find('{', fn_pos + 1);
                if (open_brace != std::string::npos && open_brace < marker) {
                    const size_t end_pos = find_matching_brace(player_js, open_brace);
                    if (end_pos != std::string::npos && end_pos > marker) {
                        const std::string body = player_js.substr(fn_pos + 1, end_pos - (fn_pos + 1));
                        logf("throttle: extracted via enhanced_except pattern (%zu bytes)", body.size());
                        return body;
                    }
                }
                if (fn_pos == 0) {
                    break;
                }
                search_pos = fn_pos - 1;
            }
        }
    }

    // Pattern C: Direct split("") ... join("") function pattern
    {
        static const std::regex kDirectPattern(
            R"(\b([a-zA-Z0-9$_]+)\s*=\s*function\s*\(\s*[a-zA-Z0-9$_]+\s*\)\s*\{)"
            R"(\s*var\s+[a-zA-Z0-9$_]+\s*=\s*[a-zA-Z0-9$_]+\s*\.\s*split\s*\(\s*(?:""|'')\s*\))");
        std::smatch direct_match;
        std::string::const_iterator search_start = player_js.cbegin();
        while (std::regex_search(search_start, player_js.cend(), direct_match, kDirectPattern)) {
            const size_t func_pos = static_cast<size_t>(direct_match.position()) +
                static_cast<size_t>(std::distance(player_js.cbegin(), search_start));
            const size_t func_keyword = player_js.find("function", func_pos);
            if (func_keyword != std::string::npos) {
                const size_t open_brace = player_js.find('{', func_keyword);
                const size_t end_pos = find_matching_brace(player_js, open_brace);
                if (end_pos != std::string::npos) {
                    const std::string body = player_js.substr(func_keyword, end_pos - func_keyword);
                    if (body.find("join(\"\")") != std::string::npos
                        || body.find("join('')") != std::string::npos) {
                        logf("throttle: extracted via direct pattern (%zu bytes)", body.size());
                        return body;
                    }
                }
            }
            search_start = direct_match.suffix().first;
        }
    }

    return std::nullopt;
}

}  // namespace newpipe

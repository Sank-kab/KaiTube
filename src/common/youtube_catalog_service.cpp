// SPDX-License-Identifier: GPL-3.0-or-later
#include "newpipe/ui_text.hpp"
#include "newpipe/youtube_catalog_service.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <chrono>
#include <cstdint>
#include <functional>
#include <iomanip>
#include <map>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include "nlohmann/json.hpp"
#include "newpipe/disk_cache.hpp"
#include "newpipe/log.hpp"
#include "newpipe/youtube_resolver.hpp"

#ifdef __SWITCH__
#include <switch.h>
#endif

namespace newpipe {
namespace {

using nlohmann::json;

constexpr const char* kSearchApiUrl = "https://www.youtube.com/youtubei/v1/search?prettyPrint=false";
constexpr const char* kBrowseApiUrl = "https://www.youtube.com/youtubei/v1/browse?prettyPrint=false";
constexpr const char* kPlayerApiUrl = "https://www.youtube.com/youtubei/v1/player?prettyPrint=false";
constexpr const char* kNextApiUrl = "https://www.youtube.com/youtubei/v1/next?prettyPrint=false";
constexpr const char* kLikeApiUrl = "https://www.youtube.com/youtubei/v1/like/like?prettyPrint=false";
constexpr const char* kRemoveLikeApiUrl = "https://www.youtube.com/youtubei/v1/like/removelike?prettyPrint=false";
constexpr const char* kSubscribeApiUrl = "https://www.youtube.com/youtubei/v1/subscription/subscribe?prettyPrint=false";
constexpr const char* kUnsubscribeApiUrl = "https://www.youtube.com/youtubei/v1/subscription/unsubscribe?prettyPrint=false";
constexpr const char* kEditPlaylistApiUrl = "https://www.youtube.com/youtubei/v1/browse/edit_playlist?prettyPrint=false";
constexpr const char* kFeedbackApiUrl = "https://www.youtube.com/youtubei/v1/feedback?prettyPrint=false";
constexpr const char* kLiveChatApiUrl = "https://www.youtube.com/youtubei/v1/live_chat/get_live_chat?prettyPrint=false";
constexpr const char* kChannelFeedUrlPrefix = "https://www.youtube.com/feeds/videos.xml?channel_id=";
constexpr const char* kSuggestionsUrlPrefix =
    "https://suggestqueries.google.com/complete/search?client=firefox&ds=yt";
constexpr const char* kSponsorBlockApiPrefix =
    "https://sponsor.ajay.app/api/skipSegments?categories=%5B%22sponsor%22%2C%22selfpromo%22%2C%22interaction%22%2C%22intro%22%2C%22outro%22%5D&videoID=";

constexpr const char* kAndroidClientVersion = "20.42.38";
constexpr const char* kAndroidUserAgent =
    "com.google.android.youtube/20.42.38 (Linux; U; Android 14) gzip";
constexpr const char* kWebClientVersion = "2.20261115.01.00";
constexpr const char* kWebUserAgent =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/142.0.0.0 Safari/537.36";
constexpr const char* kTvClientVersion = "7.20261115.10.00";

constexpr size_t kMaxCacheEntries = 64;
constexpr auto kFeedCacheTtl = std::chrono::minutes(5);
constexpr auto kDetailCacheTtl = std::chrono::minutes(10);

struct LocaleProfile {
    const char* hl;
    const char* gl;
    int utc_offset_minutes;
    const char* accept_language;
};

std::string resolve_effective_language(const std::string& setting_lang) {
    if (!setting_lang.empty() && setting_lang != "auto") {
        return setting_lang;
    }
#ifdef __SWITCH__
    u64 lang_code = 0;
    SetLanguage sys_lang = SetLanguage_ENUS;
    if (R_SUCCEEDED(setGetSystemLanguage(&lang_code))
        && R_SUCCEEDED(setMakeLanguage(lang_code, &sys_lang))) {
        switch (sys_lang) {
            case SetLanguage_IT: return "it";
            case SetLanguage_FR:
            case SetLanguage_FRCA: return "fr";
            case SetLanguage_DE: return "de";
            case SetLanguage_ES:
            case SetLanguage_ES419: return "es";
            case SetLanguage_PT:
            case SetLanguage_PTBR: return "pt";
            case SetLanguage_KO: return "ko";
            default: return "en-US";
        }
    }
#endif
    return "en-US";
}

LocaleProfile current_locale_profile(const AppSettings& settings) {
    const std::string lang = resolve_effective_language(settings.language);
    if (lang == "it") return {"it", "IT", 60, "it-IT,it;q=0.9,en-US;q=0.8"};
    if (lang == "fr") return {"fr", "FR", 60, "fr-FR,fr;q=0.9,en-US;q=0.8"};
    if (lang == "de") return {"de", "DE", 60, "de-DE,de;q=0.9,en-US;q=0.8"};
    if (lang == "es") return {"es", "ES", 60, "es-ES,es;q=0.9,en-US;q=0.8"};
    if (lang == "pt") return {"pt", "BR", -180, "pt-BR,pt;q=0.9,en-US;q=0.8"};
    if (lang == "ko") return {"ko", "KR", 540, "ko-KR,ko;q=0.9,en-US;q=0.8"};
    return {"en", "US", 0, "en-US,en;q=0.9"};
}

json make_web_client_context(const LocaleProfile& locale) {
    return {
        {"clientName", "WEB"},
        {"clientVersion", kWebClientVersion},
        {"hl", locale.hl},
        {"gl", locale.gl},
        {"utcOffsetMinutes", locale.utc_offset_minutes},
        {"platform", "DESKTOP"},
        {"screenWidthPoints", 1280},
        {"screenHeightPoints", 720},
        {"screenPixelDensity", 1},
    };
}

json make_tv_client_context(const LocaleProfile& locale) {
    return {
        {"clientName", "TVHTML5"},
        {"clientVersion", kTvClientVersion},
        {"hl", locale.hl},
        {"gl", locale.gl},
        {"utcOffsetMinutes", locale.utc_offset_minutes},
    };
}

json make_android_client_context(const LocaleProfile& locale) {
    return {
        {"clientName", "ANDROID"},
        {"clientVersion", kAndroidClientVersion},
        {"androidSdkVersion", 34},
        {"hl", locale.hl},
        {"gl", locale.gl},
        {"utcOffsetMinutes", locale.utc_offset_minutes},
    };
}

std::vector<HttpHeader> make_web_headers(const LocaleProfile& locale) {
    return {
        {"Content-Type", "application/json"},
        {"User-Agent", kWebUserAgent},
        {"Accept-Language", locale.accept_language},
        {"X-Youtube-Client-Name", "1"},
        {"X-Youtube-Client-Version", kWebClientVersion},
        {"Origin", "https://www.youtube.com"},
    };
}

std::vector<HttpHeader> make_android_headers(const LocaleProfile& locale) {
    return {
        {"Content-Type", "application/json"},
        {"User-Agent", kAndroidUserAgent},
        {"Accept-Language", locale.accept_language},
        {"X-Youtube-Client-Name", "3"},
        {"X-Youtube-Client-Version", kAndroidClientVersion},
        {"Origin", "https://www.youtube.com"},
    };
}

template <typename T>
struct CachedValue {
    T value;
    std::chrono::steady_clock::time_point stored_at;
};

struct SharedCatalogCache {
    std::mutex mutex;
    std::unordered_map<std::string, CachedValue<HomeFeed>> home_feeds;
    std::unordered_map<std::string, CachedValue<HomeFeed>> auth_browse_feeds;
    std::unordered_map<std::string, std::string> auth_reload_tokens;
    std::unordered_map<std::string, HomeFeed> last_auth_browse_snapshots;
    std::unordered_map<std::string, CachedValue<HomeFeed>> related_feeds;
    std::unordered_map<std::string, CachedValue<HomeFeed>> channel_feeds;
    std::unordered_map<std::string, CachedValue<HomeFeed>> playlist_feeds;
    std::unordered_map<std::string, CachedValue<StreamDetail>> details;
    std::unordered_map<std::string, CachedValue<CommentPage>> comments;
    std::unordered_map<std::string, CachedValue<std::vector<PlaylistSummary>>> account_playlists;
    std::unordered_map<std::string, CachedValue<std::vector<SponsorSegment>>> sponsor_segments;
    std::unordered_set<std::string> home_disk_keys;
};

SharedCatalogCache& shared_cache() {
    static SharedCatalogCache cache;
    return cache;
}

template <typename T>
std::optional<T> cache_get_locked(
    std::unordered_map<std::string, CachedValue<T>>& map,
    const std::string& key,
    std::chrono::steady_clock::duration ttl) {
    const auto it = map.find(key);
    if (it == map.end()) {
        return std::nullopt;
    }
    if (std::chrono::steady_clock::now() - it->second.stored_at > ttl) {
        map.erase(it);
        return std::nullopt;
    }
    return it->second.value;
}

template <typename T>
void cache_put_locked(
    std::unordered_map<std::string, CachedValue<T>>& map,
    const std::string& key,
    T value) {
    if (map.size() >= kMaxCacheEntries && map.find(key) == map.end()) {
        auto oldest = map.begin();
        for (auto it = map.begin(); it != map.end(); ++it) {
            if (it->second.stored_at < oldest->second.stored_at) {
                oldest = it;
            }
        }
        if (oldest != map.end()) {
            map.erase(oldest);
        }
    }
    map[key] = CachedValue<T>{std::move(value), std::chrono::steady_clock::now()};
}

std::string cache_key_with_locale(
    const std::string& base,
    const LocaleProfile& locale,
    bool hide_shorts) {
    return base + "|" + locale.hl + "|" + (hide_shorts ? "1" : "0");
}

struct FeedPreset {
    const char* id;
    const char* title_key;
    const char* query;
    bool allow_short_videos = false;
};

constexpr std::array<FeedPreset, 4> kFeedPresets = {{
    {"recommended", "Recommended", "best videos today", false},
    {"live", "Live", "live now", true},
    {"music", "Music", "music video", false},
    {"gaming", "Gaming", "gaming trailer", false},
}};

std::string get_string(const json& node, const char* key) {
    if (!node.is_object() || !node.contains(key) || node.at(key).is_null()) {
        return {};
    }

    if (node.at(key).is_string()) {
        return node.at(key).get<std::string>();
    }

    return {};
}

std::string get_text(const json& node) {
    if (node.is_null()) {
        return {};
    }

    if (node.is_string()) {
        return node.get<std::string>();
    }

    if (node.is_object()) {
        if (node.contains("content") && node.at("content").is_string()) {
            return node.at("content").get<std::string>();
        }

        if (node.contains("simpleText") && node.at("simpleText").is_string()) {
            return node.at("simpleText").get<std::string>();
        }

        if (node.contains("runs") && node.at("runs").is_array()) {
            std::string text;
            for (const auto& run : node.at("runs")) {
                const std::string part = get_string(run, "text");
                if (!part.empty()) {
                    text += part;
                }
            }
            return text;
        }
    }

    return {};
}

std::string to_lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return value;
}

bool contains_case_insensitive(const std::string& haystack, const std::string& needle) {
    return to_lower(haystack).find(to_lower(needle)) != std::string::npos;
}

std::string url_encode(const std::string& input) {
    std::ostringstream out;
    out << std::uppercase << std::hex << std::setfill('0');
    for (unsigned char ch : input) {
        if (std::isalnum(ch) || ch == '-' || ch == '_' || ch == '.' || ch == '~') {
            out << static_cast<char>(ch);
        } else if (ch == ' ') {
            out << "%20";
        } else {
            out << '%' << std::setw(2) << static_cast<int>(ch);
        }
    }
    return out.str();
}

int parse_duration_seconds(const std::string& duration_text) {
    if (duration_text.empty()) {
        return -1;
    }

    int total = 0;
    int current = 0;
    int parts = 0;
    for (char ch : duration_text) {
        if (ch == ':') {
            total = total * 60 + current;
            current = 0;
            parts++;
            continue;
        }

        if (!std::isdigit(static_cast<unsigned char>(ch))) {
            return -1;
        }

        current = current * 10 + (ch - '0');
    }

    if (parts == 0 && current == 0) {
        return -1;
    }

    return total * 60 + current;
}

std::string get_thumbnail_url(const json& renderer) {
    if (!renderer.is_object()) {
        return {};
    }

    const auto thumbnail_it = renderer.find("thumbnail");
    if (thumbnail_it == renderer.end() || !thumbnail_it->is_object()) {
        return {};
    }

    const auto thumbs_it = thumbnail_it->find("thumbnails");
    if (thumbs_it == thumbnail_it->end() || !thumbs_it->is_array() || thumbs_it->empty()) {
        return {};
    }

    const auto& last = thumbs_it->back();
    return get_string(last, "url");
}

std::string get_channel_url(const json& text_node) {
    if (!text_node.is_object() || !text_node.contains("runs") || !text_node.at("runs").is_array()) {
        return {};
    }

    for (const auto& run : text_node.at("runs")) {
        if (!run.is_object() || !run.contains("navigationEndpoint")) {
            continue;
        }

        const auto& endpoint = run.at("navigationEndpoint");
        if (!endpoint.is_object()) {
            continue;
        }

        if (endpoint.contains("browseEndpoint") && endpoint.at("browseEndpoint").is_object()) {
            const auto& browse = endpoint.at("browseEndpoint");
            const std::string canonical = get_string(browse, "canonicalBaseUrl");
            if (!canonical.empty()) {
                return "https://www.youtube.com" + canonical;
            }

            const std::string browse_id = get_string(browse, "browseId");
            if (!browse_id.empty()) {
                return "https://www.youtube.com/channel/" + browse_id;
            }
        }

        if (endpoint.contains("commandMetadata") && endpoint.at("commandMetadata").is_object()) {
            const auto& metadata = endpoint.at("commandMetadata");
            if (metadata.contains("webCommandMetadata") && metadata.at("webCommandMetadata").is_object()) {
                const std::string url = get_string(metadata.at("webCommandMetadata"), "url");
                if (!url.empty() && url[0] == '/') {
                    return "https://www.youtube.com" + url;
                }
            }
        }
    }

    return {};
}

std::string get_channel_id(const json& text_node) {
    if (!text_node.is_object() || !text_node.contains("runs") || !text_node.at("runs").is_array()) {
        return {};
    }

    for (const auto& run : text_node.at("runs")) {
        if (!run.is_object() || !run.contains("navigationEndpoint")) {
            continue;
        }

        const auto& endpoint = run.at("navigationEndpoint");
        if (!endpoint.is_object() || !endpoint.contains("browseEndpoint")
            || !endpoint.at("browseEndpoint").is_object()) {
            continue;
        }

        const std::string browse_id = get_string(endpoint.at("browseEndpoint"), "browseId");
        if (!browse_id.empty()) {
            return browse_id;
        }
    }

    return {};
}

std::string get_thumbnail_url_from_node(const json& thumbnail_node) {
    if (!thumbnail_node.is_object()) {
        return {};
    }

    const auto thumbs_it = thumbnail_node.find("thumbnails");
    if (thumbs_it == thumbnail_node.end() || !thumbs_it->is_array() || thumbs_it->empty()) {
        return {};
    }

    const auto& last = thumbs_it->back();
    return get_string(last, "url");
}

std::string get_thumbnail_url_from_sources(const json& image_node) {
    if (!image_node.is_object()) {
        return {};
    }

    const auto sources_it = image_node.find("sources");
    if (sources_it == image_node.end() || !sources_it->is_array() || sources_it->empty()) {
        return {};
    }

    const auto& last = sources_it->back();
    return get_string(last, "url");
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
            return url.substr(value_start, value_end == std::string::npos ? std::string::npos
                                                                          : value_end - value_start);
        }

        search_from = pos + 1;
    }
}

std::optional<std::string> extract_video_id_from_url(const std::string& url) {
    if (const auto value = find_query_value(url, "v")) {
        return value;
    }

    for (const char* marker : {"/watch/", "/shorts/", "/live/", "/embed/", "youtu.be/"}) {
        const size_t pos = url.find(marker);
        if (pos == std::string::npos) {
            continue;
        }

        const size_t value_start = pos + std::char_traits<char>::length(marker);
        const size_t value_end = url.find_first_of("/?#", value_start);
        if (value_start < url.size()) {
            return url.substr(
                value_start,
                value_end == std::string::npos ? std::string::npos : value_end - value_start);
        }
    }

    return std::nullopt;
}

std::optional<std::string> extract_playlist_id_from_url(const std::string& url) {
    if (const auto value = find_query_value(url, "list"); value.has_value() && !value->empty()) {
        return value;
    }

    return std::nullopt;
}

std::string extract_channel_id_from_url(const std::string& channel_url) {
    const std::string marker = "/channel/";
    const size_t pos = channel_url.find(marker);
    if (pos == std::string::npos) {
        return {};
    }

    const size_t value_start = pos + marker.size();
    const size_t value_end = channel_url.find_first_of("/?#", value_start);
    return channel_url.substr(
        value_start,
        value_end == std::string::npos ? std::string::npos : value_end - value_start);
}

std::string absolutize_youtube_url(const std::string& url) {
    if (url.empty()) {
        return {};
    }

    if (url.rfind("http://", 0) == 0 || url.rfind("https://", 0) == 0) {
        return url;
    }

    if (url[0] == '/') {
        return "https://www.youtube.com" + url;
    }

    return url;
}

std::string get_command_url(const json& command_node) {
    if (!command_node.is_object()) {
        return {};
    }

    if (command_node.contains("commandMetadata") && command_node.at("commandMetadata").is_object()) {
        const auto& metadata = command_node.at("commandMetadata");
        if (metadata.contains("webCommandMetadata") && metadata.at("webCommandMetadata").is_object()) {
            return absolutize_youtube_url(get_string(metadata.at("webCommandMetadata"), "url"));
        }
    }

    if (command_node.contains("innertubeCommand") && command_node.at("innertubeCommand").is_object()) {
        return get_command_url(command_node.at("innertubeCommand"));
    }

    return {};
}

std::string format_duration_text_from_seconds(const std::string& raw_seconds) {
    if (raw_seconds.empty()) {
        return {};
    }

    int total = 0;
    try {
        total = std::stoi(raw_seconds);
    } catch (...) {
        return {};
    }

    const int hours = total / 3600;
    const int minutes = (total % 3600) / 60;
    const int seconds = total % 60;

    std::ostringstream stream;
    if (hours > 0) {
        stream << hours << ':';
        if (minutes < 10) {
            stream << '0';
        }
    }
    stream << minutes << ':';
    if (seconds < 10) {
        stream << '0';
    }
    stream << seconds;
    return stream.str();
}

std::string format_view_count_text(const std::string& raw_views) {
    if (raw_views.empty()) {
        return {};
    }
    return raw_views + newpipe::ui(" views");
}

void append_utf8(std::string& out, uint32_t codepoint) {
    if (codepoint == 0 || codepoint > 0x10FFFFU) {
        return;
    }
    if (codepoint < 0x80U) {
        out.push_back(static_cast<char>(codepoint));
    } else if (codepoint < 0x800U) {
        out.push_back(static_cast<char>(0xC0U | (codepoint >> 6U)));
        out.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
    } else if (codepoint < 0x10000U) {
        out.push_back(static_cast<char>(0xE0U | (codepoint >> 12U)));
        out.push_back(static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
    } else {
        out.push_back(static_cast<char>(0xF0U | (codepoint >> 18U)));
        out.push_back(static_cast<char>(0x80U | ((codepoint >> 12U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | ((codepoint >> 6U) & 0x3FU)));
        out.push_back(static_cast<char>(0x80U | (codepoint & 0x3FU)));
    }
}

std::string decode_xml_entities(const std::string& text) {
    std::string out;
    out.reserve(text.size());

    size_t i = 0;
    while (i < text.size()) {
        if (text[i] == '&') {
            const size_t semi = text.find(';', i + 1);
            if (semi != std::string::npos && semi - i <= 12) {
                const std::string entity = text.substr(i + 1, semi - i - 1);
                if (entity == "quot") {
                    out.push_back('"');
                    i = semi + 1;
                    continue;
                }
                if (entity == "apos") {
                    out.push_back('\'');
                    i = semi + 1;
                    continue;
                }
                if (entity == "lt") {
                    out.push_back('<');
                    i = semi + 1;
                    continue;
                }
                if (entity == "gt") {
                    out.push_back('>');
                    i = semi + 1;
                    continue;
                }
                if (entity == "amp") {
                    out.push_back('&');
                    i = semi + 1;
                    continue;
                }
                if (!entity.empty() && entity[0] == '#') {
                    try {
                        uint32_t cp = 0;
                        if (entity.size() > 2 && (entity[1] == 'x' || entity[1] == 'X')) {
                            cp = static_cast<uint32_t>(std::stoul(entity.substr(2), nullptr, 16));
                        } else if (entity.size() > 1) {
                            cp = static_cast<uint32_t>(std::stoul(entity.substr(1), nullptr, 10));
                        }
                        if (cp > 0 && cp <= 0x10FFFFU) {
                            append_utf8(out, cp);
                            i = semi + 1;
                            continue;
                        }
                    } catch (...) {
                    }
                }
            }
        }
        out.push_back(text[i]);
        ++i;
    }

    return out;
}

std::string extract_xml_tag(const std::string& xml, const std::string& tag) {
    const std::string open_tag = "<" + tag + ">";
    const std::string close_tag = "</" + tag + ">";
    const size_t start = xml.find(open_tag);
    if (start == std::string::npos) {
        return {};
    }
    const size_t value_start = start + open_tag.size();
    const size_t end = xml.find(close_tag, value_start);
    if (end == std::string::npos) {
        return {};
    }
    return decode_xml_entities(xml.substr(value_start, end - value_start));
}

std::string extract_xml_attribute(
    const std::string& xml,
    const std::string& tag_start,
    const std::string& attribute) {
    const size_t start = xml.find(tag_start);
    if (start == std::string::npos) {
        return {};
    }

    const std::string pattern = attribute + "=\"";
    const size_t attr_start = xml.find(pattern, start);
    if (attr_start == std::string::npos) {
        return {};
    }
    const size_t value_start = attr_start + pattern.size();
    const size_t value_end = xml.find('"', value_start);
    if (value_end == std::string::npos) {
        return {};
    }
    return decode_xml_entities(xml.substr(value_start, value_end - value_start));
}

bool is_live_text_label(const std::string& text) {
    if (text.empty()) {
        return false;
    }
    const std::string lower = to_lower(text);
    return lower == "live"
        || lower.find("live") != std::string::npos
        || lower.find("dal vivo") != std::string::npos
        || lower.find("en direct") != std::string::npos
        || lower.find("en directo") != std::string::npos
        || lower.find("ao vivo") != std::string::npos
        || text.find("\xEC\x8B\xA4\xEC\x8B\x9C\xEA\xB0\x84") != std::string::npos
        || text.find("\xEC\x9E\xAC\xEC\x83\x9D \xEC\xA4\x91") != std::string::npos;
}

bool is_live_renderer(const json& renderer) {
    const auto check_badge_list = [](const json& badge_list) {
        if (!badge_list.is_array()) {
            return false;
        }

        for (const auto& badge : badge_list) {
            if (!badge.is_object()) {
                continue;
            }

            if (badge.contains("metadataBadgeRenderer") && badge.at("metadataBadgeRenderer").is_object()) {
                const auto& mbr = badge.at("metadataBadgeRenderer");
                const std::string style = get_string(mbr, "style");
                if (style.find("LIVE") != std::string::npos) {
                    return true;
                }
                if (is_live_text_label(get_string(mbr, "label"))) {
                    return true;
                }
            }
            if (badge.contains("thumbnailOverlayTimeStatusRenderer")
                && badge.at("thumbnailOverlayTimeStatusRenderer").is_object()) {
                const auto& overlay = badge.at("thumbnailOverlayTimeStatusRenderer");
                const std::string style = get_string(overlay, "style");
                if (style == "LIVE" || style.find("LIVE") != std::string::npos) {
                    return true;
                }
                if (is_live_text_label(get_text(overlay.value("text", json::object())))) {
                    return true;
                }
            }
            if (badge.contains("badgeRenderer") && badge.at("badgeRenderer").is_object()) {
                const auto& br = badge.at("badgeRenderer");
                if (get_string(br, "style").find("LIVE") != std::string::npos
                    || is_live_text_label(get_string(br, "label"))) {
                    return true;
                }
            }
            if (badge.contains("thumbnailOverlayNowPlayingRenderer")) {
                return true;
            }
        }

        return false;
    };

    return check_badge_list(renderer.value("badges", json::array()))
        || check_badge_list(renderer.value("thumbnailOverlays", json::array()));
}

void inspect_lockup_thumbnail_overlays(
    const json& content_image,
    std::string& duration_text,
    bool& is_live) {
    const auto thumbnail_view = content_image.value("thumbnailViewModel", json::object());
    for (const auto& overlay : thumbnail_view.value("overlays", json::array())) {
        if (!overlay.is_object()) {
            continue;
        }
        const auto inspect_badges = [&](const json& badges) {
            if (!badges.is_array()) {
                return;
            }
            for (const auto& badge : badges) {
                const auto vm = badge.value("thumbnailBadgeViewModel", json::object());
                const std::string style = get_string(vm, "badgeStyle");
                if (style.find("LIVE") != std::string::npos) {
                    is_live = true;
                }
                const std::string text = get_text(vm.value("text", json::object()));
                if (!text.empty() && duration_text.empty()) {
                    duration_text = text;
                }
            }
        };
        if (overlay.contains("thumbnailBottomOverlayViewModel")) {
            inspect_badges(overlay.at("thumbnailBottomOverlayViewModel").value("badges", json::array()));
        }
        if (overlay.contains("thumbnailOverlayBadgeViewModel")) {
            inspect_badges(overlay.at("thumbnailOverlayBadgeViewModel").value("thumbnailBadges", json::array()));
        }
    }
}

void parse_lockup_metadata_rows(
    const json& metadata_rows,
    std::string& channel_name,
    std::string& view_count_text,
    std::string& published_text) {
    if (!metadata_rows.is_array()) {
        return;
    }

    if (metadata_rows.size() >= 1) {
        const auto& row = metadata_rows.at(0);
        for (const auto& part : row.value("metadataParts", json::array())) {
            const std::string text = get_text(part.value("text", json::object()));
            if (!text.empty()) {
                channel_name = text;
                break;
            }
        }
    }

    if (metadata_rows.size() >= 2) {
        const auto& row = metadata_rows.at(1);
        std::vector<std::string> parts;
        for (const auto& part : row.value("metadataParts", json::array())) {
            const std::string text = get_text(part.value("text", json::object()));
            if (!text.empty()) {
                parts.push_back(text);
            }
        }

        if (!parts.empty()) {
            view_count_text = parts.front();
        }
        if (parts.size() >= 2) {
            published_text = parts.back();
        }
    }
}

void extract_feedback_tokens(const json& node, StreamItem& item) {
    if (!node.is_object()) {
        return;
    }

    auto assign_token = [&](const std::string& token, const std::string& icon_type, const std::string& label_text) {
        if (token.empty()) {
            return;
        }
        const std::string icon_lower = to_lower(icon_type);
        const std::string text_lower = to_lower(label_text);
        const bool is_dont_recommend =
            icon_lower.find("block") != std::string::npos
            || icon_lower.find("do_not_disturb") != std::string::npos
            || icon_lower.find("not_recommend") != std::string::npos
            || text_lower.find("recommend") != std::string::npos
            || text_lower.find("consigliare") != std::string::npos
            || text_lower.find("channel") != std::string::npos
            || text_lower.find("canale") != std::string::npos;
        const bool is_not_interested =
            icon_lower.find("not_interested") != std::string::npos
            || icon_lower.find("remove") != std::string::npos
            || text_lower.find("not interested") != std::string::npos
            || text_lower.find("non mi interessa") != std::string::npos;

        if (is_dont_recommend && item.feedback_dont_recommend_token.empty()) {
            item.feedback_dont_recommend_token = token;
        } else if (is_not_interested && item.feedback_not_interested_token.empty()) {
            item.feedback_not_interested_token = token;
        } else if (item.feedback_not_interested_token.empty()) {
            item.feedback_not_interested_token = token;
        } else if (item.feedback_dont_recommend_token.empty() && token != item.feedback_not_interested_token) {
            item.feedback_dont_recommend_token = token;
        }
    };

    const auto inspect_menu_items = [&](const json& items) {
        if (!items.is_array()) {
            return;
        }
        for (const auto& entry : items) {
            if (!entry.is_object()) {
                continue;
            }
            if (entry.contains("menuServiceItemRenderer") && entry.at("menuServiceItemRenderer").is_object()) {
                const auto& r = entry.at("menuServiceItemRenderer");
                const std::string token = get_string(
                    r.value("serviceEndpoint", json::object()).value("feedbackEndpoint", json::object()),
                    "feedbackToken");
                const std::string icon = get_string(r.value("icon", json::object()), "iconType");
                const std::string label = get_text(r.value("text", json::object()));
                assign_token(token, icon, label);
            }
            if (entry.contains("listItemViewModel") && entry.at("listItemViewModel").is_object()) {
                const auto& vm = entry.at("listItemViewModel");
                const std::string token = get_string(
                    vm.value("rendererContext", json::object())
                        .value("commandContext", json::object())
                        .value("onTap", json::object())
                        .value("innertubeCommand", json::object())
                        .value("feedbackEndpoint", json::object()),
                    "feedbackToken");
                const std::string label = get_text(vm.value("title", json::object()));
                assign_token(token, {}, label);
            }
        }
    };

    if (node.contains("menu") && node.at("menu").is_object()) {
        inspect_menu_items(node.at("menu").value("menuRenderer", json::object()).value("items", json::array()));
    }
    if (node.contains("overflowMenu") && node.at("overflowMenu").is_object()) {
        inspect_menu_items(node.at("overflowMenu").value("menuRenderer", json::object()).value("items", json::array()));
    }
}

std::string serialize_home_feed_snapshot(const HomeFeed& feed) {
    json items_json = json::array();
    for (const auto& it : feed.items) {
        items_json.push_back({
            {"id", it.id},
            {"url", it.url},
            {"title", it.title},
            {"channel_name", it.channel_name},
            {"channel_url", it.channel_url},
            {"channel_id", it.channel_id},
            {"thumbnail_url", it.thumbnail_url},
            {"duration_text", it.duration_text},
            {"view_count_text", it.view_count_text},
            {"published_text", it.published_text},
            {"feedback_not_interested_token", it.feedback_not_interested_token},
            {"feedback_dont_recommend_token", it.feedback_dont_recommend_token},
            {"is_live", it.is_live},
        });
    }
    json root = {
        {"kiosk_id", feed.kiosk.id},
        {"kiosk_title", feed.kiosk.title},
        {"continuation_token", feed.continuation_token},
        {"items", std::move(items_json)},
    };
    return root.dump();
}

std::optional<HomeFeed> deserialize_home_feed_snapshot(const std::string& raw) {
    const json root = json::parse(raw, nullptr, false);
    if (root.is_discarded() || !root.is_object() || !root.contains("items") || !root.at("items").is_array()) {
        return std::nullopt;
    }
    HomeFeed feed;
    feed.kiosk.id = get_string(root, "kiosk_id");
    feed.kiosk.title = get_string(root, "kiosk_title");
    feed.continuation_token = get_string(root, "continuation_token");
    for (const auto& entry : root.at("items")) {
        if (!entry.is_object()) continue;
        StreamItem item;
        item.id = get_string(entry, "id");
        item.url = get_string(entry, "url");
        item.title = get_string(entry, "title");
        item.channel_name = get_string(entry, "channel_name");
        item.channel_url = get_string(entry, "channel_url");
        item.channel_id = get_string(entry, "channel_id");
        item.thumbnail_url = get_string(entry, "thumbnail_url");
        item.duration_text = get_string(entry, "duration_text");
        item.view_count_text = get_string(entry, "view_count_text");
        item.published_text = get_string(entry, "published_text");
        item.feedback_not_interested_token = get_string(entry, "feedback_not_interested_token");
        item.feedback_dont_recommend_token = get_string(entry, "feedback_dont_recommend_token");
        item.is_live = entry.value("is_live", false);
        if (!item.id.empty() && !item.title.empty()) {
            feed.items.push_back(std::move(item));
        }
    }
    if (feed.items.empty()) {
        return std::nullopt;
    }
    return feed;
}

std::string base64_encode_bytes(const std::vector<uint8_t>& bytes) {
    static constexpr char kAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    std::string out;
    out.reserve(((bytes.size() + 2) / 3) * 4);
    size_t i = 0;
    while (i + 2 < bytes.size()) {
        const uint32_t n = (static_cast<uint32_t>(bytes[i]) << 16U)
            | (static_cast<uint32_t>(bytes[i + 1]) << 8U)
            | static_cast<uint32_t>(bytes[i + 2]);
        out.push_back(kAlphabet[(n >> 18U) & 0x3FU]);
        out.push_back(kAlphabet[(n >> 12U) & 0x3FU]);
        out.push_back(kAlphabet[(n >> 6U) & 0x3FU]);
        out.push_back(kAlphabet[n & 0x3FU]);
        i += 3;
    }
    if (i < bytes.size()) {
        uint32_t n = static_cast<uint32_t>(bytes[i]) << 16U;
        if (i + 1 < bytes.size()) {
            n |= static_cast<uint32_t>(bytes[i + 1]) << 8U;
        }
        out.push_back(kAlphabet[(n >> 18U) & 0x3FU]);
        out.push_back(kAlphabet[(n >> 12U) & 0x3FU]);
        out.push_back((i + 1 < bytes.size()) ? kAlphabet[(n >> 6U) & 0x3FU] : '=');
        out.push_back('=');
    }
    return out;
}

void pb_write_varint(std::vector<uint8_t>& buf, uint64_t val) {
    while (val >= 0x80ULL) {
        buf.push_back(static_cast<uint8_t>((val & 0x7FULL) | 0x80ULL));
        val >>= 7U;
    }
    buf.push_back(static_cast<uint8_t>(val));
}

void pb_write_field_varint(std::vector<uint8_t>& buf, uint32_t field_number, uint64_t val) {
    pb_write_varint(buf, (static_cast<uint64_t>(field_number) << 3U) | 0ULL);
    pb_write_varint(buf, val);
}

void pb_write_field_bytes(std::vector<uint8_t>& buf, uint32_t field_number, const std::vector<uint8_t>& payload) {
    pb_write_varint(buf, (static_cast<uint64_t>(field_number) << 3U) | 2ULL);
    pb_write_varint(buf, payload.size());
    buf.insert(buf.end(), payload.begin(), payload.end());
}

std::string get_chat_message_text(const json& node) {
    if (!node.is_object()) {
        return get_text(node);
    }
    if (node.contains("runs") && node.at("runs").is_array()) {
        std::string out;
        for (const auto& run : node.at("runs")) {
            if (!run.is_object()) continue;
            const std::string text = get_string(run, "text");
            if (!text.empty()) {
                out += text;
            } else if (run.contains("emoji") && run.at("emoji").is_object()) {
                const auto& emoji = run.at("emoji");
                const auto shortcuts = emoji.value("shortcuts", json::array());
                if (shortcuts.is_array() && !shortcuts.empty() && shortcuts.front().is_string()) {
                    out += shortcuts.front().get<std::string>();
                } else {
                    const std::string emoji_id = get_string(emoji, "emojiId");
                    if (!emoji_id.empty()) {
                        out += emoji_id;
                    }
                }
            }
        }
        return out;
    }
    return get_text(node);
}

void extract_next_metadata(const json& root, StreamDetail& detail) {
    std::vector<ChapterMarker> structured_chapters;
    bool saw_liked = false;
    bool saw_subscribed = false;

    const auto walk = [&](const auto& self, const json& node) -> void {
        if (node.is_object()) {
            if (node.contains("chapterRenderer") && node.at("chapterRenderer").is_object()) {
                const auto& ch = node.at("chapterRenderer");
                const std::string title = get_text(ch.value("title", json::object()));
                double start_sec = -1.0;
                if (ch.contains("timeRangeStartMillis") && ch.at("timeRangeStartMillis").is_number()) {
                    start_sec = ch.at("timeRangeStartMillis").get<double>() / 1000.0;
                } else if (ch.contains("timeRangeStartMillis") && ch.at("timeRangeStartMillis").is_string()) {
                    try {
                        start_sec = std::stod(ch.at("timeRangeStartMillis").get<std::string>()) / 1000.0;
                    } catch (...) {
                    }
                }
                if (!title.empty() && start_sec >= 0.0) {
                    structured_chapters.push_back(ChapterMarker{title, start_sec});
                }
            }
            if (node.contains("macroMarkersListItemRenderer") && node.at("macroMarkersListItemRenderer").is_object()) {
                const auto& m = node.at("macroMarkersListItemRenderer");
                const std::string title = get_text(m.value("title", json::object()));
                const auto watch_ep = m.value("onTap", json::object()).value("watchEndpoint", json::object());
                double start_sec = -1.0;
                if (watch_ep.contains("startTimeSeconds") && watch_ep.at("startTimeSeconds").is_number()) {
                    start_sec = watch_ep.at("startTimeSeconds").get<double>();
                } else {
                    const std::string time_desc = get_text(m.value("timeDescription", json::object()));
                    const int sec = parse_duration_seconds(time_desc);
                    if (sec >= 0) start_sec = static_cast<double>(sec);
                }
                if (!title.empty() && start_sec >= 0.0) {
                    structured_chapters.push_back(ChapterMarker{title, start_sec});
                }
            }

            if (!saw_liked && node.contains("segmentedLikeDislikeButtonViewModel")
                && node.at("segmentedLikeDislikeButtonViewModel").is_object()) {
                const auto& vm = node.at("segmentedLikeDislikeButtonViewModel");
                const auto& toggle = vm.value("likeButtonViewModel", json::object())
                                         .value("likeButtonViewModel", json::object())
                                         .value("toggleButtonViewModel", json::object())
                                         .value("toggleButtonViewModel", json::object());
                if (toggle.contains("isToggled") && toggle.at("isToggled").is_boolean()) {
                    detail.is_liked = toggle.at("isToggled").get<bool>();
                    saw_liked = true;
                }
            }
            if (!saw_liked && node.contains("likeStatus") && node.at("likeStatus").is_string()) {
                detail.is_liked = (node.at("likeStatus").get<std::string>() == "LIKE");
                saw_liked = true;
            }
            if (!saw_liked && node.contains("segmentedLikeDislikeButtonRenderer")
                && node.at("segmentedLikeDislikeButtonRenderer").is_object()) {
                const auto& toggle = node.at("segmentedLikeDislikeButtonRenderer")
                                         .value("likeButton", json::object())
                                         .value("toggleButtonRenderer", json::object());
                if (toggle.contains("isToggled") && toggle.at("isToggled").is_boolean()) {
                    detail.is_liked = toggle.at("isToggled").get<bool>();
                    saw_liked = true;
                }
            }
            if (!saw_liked && node.contains("toggleButtonRenderer")
                && node.at("toggleButtonRenderer").is_object()) {
                const auto& toggle = node.at("toggleButtonRenderer");
                const std::string icon_type = get_string(toggle.value("defaultIcon", json::object()), "iconType");
                const bool is_like_btn = (icon_type == "LIKE" || icon_type == "LIKE_FILLED")
                    || toggle.value("defaultServiceEndpoint", json::object()).contains("likeEndpoint")
                    || toggle.value("toggledServiceEndpoint", json::object()).contains("likeEndpoint");
                if (is_like_btn && toggle.contains("isToggled") && toggle.at("isToggled").is_boolean()) {
                    detail.is_liked = toggle.at("isToggled").get<bool>();
                    saw_liked = true;
                }
            }

            if (node.contains("subscribeButtonRenderer")
                && node.at("subscribeButtonRenderer").is_object()) {
                const auto& sub = node.at("subscribeButtonRenderer");
                if (!saw_subscribed && sub.contains("subscribed") && sub.at("subscribed").is_boolean()) {
                    detail.is_subscribed = sub.at("subscribed").get<bool>();
                    saw_subscribed = true;
                }
                if (detail.channel_id.empty()) {
                    const std::string cid = get_string(sub, "channelId");
                    if (!cid.empty()) {
                        detail.channel_id = cid;
                        detail.item.channel_id = cid;
                    }
                }
            }
            if (node.contains("subscribeButtonViewModel")
                && node.at("subscribeButtonViewModel").is_object()) {
                const auto& sub = node.at("subscribeButtonViewModel");
                if (!saw_subscribed && sub.contains("subscribeButtonContent") && sub.at("subscribeButtonContent").is_object()
                    && sub.at("subscribeButtonContent").contains("subscribed")
                    && sub.at("subscribeButtonContent").at("subscribed").is_boolean()) {
                    detail.is_subscribed = sub.at("subscribeButtonContent").at("subscribed").get<bool>();
                    saw_subscribed = true;
                }
                if (detail.channel_id.empty()) {
                    const std::string cid = get_string(sub, "channelId");
                    if (!cid.empty()) {
                        detail.channel_id = cid;
                        detail.item.channel_id = cid;
                    }
                }
            }
            if (!saw_subscribed && node.contains("subscriptionStateEntity")
                && node.at("subscriptionStateEntity").is_object()
                && node.at("subscriptionStateEntity").contains("subscribed")
                && node.at("subscriptionStateEntity").at("subscribed").is_boolean()) {
                detail.is_subscribed = node.at("subscriptionStateEntity").at("subscribed").get<bool>();
                saw_subscribed = true;
            }
            if (node.contains("videoOwnerRenderer") && node.at("videoOwnerRenderer").is_object()) {
                const auto& owner = node.at("videoOwnerRenderer");
                if (detail.channel_subscriber_count_text.empty()) {
                    detail.channel_subscriber_count_text = get_text(owner.value("subscriberCountText", json::object()));
                }
                if (detail.channel_id.empty()) {
                    std::string cid = get_string(
                        owner.value("navigationEndpoint", json::object()).value("browseEndpoint", json::object()),
                        "browseId");
                    if (cid.empty()) {
                        cid = get_channel_id(owner.value("title", json::object()));
                    }
                    if (!cid.empty()) {
                        detail.channel_id = cid;
                        detail.item.channel_id = cid;
                    }
                }
            }

            for (const auto& entry : node.items()) {
                self(self, entry.value());
            }
            return;
        }
        if (node.is_array()) {
            for (const auto& child : node) {
                self(self, child);
            }
        }
    };
    walk(walk, root);

    if (!structured_chapters.empty()) {
        std::stable_sort(structured_chapters.begin(), structured_chapters.end(),
                         [](const ChapterMarker& a, const ChapterMarker& b) {
                             return a.start_seconds < b.start_seconds;
                         });
        std::vector<ChapterMarker> deduped;
        for (auto& ch : structured_chapters) {
            if (deduped.empty() || ch.start_seconds > deduped.back().start_seconds + 0.5) {
                deduped.push_back(std::move(ch));
            }
        }
        if (!deduped.empty()) {
            detail.chapters = std::move(deduped);
        }
    }
}

std::optional<StreamItem> parse_lockup_stream_item(const json& lockup, bool allow_short_videos) {
    if (!lockup.is_object()) {
        return std::nullopt;
    }

    const std::string content_id = get_string(lockup, "contentId");
    if (content_id.empty()) {
        return std::nullopt;
    }

    const std::string content_type = get_string(lockup, "contentType");
    if (!content_type.empty() && !contains_case_insensitive(content_type, "video")) {
        return std::nullopt;
    }

    StreamItem item;
    item.id = content_id;

    const auto command = lockup.value("rendererContext", json::object())
                             .value("commandContext", json::object())
                             .value("onTap", json::object())
                             .value("innertubeCommand", json::object());
    item.url = get_command_url(command);
    if (item.url.empty()) {
        item.url = "https://www.youtube.com/watch?v=" + item.id;
    }
    if (!allow_short_videos && item.url.find("/shorts/") != std::string::npos) {
        return std::nullopt;
    }

    const auto metadata = lockup.value("metadata", json::object()).value("lockupMetadataViewModel", json::object());
    item.title = get_text(metadata.value("title", json::object()));

    parse_lockup_metadata_rows(
        metadata.value("metadata", json::object())
            .value("contentMetadataViewModel", json::object())
            .value("metadataRows", json::array()),
        item.channel_name,
        item.view_count_text,
        item.published_text);

    const auto avatar_command = metadata.value("image", json::object())
                                    .value("decoratedAvatarViewModel", json::object())
                                    .value("rendererContext", json::object())
                                    .value("commandContext", json::object())
                                    .value("onTap", json::object())
                                    .value("innertubeCommand", json::object());
    item.channel_url = get_command_url(avatar_command);
    item.channel_id =
        get_string(avatar_command.value("browseEndpoint", json::object()), "browseId");

    const auto content_image = lockup.value("contentImage", json::object());
    item.thumbnail_url = get_thumbnail_url_from_sources(
        content_image.value("thumbnailViewModel", json::object()).value("image", json::object()));
    bool badge_is_live = false;
    inspect_lockup_thumbnail_overlays(content_image, item.duration_text, badge_is_live);
    // Also check avatar live ring on lockup
    const auto live_ring = metadata.value("image", json::object())
                               .value("decoratedAvatarViewModel", json::object())
                               .value("liveBadge", json::object());
    if (!live_ring.empty()) {
        badge_is_live = true;
    }

    item.is_live = badge_is_live || is_live_text_label(item.duration_text);
    if (item.is_live) {
        item.duration_text.clear();
    }

    if (item.title.empty()) {
        return std::nullopt;
    }

    extract_feedback_tokens(lockup, item);
    if (item.feedback_not_interested_token.empty() && item.feedback_dont_recommend_token.empty()) {
        extract_feedback_tokens(metadata, item);
    }

    const int duration_seconds = parse_duration_seconds(item.duration_text);
    if (!allow_short_videos && !item.is_live && duration_seconds > 0 && duration_seconds < 120) {
        return std::nullopt;
    }

    return item;
}

std::optional<StreamItem> parse_stream_item(const json& renderer, bool allow_short_videos) {
    if (!renderer.is_object()) {
        return std::nullopt;
    }

    StreamItem item;
    item.id = get_string(renderer, "videoId");
    if (item.id.empty()) {
        return std::nullopt;
    }

    item.url = "https://www.youtube.com/watch?v=" + item.id;
    item.title = get_text(renderer.value("title", json::object()));
    item.channel_name = get_text(renderer.value("longBylineText", json::object()));
    if (item.channel_name.empty()) {
        item.channel_name = get_text(renderer.value("shortBylineText", json::object()));
    }
    if (item.channel_name.empty()) {
        item.channel_name = get_text(renderer.value("ownerText", json::object()));
    }
    item.channel_id = get_channel_id(renderer.value("longBylineText", json::object()));
    if (item.channel_id.empty()) {
        item.channel_id = get_channel_id(renderer.value("shortBylineText", json::object()));
    }
    if (item.channel_id.empty()) {
        item.channel_id = get_channel_id(renderer.value("ownerText", json::object()));
    }
    item.channel_url = get_channel_url(renderer.value("longBylineText", json::object()));
    if (item.channel_url.empty()) {
        item.channel_url = get_channel_url(renderer.value("shortBylineText", json::object()));
    }
    if (item.channel_url.empty()) {
        item.channel_url = get_channel_url(renderer.value("ownerText", json::object()));
    }
    item.thumbnail_url = get_thumbnail_url(renderer);
    item.duration_text = get_text(renderer.value("lengthText", json::object()));
    item.view_count_text = get_text(renderer.value("viewCountText", json::object()));
    if (item.view_count_text.empty()) {
        item.view_count_text = get_text(renderer.value("shortViewCountText", json::object()));
    }
    item.published_text = get_text(renderer.value("publishedTimeText", json::object()));
    item.is_live = is_live_renderer(renderer);
    if (item.is_live) {
        item.duration_text.clear();
    }

    if (item.title.empty()) {
        return std::nullopt;
    }

    extract_feedback_tokens(renderer, item);

    const int duration_seconds = parse_duration_seconds(item.duration_text);
    if (!allow_short_videos && !item.is_live && duration_seconds > 0 && duration_seconds < 120) {
        return std::nullopt;
    }

    return item;
}

std::optional<StreamItem> parse_playlist_stream_item(const json& renderer, bool allow_short_videos) {
    if (!renderer.is_object()) {
        return std::nullopt;
    }

    StreamItem item;
    item.id = get_string(renderer, "videoId");
    if (item.id.empty() || !renderer.value("isPlayable", true)) {
        return std::nullopt;
    }

    item.url = get_command_url(renderer.value("navigationEndpoint", json::object()));
    if (item.url.empty()) {
        item.url = "https://www.youtube.com/watch?v=" + item.id;
    }
    item.title = get_text(renderer.value("title", json::object()));
    item.channel_name = get_text(renderer.value("shortBylineText", json::object()));
    item.channel_id = get_channel_id(renderer.value("shortBylineText", json::object()));
    item.channel_url = get_channel_url(renderer.value("shortBylineText", json::object()));
    item.thumbnail_url = get_thumbnail_url_from_node(renderer.value("thumbnail", json::object()));
    item.duration_text = get_text(renderer.value("lengthText", json::object()));
    if (item.duration_text.empty()) {
        item.duration_text = format_duration_text_from_seconds(get_string(renderer, "lengthSeconds"));
    }
    item.is_live = is_live_renderer(renderer) || item.duration_text.empty();

    if (item.title.empty()) {
        return std::nullopt;
    }

    const int duration_seconds = parse_duration_seconds(item.duration_text);
    if (!allow_short_videos && !item.is_live && duration_seconds > 0 && duration_seconds < 120) {
        return std::nullopt;
    }

    return item;
}

std::optional<StreamItem> parse_tile_stream_item(const json& tile, bool allow_short_videos) {
    if (!tile.is_object()) {
        return std::nullopt;
    }
    const auto select_cmd = tile.value("onSelectCommand", json::object());
    const auto watch_ep = select_cmd.value("watchEndpoint", json::object());
    const std::string video_id = get_string(watch_ep, "videoId");
    if (video_id.empty()) {
        return std::nullopt;
    }

    StreamItem item;
    item.id = video_id;
    item.url = "https://www.youtube.com/watch?v=" + video_id;

    const auto meta = tile.value("metadata", json::object()).value("tileMetadataRenderer", json::object());
    item.title = get_text(meta.value("title", json::object()));

    // Extract channel, views, and published time from TV tileMetadataRenderer lines.
    std::vector<std::string> line_texts;
    for (const auto& line : meta.value("lines", json::array())) {
        const auto lr = line.value("lineRenderer", json::object());
        for (const auto& line_item : lr.value("items", json::array())) {
            const auto lir = line_item.value("lineItemRenderer", json::object());
            const std::string t = get_text(lir.value("text", json::object()));
            if (!t.empty()) {
                line_texts.push_back(t);
            }
        }
    }
    if (!line_texts.empty()) {
        item.channel_name = line_texts[0];
    }
    if (line_texts.size() >= 2) {
        item.view_count_text = line_texts[1];
    }
    if (line_texts.size() >= 3) {
        item.published_text = line_texts[2];
    }

    const auto header = tile.value("header", json::object()).value("tileHeaderRenderer", json::object());
    item.thumbnail_url = get_thumbnail_url_from_node(header.value("thumbnail", json::object()));
    item.is_live = is_live_renderer(header) || is_live_renderer(tile);

    for (const auto& overlay : header.value("thumbnailOverlays", json::array())) {
        if (!overlay.is_object()) continue;
        if (overlay.contains("thumbnailOverlayTimeStatusRenderer")) {
            const auto& ts = overlay.at("thumbnailOverlayTimeStatusRenderer");
            const std::string style = get_string(ts, "style");
            const std::string text = get_text(ts.value("text", json::object()));
            if (style == "LIVE" || style.find("LIVE") != std::string::npos || is_live_text_label(text)) {
                item.is_live = true;
            } else if (!text.empty() && item.duration_text.empty()) {
                item.duration_text = text;
            }
        }
    }

    // Fallback recursive field lookup for variant TV tile layouts.
    if (item.title.empty() || item.thumbnail_url.empty() || item.duration_text.empty()) {
        std::function<void(const json&)> scan = [&](const json& cur) {
            if (cur.is_object()) {
                for (auto it = cur.begin(); it != cur.end(); ++it) {
                    if (it.key() == "title" && item.title.empty()) {
                        item.title = get_text(it.value());
                    } else if (it.key() == "thumbnail" && item.thumbnail_url.empty()) {
                        item.thumbnail_url = get_thumbnail_url_from_node(it.value());
                    } else if (it.key() == "lengthText" && item.duration_text.empty()) {
                        item.duration_text = get_text(it.value());
                    } else if ((it.key() == "longBylineText" || it.key() == "shortBylineText")
                               && item.channel_name.empty()) {
                        item.channel_name = get_text(it.value());
                        item.channel_id = get_channel_id(it.value());
                        item.channel_url = get_channel_url(it.value());
                    } else {
                        scan(it.value());
                    }
                }
            } else if (cur.is_array()) {
                for (const auto& v : cur) {
                    scan(v);
                }
            }
        };
        scan(tile);
    }

    if (item.is_live) {
        item.duration_text.clear();
    }
    if (item.title.empty()) {
        return std::nullopt;
    }

    extract_feedback_tokens(tile, item);

    const int duration_seconds = parse_duration_seconds(item.duration_text);
    if (!allow_short_videos && !item.is_live && duration_seconds > 0 && duration_seconds < 120) {
        return std::nullopt;
    }
    return item;
}

void collect_stream_items(
    const json& node,
    bool allow_short_videos,
    size_t limit,
    std::unordered_set<std::string>& seen_ids,
    std::vector<StreamItem>& out_items) {
    if (out_items.size() >= limit) {
        return;
    }

    if (node.is_object()) {
        if (const auto item = parse_lockup_stream_item(node, allow_short_videos);
            item.has_value() && seen_ids.insert(item->id).second) {
            out_items.push_back(*item);
            if (out_items.size() >= limit) {
                return;
            }
        }

        if (node.contains("tileRenderer") && node["tileRenderer"].is_object()) {
            const auto item = parse_tile_stream_item(node["tileRenderer"], allow_short_videos);
            if (item.has_value() && seen_ids.insert(item->id).second) {
                out_items.push_back(*item);
                if (out_items.size() >= limit) {
                    return;
                }
            }
        }

        for (const char* key : {"compactVideoRenderer", "videoRenderer", "gridVideoRenderer"}) {
            if (node.contains(key)) {
                const auto item = parse_stream_item(node.at(key), allow_short_videos);
                if (item.has_value() && seen_ids.insert(item->id).second) {
                    out_items.push_back(*item);
                    if (out_items.size() >= limit) {
                        return;
                    }
                }
            }
        }

        for (const auto& entry : node.items()) {
            collect_stream_items(entry.value(), allow_short_videos, limit, seen_ids, out_items);
            if (out_items.size() >= limit) {
                return;
            }
        }
        return;
    }

    if (node.is_array()) {
        for (const auto& child : node) {
            collect_stream_items(child, allow_short_videos, limit, seen_ids, out_items);
            if (out_items.size() >= limit) {
                return;
            }
        }
    }
}

void collect_playlist_items(
    const json& node,
    bool allow_short_videos,
    size_t limit,
    std::unordered_set<std::string>& seen_ids,
    std::vector<StreamItem>& out_items) {
    if (out_items.size() >= limit) {
        return;
    }

    if (node.is_object()) {
        if (node.contains("playlistVideoRenderer")) {
            const auto item = parse_playlist_stream_item(node.at("playlistVideoRenderer"), allow_short_videos);
            if (item.has_value() && seen_ids.insert(item->id).second) {
                out_items.push_back(*item);
                if (out_items.size() >= limit) {
                    return;
                }
            }
        }

        for (const auto& entry : node.items()) {
            collect_playlist_items(entry.value(), allow_short_videos, limit, seen_ids, out_items);
            if (out_items.size() >= limit) {
                return;
            }
        }
        return;
    }

    if (node.is_array()) {
        for (const auto& child : node) {
            collect_playlist_items(child, allow_short_videos, limit, seen_ids, out_items);
            if (out_items.size() >= limit) {
                return;
            }
        }
    }
}

void collect_account_playlists(
    const json& node,
    size_t limit,
    std::unordered_set<std::string>& seen_ids,
    std::vector<PlaylistSummary>& out) {
    if (out.size() >= limit) {
        return;
    }

    if (node.is_object()) {
        for (const char* key : {"gridPlaylistRenderer", "playlistRenderer", "compactPlaylistRenderer"}) {
            if (node.contains(key) && node.at(key).is_object()) {
                const auto& r = node.at(key);
                PlaylistSummary summary;
                summary.id = get_string(r, "playlistId");
                summary.title = get_text(r.value("title", json::object()));
                summary.thumbnail_url = get_thumbnail_url_from_node(r.value("thumbnail", json::object()));
                if (summary.thumbnail_url.empty() && r.contains("thumbnails") && r.at("thumbnails").is_array()
                    && !r.at("thumbnails").empty()) {
                    summary.thumbnail_url = get_thumbnail_url_from_node(r.at("thumbnails").front());
                }
                summary.video_count_text = get_text(r.value("videoCountShortText", json::object()));
                if (summary.video_count_text.empty()) {
                    summary.video_count_text = get_text(r.value("videoCountText", json::object()));
                }
                if (!summary.id.empty() && !summary.title.empty() && seen_ids.insert(summary.id).second) {
                    out.push_back(std::move(summary));
                    if (out.size() >= limit) {
                        return;
                    }
                }
            }
        }

        // TVHTML5 tileRenderer playlists (onSelectCommand.browseEndpoint.browseId == "VL...")
        if (node.contains("tileRenderer") && node.at("tileRenderer").is_object()) {
            const auto& tile = node.at("tileRenderer");
            const std::string browse_id = get_string(
                tile.value("onSelectCommand", json::object()).value("browseEndpoint", json::object()),
                "browseId");
            if (browse_id.size() > 2 && browse_id.rfind("VL", 0) == 0) {
                PlaylistSummary summary;
                summary.id = browse_id.substr(2);
                const auto meta = tile.value("metadata", json::object()).value("tileMetadataRenderer", json::object());
                summary.title = get_text(meta.value("title", json::object()));
                const auto header = tile.value("header", json::object()).value("tileHeaderRenderer", json::object());
                summary.thumbnail_url = get_thumbnail_url_from_node(header.value("thumbnail", json::object()));
                for (const auto& line : meta.value("lines", json::array())) {
                    const auto lr = line.value("lineRenderer", json::object());
                    for (const auto& li : lr.value("items", json::array())) {
                        const std::string txt = get_text(li.value("lineItemRenderer", json::object()).value("text", json::object()));
                        if (!txt.empty() && summary.video_count_text.empty()) {
                            summary.video_count_text = txt;
                        }
                    }
                }
                if (!summary.id.empty() && !summary.title.empty() && seen_ids.insert(summary.id).second) {
                    out.push_back(std::move(summary));
                    if (out.size() >= limit) {
                        return;
                    }
                }
            }
        }

        // Modern lockupViewModel playlists
        if (get_string(node, "contentType").find("PLAYLIST") != std::string::npos) {
            const std::string content_id = get_string(node, "contentId");
            if (!content_id.empty()) {
                PlaylistSummary summary;
                summary.id = content_id;
                const auto meta = node.value("metadata", json::object())
                                      .value("lockupMetadataViewModel", json::object());
                summary.title = get_text(meta.value("title", json::object()));
                const auto thumb_model = node.value("contentImage", json::object())
                                             .value("collectionThumbnailViewModel", json::object())
                                             .value("primaryThumbnail", json::object())
                                             .value("thumbnailViewModel", json::object());
                summary.thumbnail_url = get_thumbnail_url_from_sources(thumb_model.value("image", json::object()));
                bool unused_live = false;
                inspect_lockup_thumbnail_overlays(
                    json{{"thumbnailViewModel", thumb_model}},
                    summary.video_count_text,
                    unused_live);
                if (!summary.title.empty() && seen_ids.insert(summary.id).second) {
                    out.push_back(std::move(summary));
                    if (out.size() >= limit) {
                        return;
                    }
                }
            }
        }

        for (const auto& entry : node.items()) {
            collect_account_playlists(entry.value(), limit, seen_ids, out);
            if (out.size() >= limit) {
                return;
            }
        }
        return;
    }

    if (node.is_array()) {
        for (const auto& child : node) {
            collect_account_playlists(child, limit, seen_ids, out);
            if (out.size() >= limit) {
                return;
            }
        }
    }
}

std::string extract_continuation_from_array(const json& continuations, const char* data_key) {
    if (!continuations.is_array()) {
        return {};
    }
    for (const auto& entry : continuations) {
        if (!entry.is_object() || !entry.contains(data_key) || !entry.at(data_key).is_object()) {
            continue;
        }
        const std::string token = get_string(entry.at(data_key), "continuation");
        if (!token.empty()) {
            return token;
        }
    }
    return {};
}

// Extracts pagination continuation token across both WEB and TVHTML5 InnerTube shapes:
// prioritizes top-level sectionList/grid nextContinuationData before falling back
// to inner horizontalList/shelf nextContinuationData and continuationItemRenderer.
std::string feed_next_token(const json& root) {
    std::string primary;
    std::string secondary;

    std::function<void(const json&)> walk = [&](const json& node) {
        if (!primary.empty()) {
            return;
        }
        if (node.is_object()) {
            // Priority 1: top-level sectionList/grid continuations (TVHTML5 & WEB)
            for (const char* container_key : {
                     "sectionListRenderer",
                     "sectionListContinuation",
                     "gridRenderer",
                     "gridContinuation",
                     "itemSectionRenderer",
                     "itemSectionContinuation"}) {
                if (node.contains(container_key) && node.at(container_key).is_object()) {
                    const auto& c = node.at(container_key);
                    if (c.contains("continuations")) {
                        const std::string t =
                            extract_continuation_from_array(c.at("continuations"), "nextContinuationData");
                        if (!t.empty()) {
                            primary = t;
                            return;
                        }
                    }
                }
            }

            // Priority 2: WEB continuationItemRenderer or any nextContinuationData (e.g. horizontalListRenderer)
            if (secondary.empty()) {
                if (node.contains("continuationItemRenderer") && node.at("continuationItemRenderer").is_object()) {
                    const auto& item = node.at("continuationItemRenderer");
                    const auto command = item.value("continuationEndpoint", json::object())
                                             .value("continuationCommand", json::object());
                    const std::string t = get_string(command, "token");
                    if (!t.empty()) {
                        secondary = t;
                    }
                }
                if (secondary.empty() && node.contains("nextContinuationData")
                    && node.at("nextContinuationData").is_object()) {
                    const std::string t = get_string(node.at("nextContinuationData"), "continuation");
                    if (!t.empty()) {
                        secondary = t;
                    }
                }
                if (secondary.empty() && node.contains("continuations")) {
                    const std::string t =
                        extract_continuation_from_array(node.at("continuations"), "nextContinuationData");
                    if (!t.empty()) {
                        secondary = t;
                    }
                }
            }

            for (const auto& entry : node.items()) {
                walk(entry.value());
                if (!primary.empty()) {
                    return;
                }
            }
        } else if (node.is_array()) {
            for (const auto& child : node) {
                walk(child);
                if (!primary.empty()) {
                    return;
                }
            }
        }
    };

    walk(root);
    return !primary.empty() ? primary : secondary;
}

// Extracts TVHTML5/WEB reloadContinuationData token (used for fresh Home refresh).
std::string feed_reload_token(const json& root) {
    std::string token;
    std::function<void(const json&)> walk = [&](const json& node) {
        if (!token.empty()) {
            return;
        }
        if (node.is_object()) {
            if (node.contains("reloadContinuationData") && node.at("reloadContinuationData").is_object()) {
                const std::string t = get_string(node.at("reloadContinuationData"), "continuation");
                if (!t.empty()) {
                    token = t;
                    return;
                }
            }
            if (node.contains("continuations")) {
                const std::string t =
                    extract_continuation_from_array(node.at("continuations"), "reloadContinuationData");
                if (!t.empty()) {
                    token = t;
                    return;
                }
            }
            for (const auto& entry : node.items()) {
                walk(entry.value());
                if (!token.empty()) {
                    return;
                }
            }
        } else if (node.is_array()) {
            for (const auto& child : node) {
                walk(child);
                if (!token.empty()) {
                    return;
                }
            }
        }
    };
    walk(root);
    return token;
}

bool same_leading_items(const std::vector<StreamItem>& a, const std::vector<StreamItem>& b) {
    if (a.empty() || b.empty()) {
        return false;
    }
    const size_t n = std::min<size_t>({a.size(), b.size(), 6});
    for (size_t i = 0; i < n; ++i) {
        if (a[i].id != b[i].id) {
            return false;
        }
    }
    return true;
}

std::optional<std::string> extract_json_assignment(
    const std::string& text,
    const std::string& marker) {
    const size_t marker_pos = text.find(marker);
    if (marker_pos == std::string::npos) {
        return std::nullopt;
    }

    size_t json_start = std::string::npos;
    int depth = 0;
    bool in_string = false;
    bool escaped = false;

    for (size_t i = marker_pos + marker.size(); i < text.size(); i++) {
        const char ch = text[i];
        if (json_start == std::string::npos) {
            if (ch == '{' || ch == '[') {
                json_start = i;
                depth = 1;
            }
            continue;
        }

        if (in_string) {
            if (escaped) {
                escaped = false;
            } else if (ch == '\\') {
                escaped = true;
            } else if (ch == '"') {
                in_string = false;
            }
            continue;
        }

        if (ch == '"') {
            in_string = true;
            continue;
        }

        if (ch == '{' || ch == '[') {
            depth++;
            continue;
        }

        if (ch == '}' || ch == ']') {
            depth--;
            if (depth == 0) {
                return text.substr(json_start, i - json_start + 1);
            }
        }
    }

    return std::nullopt;
}

std::optional<json> fetch_watch_page_initial_data(
    HttpClient* client,
    const std::string& watch_url,
    const LocaleProfile& locale) {
    const std::string watch_url_with_flags =
        watch_url + (watch_url.find('?') == std::string::npos ? "?" : "&")
        + "bpctr=9999999999&has_verified=1";
    const auto response = client->get(
        watch_url_with_flags,
        {
            {"User-Agent", kWebUserAgent},
            {"Accept-Language", locale.accept_language},
            {"Cookie", std::string("PREF=hl=") + locale.hl + "&gl=" + locale.gl},
        });
    if (!response.has_value() || response->empty()) {
        return std::nullopt;
    }

    std::optional<std::string> json_text;
    for (const char* marker : {"var ytInitialData = ", "window[\"ytInitialData\"] = ", "ytInitialData = "}) {
        json_text = extract_json_assignment(*response, marker);
        if (json_text.has_value()) {
            break;
        }
    }
    if (!json_text.has_value()) {
        return std::nullopt;
    }

    const json initial_data = json::parse(*json_text, nullptr, false);
    if (initial_data.is_discarded()) {
        return std::nullopt;
    }

    return initial_data;
}

std::string extract_comments_continuation_token(const json& initial_data) {
    const json contents = initial_data.value("contents", json::object())
                              .value("twoColumnWatchNextResults", json::object())
                              .value("results", json::object())
                              .value("results", json::object())
                              .value("contents", json::array());

    return feed_next_token(contents);
}

std::vector<StreamItem> fetch_watch_related_items(
    HttpClient* client,
    const std::string& watch_url,
    const std::string& current_video_id,
    bool allow_short_videos,
    const LocaleProfile& locale) {
    const auto initial_data = fetch_watch_page_initial_data(client, watch_url, locale);
    if (!initial_data.has_value()) {
        return {};
    }

    const json secondary_results = initial_data->value("contents", json::object())
                                       .value("twoColumnWatchNextResults", json::object())
                                       .value("secondaryResults", json::object())
                                       .value("secondaryResults", json::object())
                                       .value("results", json::array());

    std::vector<StreamItem> items;
    std::unordered_set<std::string> seen_ids;
    if (!current_video_id.empty()) {
        seen_ids.insert(current_video_id);
    }
    collect_stream_items(secondary_results, allow_short_videos, 16, seen_ids, items);
    return items;
}

std::optional<CommentPage> fetch_comments_page(
    HttpClient* client,
    const std::string& continuation_token,
    size_t limit,
    const LocaleProfile& locale) {
    if (continuation_token.empty()) {
        return std::nullopt;
    }

    json payload = {
        {"continuation", continuation_token},
        {"context", {{"client", make_web_client_context(locale)}}},
    };

    const auto response = client->post(
        kNextApiUrl,
        payload.dump(),
        make_web_headers(locale));
    if (!response.has_value() || response->empty()) {
        return std::nullopt;
    }

    const json root = json::parse(*response, nullptr, false);
    if (root.is_discarded()) {
        return std::nullopt;
    }

    CommentPage page;
    json continuation_items = json::array();
    const json endpoints = root.value("onResponseReceivedEndpoints", json::array());
    if (endpoints.is_array() && !endpoints.empty() && endpoints.front().is_object()) {
        continuation_items = endpoints.front()
                                 .value("reloadContinuationItemsCommand", json::object())
                                 .value("continuationItems", json::array());
    }
    if (!continuation_items.empty()) {
        page.title = get_text(continuation_items.at(0).value("commentsHeaderRenderer", json::object()).value(
            "countText", json::object()));
    }

    const json mutations = root.value("frameworkUpdates", json::object())
                               .value("entityBatchUpdate", json::object())
                               .value("mutations", json::array());
    for (const auto& mutation : mutations) {
        if (!mutation.is_object() || !mutation.contains("payload") || !mutation.at("payload").is_object()) {
            continue;
        }

        const json payload_node = mutation.at("payload");
        if (!payload_node.contains("commentEntityPayload")
            || !payload_node.at("commentEntityPayload").is_object()) {
            continue;
        }

        const json comment = payload_node.at("commentEntityPayload");
        CommentItem item;
        item.body = get_text(comment.value("properties", json::object()).value("content", json::object()));
        item.published_text = get_string(comment.value("properties", json::object()), "publishedTime");
        item.author_name = get_string(comment.value("author", json::object()), "displayName");
        item.author_url = get_command_url(
            comment.value("author", json::object())
                .value("channelCommand", json::object())
                .value("innertubeCommand", json::object()));
        item.author_thumbnail_url = get_string(comment.value("author", json::object()), "avatarThumbnailUrl");
        item.like_count_text = get_string(comment.value("toolbar", json::object()), "likeCountNotliked");
        item.reply_count_text = get_string(comment.value("toolbar", json::object()), "replyCount");
        item.is_verified = comment.value("author", json::object()).value("isVerified", false);

        if (item.body.empty()) {
            continue;
        }

        page.items.push_back(std::move(item));
        if (page.items.size() >= limit) {
            break;
        }
    }

    if (page.items.empty()) {
        return std::nullopt;
    }

    if (page.title.empty()) {
        page.title = newpipe::ui("Comments");
    }
    return page;
}

std::string extract_playlist_title(const json& root) {
    std::string title;
    const auto walk = [&](const auto& self, const json& node) -> void {
        if (!title.empty() || node.is_null()) {
            return;
        }

        if (node.is_object()) {
            if (node.contains("playlistSidebarPrimaryInfoRenderer")
                && node.at("playlistSidebarPrimaryInfoRenderer").is_object()) {
                title = get_text(
                    node.at("playlistSidebarPrimaryInfoRenderer").value("title", json::object()));
                if (!title.empty()) {
                    return;
                }
            }
            if (node.contains("playlistMetadataRenderer")
                && node.at("playlistMetadataRenderer").is_object()) {
                title = get_string(node.at("playlistMetadataRenderer"), "title");
                if (!title.empty()) {
                    return;
                }
            }
            if (node.contains("playlistHeaderRenderer")
                && node.at("playlistHeaderRenderer").is_object()) {
                title = get_text(node.at("playlistHeaderRenderer").value("title", json::object()));
                if (!title.empty()) {
                    return;
                }
            }
            if (node.contains("pageHeaderViewModel")
                && node.at("pageHeaderViewModel").is_object()) {
                title = get_text(
                    node.at("pageHeaderViewModel")
                        .value("title", json::object())
                        .value("dynamicTextViewModel", json::object())
                        .value("text", json::object()));
                if (!title.empty()) {
                    return;
                }
            }

            for (const auto& entry : node.items()) {
                self(self, entry.value());
                if (!title.empty()) {
                    return;
                }
            }
            return;
        }

        if (node.is_array()) {
            for (const auto& child : node) {
                self(self, child);
                if (!title.empty()) {
                    return;
                }
            }
        }
    };

    walk(walk, root);
    return title;
}

std::string extract_channel_title(const json& root) {
    const std::string meta_title = get_string(
        root.value("metadata", json::object()).value("channelMetadataRenderer", json::object()),
        "title");
    if (!meta_title.empty()) {
        return meta_title;
    }
    const std::string header_title = get_text(
        root.value("header", json::object())
            .value("c4TabbedHeaderRenderer", json::object())
            .value("title", json::object()));
    if (!header_title.empty()) {
        return header_title;
    }
    return get_text(
        root.value("header", json::object())
            .value("pageHeaderRenderer", json::object())
            .value("pageTitle", json::object()));
}

}  // namespace

YouTubeCatalogService::YouTubeCatalogService(HttpClient* client, AuthStore* auth_store)
    : client_(client ? client : &owned_client_)
    , auth_store_(auth_store ? auth_store : &AuthStore::instance()) {
    std::string ignored_error;
    this->auth_store_->load(&ignored_error);
}

void YouTubeCatalogService::invalidate_all_caches() {
    auto& cache = shared_cache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    cache.home_feeds.clear();
    cache.auth_browse_feeds.clear();
    cache.auth_reload_tokens.clear();
    cache.last_auth_browse_snapshots.clear();
    cache.related_feeds.clear();
    cache.channel_feeds.clear();
    cache.playlist_feeds.clear();
    cache.details.clear();
    cache.comments.clear();
    cache.account_playlists.clear();
    cache.sponsor_segments.clear();
    for (const auto& disk_key : cache.home_disk_keys) {
        disk_cache_remove("home", disk_key);
    }
    cache.home_disk_keys.clear();
}

bool YouTubeCatalogService::load_auth_session(std::string* error_message) {
    return this->auth_store_->load(error_message);
}

bool YouTubeCatalogService::reload_auth_session(std::string* error_message) {
    if (!this->auth_store_->reload(error_message)) {
        return false;
    }
    this->invalidate_auth_caches();
    return this->auth_store_->load(error_message);
}

bool YouTubeCatalogService::has_auth_session() const {
    return this->auth_store_->has_session();
}

AuthSession YouTubeCatalogService::auth_session() const {
    return this->auth_store_->session();
}

bool YouTubeCatalogService::import_auth_session_from_file(
    const std::string& file_path,
    std::string* error_message) {
    if (!this->auth_store_->import_from_file(file_path, error_message)) {
        return false;
    }
    this->invalidate_auth_caches();
    return true;
}

bool YouTubeCatalogService::update_auth_session_from_cookie(
    const std::string& cookie_header,
    const std::string& source_label,
    std::string* error_message) {
    if (!this->auth_store_->update_from_cookie_header(cookie_header, source_label, error_message)) {
        return false;
    }
    this->invalidate_auth_caches();
    return true;
}

bool YouTubeCatalogService::clear_auth_session(std::string* error_message) {
    if (!this->auth_store_->clear(error_message)) {
        return false;
    }
    this->invalidate_auth_caches();
    return true;
}

std::vector<Kiosk> YouTubeCatalogService::list_kiosks() const {
    std::vector<Kiosk> kiosks;
    kiosks.reserve(kFeedPresets.size());
    for (const auto& preset : kFeedPresets) {
        kiosks.push_back(Kiosk{preset.id, newpipe::ui(preset.title_key)});
    }
    return kiosks;
}

std::optional<HomeFeed> YouTubeCatalogService::fetch_home_feed(
    const std::string& kiosk_id,
    const std::string& title,
    const std::string& query,
    bool allow_short_videos,
    bool force_refresh) const {
    const AppSettings settings = SettingsStore::instance().settings();
    const LocaleProfile locale = current_locale_profile(settings);
    const std::string cache_key = cache_key_with_locale(kiosk_id, locale, settings.hide_short_videos);

    if (!force_refresh) {
        auto& cache = shared_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        if (auto hit = cache_get_locked(cache.home_feeds, cache_key, kFeedCacheTtl)) {
            error_message_.clear();
            return hit;
        }
    }

    const auto results = fetch_search_results(query, 36, allow_short_videos);
    if (!error_message_.empty()) {
        logf("youtube: home feed failed id=%s error=%s", kiosk_id.c_str(), error_message_.c_str());
        return std::nullopt;
    }

    HomeFeed feed;
    feed.kiosk = {kiosk_id, title};
    feed.items = results.items;
    feed.continuation_token = results.continuation_token;

    {
        auto& cache = shared_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        cache_put_locked(cache.home_feeds, cache_key, feed);
    }

    logf("youtube: home feed id=%s query=%s items=%zu",
         kiosk_id.c_str(),
         query.c_str(),
         feed.items.size());
    return feed;
}

std::optional<HomeFeed> YouTubeCatalogService::experimental_account_feed(
    bool history,
    bool force_refresh) const {
    return fetch_authenticated_browse_feed(
        history ? "FEhistory" : "FEwhat_to_watch",
        history ? newpipe::ui("YouTube history") : newpipe::ui("Recommended"),
        "https://www.youtube.com/",
        36,
        true,
        force_refresh);
}

std::optional<HomeFeed> YouTubeCatalogService::get_home_feed(const std::string& kiosk_id) const {
    return get_home_feed(kiosk_id, false);
}

std::optional<HomeFeed> YouTubeCatalogService::get_home_feed(
    const std::string& kiosk_id,
    bool force_refresh) const {
    const AppSettings settings = SettingsStore::instance().settings();
    const LocaleProfile locale = current_locale_profile(settings);

    if (kiosk_id == "recommended" && auth_store_->has_session()) {
        auto feed = fetch_authenticated_browse_feed(
            "FEwhat_to_watch",
            newpipe::ui("Recommended"),
            "https://www.youtube.com/",
            36,
            !settings.hide_short_videos,
            force_refresh);
        if (feed.has_value()) {
            feed->kiosk = {"recommended", newpipe::ui("Recommended")};
        }
        return feed;
    }

    if (kiosk_id == "recommended") {
        const std::string pub_cache_key =
            cache_key_with_locale("public_recommended", locale, settings.hide_short_videos);
        const bool use_disk_snapshot = (client_ == &owned_client_);
        if (force_refresh) {
            auto& cache = shared_cache();
            std::lock_guard<std::mutex> lock(cache.mutex);
            cache.home_feeds.erase(pub_cache_key);
            if (use_disk_snapshot) {
                disk_cache_remove("home", pub_cache_key);
            }
        } else {
            {
                auto& cache = shared_cache();
                std::lock_guard<std::mutex> lock(cache.mutex);
                if (auto hit = cache_get_locked(cache.home_feeds, pub_cache_key, kFeedCacheTtl)) {
                    error_message_.clear();
                    return hit;
                }
            }
            if (use_disk_snapshot) {
                if (auto disk_raw = disk_cache_get("home", pub_cache_key, 900ULL); disk_raw.has_value()) {
                    if (auto disk_feed = deserialize_home_feed_snapshot(*disk_raw); disk_feed.has_value()) {
                        this->cache_stream_details(disk_feed->items);
                        {
                            auto& cache = shared_cache();
                            std::lock_guard<std::mutex> lock(cache.mutex);
                            cache_put_locked(cache.home_feeds, pub_cache_key, *disk_feed);
                            cache.home_disk_keys.insert(pub_cache_key);
                        }
                        error_message_.clear();
                        logf("youtube: cold-start home disk cache hit key=%s items=%zu",
                             pub_cache_key.c_str(), disk_feed->items.size());
                        return disk_feed;
                    }
                }
            }
        }

        json payload = {
            {"browseId", "FEwhat_to_watch"},
            {"context", {{"client", make_web_client_context(locale)}}},
        };
        auto body = client_->post(kBrowseApiUrl, payload.dump(), make_web_headers(locale));
        if (body) {
            auto root = json::parse(*body, nullptr, false);
            if (root.is_object()) {
                HomeFeed feed;
                feed.kiosk = {"recommended", newpipe::ui("Recommended")};
                std::unordered_set<std::string> seen;
                collect_stream_items(root, !settings.hide_short_videos, 36, seen, feed.items);
                feed.continuation_token = feed_next_token(root);
                if (!feed.items.empty()) {
                    this->cache_stream_details(feed.items);
                    {
                        auto& cache = shared_cache();
                        std::lock_guard<std::mutex> lock(cache.mutex);
                        cache_put_locked(cache.home_feeds, pub_cache_key, feed);
                        if (use_disk_snapshot) {
                            cache.home_disk_keys.insert(pub_cache_key);
                        }
                    }
                    if (use_disk_snapshot) {
                        disk_cache_put("home", pub_cache_key, serialize_home_feed_snapshot(feed));
                    }
                    error_message_.clear();
                    return feed;
                }
            }
        }
    }

    for (const auto& preset : kFeedPresets) {
        if (kiosk_id == preset.id) {
            auto fallback = fetch_home_feed(
                preset.id,
                newpipe::ui(preset.title_key),
                preset.query,
                preset.allow_short_videos && !settings.hide_short_videos,
                force_refresh);
            if (fallback && kiosk_id == "recommended") {
                fallback->kiosk = {"recommended", newpipe::ui("Recommended")};
            }
            return fallback;
        }
    }

    error_message_ = newpipe::ui("Unsupported home category");
    return std::nullopt;
}

std::optional<HomeFeed> YouTubeCatalogService::fetch_authenticated_browse_feed(
    const std::string& browse_id,
    const std::string& title,
    const std::string& referer,
    size_t limit,
    bool allow_short_videos,
    bool force_refresh) const {
    const AppSettings settings = SettingsStore::instance().settings();
    const LocaleProfile locale = current_locale_profile(settings);
    const std::string cache_key = cache_key_with_locale(browse_id, locale, !allow_short_videos);
    const bool use_home_disk_snapshot = (browse_id == "FEwhat_to_watch" && client_ == &owned_client_);
    const std::string auth_disk_key = "auth|" + cache_key;

    std::string saved_reload_token;
    std::optional<HomeFeed> previous_snapshot;
    if (force_refresh) {
        auto& cache = shared_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        cache.auth_browse_feeds.erase(cache_key);
        if (use_home_disk_snapshot) {
            disk_cache_remove("home", auth_disk_key);
        }
        if (auto rt_it = cache.auth_reload_tokens.find(cache_key); rt_it != cache.auth_reload_tokens.end()) {
            saved_reload_token = rt_it->second;
            cache.auth_reload_tokens.erase(rt_it);
        }
        if (auto prev_it = cache.last_auth_browse_snapshots.find(cache_key);
            prev_it != cache.last_auth_browse_snapshots.end()) {
            previous_snapshot = prev_it->second;
        }
    } else {
        {
            auto& cache = shared_cache();
            std::lock_guard<std::mutex> lock(cache.mutex);
            if (auto hit = cache_get_locked(cache.auth_browse_feeds, cache_key, kFeedCacheTtl)) {
                this->error_message_.clear();
                return hit;
            }
        }
        if (use_home_disk_snapshot && this->auth_store_->has_session()) {
            if (auto disk_raw = disk_cache_get("home", auth_disk_key, 900ULL); disk_raw.has_value()) {
                if (auto disk_feed = deserialize_home_feed_snapshot(*disk_raw); disk_feed.has_value()) {
                    this->cache_stream_details(disk_feed->items);
                    {
                        auto& cache = shared_cache();
                        std::lock_guard<std::mutex> lock(cache.mutex);
                        cache_put_locked(cache.auth_browse_feeds, cache_key, *disk_feed);
                        cache.last_auth_browse_snapshots[cache_key] = *disk_feed;
                        cache.home_disk_keys.insert(auth_disk_key);
                    }
                    this->error_message_.clear();
                    logf("auth-feed: cold-start home disk cache hit items=%zu", disk_feed->items.size());
                    return disk_feed;
                }
            }
        }
    }

    std::string auth_error;
    if (!this->auth_store_->load(&auth_error)) {
        this->error_message_ = auth_error.empty()
            ? newpipe::ui("Failed to load sign-in session")
            : auth_error;
        return std::nullopt;
    }
    if (!this->auth_store_->has_session()) {
        this->error_message_ = newpipe::ui("Sign-in session required to view this feed");
        return std::nullopt;
    }

    const bool use_tv_oauth = this->auth_store_->is_tv_oauth();
    auto build_auth_request = [&](const std::string& req_referer,
                                  json& out_client_ctx,
                                  std::vector<HttpHeader>& out_headers,
                                  std::string& out_err) -> bool {
        if (use_tv_oauth) {
            out_client_ctx = make_tv_client_context(locale);
            out_headers = this->auth_store_->build_tv_oauth_headers(this->client_, &out_err);
            if (!out_err.empty() || out_headers.empty()) {
                return false;
            }
            out_headers.push_back({"Accept-Language", locale.accept_language});
            return true;
        }
        out_client_ctx = make_web_client_context(locale);
        out_headers = this->auth_store_->build_youtube_headers("https://www.youtube.com", req_referer, &out_err);
        if (!out_err.empty() || out_headers.empty()) {
            return false;
        }
        out_headers.push_back({"Content-Type", "application/json"});
        out_headers.push_back({"User-Agent", kWebUserAgent});
        out_headers.push_back({"Accept-Language", locale.accept_language});
        out_headers.push_back({"X-Youtube-Client-Name", "1"});
        out_headers.push_back({"X-Youtube-Client-Version", kWebClientVersion});
        return true;
    };

    json client_ctx;
    std::vector<HttpHeader> headers;
    if (!build_auth_request(referer, client_ctx, headers, auth_error)) {
        this->error_message_ = auth_error;
        return std::nullopt;
    }

    std::optional<std::string> response;
    json root;
    bool loaded_via_reload_token = false;

    // On Home explicit refresh, prefer YouTube's reloadContinuationData token when
    // available so TVHTML5/WEB actually refreshes recommendations instead of
    // returning the same static initial shelf.
    if (force_refresh && browse_id == "FEwhat_to_watch" && !saved_reload_token.empty()) {
        json reload_payload = {
            {"continuation", saved_reload_token},
            {"context", {{"client", client_ctx}}},
        };
        auto reload_resp = this->client_->post(kBrowseApiUrl, reload_payload.dump(), headers);
        if (reload_resp.has_value() && !reload_resp->empty()) {
            json parsed = json::parse(*reload_resp, nullptr, false);
            if (!parsed.is_discarded() && parsed.is_object()) {
                std::unordered_set<std::string> probe_seen;
                std::vector<StreamItem> probe_items;
                collect_stream_items(parsed, allow_short_videos, limit, probe_seen, probe_items);
                if (!probe_items.empty()) {
                    response = std::move(reload_resp);
                    root = std::move(parsed);
                    loaded_via_reload_token = true;
                    log_line("auth-feed: refreshed FEwhat_to_watch via reloadContinuationData");
                }
            }
        }
    }

    if (!loaded_via_reload_token) {
        json payload = {
            {"browseId", browse_id},
            {"context", {{"client", client_ctx}}},
        };
        response = this->client_->post(kBrowseApiUrl, payload.dump(), headers);
        if (!response.has_value() || response->empty()) {
            this->error_message_ = newpipe::ui("Authenticated feed request failed");
            return std::nullopt;
        }
        root = json::parse(*response, nullptr, false);
        if (root.is_discarded()) {
            this->error_message_ = newpipe::ui("Failed to parse feed response");
            return std::nullopt;
        }
    }

    // Structural diagnostics only: never write response values, cookies or tokens.
    const bool dump_shapes = is_debug_logging();
    std::map<std::string, size_t> shapes;
    int logged_out = -1;
    std::function<void(const json&)> inspect = [&](const json& value) {
        if (value.is_object()) {
            for (auto it = value.begin(); it != value.end(); ++it) {
                const auto& key = it.key();
                if (key == "loggedOut" && it.value().is_boolean()) {
                    logged_out = it.value().get<bool>() ? 1 : 0;
                }
                if (dump_shapes && key.size() < 80
                    && (key.find("Renderer") != std::string::npos
                        || key.find("ViewModel") != std::string::npos
                        || key == "error" || key == "contents" || key == "actions")) {
                    ++shapes[key];
                }
                if (dump_shapes || logged_out == -1) {
                    inspect(it.value());
                }
            }
        } else if (value.is_array()) {
            for (const auto& child : value) {
                if (dump_shapes || logged_out == -1) {
                    inspect(child);
                }
            }
        }
    };
    inspect(root);
    logf("auth-feed: mode=%s browse=%s logged_out=%d bytes=%zu",
         use_tv_oauth ? "tv_oauth" : "cookie",
         browse_id.c_str(),
         logged_out,
         response->size());
    if (dump_shapes) {
        for (const auto& shape : shapes) {
            logf_debug("auth-feed: shape=%s count=%zu", shape.first.c_str(), shape.second);
        }
    }
    if (logged_out == 1) {
        error_message_ = use_tv_oauth
            ? newpipe::ui("YouTube TV session expired. Please sign in again.")
            : newpipe::ui("YouTube rejected the saved cookie session. Import fresh cookies from the active YouTube account.");
        return std::nullopt;
    }

    HomeFeed feed;
    feed.kiosk = {browse_id, title};
    std::unordered_set<std::string> seen_ids;
    collect_stream_items(root, allow_short_videos, limit, seen_ids, feed.items);

    const std::string fresh_reload_token = feed_reload_token(root);
    std::string next_token = feed_next_token(root);

    // If Home explicit refresh still returned the exact same static leading videos
    // (common on TVHTML5 when no reloadContinuationData is provided), advance to
    // the next continuation page so pressing Refresh yields fresh recommendations.
    if (force_refresh && browse_id == "FEwhat_to_watch"
        && previous_snapshot.has_value()
        && same_leading_items(feed.items, previous_snapshot->items)) {
        std::string advance_token = !previous_snapshot->continuation_token.empty()
            ? previous_snapshot->continuation_token
            : next_token;
        if (!advance_token.empty()) {
            json next_ctx;
            std::vector<HttpHeader> next_headers;
            if (build_auth_request(referer, next_ctx, next_headers, auth_error)) {
                json next = {{"context", {{"client", next_ctx}}}, {"continuation", advance_token}};
                auto response_page = client_->post(kBrowseApiUrl, next.dump(), next_headers);
                if (response_page.has_value() && !response_page->empty()) {
                    json adv_root = json::parse(*response_page, nullptr, false);
                    if (adv_root.is_object()) {
                        std::vector<StreamItem> fresh_items;
                        std::unordered_set<std::string> fresh_seen;
                        collect_stream_items(adv_root, allow_short_videos, limit, fresh_seen, fresh_items);
                        if (!fresh_items.empty()) {
                            feed.items = std::move(fresh_items);
                            seen_ids = std::move(fresh_seen);
                            const std::string adv_next = feed_next_token(adv_root);
                            next_token = (adv_next != advance_token) ? adv_next : std::string{};
                            logf("auth-feed: Home refresh advanced via continuation items=%zu next=%d",
                                 feed.items.size(),
                                 next_token.empty() ? 0 : 1);
                        }
                    }
                }
            }
        }
    }

    // Fast first-paint: single initial page when >= 18 items (6 rows) so
    // navigation is instant and continuation_token stays available for "Load More";
    // fetch at most 1 continuation only if page 1 returned fewer than 18 items.
    json current = root;
    std::unordered_set<std::string> tokens;
    const size_t first_paint_target = std::min<size_t>(limit, 18);
    for (int page = 0; page < 1 && feed.items.size() < first_paint_target && !next_token.empty(); ++page) {
        if (!tokens.insert(next_token).second) {
            next_token.clear();
            break;
        }
        json next_ctx;
        std::vector<HttpHeader> next_headers;
        if (!build_auth_request(referer, next_ctx, next_headers, auth_error)) {
            break;
        }
        json next = {{"context", {{"client", next_ctx}}}, {"continuation", next_token}};
        auto response_page = client_->post(kBrowseApiUrl, next.dump(), next_headers);
        if (!response_page) {
            break;
        }
        current = json::parse(*response_page, nullptr, false);
        if (!current.is_object()) {
            next_token.clear();
            break;
        }
        collect_stream_items(current, allow_short_videos, limit, seen_ids, feed.items);
        next_token = feed_next_token(current);
        if (tokens.count(next_token) > 0) {
            next_token.clear();
        }
    }
    feed.continuation_token = next_token;

    if (feed.items.empty()) {
        this->error_message_ = newpipe::ui("YouTube returned no readable videos. Check cookie-feed diagnostics in app.log.");
        return std::nullopt;
    }

    this->cache_stream_details(feed.items);
    {
        auto& cache = shared_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        cache_put_locked(cache.auth_browse_feeds, cache_key, feed);
        cache.last_auth_browse_snapshots[cache_key] = feed;
        if (!fresh_reload_token.empty()) {
            cache.auth_reload_tokens[cache_key] = fresh_reload_token;
        }
        if (use_home_disk_snapshot) {
            cache.home_disk_keys.insert(auth_disk_key);
        }
    }
    if (use_home_disk_snapshot) {
        disk_cache_put("home", auth_disk_key, serialize_home_feed_snapshot(feed));
    }
    this->error_message_.clear();
    logf("youtube: authenticated browse id=%s items=%zu next=%d",
         browse_id.c_str(),
         feed.items.size(),
         feed.continuation_token.empty() ? 0 : 1);
    return feed;
}

std::optional<HomeFeed> YouTubeCatalogService::fetch_browse_continuation(
    const std::string& token,
    bool authenticated) const {
    if (token.empty()) {
        this->error_message_ = newpipe::ui("Failed to load more items");
        return std::nullopt;
    }

    const AppSettings settings = SettingsStore::instance().settings();
    const LocaleProfile locale = current_locale_profile(settings);

    const bool use_tv_oauth = authenticated && this->auth_store_->is_tv_oauth();
    json client_ctx = use_tv_oauth ? make_tv_client_context(locale) : make_web_client_context(locale);
    json payload = {
        {"continuation", token},
        {"context", {{"client", client_ctx}}},
    };

    std::vector<HttpHeader> headers;
    if (use_tv_oauth) {
        std::string auth_error;
        headers = this->auth_store_->build_tv_oauth_headers(this->client_, &auth_error);
        if (!auth_error.empty() || headers.empty()) {
            this->error_message_ = auth_error.empty()
                ? newpipe::ui("YouTube TV session expired. Please sign in again.")
                : auth_error;
            return std::nullopt;
        }
        headers.push_back({"Accept-Language", locale.accept_language});
    } else {
        if (authenticated && this->auth_store_->has_session()) {
            std::string auth_error;
            headers = this->auth_store_->build_youtube_headers(
                "https://www.youtube.com",
                "https://www.youtube.com/",
                &auth_error);
            if (!auth_error.empty()) {
                headers.clear();
            }
        }
        headers.push_back({"Content-Type", "application/json"});
        headers.push_back({"User-Agent", kWebUserAgent});
        headers.push_back({"Accept-Language", locale.accept_language});
        headers.push_back({"X-Youtube-Client-Name", "1"});
        headers.push_back({"X-Youtube-Client-Version", kWebClientVersion});
        if (!authenticated) {
            headers.push_back({"Origin", "https://www.youtube.com"});
        }
    }

    const auto response = this->client_->post(kBrowseApiUrl, payload.dump(), headers);
    if (!response.has_value() || response->empty()) {
        this->error_message_ = newpipe::ui("Failed to load more items");
        return std::nullopt;
    }

    const json root = json::parse(*response, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        this->error_message_ = newpipe::ui("Failed to parse feed response");
        return std::nullopt;
    }

    HomeFeed feed;
    std::unordered_set<std::string> seen_ids;
    collect_stream_items(root, !settings.hide_short_videos, 96, seen_ids, feed.items);
    if (feed.items.empty()) {
        collect_playlist_items(root, !settings.hide_short_videos, 96, seen_ids, feed.items);
    }
    const std::string next = feed_next_token(root);
    if (!next.empty() && next != token) {
        feed.continuation_token = next;
    }

    if (feed.items.empty()) {
        this->error_message_ = newpipe::ui("Failed to load more items");
        return std::nullopt;
    }

    this->cache_stream_details(feed.items);
    this->error_message_.clear();
    logf("youtube: browse continuation items=%zu next=%d",
         feed.items.size(),
         feed.continuation_token.empty() ? 0 : 1);
    return feed;
}

SearchResults YouTubeCatalogService::fetch_search_continuation(const std::string& token) const {
    error_message_.clear();
    SearchResults results;
    if (token.empty()) {
        error_message_ = newpipe::ui("Failed to load more items");
        return results;
    }

    const AppSettings settings = SettingsStore::instance().settings();
    const LocaleProfile locale = current_locale_profile(settings);

    json payload = {
        {"continuation", token},
        {"context", {{"client", make_android_client_context(locale)}}},
    };

    const auto response = client_->post(kSearchApiUrl, payload.dump(), make_android_headers(locale));
    if (!response.has_value() || response->empty()) {
        error_message_ = newpipe::ui("YouTube search request failed");
        return results;
    }

    const json root = json::parse(*response, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        error_message_ = newpipe::ui("Failed to parse search results");
        return results;
    }

    std::unordered_set<std::string> seen_ids;
    collect_stream_items(root, !settings.hide_short_videos, 96, seen_ids, results.items);
    const std::string next = feed_next_token(root);
    if (!next.empty() && next != token) {
        results.continuation_token = next;
    }

    if (results.items.empty()) {
        error_message_ = newpipe::ui("Failed to load more items");
        return results;
    }

    this->cache_stream_details(results.items);
    logf("youtube: search continuation items=%zu next=%d",
         results.items.size(),
         results.continuation_token.empty() ? 0 : 1);
    return results;
}

std::optional<StreamDetail> YouTubeCatalogService::fetch_stream_detail_from_player(
    const std::string& url) const {
    const auto video_id = extract_video_id_from_url(url);
    if (!video_id.has_value()) {
        this->error_message_ = newpipe::ui("Could not extract video ID");
        return std::nullopt;
    }

    const AppSettings settings = SettingsStore::instance().settings();
    const LocaleProfile locale = current_locale_profile(settings);

    json payload = {
        {"videoId", *video_id},
        {"contentCheckOk", true},
        {"racyCheckOk", true},
        {"context", {{"client", make_android_client_context(locale)}}},
    };

    const auto response = this->client_->post(
        kPlayerApiUrl,
        payload.dump(),
        make_android_headers(locale));

    if (!response.has_value() || response->empty()) {
        this->error_message_ = newpipe::ui("Video details request failed");
        return std::nullopt;
    }

    const json root = json::parse(*response, nullptr, false);
    if (root.is_discarded()) {
        this->error_message_ = newpipe::ui("Failed to parse video details");
        return std::nullopt;
    }

    const json playability = root.value("playabilityStatus", json::object());
    const std::string playability_status = get_string(playability, "status");
    if (!playability_status.empty() && playability_status != "OK") {
        this->error_message_ = newpipe::ui("Failed to load video details: ") + playability_status;
        return std::nullopt;
    }

    StreamDetail detail;
    {
        auto& cache = shared_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        if (auto hit = cache_get_locked(cache.details, url, kDetailCacheTtl)) {
            detail = *hit;
        }
    }

    const json video_details = root.value("videoDetails", json::object());
    const json microformat = root.value("microformat", json::object())
                                 .value("playerMicroformatRenderer", json::object());

    detail.item.id = video_id.value_or(detail.item.id);
    detail.item.url = "https://www.youtube.com/watch?v=" + detail.item.id;
    if (detail.item.title.empty()) {
        detail.item.title = get_string(video_details, "title");
    }
    if (detail.item.channel_name.empty()) {
        detail.item.channel_name = get_string(video_details, "author");
    }
    if (detail.item.channel_id.empty()) {
        detail.item.channel_id = get_string(video_details, "channelId");
    }
    if (detail.item.channel_id.empty()) {
        detail.item.channel_id = get_string(microformat, "externalChannelId");
    }
    if (detail.item.channel_id.empty() && !detail.item.channel_url.empty()) {
        detail.item.channel_id = extract_channel_id_from_url(detail.item.channel_url);
    }
    if (detail.item.channel_url.empty() && !detail.item.channel_id.empty()) {
        detail.item.channel_url = "https://www.youtube.com/channel/" + detail.item.channel_id;
    }
    if (detail.item.thumbnail_url.empty()) {
        detail.item.thumbnail_url = get_thumbnail_url_from_node(video_details.value("thumbnail", json::object()));
    }
    if (detail.item.duration_text.empty()) {
        detail.item.duration_text = format_duration_text_from_seconds(get_string(video_details, "lengthSeconds"));
    }
    if (detail.item.view_count_text.empty()) {
        detail.item.view_count_text = format_view_count_text(get_string(video_details, "viewCount"));
    }
    if (detail.item.published_text.empty()) {
        detail.item.published_text = get_string(microformat, "publishDate");
        if (detail.item.published_text.empty()) {
            detail.item.published_text = get_string(microformat, "uploadDate");
        }
    }
    detail.item.is_live = video_details.value("isLiveContent", detail.item.is_live);

    if (detail.description.empty()) {
        detail.description = get_string(video_details, "shortDescription");
    }
    detail.channel_id = detail.item.channel_id;
    if (detail.chapters.empty() && !detail.description.empty()) {
        detail.chapters = parse_chapters_from_description(detail.description);
    }

    // Fetch /next to populate like/subscribe state, structured chapters, and related videos.
    {
        json next_client_ctx = make_web_client_context(locale);
        std::vector<HttpHeader> next_headers = make_web_headers(locale);
        if (this->auth_store_->has_session()) {
            std::string auth_err;
            if (this->auth_store_->is_tv_oauth()) {
                auto tv_headers = this->auth_store_->build_tv_oauth_headers(this->client_, &auth_err);
                if (auth_err.empty() && !tv_headers.empty()) {
                    next_client_ctx = make_tv_client_context(locale);
                    next_headers = std::move(tv_headers);
                    next_headers.push_back({"Accept-Language", locale.accept_language});
                }
            } else {
                auto cookie_headers = this->auth_store_->build_youtube_headers(
                    "https://www.youtube.com",
                    detail.item.url,
                    &auth_err);
                if (auth_err.empty() && !cookie_headers.empty()) {
                    cookie_headers.push_back({"Content-Type", "application/json"});
                    cookie_headers.push_back({"User-Agent", kWebUserAgent});
                    cookie_headers.push_back({"Accept-Language", locale.accept_language});
                    cookie_headers.push_back({"X-Youtube-Client-Name", "1"});
                    cookie_headers.push_back({"X-Youtube-Client-Version", kWebClientVersion});
                    next_headers = std::move(cookie_headers);
                }
            }
        }
        json next_payload = {
            {"videoId", detail.item.id},
            {"context", {{"client", next_client_ctx}}},
        };
        if (const auto next_resp = this->client_->post(kNextApiUrl, next_payload.dump(), next_headers);
            next_resp.has_value() && !next_resp->empty()) {
            const json next_root = json::parse(*next_resp, nullptr, false);
            if (!next_root.is_discarded() && next_root.is_object()) {
                extract_next_metadata(next_root, detail);
                if (detail.item.channel_id.empty() && !detail.channel_id.empty()) {
                    detail.item.channel_id = detail.channel_id;
                } else if (detail.channel_id.empty() && !detail.item.channel_id.empty()) {
                    detail.channel_id = detail.item.channel_id;
                }
                if (detail.item.channel_url.empty() && !detail.channel_id.empty()) {
                    detail.item.channel_url = "https://www.youtube.com/channel/" + detail.channel_id;
                }
                if (detail.related_items.empty()) {
                    std::unordered_set<std::string> seen_related{detail.item.id};
                    collect_stream_items(next_root, !settings.hide_short_videos, 12, seen_related, detail.related_items);
                }
            }
        }
    }

    if (detail.related_items.empty() && !detail.item.title.empty()) {
        const std::string saved_error = this->error_message_;
        detail.related_items = fetch_watch_related_items(
            this->client_,
            detail.item.url,
            detail.item.id,
            !settings.hide_short_videos,
            locale);

        if (detail.related_items.empty()) {
            SearchResults related_results = this->fetch_search_results(
                detail.item.title + " " + detail.item.channel_name,
                16,
                !settings.hide_short_videos);
            this->error_message_.clear();

            for (const auto& candidate : related_results.items) {
                if (candidate.id == detail.item.id) {
                    continue;
                }
                detail.related_items.push_back(candidate);
                if (detail.related_items.size() >= 12) {
                    break;
                }
            }
        }

        if (detail.related_items.empty()) {
            this->error_message_ = saved_error;
        }
    }

    this->cache_stream_detail(detail);
    this->error_message_.clear();
    logf("youtube: detail url=%s related=%zu", detail.item.url.c_str(), detail.related_items.size());
    return detail;
}

std::optional<HomeFeed> YouTubeCatalogService::fetch_channel_feed_from_browse(
    const StreamItem& item,
    const std::string& channel_id,
    size_t limit) const {
    const AppSettings settings = SettingsStore::instance().settings();
    const LocaleProfile locale = current_locale_profile(settings);

    // InnerTube Videos tab param ("EgZ2aWRlb3PyBgQKAjoA") lists channel uploads
    // with full duration/views/thumbnails and continuation pagination.
    auto request_channel_page = [&](const char* params) -> std::optional<json> {
        json payload = {
            {"browseId", channel_id},
            {"context", {{"client", make_web_client_context(locale)}}},
        };
        if (params && *params) {
            payload["params"] = params;
        }
        const auto response = this->client_->post(kBrowseApiUrl, payload.dump(), make_web_headers(locale));
        if (!response.has_value() || response->empty()) {
            return std::nullopt;
        }
        const json root = json::parse(*response, nullptr, false);
        if (root.is_discarded() || !root.is_object()) {
            return std::nullopt;
        }
        return root;
    };

    auto root = request_channel_page("EgZ2aWRlb3PyBgQKAjoA");
    HomeFeed feed;
    std::unordered_set<std::string> seen_ids;
    std::string channel_title;

    if (root.has_value()) {
        channel_title = extract_channel_title(*root);
        collect_stream_items(*root, !settings.hide_short_videos, limit, seen_ids, feed.items);
        feed.continuation_token = feed_next_token(*root);
    }

    if (feed.items.empty()) {
        root = request_channel_page(nullptr);
        if (root.has_value()) {
            if (channel_title.empty()) {
                channel_title = extract_channel_title(*root);
            }
            collect_stream_items(*root, !settings.hide_short_videos, limit, seen_ids, feed.items);
            feed.continuation_token = feed_next_token(*root);
        }
    }

    if (feed.items.empty()) {
        return std::nullopt;
    }

    if (channel_title.empty()) {
        channel_title = item.channel_name;
    }
    for (auto& video : feed.items) {
        if (video.channel_name.empty()) {
            video.channel_name = channel_title;
        }
        if (video.channel_id.empty()) {
            video.channel_id = channel_id;
        }
        if (video.channel_url.empty()) {
            video.channel_url = "https://www.youtube.com/channel/" + channel_id;
        }
    }

    feed.kiosk = {
        channel_id,
        channel_title.empty() ? newpipe::ui("Channel uploads") : channel_title + newpipe::ui(" uploads"),
    };
    logf("youtube: channel browse id=%s items=%zu next=%d",
         channel_id.c_str(),
         feed.items.size(),
         feed.continuation_token.empty() ? 0 : 1);
    return feed;
}

std::optional<HomeFeed> YouTubeCatalogService::fetch_channel_feed_from_rss(
    const StreamItem& item,
    const std::string& channel_id,
    size_t limit) const {
    const auto response = this->client_->get(kChannelFeedUrlPrefix + channel_id);
    if (!response.has_value() || response->empty()) {
        this->error_message_ = newpipe::ui("Channel feed request failed");
        return std::nullopt;
    }

    HomeFeed feed;
    feed.kiosk = {
        channel_id,
        item.channel_name.empty()
            ? newpipe::ui("Channel uploads")
            : item.channel_name + newpipe::ui(" uploads"),
    };

    size_t search_from = 0;
    while (feed.items.size() < limit) {
        const size_t entry_start = response->find("<entry>", search_from);
        if (entry_start == std::string::npos) {
            break;
        }

        const size_t entry_end = response->find("</entry>", entry_start);
        if (entry_end == std::string::npos) {
            break;
        }

        const std::string entry = response->substr(entry_start, entry_end - entry_start);
        search_from = entry_end + 8;

        StreamItem entry_item;
        entry_item.id = extract_xml_tag(entry, "yt:videoId");
        if (entry_item.id.empty()) {
            continue;
        }

        entry_item.url = "https://www.youtube.com/watch?v=" + entry_item.id;
        entry_item.title = extract_xml_tag(entry, "title");
        entry_item.channel_name = extract_xml_tag(entry, "name");
        entry_item.channel_url = extract_xml_tag(entry, "uri");
        entry_item.channel_id = extract_xml_tag(entry, "yt:channelId");
        entry_item.thumbnail_url = extract_xml_attribute(entry, "<media:thumbnail", "url");
        entry_item.view_count_text =
            format_view_count_text(extract_xml_attribute(entry, "<media:statistics", "views"));
        entry_item.published_text = extract_xml_tag(entry, "published");
        entry_item.is_live = false;

        if (entry_item.title.empty()) {
            continue;
        }

        feed.items.push_back(entry_item);
    }

    if (feed.items.empty()) {
        this->error_message_ = newpipe::ui("No videos found in channel feed");
        return std::nullopt;
    }

    logf("youtube: channel RSS fallback id=%s items=%zu", channel_id.c_str(), feed.items.size());
    return feed;
}

std::optional<HomeFeed> YouTubeCatalogService::fetch_playlist_feed_from_browse(
    const std::string& playlist_id,
    size_t limit,
    bool force_refresh) const {
    if (playlist_id.empty()) {
        this->error_message_ = newpipe::ui("Playlist ID not found");
        return std::nullopt;
    }

    const AppSettings settings = SettingsStore::instance().settings();
    const LocaleProfile locale = current_locale_profile(settings);
    const std::string cache_key = cache_key_with_locale(playlist_id, locale, settings.hide_short_videos);

    if (!force_refresh) {
        auto& cache = shared_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        if (auto hit = cache_get_locked(cache.playlist_feeds, cache_key, kFeedCacheTtl)) {
            this->error_message_.clear();
            return hit;
        }
    }

    const std::string browse_id = playlist_id.rfind("VL", 0) == 0 ? playlist_id : "VL" + playlist_id;
    const bool use_tv_oauth = this->auth_store_->is_tv_oauth();
    json payload = {
        {"browseId", browse_id},
        {"context", {{"client", use_tv_oauth ? make_tv_client_context(locale) : make_web_client_context(locale)}}},
    };

    std::vector<HttpHeader> headers;
    if (use_tv_oauth) {
        std::string auth_error;
        headers = this->auth_store_->build_tv_oauth_headers(this->client_, &auth_error);
        if (!auth_error.empty() || headers.empty()) {
            this->error_message_ = auth_error.empty()
                ? newpipe::ui("YouTube TV session expired. Please sign in again.")
                : auth_error;
            return std::nullopt;
        }
        headers.push_back({"Accept-Language", locale.accept_language});
    } else {
        if (this->auth_store_->has_session()) {
            std::string auth_error;
            headers = this->auth_store_->build_youtube_headers(
                "https://www.youtube.com",
                "https://www.youtube.com/playlist?list=" + playlist_id,
                &auth_error);
            if (!auth_error.empty()) {
                headers.clear();
            }
        }
        headers.push_back({"Content-Type", "application/json"});
        headers.push_back({"User-Agent", kWebUserAgent});
        headers.push_back({"Accept-Language", locale.accept_language});
        headers.push_back({"X-Youtube-Client-Name", "1"});
        headers.push_back({"X-Youtube-Client-Version", kWebClientVersion});
        if (!this->auth_store_->has_session()) {
            headers.push_back({"Origin", "https://www.youtube.com"});
        }
    }

    const auto response = this->client_->post(kBrowseApiUrl, payload.dump(), headers);
    if (!response.has_value() || response->empty()) {
        this->error_message_ = newpipe::ui("Playlist request failed");
        return std::nullopt;
    }

    const json root = json::parse(*response, nullptr, false);
    if (root.is_discarded()) {
        this->error_message_ = newpipe::ui("Failed to parse playlist response");
        return std::nullopt;
    }

    if (root.contains("alerts") && root.at("alerts").is_array() && !root.at("alerts").empty()) {
        const std::string alert_text = get_text(
            root.at("alerts").front().value("alertRenderer", json::object()).value("text", json::object()));
        if (!alert_text.empty()) {
            this->error_message_ = alert_text;
            return std::nullopt;
        }
    }

    HomeFeed feed;
    std::string playlist_title = extract_playlist_title(root);
    if (playlist_title.empty()) {
        if (playlist_id == "WL") {
            playlist_title = newpipe::ui("Watch Later");
        } else if (playlist_id == "LL") {
            playlist_title = newpipe::ui("Liked Videos");
        } else {
            playlist_title = newpipe::ui("Playlist");
        }
    }
    feed.kiosk = {playlist_id, playlist_title};

    std::unordered_set<std::string> seen_ids;
    collect_playlist_items(root, !settings.hide_short_videos, limit, seen_ids, feed.items);
    if (feed.items.empty()) {
        collect_stream_items(root, !settings.hide_short_videos, limit, seen_ids, feed.items);
    }
    feed.continuation_token = feed_next_token(root);

    if (feed.items.empty()) {
        this->error_message_ = newpipe::ui("No items found in playlist");
        return std::nullopt;
    }

    this->cache_stream_details(feed.items);
    {
        auto& cache = shared_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        cache_put_locked(cache.playlist_feeds, cache_key, feed);
    }
    this->error_message_.clear();
    logf("youtube: playlist feed id=%s items=%zu next=%d",
         playlist_id.c_str(),
         feed.items.size(),
         feed.continuation_token.empty() ? 0 : 1);
    return feed;
}

std::optional<CommentPage> YouTubeCatalogService::fetch_comments_from_watch(
    const StreamItem& item,
    size_t limit) const {
    const AppSettings settings = SettingsStore::instance().settings();
    const LocaleProfile locale = current_locale_profile(settings);
    const std::string cache_key =
        (!item.url.empty() ? item.url : item.id) + "|" + locale.hl;

    {
        auto& cache = shared_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        if (auto hit = cache_get_locked(cache.comments, cache_key, kDetailCacheTtl)) {
            this->error_message_.clear();
            return hit;
        }
    }

    if (item.url.empty()) {
        this->error_message_ = newpipe::ui("No URL available to load comments");
        return std::nullopt;
    }

    const auto initial_data = fetch_watch_page_initial_data(this->client_, item.url, locale);
    if (!initial_data.has_value()) {
        this->error_message_ = newpipe::ui("Failed to fetch comments page");
        return std::nullopt;
    }

    const std::string continuation_token = extract_comments_continuation_token(*initial_data);
    if (continuation_token.empty()) {
        this->error_message_ = newpipe::ui("Comments are unavailable for this video");
        return std::nullopt;
    }

    const auto page = fetch_comments_page(this->client_, continuation_token, limit, locale);
    if (!page.has_value()) {
        this->error_message_ = newpipe::ui("Failed to parse comments");
        return std::nullopt;
    }

    {
        auto& cache = shared_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        cache_put_locked(cache.comments, cache_key, *page);
    }
    this->error_message_.clear();
    logf("youtube: comments url=%s items=%zu", item.url.c_str(), page->items.size());
    return page;
}

SearchResults YouTubeCatalogService::fetch_search_results(
    const std::string& query,
    size_t limit,
    bool allow_short_videos,
    const SearchFilters& filters) const {
    error_message_.clear();

    SearchResults results;
    results.query = query;
    if (query.empty()) {
        return results;
    }

    const AppSettings settings = SettingsStore::instance().settings();
    const LocaleProfile locale = current_locale_profile(settings);

    json payload = {
        {"query", query},
        {"context", {{"client", make_android_client_context(locale)}}},
    };
    const std::string filter_params = encode_search_filter_params(filters);
    if (!filter_params.empty()) {
        payload["params"] = filter_params;
    }

    const auto response = client_->post(
        kSearchApiUrl,
        payload.dump(),
        make_android_headers(locale));

    if (!response.has_value() || response->empty()) {
        error_message_ = newpipe::ui("YouTube search request failed");
        return results;
    }

    const json root = json::parse(*response, nullptr, false);
    if (root.is_discarded()) {
        error_message_ = newpipe::ui("Failed to parse search results");
        return results;
    }

    std::unordered_set<std::string> seen_ids;
    collect_stream_items(root, allow_short_videos, limit, seen_ids, results.items);

    // Fast first-paint: single initial page when >= 18 items so search is snappy
    // and continuation_token stays available for "Load More".
    json page_root = root;
    std::unordered_set<std::string> visited;
    std::string next_token = feed_next_token(page_root);
    const size_t first_paint_target = std::min<size_t>(limit, 18);
    for (int page = 0; page < 1 && results.items.size() < first_paint_target && !next_token.empty(); ++page) {
        if (!visited.insert(next_token).second) {
            next_token.clear();
            break;
        }
        json next_payload = {{"context", payload["context"]}, {"continuation", next_token}};
        auto more = client_->post(kSearchApiUrl, next_payload.dump(), make_android_headers(locale));
        if (!more) {
            break;
        }
        page_root = json::parse(*more, nullptr, false);
        if (!page_root.is_object()) {
            next_token.clear();
            break;
        }
        collect_stream_items(page_root, allow_short_videos, limit, seen_ids, results.items);
        next_token = feed_next_token(page_root);
        if (visited.count(next_token) > 0) {
            next_token.clear();
        }
    }
    results.continuation_token = next_token;

    if (results.items.empty()) {
        error_message_ = newpipe::ui("No YouTube search results found");
        return results;
    }

    this->cache_stream_details(results.items);

    logf("youtube: search query=%s items=%zu next=%d",
         query.c_str(),
         results.items.size(),
         results.continuation_token.empty() ? 0 : 1);
    return results;
}

std::optional<HomeFeed> YouTubeCatalogService::get_subscriptions_feed(bool force_refresh) const {
    const AppSettings settings = SettingsStore::instance().settings();
    return this->fetch_authenticated_browse_feed(
        "FEsubscriptions",
        newpipe::ui("Subscriptions"),
        "https://www.youtube.com/feed/subscriptions",
        36,
        !settings.hide_short_videos,
        force_refresh);
}

std::optional<HomeFeed> YouTubeCatalogService::get_related_feed(const StreamItem& item) const {
    const std::string cache_key = !item.url.empty() ? item.url : item.id;
    {
        auto& cache = shared_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        if (auto hit = cache_get_locked(cache.related_feeds, cache_key, kDetailCacheTtl)) {
            this->error_message_.clear();
            return hit;
        }
    }

    const auto detail = this->get_stream_detail(item.url);
    if (!detail.has_value() || detail->related_items.empty()) {
        this->error_message_ = newpipe::ui("No related videos found");
        return std::nullopt;
    }

    HomeFeed feed;
    feed.kiosk = {"related", newpipe::ui("Related")};
    feed.items = detail->related_items;
    this->cache_stream_details(feed.items);
    {
        auto& cache = shared_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        cache_put_locked(cache.related_feeds, cache_key, feed);
    }
    this->error_message_.clear();
    return feed;
}

std::optional<HomeFeed> YouTubeCatalogService::get_channel_feed(const StreamItem& item) const {
    std::string channel_id = item.channel_id;
    if (channel_id.empty()) {
        channel_id = extract_channel_id_from_url(item.channel_url);
    }
    if (channel_id.empty() && !item.url.empty()) {
        const auto detail = this->get_stream_detail(item.url);
        if (detail.has_value()) {
            channel_id = detail->item.channel_id;
        }
    }
    if (channel_id.empty()) {
        this->error_message_ = newpipe::ui("Channel ID not found");
        return std::nullopt;
    }

    const AppSettings settings = SettingsStore::instance().settings();
    const LocaleProfile locale = current_locale_profile(settings);
    const std::string cache_key = cache_key_with_locale(channel_id, locale, settings.hide_short_videos);

    {
        auto& cache = shared_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        if (auto hit = cache_get_locked(cache.channel_feeds, cache_key, kFeedCacheTtl)) {
            this->error_message_.clear();
            return hit;
        }
    }

    // Primary: InnerTube browse (full uploads, duration, views, continuation).
    // Automatic fallback: Atom RSS feed.
    auto feed = this->fetch_channel_feed_from_browse(item, channel_id, 48);
    if (!feed.has_value()) {
        feed = this->fetch_channel_feed_from_rss(item, channel_id, 24);
    }
    if (!feed.has_value()) {
        return std::nullopt;
    }

    this->cache_stream_details(feed->items);
    {
        auto& cache = shared_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        cache_put_locked(cache.channel_feeds, cache_key, *feed);
    }
    this->error_message_.clear();
    return feed;
}

std::optional<HomeFeed> YouTubeCatalogService::get_playlist_feed(const StreamItem& item) const {
    const auto playlist_id = extract_playlist_id_from_url(item.url);
    if (!playlist_id.has_value()) {
        this->error_message_ = newpipe::ui("Playlist ID not found");
        return std::nullopt;
    }

    return this->fetch_playlist_feed_from_browse(*playlist_id, 96, false);
}

std::optional<HomeFeed> YouTubeCatalogService::get_playlist_feed_by_id(
    const std::string& playlist_id,
    bool force_refresh) const {
    return this->fetch_playlist_feed_from_browse(playlist_id, 96, force_refresh);
}

std::optional<HomeFeed> YouTubeCatalogService::get_watch_later_feed(bool force_refresh) const {
    if (!this->auth_store_->has_session()) {
        this->error_message_ = newpipe::ui("Sign-in session required to view this feed");
        return std::nullopt;
    }
    return this->fetch_playlist_feed_from_browse("WL", 96, force_refresh);
}

std::optional<HomeFeed> YouTubeCatalogService::get_liked_videos_feed(bool force_refresh) const {
    if (!this->auth_store_->has_session()) {
        this->error_message_ = newpipe::ui("Sign-in session required to view this feed");
        return std::nullopt;
    }
    return this->fetch_playlist_feed_from_browse("LL", 96, force_refresh);
}

std::vector<PlaylistSummary> YouTubeCatalogService::get_account_playlists(bool force_refresh) const {
    this->error_message_.clear();
    std::string auth_error;
    if (!this->auth_store_->load(&auth_error)) {
        this->error_message_ = auth_error.empty()
            ? newpipe::ui("Failed to load sign-in session")
            : auth_error;
        return {};
    }
    if (!this->auth_store_->has_session()) {
        this->error_message_ = newpipe::ui("Sign-in session required to view this feed");
        return {};
    }

    const AppSettings settings = SettingsStore::instance().settings();
    const LocaleProfile locale = current_locale_profile(settings);
    const std::string cache_key = std::string("account_playlists|") + locale.hl;

    if (!force_refresh) {
        auto& cache = shared_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        if (auto hit = cache_get_locked(cache.account_playlists, cache_key, kFeedCacheTtl)) {
            return *hit;
        }
    }

    std::vector<PlaylistSummary> playlists;
    std::unordered_set<std::string> seen_ids;
    const bool use_tv_oauth = this->auth_store_->is_tv_oauth();
    const std::array<const char*, 2> browse_order = use_tv_oauth
        ? std::array<const char*, 2>{"FElibrary", "FEplaylist_aggregation"}
        : std::array<const char*, 2>{"FEplaylist_aggregation", "FElibrary"};

    for (const char* browse_id : browse_order) {
        std::vector<HttpHeader> headers;
        if (use_tv_oauth) {
            headers = this->auth_store_->build_tv_oauth_headers(this->client_, &auth_error);
            if (!auth_error.empty() || headers.empty()) {
                this->error_message_ = auth_error;
                return {};
            }
            headers.push_back({"Accept-Language", locale.accept_language});
        } else {
            headers = this->auth_store_->build_youtube_headers(
                "https://www.youtube.com",
                "https://www.youtube.com/feed/playlists",
                &auth_error);
            if (!auth_error.empty()) {
                this->error_message_ = auth_error;
                return {};
            }
            headers.push_back({"Content-Type", "application/json"});
            headers.push_back({"User-Agent", kWebUserAgent});
            headers.push_back({"Accept-Language", locale.accept_language});
            headers.push_back({"X-Youtube-Client-Name", "1"});
            headers.push_back({"X-Youtube-Client-Version", kWebClientVersion});
        }

        json payload = {
            {"browseId", browse_id},
            {"context", {{"client", use_tv_oauth ? make_tv_client_context(locale) : make_web_client_context(locale)}}},
        };
        const auto response = this->client_->post(kBrowseApiUrl, payload.dump(), headers);
        if (!response.has_value() || response->empty()) {
            continue;
        }
        const json root = json::parse(*response, nullptr, false);
        if (root.is_discarded() || !root.is_object()) {
            continue;
        }
        collect_account_playlists(root, 100, seen_ids, playlists);
        if (!playlists.empty()) {
            break;
        }
    }

    if (!playlists.empty()) {
        auto& cache = shared_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        cache_put_locked(cache.account_playlists, cache_key, playlists);
    }
    logf("youtube: account playlists count=%zu", playlists.size());
    return playlists;
}

std::vector<std::string> YouTubeCatalogService::get_search_suggestions(const std::string& query) const {
    if (query.empty()) {
        return {};
    }
    const AppSettings settings = SettingsStore::instance().settings();
    const LocaleProfile locale = current_locale_profile(settings);

    const std::string url = std::string(kSuggestionsUrlPrefix)
        + "&hl=" + locale.hl
        + "&q=" + url_encode(query);
    const auto response = this->client_->get(
        url,
        {
            {"User-Agent", kWebUserAgent},
            {"Accept-Language", locale.accept_language},
        });
    if (!response.has_value() || response->empty()) {
        return {};
    }

    const json root = json::parse(*response, nullptr, false);
    if (root.is_discarded() || !root.is_array() || root.size() < 2 || !root.at(1).is_array()) {
        return {};
    }

    std::vector<std::string> suggestions;
    for (const auto& entry : root.at(1)) {
        if (entry.is_string()) {
            const std::string s = entry.get<std::string>();
            if (!s.empty()) {
                suggestions.push_back(s);
                if (suggestions.size() >= 10) {
                    break;
                }
            }
        }
    }
    return suggestions;
}

std::vector<SponsorSegment> YouTubeCatalogService::fetch_sponsor_segments(
    const std::string& video_id_or_url) const {
    std::string video_id = video_id_or_url;
    if (video_id.find("://") != std::string::npos || video_id.find('/') != std::string::npos) {
        const auto extracted = extract_video_id_from_url(video_id);
        if (!extracted.has_value()) {
            return {};
        }
        video_id = *extracted;
    }
    if (video_id.empty() || video_id.size() > 32) {
        return {};
    }
    for (unsigned char ch : video_id) {
        if (!std::isalnum(ch) && ch != '-' && ch != '_') {
            return {};
        }
    }

    {
        auto& cache = shared_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        if (auto hit = cache_get_locked(cache.sponsor_segments, video_id, kDetailCacheTtl)) {
            return *hit;
        }
    }

    const auto response = this->client_->get(
        std::string(kSponsorBlockApiPrefix) + video_id,
        {{"User-Agent", "KaiTube/1.1.0"}});
    if (!response.has_value() || response->empty()) {
        return {};
    }

    const json root = json::parse(*response, nullptr, false);
    if (root.is_discarded() || !root.is_array()) {
        return {};
    }

    std::vector<SponsorSegment> segments;
    for (const auto& entry : root) {
        if (!entry.is_object() || !entry.contains("segment") || !entry.at("segment").is_array()
            || entry.at("segment").size() < 2) {
            continue;
        }
        const auto& seg = entry.at("segment");
        if (!seg.at(0).is_number() || !seg.at(1).is_number()) {
            continue;
        }
        SponsorSegment s;
        s.start = seg.at(0).get<double>();
        s.end = seg.at(1).get<double>();
        s.category = get_string(entry, "category");
        if (s.start >= 0.0 && s.end > s.start + 0.5) {
            segments.push_back(std::move(s));
        }
    }

    std::sort(segments.begin(), segments.end(), [](const SponsorSegment& a, const SponsorSegment& b) {
        return a.start < b.start;
    });

    {
        auto& cache = shared_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        cache_put_locked(cache.sponsor_segments, video_id, segments);
    }
    logf("sponsorblock: video=%s segments=%zu", video_id.c_str(), segments.size());
    return segments;
}

std::optional<CommentPage> YouTubeCatalogService::get_comments(const StreamItem& item) const {
    return this->fetch_comments_from_watch(item, 24);
}

std::string encode_search_filter_params(const SearchFilters& filters) {
    if (filters.empty()) {
        return {};
    }

    const std::string sort = to_lower(filters.sort_by);
    const std::string date = to_lower(filters.upload_date);
    const std::string dur = to_lower(filters.duration);
    const std::string type = to_lower(filters.type);

    std::vector<uint8_t> sub;
    if (date == "hour") {
        pb_write_field_varint(sub, 1, 1);
    } else if (date == "today") {
        pb_write_field_varint(sub, 1, 2);
    } else if (date == "week") {
        pb_write_field_varint(sub, 1, 3);
    } else if (date == "month") {
        pb_write_field_varint(sub, 1, 4);
    } else if (date == "year") {
        pb_write_field_varint(sub, 1, 5);
    }

    if (type == "video" || type == "live") {
        pb_write_field_varint(sub, 2, 1);
    } else if (type == "channel") {
        pb_write_field_varint(sub, 2, 2);
    } else if (type == "playlist") {
        pb_write_field_varint(sub, 2, 3);
    } else if (type == "movie") {
        pb_write_field_varint(sub, 2, 4);
    }

    if (dur == "short") {
        pb_write_field_varint(sub, 3, 1);
    } else if (dur == "long") {
        pb_write_field_varint(sub, 3, 2);
    } else if (dur == "medium") {
        pb_write_field_varint(sub, 3, 3);
    }

    if (type == "live") {
        pb_write_field_varint(sub, 8, 1);
    }

    std::vector<uint8_t> root;
    if (sort == "rating") {
        pb_write_field_varint(root, 1, 1);
    } else if (sort == "upload_date") {
        pb_write_field_varint(root, 1, 2);
    } else if (sort == "view_count") {
        pb_write_field_varint(root, 1, 3);
    } else if (sort == "relevance" && !sub.empty()) {
        pb_write_field_varint(root, 1, 0);
    }

    if (!sub.empty()) {
        pb_write_field_bytes(root, 2, sub);
    }

    return root.empty() ? std::string{} : base64_encode_bytes(root);
}

SearchResults YouTubeCatalogService::search(const std::string& query) const {
    return search(query, SearchFilters{});
}

SearchResults YouTubeCatalogService::search(
    const std::string& query,
    const SearchFilters& filters) const {
    const AppSettings settings = SettingsStore::instance().settings();
    const bool allow_shorts = !settings.hide_short_videos
        || to_lower(filters.duration) == "short"
        || to_lower(filters.type) == "live";
    return fetch_search_results(query, 36, allow_shorts, filters);
}

namespace {

std::string extract_api_error_reason(const std::string& body) {
    if (body.empty()) {
        return {};
    }
    const json parsed = json::parse(body, nullptr, false);
    if (parsed.is_discarded() || !parsed.is_object()) {
        return {};
    }
    if (parsed.contains("error") && parsed.at("error").is_object()) {
        const auto& err_obj = parsed.at("error");
        const std::string msg = get_string(err_obj, "message");
        const std::string st = get_string(err_obj, "status");
        if (!msg.empty() && !st.empty()) {
            return st + ": " + msg;
        }
        return !msg.empty() ? msg : st;
    }
    return {};
}

bool execute_authenticated_mutation(
    HttpClient* client,
    AuthStore* auth_store,
    const LocaleProfile& locale,
    const char* action_name,
    const char* endpoint_url,
    const std::string& referer,
    const std::function<json(const json& client_ctx)>& build_payload,
    json* out_root,
    std::string* error_message) {
    std::string auth_err;
    if (!auth_store->load(&auth_err) || !auth_store->has_session()) {
        if (error_message) *error_message = auth_err.empty() ? "sign-in session required" : auth_err;
        return false;
    }

    const bool use_tv_oauth = auth_store->is_tv_oauth();
    auto send_once = [&](bool as_android_bearer, HttpResponse& out_resp, std::string& out_err) -> bool {
        json client_ctx;
        std::vector<HttpHeader> headers;
        if (use_tv_oauth) {
            if (as_android_bearer) {
                std::string token;
                if (!auth_store->ensure_fresh_access_token(client, &token, &out_err) || token.empty()) {
                    if (out_err.empty()) out_err = "TV OAuth token unavailable";
                    return false;
                }
                client_ctx = make_android_client_context(locale);
                headers = {
                    {"Authorization", "Bearer " + token},
                    {"Content-Type", "application/json"},
                    {"User-Agent", kAndroidUserAgent},
                    {"Accept-Language", locale.accept_language},
                    {"X-Youtube-Client-Name", "3"},
                    {"X-Youtube-Client-Version", kAndroidClientVersion},
                };
            } else {
                client_ctx = make_tv_client_context(locale);
                headers = auth_store->build_tv_oauth_headers(client, &out_err);
                if (!out_err.empty() || headers.empty()) {
                    if (out_err.empty()) out_err = "TV OAuth token unavailable";
                    return false;
                }
                headers.push_back({"Accept-Language", locale.accept_language});
            }
        } else {
            client_ctx = make_web_client_context(locale);
            headers = auth_store->build_youtube_headers("https://www.youtube.com", referer, &out_err);
            if (!out_err.empty() || headers.empty()) {
                if (out_err.empty()) out_err = "cookie auth headers unavailable";
                return false;
            }
            headers.push_back({"Content-Type", "application/json"});
            headers.push_back({"User-Agent", kWebUserAgent});
            headers.push_back({"Accept-Language", locale.accept_language});
            headers.push_back({"X-Youtube-Client-Name", "1"});
            headers.push_back({"X-Youtube-Client-Version", kWebClientVersion});
        }

        const json payload = build_payload(client_ctx);
        out_resp = client->post_raw(endpoint_url, payload.dump(), headers);
        return true;
    };

    HttpResponse resp;
    std::string prep_err;
    if (!send_once(false, resp, prep_err)) {
        if (error_message) *error_message = prep_err;
        return false;
    }

    // If TVHTML5 rejects a write endpoint with 400/403, retry with ANDROID Bearer
    // (Google OAuth youtube scope is accepted by ANDROID InnerTube write endpoints).
    if (use_tv_oauth && resp.transport_ok && (resp.status_code == 400 || resp.status_code == 403)) {
        const std::string tv_reason = extract_api_error_reason(resp.body);
        logf("youtube: %s TVHTML5 rejected status=%ld reason=%s; retrying with ANDROID Bearer",
             action_name, resp.status_code, tv_reason.c_str());
        HttpResponse android_resp;
        std::string android_err;
        if (send_once(true, android_resp, android_err) && android_resp.transport_ok
            && android_resp.status_code >= 200 && android_resp.status_code < 300) {
            resp = std::move(android_resp);
        } else if (android_resp.transport_ok) {
            logf("youtube: %s ANDROID Bearer fallback status=%ld reason=%s",
                 action_name,
                 android_resp.status_code,
                 extract_api_error_reason(android_resp.body).c_str());
        }
    }

    if (!resp.transport_ok) {
        logf("youtube: %s transport failure mode=%s",
             action_name, use_tv_oauth ? "tv_oauth" : "cookie");
        if (error_message) *error_message = std::string(action_name) + " request failed (network)";
        return false;
    }

    if (resp.status_code < 200 || resp.status_code >= 300) {
        const std::string reason = extract_api_error_reason(resp.body);
        logf("youtube: %s HTTP error mode=%s status=%ld reason=%s",
             action_name,
             use_tv_oauth ? "tv_oauth" : "cookie",
             resp.status_code,
             reason.c_str());
        if (error_message) {
            if (resp.status_code == 401) {
                *error_message = use_tv_oauth
                    ? newpipe::ui("YouTube TV session expired. Please sign in again.")
                    : newpipe::ui("YouTube rejected the saved cookie session. Import fresh cookies from the active YouTube account.");
            } else if (!reason.empty()) {
                *error_message = "HTTP " + std::to_string(resp.status_code) + ": " + reason;
            } else {
                *error_message = std::string(action_name) + " failed (HTTP " + std::to_string(resp.status_code) + ")";
            }
        }
        return false;
    }

    const json root = resp.body.empty() ? json::object() : json::parse(resp.body, nullptr, false);
    if (root.is_discarded() || root.contains("error")) {
        const std::string reason = extract_api_error_reason(resp.body);
        logf("youtube: %s API error mode=%s reason=%s",
             action_name, use_tv_oauth ? "tv_oauth" : "cookie", reason.c_str());
        if (error_message) {
            *error_message = !reason.empty()
                ? reason
                : (std::string("YouTube rejected ") + action_name + " request");
        }
        return false;
    }

    if (out_root) {
        *out_root = root;
    }
    return true;
}

}  // namespace

bool YouTubeCatalogService::set_video_like(
    const std::string& video_id,
    bool liked,
    std::string* error_message) const {
    if (video_id.empty()) {
        if (error_message) *error_message = "missing video ID";
        return false;
    }
    const AppSettings settings = SettingsStore::instance().settings();
    const LocaleProfile locale = current_locale_profile(settings);

    if (!execute_authenticated_mutation(
            this->client_,
            this->auth_store_,
            locale,
            liked ? "like" : "removelike",
            liked ? kLikeApiUrl : kRemoveLikeApiUrl,
            "https://www.youtube.com/watch?v=" + video_id,
            [&](const json& client_ctx) {
                return json{
                    {"target", {{"videoId", video_id}}},
                    {"context", {{"client", client_ctx}}},
                };
            },
            nullptr,
            error_message)) {
        return false;
    }

    {
        auto& cache = shared_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        cache.playlist_feeds.clear();
        const std::string watch_url = "https://www.youtube.com/watch?v=" + video_id;
        if (auto it = cache.details.find(watch_url); it != cache.details.end()) {
            it->second.value.is_liked = liked;
        }
    }
    if (error_message) error_message->clear();
    logf("youtube: set_video_like video=%s liked=%d mode=%s",
         video_id.c_str(), liked ? 1 : 0, this->auth_store_->is_tv_oauth() ? "tv_oauth" : "cookie");
    return true;
}

bool YouTubeCatalogService::set_channel_subscribed(
    const std::string& channel_id,
    bool subscribed,
    std::string* error_message) const {
    if (channel_id.empty()) {
        if (error_message) *error_message = "missing channel ID";
        return false;
    }
    const AppSettings settings = SettingsStore::instance().settings();
    const LocaleProfile locale = current_locale_profile(settings);

    if (!execute_authenticated_mutation(
            this->client_,
            this->auth_store_,
            locale,
            subscribed ? "subscribe" : "unsubscribe",
            subscribed ? kSubscribeApiUrl : kUnsubscribeApiUrl,
            "https://www.youtube.com/channel/" + channel_id,
            [&](const json& client_ctx) {
                return json{
                    {"channelIds", json::array({channel_id})},
                    {"context", {{"client", client_ctx}}},
                };
            },
            nullptr,
            error_message)) {
        return false;
    }

    {
        auto& cache = shared_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        cache.auth_browse_feeds.clear();
        for (auto& kv : cache.details) {
            if (kv.second.value.channel_id == channel_id || kv.second.value.item.channel_id == channel_id) {
                kv.second.value.is_subscribed = subscribed;
            }
        }
    }
    if (error_message) error_message->clear();
    logf("youtube: set_channel_subscribed channel=%s subscribed=%d mode=%s",
         channel_id.c_str(), subscribed ? 1 : 0, this->auth_store_->is_tv_oauth() ? "tv_oauth" : "cookie");
    return true;
}

bool YouTubeCatalogService::add_to_watch_later(
    const std::string& video_id,
    std::string* error_message) const {
    if (video_id.empty()) {
        if (error_message) *error_message = "missing video ID";
        return false;
    }
    const AppSettings settings = SettingsStore::instance().settings();
    const LocaleProfile locale = current_locale_profile(settings);

    json root;
    if (!execute_authenticated_mutation(
            this->client_,
            this->auth_store_,
            locale,
            "watch_later",
            kEditPlaylistApiUrl,
            "https://www.youtube.com/watch?v=" + video_id,
            [&](const json& client_ctx) {
                return json{
                    {"playlistId", "WL"},
                    {"actions", json::array({
                        {{"addedVideoId", video_id}, {"action", "ACTION_ADD_VIDEO"}}
                    })},
                    {"context", {{"client", client_ctx}}},
                };
            },
            &root,
            error_message)) {
        return false;
    }

    const std::string status = get_string(root, "status");
    if (!status.empty() && status != "STATUS_SUCCEEDED") {
        if (error_message) *error_message = "Watch Later status: " + status;
        return false;
    }

    {
        auto& cache = shared_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        cache.playlist_feeds.clear();
    }
    if (error_message) error_message->clear();
    logf("youtube: add_to_watch_later video=%s mode=%s",
         video_id.c_str(), this->auth_store_->is_tv_oauth() ? "tv_oauth" : "cookie");
    return true;
}

bool YouTubeCatalogService::send_feedback(
    const std::string& feedback_token,
    std::string* error_message) const {
    if (feedback_token.empty()) {
        if (error_message) *error_message = "missing feedback token";
        return false;
    }
    const AppSettings settings = SettingsStore::instance().settings();
    const LocaleProfile locale = current_locale_profile(settings);

    if (!execute_authenticated_mutation(
            this->client_,
            this->auth_store_,
            locale,
            "feedback",
            kFeedbackApiUrl,
            "https://www.youtube.com/",
            [&](const json& client_ctx) {
                return json{
                    {"feedbackTokens", json::array({feedback_token})},
                    {"isFeedbackTokenUnencrypted", false},
                    {"shouldMerge", false},
                    {"context", {{"client", client_ctx}}},
                };
            },
            nullptr,
            error_message)) {
        return false;
    }

    {
        auto& cache = shared_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        cache.auth_browse_feeds.clear();
        for (const auto& disk_key : cache.home_disk_keys) {
            disk_cache_remove("home", disk_key);
        }
        cache.home_disk_keys.clear();
    }
    if (error_message) error_message->clear();
    logf("youtube: send_feedback ok mode=%s", this->auth_store_->is_tv_oauth() ? "tv_oauth" : "cookie");
    return true;
}

std::string YouTubeCatalogService::fetch_live_chat_continuation(const std::string& video_id) const {
    if (video_id.empty()) {
        return {};
    }
    const AppSettings settings = SettingsStore::instance().settings();
    const LocaleProfile locale = current_locale_profile(settings);

    auto extract_from_next = [](const json& root) -> std::string {
        const auto continuations = root.value("contents", json::object())
            .value("twoColumnWatchNextResults", json::object())
            .value("conversationBar", json::object())
            .value("liveChatRenderer", json::object())
            .value("continuations", json::array());
        for (const auto& cont : continuations) {
            if (!cont.is_object()) continue;
            for (const char* key : {"reloadContinuationData", "invalidationContinuationData",
                                    "timedContinuationData", "liveChatReplayContinuationData"}) {
                if (cont.contains(key) && cont.at(key).is_object()) {
                    const std::string token = get_string(cont.at(key), "continuation");
                    if (!token.empty()) {
                        return token;
                    }
                }
            }
        }

        std::string found;
        const auto walk = [&](const auto& self, const json& node) -> void {
            if (!found.empty()) return;
            if (node.is_object()) {
                if (node.contains("liveChatRenderer") && node.at("liveChatRenderer").is_object()) {
                    for (const auto& cont : node.at("liveChatRenderer").value("continuations", json::array())) {
                        if (!cont.is_object()) continue;
                        for (const char* key : {"reloadContinuationData", "invalidationContinuationData",
                                                "timedContinuationData", "liveChatReplayContinuationData"}) {
                            if (cont.contains(key) && cont.at(key).is_object()) {
                                found = get_string(cont.at(key), "continuation");
                                if (!found.empty()) return;
                            }
                        }
                    }
                }
                for (const auto& entry : node.items()) {
                    self(self, entry.value());
                    if (!found.empty()) return;
                }
            } else if (node.is_array()) {
                for (const auto& child : node) {
                    self(self, child);
                    if (!found.empty()) return;
                }
            }
        };
        walk(walk, root);
        return found;
    };

    json payload = {
        {"videoId", video_id},
        {"context", {{"client", make_web_client_context(locale)}}},
    };
    if (const auto response = this->client_->post(kNextApiUrl, payload.dump(), make_web_headers(locale));
        response.has_value() && !response->empty()) {
        const json root = json::parse(*response, nullptr, false);
        if (!root.is_discarded() && root.is_object()) {
            const std::string token = extract_from_next(root);
            if (!token.empty()) {
                logf("live_chat: video=%s cont_found=1 source=next", video_id.c_str());
                return token;
            }
        }
    }

    // Fallback: YouTube popout live chat page directly embeds liveChatContinuation.
    const std::string popout_url = "https://www.youtube.com/live_chat?is_popout=1&v=" + video_id;
    if (const auto html = this->client_->get(
            popout_url,
            {{"User-Agent", kWebUserAgent}, {"Accept-Language", locale.accept_language}});
        html.has_value() && !html->empty()) {
        const std::string marker = "\"continuation\":\"";
        const size_t pos = html->find(marker);
        if (pos != std::string::npos) {
            const size_t start = pos + marker.size();
            const size_t end = html->find('"', start);
            if (end != std::string::npos && end > start) {
                const std::string token = html->substr(start, end - start);
                logf("live_chat: video=%s cont_found=1 source=popout", video_id.c_str());
                return token;
            }
        }
    }

    logf("live_chat: video=%s cont_found=0", video_id.c_str());
    return {};
}

std::optional<LiveChatBatch> YouTubeCatalogService::fetch_live_chat(const std::string& continuation) const {
    if (continuation.empty()) {
        return std::nullopt;
    }
    const AppSettings settings = SettingsStore::instance().settings();
    const LocaleProfile locale = current_locale_profile(settings);

    json payload = {
        {"continuation", continuation},
        {"context", {{"client", make_web_client_context(locale)}}},
    };
    const auto response = this->client_->post(kLiveChatApiUrl, payload.dump(), make_web_headers(locale));
    if (!response.has_value() || response->empty()) {
        return std::nullopt;
    }
    const json root = json::parse(*response, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        return std::nullopt;
    }

    const json lc = root.value("continuationContents", json::object())
                        .value("liveChatContinuation", json::object());
    if (lc.empty()) {
        return std::nullopt;
    }

    LiveChatBatch batch;
    for (const auto& action : lc.value("actions", json::array())) {
        if (!action.is_object()) continue;
        const json item = action.value("addChatItemAction", json::object()).value("item", json::object());
        if (item.empty()) continue;

        const json* renderer = nullptr;
        if (item.contains("liveChatTextMessageRenderer") && item.at("liveChatTextMessageRenderer").is_object()) {
            renderer = &item.at("liveChatTextMessageRenderer");
        } else if (item.contains("liveChatPaidMessageRenderer") && item.at("liveChatPaidMessageRenderer").is_object()) {
            renderer = &item.at("liveChatPaidMessageRenderer");
        }
        if (!renderer) continue;

        LiveChatMessage msg;
        msg.author = get_text(renderer->value("authorName", json::object()));
        msg.text = get_chat_message_text(renderer->value("message", json::object()));
        for (const auto& badge : renderer->value("authorBadges", json::array())) {
            if (!badge.is_object()) continue;
            const std::string icon_type = get_string(
                badge.value("liveChatAuthorBadgeRenderer", json::object()).value("icon", json::object()),
                "iconType");
            if (icon_type == "OWNER") {
                msg.is_owner = true;
            } else if (icon_type == "MODERATOR") {
                msg.is_moderator = true;
            }
        }
        if (!msg.author.empty() && !msg.text.empty()) {
            batch.messages.push_back(std::move(msg));
        }
    }

    for (const auto& cont : lc.value("continuations", json::array())) {
        if (!cont.is_object()) continue;
        for (const char* key : {"invalidationContinuationData", "timedContinuationData", "reloadContinuationData"}) {
            if (cont.contains(key) && cont.at(key).is_object()) {
                const auto& data = cont.at(key);
                const std::string next_token = get_string(data, "continuation");
                if (!next_token.empty()) {
                    batch.next_continuation = next_token;
                    const int timeout_ms = data.value("timeoutMs", 3000);
                    batch.poll_interval_ms = std::clamp(timeout_ms, 1500, 15000);
                    break;
                }
            }
        }
        if (!batch.next_continuation.empty()) {
            break;
        }
    }

    return batch;
}

std::optional<StreamDetail> YouTubeCatalogService::get_stream_detail(const std::string& url) const {
    {
        auto& cache = shared_cache();
        std::lock_guard<std::mutex> lock(cache.mutex);
        if (auto hit = cache_get_locked(cache.details, url, kDetailCacheTtl)) {
            if (!hit->description.empty() || !hit->related_items.empty()) {
                error_message_.clear();
                return hit;
            }
        }
    }

    return this->fetch_stream_detail_from_player(url);
}

void YouTubeCatalogService::cache_stream_details(const std::vector<StreamItem>& items) const {
    auto& cache = shared_cache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    for (const auto& item : items) {
        if (item.url.empty()) {
            continue;
        }
        StreamDetail detail;
        if (auto existing = cache_get_locked(cache.details, item.url, kDetailCacheTtl)) {
            detail = *existing;
        }
        detail.item = item;
        cache_put_locked(cache.details, item.url, std::move(detail));
    }
}

void YouTubeCatalogService::cache_stream_detail(const StreamDetail& detail) const {
    if (detail.item.url.empty()) {
        return;
    }
    auto& cache = shared_cache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    cache_put_locked(cache.details, detail.item.url, detail);
}

void YouTubeCatalogService::invalidate_auth_caches() {
    auto& cache = shared_cache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    cache.auth_browse_feeds.clear();
    cache.auth_reload_tokens.clear();
    cache.last_auth_browse_snapshots.clear();
    cache.account_playlists.clear();
    cache.playlist_feeds.clear();
    for (const auto& disk_key : cache.home_disk_keys) {
        disk_cache_remove("home", disk_key);
    }
    cache.home_disk_keys.clear();
}

}  // namespace newpipe

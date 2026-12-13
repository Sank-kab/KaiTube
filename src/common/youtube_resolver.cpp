// SPDX-License-Identifier: GPL-3.0-or-later
#include "newpipe/youtube_resolver.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <future>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <vector>

#include "nlohmann/json.hpp"
#include "newpipe/auth_store.hpp"
#include "newpipe/log.hpp"
#include "newpipe/settings_store.hpp"
#include "newpipe/ump.hpp"

#ifdef __SWITCH__
#include <switch.h>
#endif

namespace newpipe {
namespace {

using nlohmann::json;

constexpr const char* kPlayerApiUrl = "https://www.youtube.com/youtubei/v1/player?prettyPrint=false";
constexpr const char* kAndroidClientVersion = "20.42.38";
constexpr const char* kAndroidUserAgent =
    "com.google.android.youtube/20.42.38 (Linux; U; Android 14) gzip";
#ifdef __SWITCH__
constexpr const char* kAndroidVrClientVersion = "1.65.10";
constexpr const char* kAndroidVrUserAgent =
    "com.google.android.apps.youtube.vr.oculus/1.65.10 "
    "(Linux; U; Android 12L; eureka-user Build/SQ3A.220605.009.A1) gzip";
#endif
// Apple Vision Pro (visionOS) client. Returns full-length streams (direct URLs
// and HLS manifest) without a PO token. Requires visitorData in client context.
constexpr const char* kVisionOsUserAgent =
    "com.google.ios.youtube/1.02 (RealityDevice17,1; U; CPU visionOS 26_5 like Mac OS X)";
constexpr const char* kWebClientVersion = "2.20261115.01.00";
constexpr const char* kWebUserAgent =
    "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/142.0.0.0 Safari/537.36";
constexpr const char* kTvEmbedClientVersion = "2.0";
constexpr const char* kTvEmbedUserAgent =
    "Mozilla/5.0 (ChromiumStylePlatform) Cobalt/Version";
constexpr const char* kYoutubeOriginHeader = "Origin: https://www.youtube.com";

struct LocaleProfile {
    const char* hl;
    const char* gl;
    const char* accept_language;
    const char* tz;
};

LocaleProfile locale_profile_for_setting(const std::string& lang) {
    if (lang == "it") return {"it", "IT", "it-IT,it;q=0.9,en-US;q=0.8", "Europe.Rome"};
    if (lang == "fr") return {"fr", "FR", "fr-FR,fr;q=0.9,en-US;q=0.8", "Europe.Paris"};
    if (lang == "de") return {"de", "DE", "de-DE,de;q=0.9,en-US;q=0.8", "Europe.Berlin"};
    if (lang == "es") return {"es", "ES", "es-ES,es;q=0.9,en-US;q=0.8", "Europe.Madrid"};
    if (lang == "pt") return {"pt", "BR", "pt-BR,pt;q=0.9,en-US;q=0.8", "America.Sao_Paulo"};
    if (lang == "ko") return {"ko", "KR", "ko-KR,ko;q=0.9,en-US;q=0.8", "Asia.Seoul"};
    return {"en", "US", "en-US,en;q=0.9", "America.New_York"};
}

std::string trim_copy(std::string value) {
    auto not_space = [](unsigned char ch) { return !std::isspace(ch); };
    value.erase(value.begin(), std::find_if(value.begin(), value.end(), not_space));
    value.erase(std::find_if(value.rbegin(), value.rend(), not_space).base(), value.end());
    return value;
}

std::string to_lower(std::string value) {
    std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
        return static_cast<char>(std::tolower(ch));
    });
    return value;
}

std::string audio_lang_from_track_id(const std::string& track_id) {
    const size_t dot = track_id.find('.');
    return dot == std::string::npos ? track_id : track_id.substr(0, dot);
}

void merge_audio_track_options(
    std::vector<AudioTrackOption>& dst,
    const std::vector<AudioTrackOption>& src) {
    for (const auto& track : src) {
        if (track.id.empty()) {
            continue;
        }
        const std::string lower_id = to_lower(track.id);
        const std::string lower_lang = to_lower(track.language_code);
        auto it = std::find_if(dst.begin(), dst.end(), [&](const AudioTrackOption& existing) {
            if (to_lower(existing.id) == lower_id) {
                return true;
            }
            if (!lower_lang.empty() && !existing.language_code.empty()
                && to_lower(existing.language_code) == lower_lang
                && existing.is_original == track.is_original) {
                return true;
            }
            return false;
        });
        if (it == dst.end()) {
            dst.push_back(track);
        } else {
            if (it->label.empty() && !track.label.empty()) it->label = track.label;
            if (it->language_code.empty() && !track.language_code.empty()) it->language_code = track.language_code;
            it->is_default = it->is_default || track.is_default;
            it->is_original = it->is_original || track.is_original;
        }
    }
    std::stable_sort(dst.begin(), dst.end(), [](const AudioTrackOption& a, const AudioTrackOption& b) {
        if (a.is_original != b.is_original) return a.is_original;
        if (a.is_default != b.is_default) return a.is_default;
        return to_lower(a.label) < to_lower(b.label);
    });
}

std::string get_string(const json& node, const char* key);

std::vector<AudioTrackOption> collect_adaptive_audio_tracks(const json& adaptive_formats) {
    std::vector<AudioTrackOption> tracks;
    if (!adaptive_formats.is_array()) {
        return tracks;
    }
    for (const auto& format : adaptive_formats) {
        if (!format.is_object() || !format.contains("url") || !format.at("url").is_string()) {
            continue;
        }
        const std::string mime = get_string(format, "mimeType");
        if (mime.find("audio/mp4") == std::string::npos && mime.find("audio/webm") == std::string::npos) {
            continue;
        }
        if (!format.contains("audioTrack") || !format.at("audioTrack").is_object()) {
            continue;
        }
        const auto& track = format.at("audioTrack");
        const std::string raw_id = get_string(track, "id");
        const std::string display_name = get_string(track, "displayName");
        const std::string id = !raw_id.empty() ? raw_id : display_name;
        if (id.empty()) {
            continue;
        }
        const std::string lower_name = to_lower(display_name);
        const std::string lower_id = to_lower(id);

        AudioTrackOption option;
        option.id = id;
        option.language_code = audio_lang_from_track_id(raw_id);
        option.label = !display_name.empty() ? display_name : id;
        option.is_default = track.value("audioIsDefault", false);
        option.is_original = lower_name.find("original") != std::string::npos
            || lower_id.find("original") != std::string::npos
            || lower_id.find(".4") != std::string::npos;
        merge_audio_track_options(tracks, {option});
    }
    return tracks;
}

std::optional<StoryboardSpec> extract_storyboard_from_player(const json& root) {
    if (!root.is_object()) {
        return std::nullopt;
    }
    const std::string spec_str = root.value("storyboards", json::object())
        .value("playerStoryboardSpecRenderer", json::object())
        .value("spec", std::string{});
    if (spec_str.empty()) {
        return std::nullopt;
    }
    auto parsed = parse_storyboard_spec(spec_str);
    if (!parsed.has_value()) {
        return std::nullopt;
    }
    if (parsed->interval_ms <= 0.0 && parsed->tile_count > 0) {
        const std::string len_str = get_string(root.value("videoDetails", json::object()), "lengthSeconds");
        if (!len_str.empty()) {
            try {
                const double length_sec = std::stod(len_str);
                if (length_sec > 0.0) {
                    parsed->interval_ms = (length_sec * 1000.0) / static_cast<double>(parsed->tile_count);
                }
            } catch (...) {
            }
        }
    }
    return parsed->valid() ? parsed : std::nullopt;
}

std::vector<ChapterMarker> extract_chapters_from_player(const json& root) {
    if (!root.is_object()) {
        return {};
    }
    const std::string description = get_string(root.value("videoDetails", json::object()), "shortDescription");
    return parse_chapters_from_description(description);
}

bool is_live_player_response(const json& root) {
    if (!root.is_object()) {
        return false;
    }
    const json details = root.value("videoDetails", json::object());
    if (details.value("isLive", false)
        || details.value("isLiveNow", false)
        || details.value("isUpcoming", false)) {
        return true;
    }
    const std::string len_str = get_string(details, "lengthSeconds");
    if (details.value("isLiveContent", false) && (len_str.empty() || len_str == "0")) {
        return true;
    }
    const json playability = root.value("playabilityStatus", json::object());
    if (playability.contains("liveStreamability")
        && playability.at("liveStreamability").is_object()
        && !playability.at("liveStreamability").empty()
        && (len_str.empty() || len_str == "0" || !details.contains("lengthSeconds"))) {
        return true;
    }
    return false;
}

bool is_live_hls_manifest(const std::string& manifest_body, bool zero_duration_hint) {
    if (manifest_body.empty()) {
        return false;
    }
    if (manifest_body.find("#EXT-X-PLAYLIST-TYPE:EVENT") != std::string::npos) {
        return true;
    }
    if (zero_duration_hint
        && manifest_body.find("#EXT-X-ENDLIST") == std::string::npos
        && manifest_body.find("#EXT-X-PLAYLIST-TYPE:VOD") == std::string::npos) {
        return true;
    }
    return false;
}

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
        if (node.contains("simpleText") && node.at("simpleText").is_string()) {
            return node.at("simpleText").get<std::string>();
        }
        if (node.contains("runs") && node.at("runs").is_array()) {
            std::string out;
            for (const auto& run : node.at("runs")) {
                out += get_string(run, "text");
            }
            return out;
        }
    }
    return {};
}

std::string detect_video_codec(const std::string& codecs_or_mime) {
    const std::string lower = to_lower(codecs_or_mime);
    if (lower.find("avc1") != std::string::npos || lower.find("h264") != std::string::npos) {
        return "avc1";
    }
    if (lower.find("vp09") != std::string::npos || lower.find("vp9") != std::string::npos) {
        return "vp09";
    }
    if (lower.find("av01") != std::string::npos || lower.find("av1") != std::string::npos) {
        return "av01";
    }
    return {};
}

std::string codec_display_tag(const std::string& codec) {
    if (codec == "vp09") return "VP9";
    if (codec == "av01") return "AV1";
    return "AVC";
}

// Higher rank = more preferred at the same height.
// <= 1080p: prefer H.264 (avc1) for broad compatibility, fallback to VP9 / AV1.
// > 1080p (1440p / 2160p): prefer VP9 > AV1 > H.264 (hardware decode on Switch 2).
int video_codec_rank(const std::string& codec, int preferred_height) {
    if (preferred_height > 1080) {
        if (codec == "vp09") return 3;
        if (codec == "av01") return 2;
        if (codec == "avc1") return 1;
        return 0;
    }
    if (codec == "avc1") return 3;
    if (codec == "vp09") return 2;
    if (codec == "av01") return 1;
    return 0;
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

std::optional<std::string> extract_path_video_id(
    const std::string& url,
    const std::string& marker,
    bool stop_at_next_slash) {
    const size_t pos = url.find(marker);
    if (pos == std::string::npos) {
        return std::nullopt;
    }

    const size_t id_start = pos + marker.size();
    size_t id_end = url.find_first_of("?#", id_start);
    if (stop_at_next_slash) {
        const size_t slash = url.find('/', id_start);
        if (slash != std::string::npos && (id_end == std::string::npos || slash < id_end)) {
            id_end = slash;
        }
    }

    if (id_start >= url.size()) {
        return std::nullopt;
    }

    return url.substr(id_start, id_end == std::string::npos ? std::string::npos : id_end - id_start);
}

std::optional<json> pick_preferred_format(const json& formats, int preferred_height) {
    if (!formats.is_array()) {
        return std::nullopt;
    }

    std::optional<json> preferred_height_match;
    std::optional<json> best_under_match;
    std::optional<json> best_over_match;
    int best_under_height_value = -1;
    int best_over_height_value = 1 << 30;

    for (const auto& format : formats) {
        if (!format.is_object() || !format.contains("url") || !format.at("url").is_string()) {
            continue;
        }

        const std::string mime = get_string(format, "mimeType");
        if (mime.find("video/mp4") == std::string::npos) {
            continue;
        }

        const int itag = format.value("itag", -1);
        if (itag == 22 && preferred_height >= 720) {
            return format;
        }

        const int height = format.value("height", -1);
        if (height == preferred_height) {
            preferred_height_match = format;
            continue;
        }

        if (height > 0 && height < preferred_height) {
            if (!best_under_match.has_value() || height > best_under_height_value) {
                best_under_match = format;
                best_under_height_value = height;
            }
            continue;
        }

        if (height > preferred_height
            && (!best_over_match.has_value() || height < best_over_height_value)) {
            best_over_match = format;
            best_over_height_value = height;
        }
    }

    if (preferred_height_match.has_value()) {
        return preferred_height_match;
    }

    if (best_under_match.has_value()) {
        return best_under_match;
    }

    if (best_over_match.has_value()) {
        return best_over_match;
    }

    return std::nullopt;
}

int effective_quality_height(int width, int height) {
    if (height <= 0) {
        return -1;
    }
    if (width <= 0) {
        return height;
    }
    if (height > width) {
        // Portrait video (e.g. 1080x1920 -> 1080p, 2160x3840 -> 2160p).
        return width;
    }
    // Landscape / ultrawide (e.g. 3840x1600 -> 2160p, 1920x1080 -> 1080p).
    return std::max(height, (width * 9 + 8) / 16);
}

int snap_standard_quality_height(int height) {
    if (height <= 0) {
        return 0;
    }
    if (height <= 480) {
        return 360;
    }
    if (height <= 900) {
        return 720;
    }
    if (height <= 1260) {
        return 1080;
    }
    if (height <= 1800) {
        return 1440;
    }
    return 2160;
}

void add_available_height(std::vector<int>& heights, int raw_height) {
    const int bucket = snap_standard_quality_height(raw_height);
    if (bucket <= 0) {
        return;
    }
    if (std::find(heights.begin(), heights.end(), bucket) == heights.end()) {
        heights.push_back(bucket);
        std::sort(heights.begin(), heights.end());
    }
}

void merge_available_heights(std::vector<int>& dst, const std::vector<int>& src) {
    for (int h : src) {
        add_available_height(dst, h);
    }
}

void collect_progressive_heights(const json& formats, std::vector<int>& out_heights) {
    if (!formats.is_array()) {
        return;
    }
    for (const auto& format : formats) {
        if (!format.is_object() || !format.contains("url") || !format.at("url").is_string()
            || format.at("url").get<std::string>().empty()) {
            continue;
        }
        const std::string mime = get_string(format, "mimeType");
        if (mime.find("video/mp4") == std::string::npos) {
            continue;
        }
        const int height = effective_quality_height(
            format.value("width", 0),
            format.value("height", -1));
        if (height > 0) {
            add_available_height(out_heights, height);
        }
    }
}

void collect_adaptive_video_heights(const json& adaptive_formats, std::vector<int>& out_heights) {
    if (!adaptive_formats.is_array()) {
        return;
    }
    for (const auto& format : adaptive_formats) {
        if (!format.is_object() || !format.contains("url") || !format.at("url").is_string()
            || format.at("url").get<std::string>().empty()) {
            continue;
        }
        const std::string mime = get_string(format, "mimeType");
        if ((mime.find("video/mp4") == std::string::npos && mime.find("video/webm") == std::string::npos)
            || mime.find("mp4a") != std::string::npos) {
            continue;
        }
        if (detect_video_codec(mime).empty()) {
            continue;
        }
        const int height = effective_quality_height(
            format.value("width", 0),
            format.value("height", -1));
        if (height > 0) {
            add_available_height(out_heights, height);
        }
    }
}

std::optional<ResolvedPlayback> build_progressive_playback(
    const std::optional<json>& selected,
    const std::string& video_id,
    const std::string& user_agent = kAndroidUserAgent) {
    if (!selected.has_value()) {
        return std::nullopt;
    }

    ResolvedPlayback result;
    result.stream_url = get_string(*selected, "url");
    result.referer = "https://www.youtube.com/watch?v=" + video_id;
    result.http_header_fields = kYoutubeOriginHeader;
    result.user_agent = user_agent;
    result.quality_label = get_string(*selected, "qualityLabel");
    result.selected_height = effective_quality_height(
        selected->value("width", 0),
        selected->value("height", 360));
    if (result.selected_height <= 0) {
        result.selected_height = 360;
    }
    result.video_codec = detect_video_codec(get_string(*selected, "mimeType"));
    if (result.video_codec.empty()) {
        result.video_codec = "avc1";
    }
    return result.stream_url.empty() ? std::nullopt : std::optional<ResolvedPlayback>(std::move(result));
}

struct SelectedAdaptiveVideo {
    json format;
    std::string codec;
    int height = -1;
};

std::optional<SelectedAdaptiveVideo> pick_preferred_adaptive_video_format(
    const json& adaptive_formats,
    int preferred_height) {
    if (!adaptive_formats.is_array()) {
        return std::nullopt;
    }

    std::optional<SelectedAdaptiveVideo> exact_match;
    int exact_codec_rank = -1;
    int exact_fps = -1;

    std::optional<SelectedAdaptiveVideo> best_under_match;
    int best_under_height = -1;
    int best_under_codec_rank = -1;
    int best_under_fps = -1;

    std::optional<SelectedAdaptiveVideo> best_over_match;
    int best_over_height = 1 << 30;
    int best_over_codec_rank = -1;
    int best_over_fps = -1;

    for (const auto& format : adaptive_formats) {
        if (!format.is_object() || !format.contains("url") || !format.at("url").is_string()) {
            continue;
        }

        const std::string mime = get_string(format, "mimeType");
        if ((mime.find("video/mp4") == std::string::npos && mime.find("video/webm") == std::string::npos)
            || mime.find("mp4a") != std::string::npos) {
            continue;
        }

        const std::string codec = detect_video_codec(mime);
        if (codec.empty()) {
            continue;
        }

        const int height = effective_quality_height(
            format.value("width", 0),
            format.value("height", -1));
        if (height <= 0) {
            continue;
        }
        const int rank = video_codec_rank(codec, preferred_height);
        const int fps = format.value("fps", 30);

        if (height == preferred_height) {
            if (!exact_match.has_value()
                || rank > exact_codec_rank
                || (rank == exact_codec_rank && fps > exact_fps)) {
                exact_match = SelectedAdaptiveVideo{format, codec, height};
                exact_codec_rank = rank;
                exact_fps = fps;
            }
            continue;
        }

        if (height < preferred_height) {
            if (!best_under_match.has_value()
                || height > best_under_height
                || (height == best_under_height && (rank > best_under_codec_rank
                    || (rank == best_under_codec_rank && fps > best_under_fps)))) {
                best_under_match = SelectedAdaptiveVideo{format, codec, height};
                best_under_height = height;
                best_under_codec_rank = rank;
                best_under_fps = fps;
            }
            continue;
        }

        if (height > preferred_height) {
            if (!best_over_match.has_value()
                || height < best_over_height
                || (height == best_over_height && (rank > best_over_codec_rank
                    || (rank == best_over_codec_rank && fps > best_over_fps)))) {
                best_over_match = SelectedAdaptiveVideo{format, codec, height};
                best_over_height = height;
                best_over_codec_rank = rank;
                best_over_fps = fps;
            }
        }
    }

    if (exact_match.has_value()) {
        return exact_match;
    }

    if (best_under_match.has_value()) {
        return best_under_match;
    }

    return best_over_match;
}

std::optional<json> pick_preferred_adaptive_audio_format(
    const json& adaptive_formats,
    const std::string& preferred_lang = {},
    const std::string& preferred_audio_track_id = {},
    std::string* out_selected_track_id = nullptr) {
    if (!adaptive_formats.is_array()) {
        return std::nullopt;
    }

    std::optional<json> preferred;
    int preferred_score = -1;
    int preferred_bitrate = -1;
    std::string preferred_track_id;
    const std::string lower_pref = to_lower(preferred_lang);
    const std::string lower_override = to_lower(preferred_audio_track_id);

    for (const auto& format : adaptive_formats) {
        if (!format.is_object() || !format.contains("url") || !format.at("url").is_string()) {
            continue;
        }

        const std::string mime = get_string(format, "mimeType");
        const bool is_mp4_audio = mime.find("audio/mp4") != std::string::npos;
        const bool is_webm_audio = mime.find("audio/webm") != std::string::npos;
        if (!is_mp4_audio && !is_webm_audio) {
            continue;
        }

        int score = is_mp4_audio ? 11 : 1;
        std::string current_track_id;
        if (format.contains("audioTrack") && format.at("audioTrack").is_object()) {
            const auto& track = format.at("audioTrack");
            const std::string raw_display_name = get_string(track, "displayName");
            const std::string raw_track_id = get_string(track, "id");
            current_track_id = !raw_track_id.empty() ? raw_track_id : raw_display_name;
            const std::string display_name = to_lower(raw_display_name);
            const std::string track_id = to_lower(current_track_id);
            const std::string track_lang = to_lower(audio_lang_from_track_id(raw_track_id));
            const bool is_default = track.value("audioIsDefault", false);

            if (!lower_override.empty()) {
                if (track_id == lower_override || display_name == lower_override) {
                    score += 100;
                } else if (!track_lang.empty()
                           && (track_lang == lower_override
                               || track_lang.rfind(lower_override + "-", 0) == 0)) {
                    score += 50;
                }
            }

            if (display_name.find("original") != std::string::npos
                || track_id.find(".4") != std::string::npos) {
                score += 3;
            } else if (!lower_pref.empty()
                       && (track_id.rfind(lower_pref, 0) == 0 || display_name.find(lower_pref) != std::string::npos)) {
                score += 2;
            } else if (is_default) {
                score += 1;
            }
        }

        const int bitrate = format.value("bitrate", 0);
        if (!preferred.has_value()
            || score > preferred_score
            || (score == preferred_score && bitrate > preferred_bitrate)) {
            preferred = format;
            preferred_score = score;
            preferred_bitrate = bitrate;
            preferred_track_id = current_track_id;
        }
    }

    if (out_selected_track_id) {
        *out_selected_track_id = preferred_track_id;
    }
    return preferred;
}

std::optional<ResolvedPlayback> build_adaptive_split_playback(
    const json& adaptive_formats,
    const std::string& video_id,
    int preferred_height,
    const std::string& preferred_lang = {},
    int* out_selected_height = nullptr,
    const std::string& user_agent = kAndroidUserAgent,
    const std::string& preferred_audio_track_id = {}) {
    const auto selected_video = pick_preferred_adaptive_video_format(adaptive_formats, preferred_height);
    std::string selected_track_id;
    const auto selected_audio = pick_preferred_adaptive_audio_format(
        adaptive_formats, preferred_lang, preferred_audio_track_id, &selected_track_id);
    if (!selected_video.has_value() || !selected_audio.has_value()) {
        return std::nullopt;
    }

    ResolvedPlayback result;
    result.stream_url = get_string(selected_video->format, "url");
    result.external_audio_url = get_string(*selected_audio, "url");
    result.referer = "https://www.youtube.com/watch?v=" + video_id;
    result.http_header_fields = kYoutubeOriginHeader;
    result.user_agent = user_agent;
    result.video_codec = selected_video->codec;
    result.available_audio_tracks = collect_adaptive_audio_tracks(adaptive_formats);
    result.selected_audio_track_id = selected_track_id;
    if (!selected_track_id.empty()) {
        result.audio_language = audio_lang_from_track_id(selected_track_id);
    }
    const int selected_height = selected_video->height > 0 ? selected_video->height : preferred_height;
    result.selected_height = selected_height;
    result.quality_label = std::to_string(selected_height) + "p " + codec_display_tag(selected_video->codec);
    if (result.stream_url.empty() || result.external_audio_url.empty()) {
        return std::nullopt;
    }
    if (out_selected_height) {
        *out_selected_height = selected_height;
    }

    logf("youtube: selected adaptive split video=%s height=%d codec=%s audio_itag=%d track=%s",
         video_id.c_str(),
         selected_height,
         selected_video->codec.c_str(),
         selected_audio->value("itag", -1),
         selected_track_id.c_str());
    return result;
}

std::optional<json> fetch_player_response(
    HttpClient* client,
    const std::string& video_id,
    const json& client_payload,
    const std::vector<HttpHeader>& headers,
    std::string& error_message,
    std::string* out_playability_status = nullptr) {
    json payload = {
        {"videoId", video_id},
        {"contentCheckOk", true},
        {"racyCheckOk", true},
        {"context", {{"client", client_payload}}},
    };
    const auto response_body = client->post(kPlayerApiUrl, payload.dump(), headers);
    if (!response_body.has_value() || response_body->empty()) {
        error_message = "YouTube player API request failed";
        return std::nullopt;
    }

    const json root = json::parse(*response_body, nullptr, false);
    if (root.is_discarded()) {
        error_message = "YouTube player response parse failed";
        return std::nullopt;
    }

    const json playability = root.value("playabilityStatus", json::object());
    const std::string playability_status = get_string(playability, "status");
    if (out_playability_status) {
        *out_playability_status = playability_status;
    }
    if (!playability_status.empty() && playability_status != "OK") {
        const std::string reason = get_string(playability, "reason");
        error_message = "YouTube playback unavailable: "
            + (reason.empty() ? playability_status : reason);
        return std::nullopt;
    }

    return root;
}

std::string generate_web_visitor_id() {
    constexpr char kVisitorAlphabet[] =
        "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
    static std::atomic<uint64_t> sequence{0};
    uint64_t state = static_cast<uint64_t>(
        std::chrono::high_resolution_clock::now().time_since_epoch().count())
        ^ (++sequence * 0x9e3779b97f4a7c15ULL);

    std::string result(11, 'A');
    for (char& ch : result) {
        state ^= state << 13U;
        state ^= state >> 7U;
        state ^= state << 17U;
        ch = kVisitorAlphabet[state & 0x3fU];
    }
    return result;
}

constexpr auto kVisitorDataCacheTtl = std::chrono::minutes(30);
constexpr auto kResolvedStreamCacheTtl = std::chrono::seconds(180);
constexpr size_t kMaxResolvedCacheEntries = 16;

struct ResolvedStreamCacheEntry {
    std::string key;
    ResolvedPlayback playback;
    std::chrono::steady_clock::time_point stored_at{};
};

struct ResolvedStreamCache {
    std::mutex mutex;
    std::vector<ResolvedStreamCacheEntry> entries;
};

ResolvedStreamCache& resolved_stream_cache() {
    static ResolvedStreamCache cache;
    return cache;
}

std::optional<ResolvedPlayback> get_cached_resolved_playback(const std::string& key) {
    auto& cache = resolved_stream_cache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    const auto now = std::chrono::steady_clock::now();
    for (auto it = cache.entries.begin(); it != cache.entries.end(); ) {
        if (now - it->stored_at >= kResolvedStreamCacheTtl) {
            it = cache.entries.erase(it);
        } else if (it->key == key) {
            return it->playback;
        } else {
            ++it;
        }
    }
    return std::nullopt;
}

void store_cached_resolved_playback(const std::string& key, const ResolvedPlayback& playback) {
    if (playback.is_live || playback.stream_url.empty()) {
        return;
    }
    auto& cache = resolved_stream_cache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    const auto now = std::chrono::steady_clock::now();
    cache.entries.erase(
        std::remove_if(cache.entries.begin(), cache.entries.end(),
                       [&](const ResolvedStreamCacheEntry& e) {
                           return e.key == key || (now - e.stored_at >= kResolvedStreamCacheTtl);
                       }),
        cache.entries.end());
    if (cache.entries.size() >= kMaxResolvedCacheEntries) {
        cache.entries.erase(cache.entries.begin());
    }
    cache.entries.push_back(ResolvedStreamCacheEntry{key, playback, now});
}

struct VisitorDataCache {
    std::mutex mutex;
    std::string value;
    std::chrono::steady_clock::time_point stored_at{};
};

VisitorDataCache& visitor_data_cache() {
    static VisitorDataCache cache;
    return cache;
}

std::string get_cached_visitor_data() {
    auto& cache = visitor_data_cache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    if (!cache.value.empty()
        && (std::chrono::steady_clock::now() - cache.stored_at) < kVisitorDataCacheTtl) {
        return cache.value;
    }
    return {};
}

void store_cached_visitor_data(const std::string& value) {
    if (value.empty()) {
        return;
    }
    auto& cache = visitor_data_cache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    cache.value = value;
    cache.stored_at = std::chrono::steady_clock::now();
}

void invalidate_cached_visitor_data() {
    auto& cache = visitor_data_cache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    cache.value.clear();
}

std::string fetch_web_visitor_data(
    HttpClient* client,
    const LocaleProfile& locale,
    std::string& error_message) {
    const auto response = client->get(
        "https://www.youtube.com/sw.js_data",
        {
            {"Accept-Language", locale.accept_language},
            {"Accept", "*/*"},
            {"User-Agent", kWebUserAgent},
            {"Referer", "https://www.youtube.com/sw.js"},
            {"Cookie", std::string("PREF=tz=") + locale.tz + ";VISITOR_INFO1_LIVE=" + generate_web_visitor_id() + ";"},
        });
    if (!response.has_value()) {
        error_message = "YouTube WEB session request failed";
        return {};
    }

    const size_t json_start = response->find('[');
    if (json_start == std::string::npos) {
        error_message = "YouTube WEB session parse failed";
        return {};
    }
    const json data = json::parse(response->substr(json_start), nullptr, false);
    if (data.is_discarded() || !data.is_array()) {
        error_message = "YouTube WEB session parse failed";
        return {};
    }

    try {
        const json& device_info = data.at(0).at(2).at(0).at(0);
        if (device_info.is_array() && device_info.size() > 13 && device_info.at(13).is_string()) {
            return device_info.at(13).get<std::string>();
        }
    } catch (const json::exception&) {
    }
    error_message = "YouTube WEB visitorData missing";
    return {};
}

std::vector<HttpHeader> android_player_headers(const std::string& cookie = {}) {
    std::vector<HttpHeader> headers = {
        {"Content-Type", "application/json"},
        {"User-Agent", kAndroidUserAgent},
        {"X-Youtube-Client-Name", "3"},
        {"X-Youtube-Client-Version", kAndroidClientVersion},
        {"Origin", "https://www.youtube.com"},
    };
    if (!cookie.empty()) {
        headers.push_back({"Cookie", cookie});
    }
    return headers;
}

std::vector<HttpHeader> tv_embed_player_headers() {
    return {
        {"Content-Type", "application/json"},
        {"User-Agent", kTvEmbedUserAgent},
        {"X-Youtube-Client-Name", "85"},
        {"X-Youtube-Client-Version", kTvEmbedClientVersion},
        {"Origin", "https://www.youtube.com"},
    };
}

#ifdef __SWITCH__
std::vector<HttpHeader> android_vr_player_headers() {
    return {
        {"Content-Type", "application/json"},
        {"User-Agent", kAndroidVrUserAgent},
        {"X-Youtube-Client-Name", "28"},
        {"X-Youtube-Client-Version", kAndroidVrClientVersion},
        {"Origin", "https://www.youtube.com"},
    };
}

void enable_ump(ResolvedPlayback& playback, int height) {
    playback.use_ump = true;
    playback.quality_label = std::to_string(height > 0 ? height : 720)
        + "p " + codec_display_tag(playback.video_codec) + " UMP";
}
#endif

// Word-boundary-aware HLS attribute parser (e.g. "BANDWIDTH" will not match
// "AVERAGE-BANDWIDTH", and commas inside quoted values are ignored).
std::string extract_attribute(const std::string& line, const std::string& key) {
    size_t pos = line.find(':');
    if (pos == std::string::npos) {
        pos = 0;
    } else {
        ++pos;
    }

    while (pos < line.size()) {
        while (pos < line.size() && (line[pos] == ',' || line[pos] == ' ' || line[pos] == '\t')) {
            ++pos;
        }
        if (pos >= line.size()) {
            break;
        }

        const size_t eq = line.find('=', pos);
        if (eq == std::string::npos) {
            break;
        }
        const std::string attr_name = line.substr(pos, eq - pos);
        size_t value_start = eq + 1;
        std::string attr_value;
        if (value_start < line.size() && line[value_start] == '"') {
            ++value_start;
            const size_t quote_end = line.find('"', value_start);
            if (quote_end == std::string::npos) {
                attr_value = line.substr(value_start);
                pos = line.size();
            } else {
                attr_value = line.substr(value_start, quote_end - value_start);
                pos = quote_end + 1;
            }
        } else {
            const size_t comma = line.find(',', value_start);
            if (comma == std::string::npos) {
                attr_value = line.substr(value_start);
                pos = line.size();
            } else {
                attr_value = line.substr(value_start, comma - value_start);
                pos = comma + 1;
            }
        }

        if (attr_name == key) {
            return attr_value;
        }
    }

    return {};
}

int extract_int_attribute(const std::string& line, const std::string& key) {
    const std::string value = extract_attribute(line, key);
    if (value.empty()) {
        return 0;
    }

    try {
        return std::stoi(value);
    } catch (...) {
        return 0;
    }
}

int extract_resolution_height(const std::string& stream_inf) {
    const std::string resolution = extract_attribute(stream_inf, "RESOLUTION");
    const size_t separator = resolution.find('x');
    if (separator == std::string::npos) {
        return -1;
    }

    try {
        const int width = std::stoi(resolution.substr(0, separator));
        const int height = std::stoi(resolution.substr(separator + 1));
        return effective_quality_height(width, height);
    } catch (...) {
        return -1;
    }
}

std::string absolutize_url(const std::string& base_url, const std::string& candidate_url) {
    if (candidate_url.empty() || candidate_url.find("://") != std::string::npos) {
        return candidate_url;
    }

    const size_t scheme_pos = base_url.find("://");
    if (scheme_pos == std::string::npos) {
        return candidate_url;
    }

    const size_t host_end = base_url.find('/', scheme_pos + 3);
    if (!candidate_url.empty() && candidate_url[0] == '/') {
        return base_url.substr(0, host_end) + candidate_url;
    }

    const size_t directory_end = base_url.rfind('/');
    if (directory_end == std::string::npos) {
        return candidate_url;
    }

    return base_url.substr(0, directory_end + 1) + candidate_url;
}

struct MediaEntry {
    std::string group_id;
    std::string type;
    std::string name;
    std::string language;
    std::string content_id;
    std::string uri;
    std::string raw_line;
    bool is_default = false;
    bool auto_select = false;
};

bool parse_yes_no_attribute(const std::string& line, const std::string& key) {
    return to_lower(extract_attribute(line, key)) == "yes";
}

bool language_matches(const std::string& track_lang, const std::string& pref_lang) {
    if (track_lang.empty() || pref_lang.empty()) {
        return false;
    }
    const std::string lt = to_lower(track_lang);
    const std::string lp = to_lower(pref_lang);
    return lt == lp || (lt.size() > lp.size() && lt.rfind(lp + "-", 0) == 0);
}

std::string media_entry_track_id(const MediaEntry& entry) {
    if (!entry.content_id.empty()) {
        return entry.content_id;
    }
    if (!entry.language.empty()) {
        return entry.language;
    }
    return entry.name;
}

bool media_entry_is_original(const MediaEntry& entry) {
    const std::string lower_name = to_lower(entry.name);
    const std::string lower_content_id = to_lower(entry.content_id);
    return lower_name.find("original") != std::string::npos
        || lower_content_id.find("original") != std::string::npos
        || lower_content_id.find(".4") != std::string::npos;
}

std::vector<AudioTrackOption> collect_hls_audio_tracks(
    const std::vector<MediaEntry>& media_entries,
    const std::string& group_id) {
    std::vector<AudioTrackOption> tracks;
    for (const auto& entry : media_entries) {
        if (entry.group_id != group_id || entry.type != "AUDIO") {
            continue;
        }
        const std::string id = media_entry_track_id(entry);
        if (id.empty()) {
            continue;
        }
        AudioTrackOption option;
        option.id = id;
        option.language_code = !entry.language.empty() ? entry.language : audio_lang_from_track_id(id);
        option.label = !entry.name.empty() ? entry.name : (!entry.language.empty() ? entry.language : id);
        option.is_default = entry.is_default;
        option.is_original = media_entry_is_original(entry);
        merge_audio_track_options(tracks, {option});
    }
    return tracks;
}

std::optional<MediaEntry> pick_preferred_media_entry(
    const std::vector<MediaEntry>& media_entries,
    const std::string& group_id,
    const std::string& type,
    const std::string& preferred_lang,
    const std::string& preferred_track_id = {}) {
    std::optional<MediaEntry> override_exact;
    std::optional<MediaEntry> override_lang;
    std::optional<MediaEntry> original_entry;
    std::optional<MediaEntry> app_lang_entry;
    std::optional<MediaEntry> default_entry;
    std::optional<MediaEntry> english_entry;
    std::optional<MediaEntry> fallback;

    const std::string lower_override = to_lower(preferred_track_id);
    const std::string override_lang_code = audio_lang_from_track_id(lower_override);

    for (const auto& entry : media_entries) {
        if (entry.group_id != group_id || entry.type != type) {
            continue;
        }

        const std::string lower_name = to_lower(entry.name);
        const std::string lower_language = to_lower(entry.language);
        const std::string lower_track_id = to_lower(media_entry_track_id(entry));

        if (!lower_override.empty()) {
            if (lower_track_id == lower_override || lower_name == lower_override) {
                override_exact = entry;
            } else if (!override_lang_code.empty()
                       && (lower_language == override_lang_code
                           || language_matches(lower_language, override_lang_code))) {
                if (!override_lang.has_value()
                    || (lower_override.find(".4") != std::string::npos && media_entry_is_original(entry))) {
                    override_lang = entry;
                }
            }
        }

        const bool is_original = media_entry_is_original(entry);

        if (is_original) {
            if (!original_entry.has_value() || language_matches(lower_language, preferred_lang)) {
                original_entry = entry;
            }
            continue;
        }

        if (!preferred_lang.empty() && language_matches(lower_language, preferred_lang)) {
            if (!app_lang_entry.has_value() || entry.is_default) {
                app_lang_entry = entry;
            }
        }

        if (entry.is_default && !default_entry.has_value()) {
            default_entry = entry;
        }

        if (lower_language == "en" || lower_language == "en-us" || lower_name.find("english") != std::string::npos) {
            if (!english_entry.has_value()) {
                english_entry = entry;
            }
        }

        if (!fallback.has_value() || entry.name == "Default") {
            fallback = entry;
        }
    }

    if (override_exact.has_value()) {
        return override_exact;
    }
    if (override_lang.has_value()) {
        return override_lang;
    }

    // Prefer original audio over AI dubs; otherwise prefer app language -> default -> English -> fallback.
    if (original_entry.has_value()) {
        return original_entry;
    }
    if (app_lang_entry.has_value()) {
        return app_lang_entry;
    }
    if (default_entry.has_value()) {
        return default_entry;
    }
    if (english_entry.has_value()) {
        return english_entry;
    }
    return fallback;
}

struct SelectedHlsPlayback {
    std::string video_url;
    std::string audio_url;
    std::string audio_language;
    std::string selected_audio_track_id;
    std::vector<AudioTrackOption> available_audio_tracks;
    std::string video_codec;
    int bitrate = 0;
    int selected_height = -1;
    std::vector<int> available_heights;
};

std::optional<SelectedHlsPlayback> pick_preferred_hls_playback(
    const std::string& manifest_url,
    const std::string& manifest_body,
    int preferred_height,
    const std::string& preferred_lang,
    const std::string& preferred_audio_track_id = {}) {
    std::vector<std::string> lines;
    std::stringstream stream(manifest_body);
    std::string line;
    while (std::getline(stream, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        lines.push_back(line);
    }

    std::vector<MediaEntry> media_entries;
    std::vector<int> available_heights;
    std::string selected_stream_inf;
    std::string selected_uri;
    std::string selected_audio_group;
    std::string selected_codec;
    int selected_bitrate = 0;
    int selected_height = -1;
    int selected_codec_rank = -1;
    int best_under_height = -1;
    int best_over_height = 1 << 30;

    for (size_t i = 0; i < lines.size(); i++) {
        const std::string& current = lines[i];
        if (current.rfind("#EXT-X-MEDIA:", 0) == 0) {
            MediaEntry entry;
            entry.group_id = extract_attribute(current, "GROUP-ID");
            entry.type = extract_attribute(current, "TYPE");
            entry.name = extract_attribute(current, "NAME");
            entry.language = extract_attribute(current, "LANGUAGE");
            entry.content_id = extract_attribute(current, "YT-EXT-AUDIO-CONTENT-ID");
            entry.uri = absolutize_url(manifest_url, extract_attribute(current, "URI"));
            entry.raw_line = current;
            entry.is_default = parse_yes_no_attribute(current, "DEFAULT");
            entry.auto_select = parse_yes_no_attribute(current, "AUTOSELECT");
            if (!entry.group_id.empty() && !entry.type.empty()) {
                media_entries.push_back(std::move(entry));
            }
            continue;
        }

        if (current.rfind("#EXT-X-STREAM-INF:", 0) != 0 || i + 1 >= lines.size()) {
            continue;
        }

        const std::string codecs = extract_attribute(current, "CODECS");
        std::string detected_codec = detect_video_codec(codecs);
        if (!codecs.empty() && detected_codec.empty()) {
            continue;
        }
        if (detected_codec.empty()) {
            detected_codec = "avc1";
        }

        const int height = extract_resolution_height(current);
        const int bandwidth = extract_int_attribute(current, "BANDWIDTH");
        const int codec_rank = video_codec_rank(detected_codec, preferred_height);
        const std::string candidate_uri = absolutize_url(manifest_url, lines[i + 1]);
        if (!candidate_uri.empty() && height > 0) {
            add_available_height(available_heights, height);
        }
        auto choose_candidate = [&]() {
            selected_stream_inf = current;
            selected_uri = candidate_uri;
            selected_audio_group = extract_attribute(current, "AUDIO");
            selected_height = height;
            selected_bitrate = bandwidth;
            selected_codec = detected_codec;
            selected_codec_rank = codec_rank;
        };

        if (height == preferred_height) {
            if (best_under_height < preferred_height
                || codec_rank > selected_codec_rank
                || (codec_rank == selected_codec_rank && bandwidth > selected_bitrate)) {
                choose_candidate();
                best_under_height = preferred_height;
            }
            continue;
        }

        if (height > 0 && height < preferred_height) {
            if (height > best_under_height
                || (height == best_under_height
                    && (codec_rank > selected_codec_rank
                        || (codec_rank == selected_codec_rank && bandwidth > selected_bitrate)))) {
                best_under_height = height;
                choose_candidate();
            }
            continue;
        }

        if (height > preferred_height && best_under_height < 0) {
            if (height < best_over_height
                || (height == best_over_height
                    && (codec_rank > selected_codec_rank
                        || (codec_rank == selected_codec_rank && bandwidth > selected_bitrate)))) {
                best_over_height = height;
                choose_candidate();
            }
        }
    }

    if (selected_stream_inf.empty() || selected_uri.empty()) {
        return std::nullopt;
    }

    SelectedHlsPlayback result;
    result.video_url = selected_uri;
    result.bitrate = selected_bitrate;
    result.selected_height = selected_height;
    result.video_codec = selected_codec;
    result.available_heights = std::move(available_heights);
    add_available_height(result.available_heights, result.selected_height);
    if (!selected_audio_group.empty()) {
        result.available_audio_tracks = collect_hls_audio_tracks(media_entries, selected_audio_group);
        const auto selected_audio_entry = pick_preferred_media_entry(
            media_entries, selected_audio_group, "AUDIO", preferred_lang, preferred_audio_track_id);
        if (selected_audio_entry.has_value()) {
            result.audio_url = selected_audio_entry->uri;
            result.audio_language = selected_audio_entry->language;
            result.selected_audio_track_id = media_entry_track_id(*selected_audio_entry);
        }
    }
    return result;
}

void extract_caption_tracks(const json& root, std::vector<CaptionTrack>& out_tracks);

std::optional<ResolvedPlayback> resolve_visionos_hls_playback(
    HttpClient* client,
    const std::string& video_id,
    const std::string& visitor_data,
    const LocaleProfile& locale,
    int preferred_height,
    std::string& error_message,
    std::vector<CaptionTrack>* out_captions = nullptr,
    const std::string& preferred_audio_track_id = {}) {
    const int requested_height = preferred_height;
    const auto root = fetch_player_response(
        client,
        video_id,
        {
            {"clientName", "VISIONOS"},
            {"clientVersion", "1.02"},
            {"deviceMake", "Apple"},
            {"deviceModel", "RealityDevice17,1"},
            {"osName", "visionOS"},
            {"osVersion", "26.5.23O471"},
            {"hl", locale.hl},
            {"gl", locale.gl},
            {"visitorData", visitor_data},
        },
        {
            {"Content-Type", "application/json"},
            {"User-Agent", kVisionOsUserAgent},
            {"X-Youtube-Client-Name", "101"},
            {"X-Youtube-Client-Version", "1.02"},
            {"Origin", "https://www.youtube.com"},
        },
        error_message);
    if (!root.has_value()) {
        return std::nullopt;
    }

    if (out_captions && out_captions->empty()) {
        extract_caption_tracks(*root, *out_captions);
    }

    const json streaming = root->value("streamingData", json::object());
    const std::string hls_manifest_url = get_string(streaming, "hlsManifestUrl");
    const std::string vision_len_str = get_string(root->value("videoDetails", json::object()), "lengthSeconds");
    bool vision_is_live = is_live_player_response(*root);
    const auto vision_chapters = extract_chapters_from_player(*root);
    const auto vision_storyboard = extract_storyboard_from_player(*root);
    auto vision_audio_tracks = collect_adaptive_audio_tracks(streaming.value("adaptiveFormats", json::array()));
    std::optional<ResolvedPlayback> hls_result;
    std::vector<int> vision_available_heights;
    collect_progressive_heights(streaming.value("formats", json::array()), vision_available_heights);
    collect_adaptive_video_heights(streaming.value("adaptiveFormats", json::array()), vision_available_heights);
    int hls_height = -1;

    if (!hls_manifest_url.empty()) {
        const auto master_manifest = client->get(
            hls_manifest_url,
            {{"User-Agent", kVisionOsUserAgent}});
        if (master_manifest.has_value() && !master_manifest->empty()) {
            if (!vision_is_live
                && is_live_hls_manifest(*master_manifest, vision_len_str == "0")) {
                vision_is_live = true;
            }
            const auto selected_playback = pick_preferred_hls_playback(
                hls_manifest_url, *master_manifest, requested_height, locale.hl, preferred_audio_track_id);
            if (selected_playback.has_value()) {
                ResolvedPlayback result;
                result.stream_url = selected_playback->video_url;
                result.external_audio_url = selected_playback->audio_url;
                result.referer = "https://www.youtube.com/watch?v=" + video_id;
                result.http_header_fields = kYoutubeOriginHeader;
                result.user_agent = kVisionOsUserAgent;
                result.hls_bitrate = selected_playback->bitrate;
                result.audio_language = selected_playback->audio_language;
                result.selected_audio_track_id = selected_playback->selected_audio_track_id;
                result.available_audio_tracks = selected_playback->available_audio_tracks;
                merge_audio_track_options(result.available_audio_tracks, vision_audio_tracks);
                result.chapters = vision_chapters;
                result.storyboard = vision_storyboard;
                result.video_codec = selected_playback->video_codec;
                result.is_live = vision_is_live;
                hls_height = selected_playback->selected_height > 0
                    ? selected_playback->selected_height
                    : requested_height;
                result.selected_height = hls_height;
                merge_available_heights(vision_available_heights, selected_playback->available_heights);
                add_available_height(vision_available_heights, hls_height);
                result.available_heights = vision_available_heights;
                result.quality_label = std::to_string(hls_height) + "p "
                    + codec_display_tag(result.video_codec) + " HLS";
                logf("youtube: selected HLS variant video=%s height=%d codec=%s bitrate=%d audio=%s",
                     video_id.c_str(),
                     hls_height,
                     result.video_codec.c_str(),
                     result.hls_bitrate,
                     selected_playback->audio_url.empty() ? "none" : "yes");
                hls_result = std::move(result);
            } else {
                error_message = std::to_string(requested_height) + "p HLS variant not found";
            }
        } else {
            error_message = "visionOS HLS manifest download failed";
        }
    } else {
        error_message = "visionOS HLS manifest unavailable";
    }

    // For 1440p/2160p, if HLS maxed out <= 1080p, check visionOS adaptiveFormats
    // for a higher-resolution VP9/AV1 stream and keep HLS as fallback.
    if (requested_height > 1080 && (!hls_result.has_value() || hls_height < requested_height)) {
        int adaptive_height = -1;
        auto vision_adaptive = build_adaptive_split_playback(
            streaming.value("adaptiveFormats", json::array()),
            video_id,
            requested_height,
            locale.hl,
            &adaptive_height,
            kVisionOsUserAgent,
            preferred_audio_track_id);
        if (vision_adaptive.has_value() && adaptive_height > hls_height) {
            add_available_height(vision_available_heights, vision_adaptive->selected_height);
            vision_adaptive->available_heights = vision_available_heights;
            merge_audio_track_options(vision_adaptive->available_audio_tracks, vision_audio_tracks);
            if (hls_result.has_value()) {
                merge_audio_track_options(vision_adaptive->available_audio_tracks, hls_result->available_audio_tracks);
            }
            vision_adaptive->chapters = vision_chapters;
            vision_adaptive->storyboard = vision_storyboard;
            vision_adaptive->is_live = vision_is_live;
            if (hls_result.has_value()) {
                vision_adaptive->fallback_stream_url = hls_result->stream_url;
                vision_adaptive->fallback_referer = hls_result->referer;
                vision_adaptive->fallback_http_header_fields = hls_result->http_header_fields;
                vision_adaptive->fallback_quality_label = hls_result->quality_label;
                vision_adaptive->fallback_external_audio_url = hls_result->external_audio_url;
                vision_adaptive->fallback_user_agent = hls_result->user_agent;
            }
            return vision_adaptive;
        }
    }

    if (hls_result.has_value()) {
        hls_result->available_heights = vision_available_heights;
        hls_result->is_live = hls_result->is_live || vision_is_live;
        merge_audio_track_options(hls_result->available_audio_tracks, vision_audio_tracks);
        if (hls_result->chapters.empty()) hls_result->chapters = vision_chapters;
        if (!hls_result->storyboard.has_value()) hls_result->storyboard = vision_storyboard;
    }
    return hls_result;
}

void report_status(const ResolverStatusCallback& callback, const std::string& title, const std::string& detail) {
    if (callback) {
        callback(title, detail);
    }
}

void extract_caption_tracks(const json& root, std::vector<CaptionTrack>& out_tracks) {
    const auto tracks = root.value("captions", json::object())
        .value("playerCaptionsTracklistRenderer", json::object())
        .value("captionTracks", json::array());
    for (const auto& t : tracks) {
        CaptionTrack track;
        track.url = get_string(t, "baseUrl");
        track.language = get_string(t, "languageCode");
        track.label = get_text(t.value("name", json::object()));
        if (track.label.empty()) {
            track.label = track.language;
        }
        track.automatic = get_string(t, "kind") == "asr";
        if (track.automatic) {
            track.label += " (auto)";
        }
        if (!track.url.empty()) {
            out_tracks.push_back(std::move(track));
        }
    }
}

}  // namespace

bool StoryboardSpec::valid() const {
    return !url_template.empty()
        && tile_width > 0
        && tile_height > 0
        && cols > 0
        && rows > 0
        && tile_count > 0
        && interval_ms > 0.0;
}

std::string StoryboardSpec::sheet_url(int sheet_index) const {
    if (url_template.empty()) {
        return {};
    }
    const int idx = std::max(0, sheet_index);
    std::string url = url_template;
    if (url.rfind("//", 0) == 0) {
        url = "https:" + url;
    }
    const std::string idx_str = std::to_string(idx);
    size_t pos = 0;
    while ((pos = url.find("$M", pos)) != std::string::npos) {
        url.replace(pos, 2, idx_str);
        pos += idx_str.size();
    }
    if (!sigh.empty() && url.find("sigh=") == std::string::npos) {
        url += (url.find('?') == std::string::npos) ? "?sigh=" : "&sigh=";
        url += sigh;
    }
    return url;
}

std::optional<StoryboardSpec> parse_storyboard_spec(const std::string& spec) {
    if (spec.empty()) {
        return std::nullopt;
    }

    std::vector<std::string> parts;
    std::stringstream ss(spec);
    std::string part;
    while (std::getline(ss, part, '|')) {
        parts.push_back(part);
    }
    if (parts.size() < 2 || parts[0].empty()) {
        return std::nullopt;
    }

    const std::string& base_url = parts[0];
    struct CandidateLevel {
        int level = -1;
        StoryboardSpec spec;
    };
    std::vector<CandidateLevel> levels;

    for (size_t i = 1; i < parts.size(); ++i) {
        std::vector<std::string> fields;
        std::stringstream ls(parts[i]);
        std::string field;
        while (std::getline(ls, field, '#')) {
            fields.push_back(field);
        }
        if (fields.size() < 8) {
            continue;
        }

        try {
            StoryboardSpec candidate;
            candidate.tile_width = std::stoi(fields[0]);
            candidate.tile_height = std::stoi(fields[1]);
            candidate.tile_count = std::stoi(fields[2]);
            candidate.cols = std::stoi(fields[3]);
            candidate.rows = std::stoi(fields[4]);
            candidate.interval_ms = std::stod(fields[5]);
            const std::string& name_template = fields[6];
            candidate.sigh = fields[7];

            if (candidate.tile_width <= 0 || candidate.tile_height <= 0
                || candidate.cols <= 0 || candidate.rows <= 0 || candidate.tile_count <= 0) {
                continue;
            }

            const int level_index = static_cast<int>(i - 1);
            std::string url_tpl = base_url;
            const std::string level_str = std::to_string(level_index);
            size_t pos = 0;
            while ((pos = url_tpl.find("$L", pos)) != std::string::npos) {
                url_tpl.replace(pos, 2, level_str);
                pos += level_str.size();
            }
            pos = 0;
            while ((pos = url_tpl.find("$N", pos)) != std::string::npos) {
                url_tpl.replace(pos, 2, name_template);
                pos += name_template.size();
            }
            candidate.url_template = std::move(url_tpl);
            levels.push_back(CandidateLevel{level_index, std::move(candidate)});
        } catch (...) {
            continue;
        }
    }

    if (levels.empty()) {
        return std::nullopt;
    }

    // Prefer compact crisp levels L2 (typically 160x90) -> L1 (typically 80x45) -> highest <= 2 -> first.
    auto find_level = [&](int wanted, bool require_interval) -> std::optional<StoryboardSpec> {
        for (const auto& entry : levels) {
            if (entry.level == wanted && (!require_interval || entry.spec.interval_ms > 0.0)) {
                return entry.spec;
            }
        }
        return std::nullopt;
    };

    if (auto l2 = find_level(2, true); l2.has_value()) return l2;
    if (auto l1 = find_level(1, true); l1.has_value()) return l1;
    for (auto it = levels.rbegin(); it != levels.rend(); ++it) {
        if (it->spec.interval_ms > 0.0) {
            return it->spec;
        }
    }
    if (auto l2 = find_level(2, false); l2.has_value()) return l2;
    if (auto l1 = find_level(1, false); l1.has_value()) return l1;
    return levels.front().spec;
}

std::vector<ChapterMarker> parse_chapters_from_description(const std::string& description) {
    if (description.empty()) {
        return {};
    }

    auto parse_timestamp_token = [](const std::string& token, double& out_seconds) -> bool {
        if (token.empty()) {
            return false;
        }
        int parts[3] = {0, 0, 0};
        int count = 0;
        size_t pos = 0;
        while (pos < token.size() && count < 3) {
            size_t colon = token.find(':', pos);
            const std::string piece = (colon == std::string::npos)
                ? token.substr(pos)
                : token.substr(pos, colon - pos);
            if (piece.empty() || piece.size() > 2) {
                return false;
            }
            for (unsigned char ch : piece) {
                if (!std::isdigit(ch)) {
                    return false;
                }
            }
            parts[count++] = std::stoi(piece);
            if (colon == std::string::npos) {
                pos = token.size();
                break;
            }
            pos = colon + 1;
        }
        if (pos < token.size() || count < 2 || count > 3) {
            return false;
        }
        if (count == 2) {
            if (parts[1] >= 60) return false;
            out_seconds = static_cast<double>(parts[0] * 60 + parts[1]);
            return true;
        }
        if (parts[1] >= 60 || parts[2] >= 60) return false;
        out_seconds = static_cast<double>(parts[0] * 3600 + parts[1] * 60 + parts[2]);
        return true;
    };

    auto strip_chapter_separators = [](std::string text) -> std::string {
        auto trim_edges = [&]() {
            text = trim_copy(std::move(text));
            while (!text.empty()) {
                const char c = text.front();
                if (c == '-' || c == ':' || c == '|' || c == ')' || c == ']' || c == '.') {
                    text.erase(text.begin());
                    text = trim_copy(std::move(text));
                } else if (text.size() >= 3 && (text.compare(0, 3, "\xE2\x80\x93") == 0
                                                || text.compare(0, 3, "\xE2\x80\x94") == 0
                                                || text.compare(0, 3, "\xE2\x80\xA2") == 0)) {
                    text.erase(0, 3);
                    text = trim_copy(std::move(text));
                } else {
                    break;
                }
            }
            while (!text.empty()) {
                const char c = text.back();
                if (c == '-' || c == ':' || c == '|' || c == '(' || c == '[') {
                    text.pop_back();
                    text = trim_copy(std::move(text));
                } else if (text.size() >= 3
                           && (text.compare(text.size() - 3, 3, "\xE2\x80\x93") == 0
                               || text.compare(text.size() - 3, 3, "\xE2\x80\x94") == 0)) {
                    text.erase(text.size() - 3);
                    text = trim_copy(std::move(text));
                } else {
                    break;
                }
            }
        };
        trim_edges();
        return text;
    };

    std::vector<ChapterMarker> raw_chapters;
    std::stringstream ss(description);
    std::string line;
    while (std::getline(ss, line)) {
        if (!line.empty() && line.back() == '\r') {
            line.pop_back();
        }
        const std::string trimmed = trim_copy(line);
        if (trimmed.empty()) {
            continue;
        }

        // Scan line for a valid timestamp token (preferring start-of-line or end-of-line).
        bool found = false;
        double ts_seconds = 0.0;
        size_t ts_start = 0;
        size_t ts_end = 0;

        for (size_t i = 0; i < trimmed.size(); ++i) {
            if (!std::isdigit(static_cast<unsigned char>(trimmed[i]))) {
                continue;
            }
            if (i > 0 && (std::isalnum(static_cast<unsigned char>(trimmed[i - 1])) || trimmed[i - 1] == ':')) {
                continue;
            }
            size_t j = i;
            while (j < trimmed.size() && (std::isdigit(static_cast<unsigned char>(trimmed[j])) || trimmed[j] == ':')) {
                ++j;
            }
            if (j < trimmed.size() && std::isalnum(static_cast<unsigned char>(trimmed[j]))) {
                i = j;
                continue;
            }
            const std::string candidate = trimmed.substr(i, j - i);
            if (candidate.find(':') != std::string::npos && parse_timestamp_token(candidate, ts_seconds)) {
                found = true;
                ts_start = i;
                ts_end = j;
                break;
            }
            i = j;
        }

        if (!found) {
            continue;
        }

        // Reject lines where the timestamp sits deep inside prose (neither near start nor near end).
        const std::string before = strip_chapter_separators(trimmed.substr(0, ts_start));
        const std::string after = strip_chapter_separators(trimmed.substr(ts_end));
        std::string title;
        if (before.empty() && !after.empty()) {
            title = after;
        } else if (after.empty() && !before.empty()) {
            title = before;
        } else if (before.size() <= 4 && !after.empty()) {
            // e.g. "1. 0:00 Intro" or "(0:00) Intro"
            title = after;
        } else {
            continue;
        }

        if (!title.empty()) {
            raw_chapters.push_back(ChapterMarker{std::move(title), ts_seconds});
        }
    }

    if (raw_chapters.size() < 2) {
        return {};
    }

    std::stable_sort(raw_chapters.begin(), raw_chapters.end(),
                     [](const ChapterMarker& a, const ChapterMarker& b) {
                         return a.start_seconds < b.start_seconds;
                     });

    std::vector<ChapterMarker> deduped;
    deduped.reserve(raw_chapters.size());
    for (auto& ch : raw_chapters) {
        if (deduped.empty() || ch.start_seconds > deduped.back().start_seconds + 0.5) {
            deduped.push_back(std::move(ch));
        }
    }
    return deduped.size() >= 2 ? deduped : std::vector<ChapterMarker>{};
}

int preferred_height_for_quality(PlaybackQualityMode mode) {
    switch (mode) {
        case PlaybackQualityMode::UHD_2160:
            return 2160;
        case PlaybackQualityMode::HD_1440:
            return 1440;
        case PlaybackQualityMode::HD_1080:
            return 1080;
        case PlaybackQualityMode::HD_720:
            return 720;
        case PlaybackQualityMode::LOW_320:
            return 360;
        case PlaybackQualityMode::BEST:
        default:
#ifdef __SWITCH__
            return appletGetOperationMode() == AppletOperationMode_Console ? 2160 : 1080;
#else
            return 2160;
#endif
    }
}

YouTubeResolver::YouTubeResolver(HttpClient* client)
    : client_(client ? client : &owned_client_),
      throttle_decrypter_(client ? client : &owned_client_) {
}

void YouTubeResolver::apply_throttle_transform(ResolvedPlayback& playback) {
    if (!playback.stream_url.empty()) {
        playback.stream_url = throttle_decrypter_.apply(playback.stream_url);
    }
    if (!playback.external_audio_url.empty()) {
        playback.external_audio_url = throttle_decrypter_.apply(playback.external_audio_url);
    }
    if (!playback.fallback_stream_url.empty()) {
        playback.fallback_stream_url = throttle_decrypter_.apply(playback.fallback_stream_url);
    }
    if (!playback.fallback_external_audio_url.empty()) {
        playback.fallback_external_audio_url = throttle_decrypter_.apply(playback.fallback_external_audio_url);
    }
}

void YouTubeResolver::invalidate_cache() {
    auto& cache = resolved_stream_cache();
    std::lock_guard<std::mutex> lock(cache.mutex);
    cache.entries.clear();
}

std::optional<ResolvedPlayback> YouTubeResolver::resolve(
    const std::string& url,
    std::string& error_message,
    ResolverStatusCallback on_status) {
    caption_tracks_.clear();
    const bool use_cache = (client_ == &owned_client_);
    std::string cache_key;
    if (use_cache) {
        if (const auto vid = extract_video_id(url); vid.has_value()) {
            const AppSettings settings = SettingsStore::instance().settings();
            const PlaybackQualityMode active_mode = quality_override_.value_or(settings.playback_quality);
            const int h = preferred_height_for_quality(active_mode);
            const uint64_t epoch = settings_quality_epoch.load(std::memory_order_acquire);
            cache_key = *vid + "#" + std::to_string(static_cast<int>(active_mode))
                + "#" + std::to_string(h) + "#" + settings.language
                + "#" + std::to_string(epoch)
                + "#audio=" + audio_track_override_.value_or("");
            if (auto hit = get_cached_resolved_playback(cache_key)) {
                logf("youtube: resolved cache hit key=%s quality=%s",
                     cache_key.c_str(),
                     hit->quality_label.c_str());
                error_message.clear();
                return hit;
            }
        }
    }

    auto result = resolve_internal(url, error_message, on_status);
    if (result.has_value()) {
        if (result->captions.empty()) {
            result->captions = caption_tracks_;
        }
        if (result->selected_height > 0) {
            add_available_height(result->available_heights, result->selected_height);
        }
        apply_throttle_transform(*result);
        if (use_cache && !cache_key.empty()) {
            store_cached_resolved_playback(cache_key, *result);
        }
    }
    return result;
}

std::optional<ResolvedPlayback> YouTubeResolver::resolve_internal(
    const std::string& url,
    std::string& error_message,
    ResolverStatusCallback on_status) {
    const auto video_id = extract_video_id(url);
    if (!video_id.has_value()) {
        error_message = "not a supported YouTube URL";
        return std::nullopt;
    }

    report_status(on_status, "RESOLVING YOUTUBE STREAM", "CONTACTING PLAYER API");
    const AppSettings settings = SettingsStore::instance().settings();
    const LocaleProfile locale = locale_profile_for_setting(settings.language);
    const int preferred_height = preferred_height_for_quality(quality_override_.value_or(settings.playback_quality));
    const std::string preferred_audio_track = audio_track_override_.value_or("");
    const bool prefer_progressive_first = preferred_height <= 360 && preferred_audio_track.empty();
    const bool allow_adaptive = preferred_height >= 720 || !preferred_audio_track.empty();
    const bool use_parallel = (client_ == &owned_client_);
    const std::atomic_bool* parent_cancel = http_cancel;
    logf("youtube: quality mode=%d preferred_height=%d lang=%s audio_override=%s",
         static_cast<int>(quality_override_.value_or(settings.playback_quality)),
         preferred_height,
         locale.hl,
         preferred_audio_track.c_str());

    // Parallelize HD startup:
    // - If visitorData is cached (30 min TTL), fire VISIONOS /player + HLS in parallel with ANDROID /player.
    // - Otherwise, fire sw.js_data (visitorData) in parallel with ANDROID /player.
    struct AsyncVisionResult {
        std::optional<ResolvedPlayback> playback;
        std::vector<CaptionTrack> captions;
        std::string error;
    };
    struct AsyncVisitorResult {
        std::string visitor_data;
        std::string error;
    };

    std::string cached_visitor = (allow_adaptive && use_parallel) ? get_cached_visitor_data() : std::string{};
    std::future<AsyncVisionResult> vision_future;
    std::future<AsyncVisitorResult> visitor_future;
    if (allow_adaptive && use_parallel) {
        const std::string vid = *video_id;
        if (!cached_visitor.empty()) {
            const std::string vd = cached_visitor;
            vision_future = std::async(
                std::launch::async,
                [vid, vd, locale, preferred_height, preferred_audio_track, parent_cancel]() -> AsyncVisionResult {
                    HttpCancelScope cancel_scope(parent_cancel);
                    ThreadHttpClientGuard http_guard;
                    HttpsHttpClient async_client;
                    AsyncVisionResult out;
                    out.playback = resolve_visionos_hls_playback(
                        &async_client, vid, vd, locale, preferred_height, out.error, &out.captions, preferred_audio_track);
                    return out;
                });
        } else {
            visitor_future = std::async(
                std::launch::async,
                [locale, parent_cancel]() -> AsyncVisitorResult {
                    HttpCancelScope cancel_scope(parent_cancel);
                    ThreadHttpClientGuard http_guard;
                    HttpsHttpClient async_client;
                    AsyncVisitorResult out;
                    out.visitor_data = fetch_web_visitor_data(&async_client, locale, out.error);
                    return out;
                });
        }
    }

    std::string playability_status;
    std::string player_user_agent = kAndroidUserAgent;
    auto root = fetch_player_response(
        client_,
        *video_id,
        {
            {"clientName", "ANDROID"},
            {"clientVersion", kAndroidClientVersion},
            {"androidSdkVersion", 34},
            {"hl", locale.hl},
            {"gl", locale.gl},
        },
        android_player_headers(),
        error_message,
        &playability_status);

    // Fast path: if ANDROID failed/blocked, check if parallel VISIONOS already
    // returned a valid playable stream so we don't stall on slow fallback calls.
    std::optional<AsyncVisionResult> consumed_vision;
    if (!root.has_value() && vision_future.valid()) {
        consumed_vision = vision_future.get();
        if (consumed_vision->playback.has_value()) {
            auto result = *consumed_vision->playback;
            if (!consumed_vision->captions.empty()) {
                caption_tracks_ = std::move(consumed_vision->captions);
            }
            error_message.clear();
            logf("youtube: fast-returned parallel visionOS stream after ANDROID miss video=%s live=%d",
                 video_id->c_str(), result.is_live ? 1 : 0);
            return result;
        }
    }

    // If ANDROID missed on a real network client (e.g. stale HTTP/2 connection after rapid
    // audio switches), reset the thread handle and retry once before falling back.
    if (!root.has_value() && use_parallel
        && (parent_cancel == nullptr || !parent_cancel->load(std::memory_order_acquire))) {
        cleanup_thread_http_client();
        invalidate_cached_visitor_data();
        root = fetch_player_response(
            client_,
            *video_id,
            {
                {"clientName", "ANDROID"},
                {"clientVersion", kAndroidClientVersion},
                {"androidSdkVersion", 34},
                {"hl", locale.hl},
                {"gl", locale.gl},
            },
            android_player_headers(),
            error_message,
            &playability_status);
    }

    // Fallback 1: If rejected as LOGIN_REQUIRED / age-restricted and user has
    // cookies saved, retry with authenticated WEB client.
    if (!root.has_value() && AuthStore::instance().session().is_cookie()) {
        std::string auth_err;
        auto auth_headers = AuthStore::instance().build_youtube_headers(
            "https://www.youtube.com",
            "https://www.youtube.com/watch?v=" + *video_id,
            &auth_err);
        if (auth_err.empty() && !auth_headers.empty()) {
            auth_headers.push_back({"Content-Type", "application/json"});
            auth_headers.push_back({"User-Agent", kWebUserAgent});
            auth_headers.push_back({"X-Youtube-Client-Name", "1"});
            auth_headers.push_back({"X-Youtube-Client-Version", kWebClientVersion});
            std::string web_error;
            root = fetch_player_response(
                client_,
                *video_id,
                {
                    {"clientName", "WEB"},
                    {"clientVersion", kWebClientVersion},
                    {"hl", locale.hl},
                    {"gl", locale.gl},
                    {"platform", "DESKTOP"},
                },
                auth_headers,
                web_error);
            if (root.has_value()) {
                player_user_agent = kWebUserAgent;
                logf("youtube: resolved player via authenticated WEB fallback video=%s", video_id->c_str());
                error_message.clear();
            }
        }
    }

    // Fallback 2: TVHTML5_SIMPLY_EMBEDDED_PLAYER (often bypasses anonymous blocks)
    if (!root.has_value()) {
        std::string tv_error;
        root = fetch_player_response(
            client_,
            *video_id,
            {
                {"clientName", "TVHTML5_SIMPLY_EMBEDDED_PLAYER"},
                {"clientVersion", kTvEmbedClientVersion},
                {"hl", locale.hl},
                {"gl", locale.gl},
            },
            tv_embed_player_headers(),
            tv_error);
        if (root.has_value()) {
            player_user_agent = kTvEmbedUserAgent;
            logf("youtube: resolved player via TVHTML5_SIMPLY_EMBEDDED_PLAYER fallback video=%s", video_id->c_str());
            error_message.clear();
        }
    }

    if (!root.has_value()) {
        return std::nullopt;
    }

    extract_caption_tracks(*root, caption_tracks_);
    const json streaming = root->value("streamingData", json::object());
    const bool player_is_live = is_live_player_response(*root);
    const auto player_chapters = extract_chapters_from_player(*root);
    const auto player_storyboard = extract_storyboard_from_player(*root);
    auto combined_audio_tracks = collect_adaptive_audio_tracks(streaming.value("adaptiveFormats", json::array()));
    std::vector<int> combined_available_heights;
    collect_progressive_heights(streaming.value("formats", json::array()), combined_available_heights);
    collect_adaptive_video_heights(streaming.value("adaptiveFormats", json::array()), combined_available_heights);
    auto finalize_heights = [&](ResolvedPlayback& playback) {
        merge_available_heights(combined_available_heights, playback.available_heights);
        if (playback.selected_height > 0) {
            add_available_height(combined_available_heights, playback.selected_height);
        }
        playback.available_heights = combined_available_heights;

        merge_audio_track_options(playback.available_audio_tracks, combined_audio_tracks);

        if (player_is_live) {
            playback.is_live = true;
        }
        if (playback.chapters.empty() && !player_chapters.empty()) {
            playback.chapters = player_chapters;
        }
        if (!playback.storyboard.has_value() && player_storyboard.has_value()) {
            playback.storyboard = player_storyboard;
        }
    };

    report_status(on_status, "RESOLVING YOUTUBE STREAM", "SELECTING PLAYABLE FORMAT");
    auto progressive_playback = build_progressive_playback(
        pick_preferred_format(streaming.value("formats", json::array()), preferred_height),
        *video_id,
        player_user_agent);

    if (prefer_progressive_first && progressive_playback.has_value()) {
        finalize_heights(*progressive_playback);
        return progressive_playback;
    }

    if (allow_adaptive || !progressive_playback.has_value()) {
        int adaptive_height = -1;
        auto adaptive_playback =
            build_adaptive_split_playback(
                streaming.value("adaptiveFormats", json::array()),
                *video_id,
                preferred_height,
                locale.hl,
                &adaptive_height,
                player_user_agent,
                preferred_audio_track);

        // visitorData unlocks the Apple Vision Pro (visionOS) player response,
        // which yields full-length 720p/1080p/1440p/4K streams without a PO token.
        std::string visitor_error;
        std::string visitor_data = cached_visitor;
        std::string vision_error;
        std::optional<ResolvedPlayback> vision_playback;

        report_status(on_status, "RESOLVING YOUTUBE STREAM", "REQUESTING HLS STREAM");

        if (vision_future.valid() || consumed_vision.has_value()) {
            AsyncVisionResult async_vision = consumed_vision.has_value()
                ? std::move(*consumed_vision)
                : vision_future.get();
            vision_playback = std::move(async_vision.playback);
            vision_error = std::move(async_vision.error);
            if (caption_tracks_.empty() && !async_vision.captions.empty()) {
                caption_tracks_ = std::move(async_vision.captions);
            }
            if (!vision_playback.has_value()) {
                // Cached visitorData may have gone stale; refresh once and retry.
                invalidate_cached_visitor_data();
                visitor_data = fetch_web_visitor_data(client_, locale, visitor_error);
                if (!visitor_data.empty()) {
                    store_cached_visitor_data(visitor_data);
                    vision_playback = resolve_visionos_hls_playback(
                        client_, *video_id, visitor_data, locale, preferred_height, vision_error,
                        &caption_tracks_, preferred_audio_track);
                }
            }
        } else {
            if (visitor_future.valid()) {
                auto async_visitor = visitor_future.get();
                visitor_data = std::move(async_visitor.visitor_data);
                visitor_error = std::move(async_visitor.error);
            } else {
                visitor_data = fetch_web_visitor_data(client_, locale, visitor_error);
            }
            if (!visitor_data.empty() && use_parallel) {
                store_cached_visitor_data(visitor_data);
            }
            if (!visitor_data.empty()) {
                vision_playback = resolve_visionos_hls_playback(
                    client_, *video_id, visitor_data, locale, preferred_height, vision_error,
                    &caption_tracks_, preferred_audio_track);
            }
        }

        if (vision_playback.has_value()) {
            merge_available_heights(combined_available_heights, vision_playback->available_heights);
            merge_audio_track_options(combined_audio_tracks, vision_playback->available_audio_tracks);
            // If user requested >1080p (1440p/2160p) and visionOS maxed out below target
            // while ANDROID/player adaptiveFormats provides a higher resolution (e.g. 1440p/4K VP9/AV1),
            // serve the requested resolution and keep visionOS HLS as the rock-solid fallback!
            if (preferred_height > 1080
                && vision_playback->selected_height > 0
                && vision_playback->selected_height < preferred_height
                && adaptive_playback.has_value()
                && adaptive_playback->selected_height > vision_playback->selected_height) {
                auto result = *adaptive_playback;
                result.fallback_stream_url = vision_playback->stream_url;
                result.fallback_referer = vision_playback->referer;
                result.fallback_http_header_fields = vision_playback->http_header_fields;
                result.fallback_quality_label = vision_playback->quality_label;
                result.fallback_external_audio_url = vision_playback->external_audio_url;
                result.fallback_user_agent = vision_playback->user_agent;
                result.is_live = result.is_live || vision_playback->is_live;
                finalize_heights(result);
                logf("youtube: upgrading >1080p from visionOS %dp to adaptive %dp (%s) with HLS fallback video=%s",
                     vision_playback->selected_height,
                     result.selected_height,
                     result.video_codec.c_str(),
                     video_id->c_str());
                return result;
            }

            auto result = *vision_playback;
            // Keep any higher-priority fallback already set (e.g. HLS under 4K adaptive),
            // otherwise attach progressive (throttle-free) > adaptive.
            if (result.fallback_stream_url.empty()) {
                if (progressive_playback.has_value()) {
                    result.fallback_stream_url = progressive_playback->stream_url;
                    result.fallback_referer = progressive_playback->referer;
                    result.fallback_http_header_fields = progressive_playback->http_header_fields;
                    result.fallback_quality_label = progressive_playback->quality_label;
                    result.fallback_user_agent = progressive_playback->user_agent;
                } else if (adaptive_playback.has_value()) {
                    result.fallback_stream_url = adaptive_playback->stream_url;
                    result.fallback_referer = adaptive_playback->referer;
                    result.fallback_http_header_fields = adaptive_playback->http_header_fields;
                    result.fallback_quality_label = adaptive_playback->quality_label;
                    result.fallback_external_audio_url = adaptive_playback->external_audio_url;
                    result.fallback_user_agent = adaptive_playback->user_agent;
                }
            }
            finalize_heights(result);
            return result;
        }
        logf("youtube: visionOS %dp HLS unavailable video=%s error=%s",
             preferred_height,
             video_id->c_str(),
             visitor_data.empty() ? visitor_error.c_str() : vision_error.c_str());

#ifdef __SWITCH__
        // Legacy tokenless Android VR UMP path (last resort).
        std::string ump_error;
        if (!visitor_data.empty() && adaptive_playback.has_value()) {
            report_status(on_status, "RESOLVING YOUTUBE STREAM", "REQUESTING UMP STREAM");
            json vr_client = {
                {"clientName", "ANDROID_VR"},
                {"clientVersion", kAndroidVrClientVersion},
                {"androidSdkVersion", 32},
                {"deviceMake", "Oculus"},
                {"deviceModel", "Quest 3"},
                {"hl", locale.hl},
                {"gl", locale.gl},
                {"visitorData", visitor_data},
            };
            const auto vr_root = fetch_player_response(
                client_,
                *video_id,
                vr_client,
                android_vr_player_headers(),
                ump_error);
            if (vr_root.has_value()) {
                const json vr_streaming =
                    vr_root->value("streamingData", json::object());
                collect_adaptive_video_heights(
                    vr_streaming.value("adaptiveFormats", json::array()),
                    combined_available_heights);
                int vr_height = preferred_height;
                auto ump_playback = build_adaptive_split_playback(
                    vr_streaming.value("adaptiveFormats", json::array()),
                    *video_id,
                    preferred_height,
                    locale.hl,
                    &vr_height,
                    kAndroidVrUserAgent,
                    preferred_audio_track);
                if (ump_playback.has_value()) {
                    enable_ump(*ump_playback, vr_height);
                    if (progressive_playback.has_value()) {
                        ump_playback->fallback_stream_url = progressive_playback->stream_url;
                        ump_playback->fallback_referer = progressive_playback->referer;
                        ump_playback->fallback_http_header_fields = progressive_playback->http_header_fields;
                        ump_playback->fallback_quality_label = progressive_playback->quality_label;
                        ump_playback->fallback_user_agent = progressive_playback->user_agent;
                    }
                    finalize_heights(*ump_playback);
                    logf("youtube: selected tokenless Android VR UMP video=%s", video_id->c_str());
                    return *ump_playback;
                }
                ump_error = "Android VR response did not contain "
                    + std::to_string(preferred_height) + "p split formats";
            }
            logf("youtube: tokenless UMP path unavailable video=%s error=%s",
                 video_id->c_str(), ump_error.c_str());
        } else if (visitor_data.empty()) {
            logf("youtube: UMP skipped video=%s error=%s", video_id->c_str(), visitor_error.c_str());
        }
#endif

        // If user asked for HD/4K and adaptive split succeeded while visionOS was
        // unavailable, prefer adaptive at requested quality with progressive fallback.
        if (adaptive_playback.has_value() && preferred_height >= 720
            && (!progressive_playback.has_value()
                || adaptive_playback->selected_height > progressive_playback->selected_height)) {
            report_status(on_status, "RESOLVING YOUTUBE STREAM", "REQUESTING AVC STREAM");
            auto result = *adaptive_playback;
            if (progressive_playback.has_value()) {
                result.fallback_stream_url = progressive_playback->stream_url;
                result.fallback_referer = progressive_playback->referer;
                result.fallback_http_header_fields = progressive_playback->http_header_fields;
                result.fallback_quality_label = progressive_playback->quality_label;
                result.fallback_user_agent = progressive_playback->user_agent;
            }
            finalize_heights(result);
            return result;
        }

        // Retain the reliable progressive fallback if visionOS/adaptive are unavailable.
        if (progressive_playback.has_value()) {
            report_status(on_status, "RESOLVING YOUTUBE STREAM", "REQUESTING PROGRESSIVE STREAM");
            auto result = *progressive_playback;
            if (adaptive_playback.has_value()) {
                result.fallback_stream_url = adaptive_playback->stream_url;
                result.fallback_referer = adaptive_playback->referer;
                result.fallback_http_header_fields = adaptive_playback->http_header_fields;
                result.fallback_quality_label = adaptive_playback->quality_label;
                result.fallback_external_audio_url = adaptive_playback->external_audio_url;
                result.fallback_user_agent = adaptive_playback->user_agent;
            }
            finalize_heights(result);
            return result;
        }

        if (adaptive_playback.has_value()) {
            report_status(on_status, "RESOLVING YOUTUBE STREAM", "REQUESTING AVC STREAM");
            finalize_heights(*adaptive_playback);
            return *adaptive_playback;
        }
    }

    if (progressive_playback.has_value()) {
        finalize_heights(*progressive_playback);
        return progressive_playback;
    }

    const std::string dash_manifest_url = get_string(streaming, "dashManifestUrl");
    if (allow_adaptive && !dash_manifest_url.empty()) {
        if (const auto picked_dash = pick_preferred_adaptive_video_format(
                streaming.value("adaptiveFormats", json::array()), preferred_height);
            picked_dash.has_value()) {
            ResolvedPlayback result;
            result.stream_url = dash_manifest_url;
            result.referer = "https://www.youtube.com/watch?v=" + *video_id;
            const int dash_height = picked_dash->height > 0 ? picked_dash->height : preferred_height;
            result.quality_label = std::to_string(dash_height) + "p DASH";
            result.selected_height = dash_height;
            finalize_heights(result);
            return result;
        }
    }

    const std::string hls_manifest_url = get_string(streaming, "hlsManifestUrl");
    if (!hls_manifest_url.empty()) {
        ResolvedPlayback result;
        result.stream_url = hls_manifest_url;
        result.referer = "https://www.youtube.com/watch?v=" + *video_id;
        result.quality_label = "HLS";
        result.is_live = true;
        finalize_heights(result);
        return result;
    }

    if (!dash_manifest_url.empty()) {
        ResolvedPlayback result;
        result.stream_url = dash_manifest_url;
        result.referer = "https://www.youtube.com/watch?v=" + *video_id;
        result.quality_label = "DASH";
        finalize_heights(result);
        return result;
    }

    error_message = "YouTube response did not contain a playable stream URL";
    return std::nullopt;
}

bool YouTubeResolver::is_youtube_url(const std::string& url) {
    return extract_video_id(url).has_value();
}

std::optional<std::string> YouTubeResolver::extract_video_id(const std::string& url) {
    const std::string lower = to_lower(url);
    if (lower.find("youtube.com") == std::string::npos && lower.find("youtu.be/") == std::string::npos) {
        return std::nullopt;
    }

    if (const auto value = find_query_value(url, "v"); value.has_value() && !value->empty()) {
        return value;
    }

    if (const auto value = extract_path_video_id(url, "youtu.be/", true); value.has_value() && !value->empty()) {
        return value;
    }

    if (const auto value = extract_path_video_id(url, "/embed/", true); value.has_value() && !value->empty()) {
        return value;
    }

    if (const auto value = extract_path_video_id(url, "/shorts/", true); value.has_value() && !value->empty()) {
        return value;
    }

    if (const auto value = extract_path_video_id(url, "/live/", true); value.has_value() && !value->empty()) {
        return value;
    }

    return std::nullopt;
}

}  // namespace newpipe

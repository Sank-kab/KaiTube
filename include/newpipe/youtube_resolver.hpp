// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "newpipe/http_client.hpp"
#include "newpipe/throttling_decrypter.hpp"
#include "newpipe/captions.hpp"
#include "newpipe/models.hpp"

namespace newpipe {

enum class PlaybackQualityMode {
    // BEST auto-selects by console state: docked -> 2160p (4K), handheld -> 1080p.
    BEST = 0,
    HD_1080 = 1,
    HD_720 = 2,
    LOW_320 = 3,
    HD_1440 = 4,
    UHD_2160 = 5,
};

// Resolves a quality mode to a target video height. BEST inspects the Switch
// operation mode (docked -> 2160p, handheld -> 1080p); on host it targets 2160p.
int preferred_height_for_quality(PlaybackQualityMode mode);

struct AudioTrackOption {
    std::string id;
    std::string language_code;
    std::string label;
    bool is_default = false;
    bool is_original = false;
};

struct StoryboardSpec {
    std::string url_template;
    int tile_width = 0;
    int tile_height = 0;
    int cols = 0;
    int rows = 0;
    int tile_count = 0;
    double interval_ms = 0.0;
    std::string sigh;

    bool valid() const;
    std::string sheet_url(int sheet_index) const;
};

std::vector<ChapterMarker> parse_chapters_from_description(const std::string& description);
std::optional<StoryboardSpec> parse_storyboard_spec(const std::string& spec);

struct ResolvedPlayback {
    std::vector<CaptionTrack> captions;
    std::vector<ChapterMarker> chapters;
    std::vector<AudioTrackOption> available_audio_tracks;
    std::string selected_audio_track_id;
    std::optional<StoryboardSpec> storyboard;
    std::string stream_url;
    std::string referer;
    std::string http_header_fields;
    std::string quality_label;
    std::string audio_language;
    int hls_bitrate = 0;
    std::string playlist_body;
    std::string external_audio_url;
    std::string external_audio_playlist_body;
    std::string fallback_stream_url;
    std::string fallback_referer;
    std::string fallback_http_header_fields;
    std::string fallback_quality_label;
    std::string fallback_external_audio_url;
    std::string user_agent;
    std::string fallback_user_agent;
    std::string video_codec;
    int selected_height = 0;
    std::vector<int> available_heights;
    bool use_ump = false;
    bool is_live = false;
};

using ResolverStatusCallback = std::function<void(const std::string&, const std::string&)>;

class YouTubeResolver {
public:
    explicit YouTubeResolver(HttpClient* client = nullptr);

    std::optional<ResolvedPlayback> resolve(
        const std::string& url,
        std::string& error_message,
        ResolverStatusCallback on_status = {});

    static bool is_youtube_url(const std::string& url);
    static std::optional<std::string> extract_video_id(const std::string& url);
    static void invalidate_cache();

    ThrottlingDecrypter& throttle_decrypter() { return throttle_decrypter_; }
    void set_quality_override(std::optional<PlaybackQualityMode> mode) { quality_override_ = mode; }
    void set_audio_track_override(std::optional<std::string> track_id) {
        audio_track_override_ = std::move(track_id);
    }
    void apply_throttle_transform(ResolvedPlayback& playback);

private:
    std::optional<ResolvedPlayback> resolve_internal(
        const std::string& url,
        std::string& error_message,
        ResolverStatusCallback on_status);

    HttpsHttpClient owned_client_;
    HttpClient* client_ = nullptr;
    ThrottlingDecrypter throttle_decrypter_;
    std::optional<PlaybackQualityMode> quality_override_;
    std::optional<std::string> audio_track_override_;
    std::vector<CaptionTrack> caption_tracks_;
};

}  // namespace newpipe

#pragma once

#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "newpipe/http_client.hpp"
#include "newpipe/throttling_decrypter.hpp"
#include "newpipe/captions.hpp"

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

struct ResolvedPlayback {
    std::vector<CaptionTrack> captions;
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
    std::vector<CaptionTrack> caption_tracks_;
};

}  // namespace newpipe

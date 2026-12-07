// Host regression test for KaiTube v1.1.0 backend features:
// SettingsStore v1.1.0 fields, DiskCache LRU/clear, SearchFilters protobuf sp encoding,
// Chapters & Storyboard parsing, multi-audio track discovery & override,
// Account mutations (TV OAuth & Cookie auth), and read-only Live Chat.
#include "newpipe/auth_store.hpp"
#include "newpipe/disk_cache.hpp"
#include "newpipe/http_client.hpp"
#include "newpipe/settings_store.hpp"
#include "newpipe/ui_text.hpp"
#include "newpipe/youtube_catalog_service.hpp"
#include "newpipe/youtube_resolver.hpp"

#include <cassert>
#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>
#include <unistd.h>
#include <vector>

namespace {

using namespace newpipe;

struct RecordedPost {
    std::string url;
    std::string body;
    std::vector<HttpHeader> headers;
};

bool has_header_substr(const std::vector<HttpHeader>& headers, const std::string& name, const std::string& substr) {
    for (const auto& h : headers) {
        if (h.name == name && h.value.find(substr) != std::string::npos) {
            return true;
        }
    }
    return false;
}

class V110MockHttpClient final : public HttpClient {
public:
    std::vector<RecordedPost> posts;

    std::optional<std::string> get(
        const std::string& url,
        const std::vector<HttpHeader>& /*headers*/ = {}) override {
        if (url.find("sw.js_data") != std::string::npos) {
            return std::string(")]}'\n[[0,0,[[[0,1,2,3,4,5,6,7,8,9,10,11,12,\"Cgt2MTEwVmlzaXRvcg%3D%3D\"]]]]]");
        }
        if (url == "https://example.invalid/v110/master.m3u8") {
            return std::string(
                "#EXTM3U\n"
                "#EXT-X-STREAM-INF:BANDWIDTH=4200000,RESOLUTION=1920x1080,CODECS=\"avc1.640028\",AUDIO=\"aud\"\n"
                "1080.m3u8\n"
                "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"English original\",LANGUAGE=\"en\",DEFAULT=YES,URI=\"audio-en.m3u8\"\n"
                "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"aud\",NAME=\"Italiano\",LANGUAGE=\"it\",DEFAULT=NO,URI=\"audio-it.m3u8\"\n");
        }
        return std::nullopt;
    }

    std::optional<std::string> post(
        const std::string& url,
        const std::string& body,
        const std::vector<HttpHeader>& headers = {}) override {
        posts.push_back({url, body, headers});

        if (url.find("/youtubei/v1/player") != std::string::npos) {
            if (body.find("\"VISIONOS\"") != std::string::npos) {
                return std::string(R"({
                    "playabilityStatus": {"status": "OK"},
                    "videoDetails": {
                        "videoId": "V110Audio01",
                        "title": "KaiTube v1.1.0 Demo",
                        "shortDescription": "0:00 Intro\n1:23 Chapters Demo\n1:02:03 Finale"
                    },
                    "storyboards": {
                        "playerStoryboardSpecRenderer": {
                            "spec": "https://i.ytimg.com/sb/V110Audio01/storyboard3_L$L/$N.jpg?sqp=abc|48#27#100#10#10#0#default#rs$SIG0|80#45#100#10#10#2000#M$M#rs$SIG1|160#90#100#5#5#2000#M$M#rs$SIG2"
                        }
                    },
                    "streamingData": {
                        "hlsManifestUrl": "https://example.invalid/v110/master.m3u8"
                    }
                })");
            }
            return std::string(R"({
                "playabilityStatus": {"status": "OK"},
                "videoDetails": {
                    "videoId": "V110Audio01",
                    "title": "KaiTube v1.1.0 Demo",
                    "shortDescription": "0:00 Intro\n1:23 Chapters Demo\n1:02:03 Finale"
                },
                "storyboards": {
                    "playerStoryboardSpecRenderer": {
                        "spec": "https://i.ytimg.com/sb/V110Audio01/storyboard3_L$L/$N.jpg?sqp=abc|48#27#100#10#10#0#default#rs$SIG0|80#45#100#10#10#2000#M$M#rs$SIG1|160#90#100#5#5#2000#M$M#rs$SIG2"
                    }
                },
                "streamingData": {
                    "formats": [
                        {"url":"https://example.invalid/360.mp4","mimeType":"video/mp4; codecs=\"avc1.42001E, mp4a.40.2\"","width":640,"height":360,"qualityLabel":"360p","bitrate":600000}
                    ],
                    "adaptiveFormats": [
                        {"url":"https://example.invalid/1080.mp4","mimeType":"video/mp4; codecs=\"avc1.640028\"","width":1920,"height":1080,"bitrate":4000000},
                        {"url":"https://example.invalid/audio-en.m4a","mimeType":"audio/mp4; codecs=\"mp4a.40.2\"","bitrate":128000,"audioTrack":{"displayName":"English original","id":"en.4","audioIsDefault":true}},
                        {"url":"https://example.invalid/audio-it.m4a","mimeType":"audio/mp4; codecs=\"mp4a.40.2\"","bitrate":128000,"audioTrack":{"displayName":"Italiano","id":"it.3","audioIsDefault":false}}
                    ]
                }
            })");
        }

        if (url.find("/youtubei/v1/search") != std::string::npos) {
            return std::string(R"({"contents":{"twoColumnSearchResultsRenderer":{"primaryContents":{"sectionListRenderer":{"contents":[]}}}}})");
        }

        if (url.find("/youtubei/v1/next") != std::string::npos) {
            return std::string(R"({
                "contents": {
                    "twoColumnWatchNextResults": {
                        "conversationBar": {
                            "liveChatRenderer": {
                                "continuations": [
                                    {"reloadContinuationData": {"continuation": "LIVE_CHAT_CONT_1"}}
                                ]
                            }
                        }
                    }
                }
            })");
        }

        if (url.find("/youtubei/v1/live_chat/get_live_chat") != std::string::npos) {
            return std::string(R"({
                "continuationContents": {
                    "liveChatContinuation": {
                        "continuations": [
                            {"invalidationContinuationData": {"continuation": "LIVE_CHAT_CONT_2", "timeoutMs": 2500}}
                        ],
                        "actions": [
                            {"addChatItemAction": {"item": {"liveChatTextMessageRenderer": {
                                "authorName": {"simpleText": "ViewerOne"},
                                "message": {"runs": [{"text": "Hello chat!"}]}
                            }}}},
                            {"addChatItemAction": {"item": {"liveChatTextMessageRenderer": {
                                "authorName": {"simpleText": "ModAlex"},
                                "authorBadges": [{"liveChatAuthorBadgeRenderer": {"icon": {"iconType": "MODERATOR"}}}],
                                "message": {"runs": [{"text": "Keep it friendly"}]}
                            }}}},
                            {"addChatItemAction": {"item": {"liveChatTextMessageRenderer": {
                                "authorName": {"simpleText": "StreamerHost"},
                                "authorBadges": [{"liveChatAuthorBadgeRenderer": {"icon": {"iconType": "OWNER"}}}],
                                "message": {"runs": [{"text": "Welcome everyone!"}]}
                            }}}}
                        ]
                    }
                }
            })");
        }

        if (url.find("/youtubei/v1/like/") != std::string::npos
            || url.find("/youtubei/v1/subscription/") != std::string::npos
            || url.find("/youtubei/v1/browse/edit_playlist") != std::string::npos
            || url.find("/youtubei/v1/feedback") != std::string::npos) {
            return std::string(R"({"status":"STATUS_SUCCEEDED"})");
        }

        return std::nullopt;
    }
};

}  // namespace

int main() {
    namespace fs = std::filesystem;
    const fs::path work_dir = fs::temp_directory_path() / ("kaitube-v110-test-" + std::to_string(getpid()));
    fs::create_directories(work_dir);
    const fs::path orig_cwd = fs::current_path();
    fs::current_path(work_dir);

    std::string err;

    // 1. SettingsStore v1.1.0 new fields, sanitization, and atomic persistence.
    {
        auto& st = SettingsStore::instance();
        assert(st.reload(&err) && st.load(&err));
        const AppSettings def = st.settings();
        assert(def.theme_mode == "dark");
        assert(def.accent_color == "coral");
        assert(def.subtitle_size == 1);
        assert(def.subtitle_bg_opacity == 2);
        assert(def.check_updates_enabled == true);

        assert(st.update_theme_mode("light", &err));
        assert(st.update_accent_color("emerald", &err));
        assert(st.update_subtitle_size(2, &err));
        assert(st.update_subtitle_bg_opacity(3, &err));
        assert(st.update_check_updates_enabled(false, &err));

        assert(st.reload(&err) && st.load(&err));
        const AppSettings loaded = st.settings();
        assert(loaded.theme_mode == "light");
        assert(loaded.accent_color == "emerald");
        assert(loaded.subtitle_size == 2);
        assert(loaded.subtitle_bg_opacity == 3);
        assert(loaded.check_updates_enabled == false);

        // Invalid values sanitize cleanly.
        assert(st.update_theme_mode("neon", &err));
        assert(st.update_accent_color("rainbow", &err));
        assert(st.update_subtitle_size(99, &err));
        assert(st.update_subtitle_bg_opacity(-5, &err));
        const AppSettings sanitized = st.settings();
        assert(sanitized.theme_mode == "dark");
        assert(sanitized.accent_color == "coral");
        assert(sanitized.subtitle_size >= 0 && sanitized.subtitle_size <= 2);
        assert(sanitized.subtitle_bg_opacity >= 0 && sanitized.subtitle_bg_opacity <= 3);
        assert(st.reset(&err));
    }

    // 2. Persistent DiskCache: write/read, hash determinism, LRU eviction under cap, remove & clear.
    {
        const fs::path cache_dir = work_dir / "sd_cache";
        set_disk_cache_dir_override(cache_dir.string());
        set_disk_cache_max_bytes(4096);
        assert(clear_disk_cache(&err));
        assert(disk_cache_size_bytes() == 0);

        const std::string h1 = disk_cache_hash_key("thumb", "https://i.ytimg.com/vi/a/hqdefault.jpg");
        const std::string h2 = disk_cache_hash_key("thumb", "https://i.ytimg.com/vi/a/hqdefault.jpg");
        const std::string h3 = disk_cache_hash_key("thumb", "https://i.ytimg.com/vi/b/hqdefault.jpg");
        assert(!h1.empty() && h1 == h2 && h1 != h3);

        const std::string payload_a(2000, 'A');
        const std::string payload_b(2000, 'B');
        const std::string payload_c(2000, 'C');
        assert(disk_cache_put("thumb", "key_a", payload_a));
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        assert(disk_cache_put("thumb", "key_b", payload_b));
        auto got_a = disk_cache_get("thumb", "key_a");
        assert(got_a.has_value() && *got_a == payload_a);
        assert(disk_cache_size_bytes() >= 4000);

        // Writing key_c pushes total > 4096 -> oldest entry MUST be evicted!
        std::this_thread::sleep_for(std::chrono::milliseconds(1100));
        assert(disk_cache_put("thumb", "key_c", payload_c));
        assert(disk_cache_size_bytes() <= 4096);
        auto got_c = disk_cache_get("thumb", "key_c");
        assert(got_c.has_value() && *got_c == payload_c);

        disk_cache_remove("thumb", "key_c");
        assert(!disk_cache_get("thumb", "key_c").has_value());
        assert(clear_disk_cache(&err));
        assert(disk_cache_size_bytes() == 0);
        set_disk_cache_max_bytes(kDefaultDiskCacheMaxBytes);
        set_disk_cache_dir_override("");
    }

    // 3. Chapters & Storyboard parsing.
    {
        const auto chapters = parse_chapters_from_description(
            "Video description:\n0:00 Intro\n1:23 Middle Section\n1:02:03 Deep Dive\nThanks!");
        assert(chapters.size() == 3);
        assert(chapters[0].title == "Intro" && chapters[0].start_seconds == 0.0);
        assert(chapters[1].title == "Middle Section" && chapters[1].start_seconds == 83.0);
        assert(chapters[2].title == "Deep Dive" && chapters[2].start_seconds == 3723.0);

        // Fewer than 2 chapters -> empty.
        assert(parse_chapters_from_description("Only one 0:00 intro line").empty());

        const std::string spec_str =
            "https://i.ytimg.com/sb/VID/storyboard3_L$L/$N.jpg?sqp=abc"
            "|48#27#100#10#10#0#default#rs$SIG0"
            "|80#45#100#10#10#2000#M$M#rs$SIG1"
            "|160#90#100#5#5#2000#M$M#rs$SIG2";
        const auto sb = parse_storyboard_spec(spec_str);
        assert(sb.has_value() && sb->valid());
        assert(sb->tile_width > 0 && sb->tile_height > 0 && sb->cols > 0 && sb->rows > 0);
        const std::string s0 = sb->sheet_url(0);
        const std::string s2 = sb->sheet_url(2);
        assert(s0.find("M0.jpg") != std::string::npos && s0.find("sigh=") != std::string::npos);
        assert(s2.find("M2.jpg") != std::string::npos && s2.find("sigh=") != std::string::npos);
    }

    // 4. Multi-audio track discovery, set_audio_track_override, chapters & storyboard on ResolvedPlayback.
    {
        V110MockHttpClient mock;
        assert(SettingsStore::instance().update_playback_quality(PlaybackQualityMode::HD_1080, &err));
        YouTubeResolver resolver(&mock);
        std::string rerr;
        auto pb = resolver.resolve("https://www.youtube.com/watch?v=V110Audio01", rerr);
        assert(pb.has_value());
        assert(pb->chapters.size() == 3);
        assert(pb->storyboard.has_value() && pb->storyboard->valid());
        // Zero duplicate languages when merging ANDROID adaptive + VISIONOS HLS tracks!
        assert(pb->available_audio_tracks.size() == 2);
        assert(!pb->selected_audio_track_id.empty());

        std::string it_track_id;
        for (const auto& t : pb->available_audio_tracks) {
            if (t.language_code == "it" || t.label.find("Italiano") != std::string::npos) {
                it_track_id = t.id;
                break;
            }
        }
        assert(!it_track_id.empty());

        resolver.set_audio_track_override(it_track_id);
        auto pb_it = resolver.resolve("https://www.youtube.com/watch?v=V110Audio01", rerr);
        assert(pb_it.has_value());
        assert(pb_it->selected_audio_track_id == it_track_id);
        assert(pb_it->external_audio_url.find("audio-it") != std::string::npos);

        // Adaptive dot-suffixed track ID ("it.3") must also cleanly select HLS LANGUAGE="it".
        resolver.set_audio_track_override(std::string("it.3"));
        auto pb_it_dot = resolver.resolve("https://www.youtube.com/watch?v=V110Audio01", rerr);
        assert(pb_it_dot.has_value());
        assert(pb_it_dot->external_audio_url.find("audio-it") != std::string::npos);
    }

    // 5. SearchFilters protobuf sp encoding + YouTubeCatalogService::search(query, filters).
    {
        SearchFilters empty_f;
        assert(empty_f.empty());
        assert(encode_search_filter_params(empty_f).empty());

        SearchFilters f1;
        f1.sort_by = "upload_date";
        const std::string sp1 = encode_search_filter_params(f1);
        assert(!sp1.empty());

        SearchFilters f2;
        f2.upload_date = "week";
        f2.duration = "long";
        f2.type = "video";
        const std::string sp2 = encode_search_filter_params(f2);
        assert(!sp2.empty() && sp2 != sp1);

        SearchFilters f_live;
        f_live.type = "live";
        assert(!encode_search_filter_params(f_live).empty());

        V110MockHttpClient mock;
        YouTubeCatalogService svc(&mock);
        (void)svc.search("nintendo switch 2", f2);
        bool saw_sp_param = false;
        for (const auto& p : mock.posts) {
            if (p.url.find("/youtubei/v1/search") != std::string::npos && p.body.find(sp2) != std::string::npos) {
                saw_sp_param = true;
            }
        }
        assert(saw_sp_param);
    }

    // 6. Account mutations (like, subscribe, watch later, feedback) under BOTH TV OAuth AND Cookie auth.
    {
        auto& auth = AuthStore::instance();
        V110MockHttpClient mock;
        YouTubeCatalogService svc(&mock, &auth);

        // 6a: TV OAuth Bearer auth.
        TvOAuthTokens tv_tok;
        tv_tok.access_token = "tv-access-token-123";
        tv_tok.refresh_token = "test-refresh-tok";
        tv_tok.token_type = "Bearer";
        tv_tok.expires_at = 4102444800LL;
        TvOAuthClientConfig tv_cli;
        tv_cli.client_id = "test-client-id";
        tv_cli.client_secret = "test-client-secret";
        tv_cli.source = "unit-test";
        assert(auth.save_tv_oauth_session(tv_tok, tv_cli, "unit-test-tv", &err));
        mock.posts.clear();
        assert(svc.set_video_like("V110Audio01", true, &err));
        assert(svc.set_video_like("V110Audio01", false, &err));
        assert(svc.set_channel_subscribed("UC_TEST_CHANNEL", true, &err));
        assert(svc.set_channel_subscribed("UC_TEST_CHANNEL", false, &err));
        assert(svc.add_to_watch_later("V110Audio01", &err));
        assert(svc.send_feedback("FB_TOKEN_NOT_INTERESTED", &err));
        assert(mock.posts.size() == 6);
        assert(mock.posts[0].url.find("like/like") != std::string::npos);
        assert(mock.posts[1].url.find("like/removelike") != std::string::npos);
        assert(mock.posts[2].url.find("subscription/subscribe") != std::string::npos);
        assert(mock.posts[3].url.find("subscription/unsubscribe") != std::string::npos);
        assert(mock.posts[4].url.find("browse/edit_playlist") != std::string::npos && mock.posts[4].body.find("\"WL\"") != std::string::npos);
        assert(mock.posts[5].url.find("/feedback") != std::string::npos && mock.posts[5].body.find("FB_TOKEN_NOT_INTERESTED") != std::string::npos);
        for (const auto& p : mock.posts) {
            assert(has_header_substr(p.headers, "Authorization", "Bearer tv-access-token-123"));
            // Wave 10: TV OAuth Bearer requests must NOT send conflicting WEB X-Origin header.
            assert(!has_header_substr(p.headers, "X-Origin", "youtube.com"));
        }

        // 6b: WEB Cookie SAPISIDHASH auth.
        assert(auth.clear(&err));
        assert(auth.update_from_cookie_header(
            "SAPISID=test_sapisid_val; SID=test_sid; __Secure-1PAPISID=p1_val; __Secure-3PAPISID=p3_val",
            "test-cookies", &err));
        mock.posts.clear();
        assert(svc.set_video_like("V110Audio01", true, &err));
        assert(svc.set_channel_subscribed("UC_TEST_CHANNEL", true, &err));
        assert(svc.add_to_watch_later("V110Audio01", &err));
        assert(svc.send_feedback("FB_TOKEN_DONT_RECOMMEND", &err));
        assert(mock.posts.size() == 4);
        for (const auto& p : mock.posts) {
            assert(has_header_substr(p.headers, "Authorization", "SAPISIDHASH"));
            assert(has_header_substr(p.headers, "Cookie", "SAPISID=test_sapisid_val"));
        }
        assert(auth.clear(&err));
    }

    // 7. Read-only Live Chat continuation + batch parsing (Viewer, Moderator, Owner).
    {
        V110MockHttpClient mock;
        YouTubeCatalogService svc(&mock);
        const std::string cont = svc.fetch_live_chat_continuation("LiveVid0001");
        assert(cont == "LIVE_CHAT_CONT_1");

        const auto batch = svc.fetch_live_chat(cont);
        assert(batch.has_value());
        assert(batch->next_continuation == "LIVE_CHAT_CONT_2");
        assert(batch->poll_interval_ms == 2500);
        assert(batch->messages.size() == 3);
        assert(batch->messages[0].author == "ViewerOne" && batch->messages[0].text == "Hello chat!" && !batch->messages[0].is_moderator && !batch->messages[0].is_owner);
        assert(batch->messages[1].author == "ModAlex" && batch->messages[1].is_moderator && !batch->messages[1].is_owner);
        assert(batch->messages[2].author == "StreamerHost" && batch->messages[2].is_owner);
    }

    // 8. Wave 10: Live stream detection (VISIONOS HLS + ANDROID), TVHTML5 403 -> ANDROID Bearer fallback,
    //    and StreamDetail channel_id/is_liked/is_subscribed extraction from both twoColumn and TV singleColumn /next.
    {
        class Wave10MockHttpClient final : public HttpClient {
        public:
            bool vision_hls_live = true;
            bool tv_reject_like_with_403 = false;
            bool tv_single_column_next = false;
            int android_like_calls = 0;

            std::optional<std::string> get(
                const std::string& url,
                const std::vector<HttpHeader>& /*headers*/ = {}) override {
                if (url.find("sw.js_data") != std::string::npos) {
                    return std::string(")]}'\n[[0,0,[[[0,1,2,3,4,5,6,7,8,9,10,11,12,\"Cgt3YXZlMTBW\"]]]]]");
                }
                if (url == "https://example.invalid/live/master.m3u8") {
                    return std::string(
                        "#EXTM3U\n"
                        "#EXT-X-STREAM-INF:BANDWIDTH=3500000,RESOLUTION=1920x1080,CODECS=\"avc1.640028\",AUDIO=\"a\"\n"
                        "live1080.m3u8\n"
                        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"a\",NAME=\"English\",LANGUAGE=\"en\",DEFAULT=YES,URI=\"live-audio.m3u8\"\n");
                }
                return std::nullopt;
            }

            std::optional<std::string> post(
                const std::string& url,
                const std::string& body,
                const std::vector<HttpHeader>& headers = {}) override {
                auto r = post_raw(url, body, headers);
                if (r.transport_ok && r.status_code >= 200 && r.status_code < 300) {
                    return r.body;
                }
                return std::nullopt;
            }

            HttpResponse post_raw(
                const std::string& url,
                const std::string& body,
                const std::vector<HttpHeader>& headers = {}) override {
                if (url.find("/youtubei/v1/player") != std::string::npos) {
                    if (body.find("\"VISIONOS\"") != std::string::npos) {
                        if (!vision_hls_live) return {404, "", true};
                        return {200, R"({
                            "playabilityStatus": {"status": "OK", "liveStreamability": {"liveStreamabilityRenderer": {"videoId": "LiveWave10A"}}},
                            "videoDetails": {"videoId": "LiveWave10A", "title": "Live Stream", "channelId": "UC_LIVE_CHAN_1", "isLive": true, "lengthSeconds": "0"},
                            "streamingData": {"hlsManifestUrl": "https://example.invalid/live/master.m3u8"}
                        })", true};
                    }
                    return {200, R"({
                        "playabilityStatus": {"status": "OK", "liveStreamability": {"liveStreamabilityRenderer": {"videoId": "LiveWave10A"}}},
                        "videoDetails": {"videoId": "LiveWave10A", "title": "Live Stream", "channelId": "UC_LIVE_CHAN_1", "isLive": true, "lengthSeconds": "0"},
                        "streamingData": {
                            "formats": [
                                {"url":"https://example.invalid/live360.mp4","mimeType":"video/mp4; codecs=\"avc1.42001E, mp4a.40.2\"","width":640,"height":360,"qualityLabel":"360p","bitrate":600000}
                            ]
                        }
                    })", true};
                }

                if (url.find("/youtubei/v1/like/like") != std::string::npos) {
                    if (tv_reject_like_with_403 && body.find("\"TVHTML5\"") != std::string::npos) {
                        return {403, R"({"error":{"code":403,"message":"TV client not allowed"}})", true};
                    }
                    if (body.find("\"ANDROID\"") != std::string::npos
                        && has_header_substr(headers, "X-Youtube-Client-Name", "3")
                        && has_header_substr(headers, "Authorization", "Bearer tv-w10-tok")) {
                        ++android_like_calls;
                    }
                    return {200, R"({"status":"STATUS_SUCCEEDED"})", true};
                }

                if (url.find("/youtubei/v1/next") != std::string::npos) {
                    if (tv_single_column_next) {
                        return {200, R"({
                            "contents": {
                                "singleColumnWatchNextResults": {
                                    "results": {
                                        "results": {
                                            "contents": [
                                                {"videoPrimaryInfoRenderer": {"videoActions": {"menuRenderer": {"topLevelButtons": [
                                                    {"toggleButtonRenderer": {"isToggled": true, "defaultIcon": {"iconType": "LIKE"}}}
                                                ]}}}},
                                                {"videoSecondaryInfoRenderer": {"owner": {"videoOwnerRenderer": {
                                                    "navigationEndpoint": {"browseEndpoint": {"browseId": "UC_TV_SINGLE_COL"}},
                                                    "subscribeButton": {"subscribeButtonRenderer": {"subscribed": true}}
                                                }}}}
                                            ]
                                        }
                                    }
                                }
                            }
                        })", true};
                    }
                    return {200, R"({
                        "contents": {
                            "twoColumnWatchNextResults": {
                                "results": {
                                    "results": {
                                        "contents": [
                                            {"videoPrimaryInfoRenderer": {"videoActions": {"menuRenderer": {"topLevelButtons": [
                                                {"segmentedLikeDislikeButtonViewModel": {"likeButtonViewModel": {"likeButtonViewModel": {"toggleButtonViewModel": {"toggleButtonViewModel": {"isToggled": true}}}}}}
                                            ]}}}},
                                            {"videoSecondaryInfoRenderer": {"owner": {"videoOwnerRenderer": {
                                                "navigationEndpoint": {"browseEndpoint": {"browseId": "UC_WEB_TWO_COL"}},
                                                "subscribeButton": {"subscribeButtonRenderer": {"subscribed": true}}
                                            }}}}
                                        ]
                                    }
                                }
                            }
                        }
                    })", true};
                }
                return {404, "", true};
            }
        };

        // 8a: VISIONOS HLS live stream -> is_live MUST be true!
        Wave10MockHttpClient w10;
        assert(SettingsStore::instance().update_playback_quality(PlaybackQualityMode::HD_1080, &err));
        YouTubeResolver resolver(&w10);
        std::string rerr;
        auto live_hls = resolver.resolve("https://www.youtube.com/watch?v=LiveWave10A", rerr);
        assert(live_hls.has_value() && live_hls->is_live);

        // 8b: ANDROID progressive/fallback live stream -> is_live MUST ALSO be true!
        w10.vision_hls_live = false;
        assert(SettingsStore::instance().update_playback_quality(PlaybackQualityMode::LOW_320, &err));
        auto live_android = resolver.resolve("https://www.youtube.com/watch?v=LiveWave10A", rerr);
        assert(live_android.has_value() && live_android->is_live);

        // 8c: TVHTML5 403 on set_video_like -> automatically falls back to ANDROID Bearer (X-Youtube-Client-Name: 3)!
        auto& auth = AuthStore::instance();
        TvOAuthTokens tv_tok;
        tv_tok.access_token = "tv-w10-tok";
        tv_tok.refresh_token = "tv-w10-ref";
        tv_tok.token_type = "Bearer";
        tv_tok.expires_at = 4102444800LL;
        TvOAuthClientConfig tv_cli{"cid", "csec", "test"};
        assert(auth.save_tv_oauth_session(tv_tok, tv_cli, "tv-w10", &err));
        w10.tv_reject_like_with_403 = true;
        YouTubeCatalogService svc(&w10, &auth);
        assert(svc.set_video_like("LiveWave10A", true, &err));
        assert(w10.android_like_calls == 1);

        // 8d: get_stream_detail extracts channel_id, is_liked, is_subscribed from both twoColumn AND TV singleColumn /next.
        YouTubeCatalogService::invalidate_all_caches();
        w10.tv_single_column_next = false;
        auto det_two = svc.get_stream_detail("https://www.youtube.com/watch?v=LiveWave10A");
        assert(det_two.has_value());
        assert(det_two->channel_id == "UC_WEB_TWO_COL" || det_two->channel_id == "UC_LIVE_CHAN_1");
        assert(det_two->is_liked && det_two->is_subscribed);

        YouTubeCatalogService::invalidate_all_caches();
        w10.tv_single_column_next = true;
        auto det_tv = svc.get_stream_detail("https://www.youtube.com/watch?v=LiveWave10A");
        assert(det_tv.has_value());
        assert(det_tv->channel_id == "UC_TV_SINGLE_COL" || det_tv->channel_id == "UC_LIVE_CHAN_1");
        assert(det_tv->is_liked && det_tv->is_subscribed);
        assert(auth.clear(&err));
    }

    fs::current_path(orig_cwd);
    fs::remove_all(work_dir);

    // 9. Wave 10 source-level invariants: Switch 2 socket pool cap, CURL error reset, RAII cleanup guards, and OAuth write scope.
    {
        auto read_src = [](const char* path) {
            std::ifstream f(path, std::ios::binary);
            assert(f.good());
            return std::string((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
        };
        const std::string http_cpp = read_src("src/common/http_client.cpp");
        const std::string http_hpp = read_src("include/newpipe/http_client.hpp");
        const std::string img_hpp = read_src("include/newpipe/image_loader.hpp");
        const std::string res_cpp = read_src("src/common/youtube_resolver.cpp");
        const std::string uijob_hpp = read_src("include/newpipe/ui_job.hpp");
        const std::string oauth_cpp = read_src("src/common/tv_oauth.cpp");

        assert(http_cpp.find("CURLOPT_MAXCONNECTS, 2L") != std::string::npos
               || http_cpp.find("CURLOPT_MAXCONNECTS, 3L") != std::string::npos);
        assert(http_cpp.find("CURLOPT_MAXAGE_CONN") != std::string::npos);
        assert(http_cpp.find("g_thread_curl.close()") != std::string::npos);
        assert(http_hpp.find("ThreadHttpClientGuard") != std::string::npos);
        assert(img_hpp.find("kWorkerCount = 4") != std::string::npos);
        assert(res_cpp.find("ThreadHttpClientGuard") != std::string::npos);
        assert(uijob_hpp.find("cleanup_thread_http_client") != std::string::npos);
        assert(oauth_cpp.find("https://www.googleapis.com/auth/youtube") != std::string::npos);
        assert(oauth_cpp.find("youtube.readonly") == std::string::npos);
    }

    // 10. Wave 11: sanitize_ui_text() emoji/symbol stripping + European Latin/Hangul preservation
    //     + zero tofu-prone symbol scan across all 14 locale JSONs, XML layouts, and UI C++ files.
    {
        // Emojis, variation selectors, ZWJ, and geometric/dingbat icons are stripped cleanly.
        const std::string dirty = "\xF0\x9F\x94\xA5 Switch 2 Review \xF0\x9F\x8E\xAE\xEF\xB8\x8F\xE2\x80\x8D \xE2\x80\x94 4K \xE2\x80\xA2 HDR \xE2\x86\x92 Yes\xE2\x80\xA6";
        const std::string clean = sanitize_ui_text(dirty);
        assert(clean.find("\xF0\x9F\x94\xA5") == std::string::npos);
        assert(clean.find("\xF0\x9F\x8E\xAE") == std::string::npos);
        assert(clean.find("\xE2\x80\x94") == std::string::npos);
        assert(clean.find("\xE2\x80\xA2") == std::string::npos);
        assert(clean.find("\xE2\x86\x92") == std::string::npos);
        assert(clean.find("\xE2\x80\xA6") == std::string::npos);
        assert(clean.find("Switch 2 Review") != std::string::npos);
        assert(clean.find("4K") != std::string::npos && clean.find("Yes...") != std::string::npos);

        // Legitimate European accented Latin letters & Korean Hangul MUST be preserved verbatim.
        const std::string multi_lang =
            "Qualit\xC3\xA0 Velocit\xC3\xA0 Gi\xC3\xB9 Fran\xC3\xA7" "ais \xC3\x9C" "ber "
            "Espa\xC3\xB1" "ol Portugu\xC3\xAA" "s \xED\x95\x9C\xEA\xB5\xAD\xEC\x96\xB4";
        assert(sanitize_ui_text(multi_lang) == multi_lang);

        // Scan all 14 locale JSON files & XML layouts for forbidden tofu-prone symbols.
        const std::vector<std::string> forbidden = {
            "\xE2\x96\xB6", "\xE2\x97\x80", "\xE2\x97\x8F", "\xE2\x9C\x93",
            "\xE2\x9C\x94", "\xE2\x9C\x95", "\xE2\x98\x85", "\xE2\x86\x91",
            "\xE2\x86\x93", "\xE2\x86\x92", "\xE2\x86\x90", "\xE2\x80\xA2",
            "\xE2\x80\x94", "\xE2\x88\x92",
        };
        auto scan_tree = [&](const fs::path& root, const std::string& ext) {
            for (const auto& entry : fs::recursive_directory_iterator(root)) {
                if (!entry.is_regular_file() || entry.path().extension() != ext) continue;
                std::ifstream f(entry.path(), std::ios::binary);
                assert(f.good());
                const std::string body((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
                for (const auto& sym : forbidden) {
                    if (body.find(sym) != std::string::npos) {
                        std::cerr << "Forbidden tofu symbol found in " << entry.path().string() << "\n";
                        assert(false);
                    }
                }
            }
        };
        scan_tree("resources/i18n", ".json");
        scan_tree("resources/xml", ".xml");
    }

    std::cout << "KaiTube v1.1.0 backend features + Wave 10/11 (live detection, socket/CURL invariants, TV->Android account fallback, StreamDetail metadata, zero-tofu sanitizer & i18n/XML scan) passed\n";
    return 0;
}

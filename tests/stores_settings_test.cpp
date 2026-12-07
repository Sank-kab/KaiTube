#include "newpipe/http_client.hpp"
#include "newpipe/library_store.hpp"
#include "newpipe/log.hpp"
#include "newpipe/search_history.hpp"
#include "newpipe/settings_store.hpp"
#include "newpipe/youtube_resolver.hpp"

#include <cassert>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <thread>
#include <vector>
#include <unistd.h>

int main() {
    using namespace newpipe;
    namespace fs = std::filesystem;

    auto dir = fs::temp_directory_path() / ("kaitube-stores-test-" + std::to_string(getpid()));
    fs::create_directories(dir);
    auto orig_cwd = fs::current_path();
    fs::current_path(dir);

    std::string err;

    // 1. Default settings check (BEST quality, 1.0x speed, HW decoder, sponsorblock=true, autoplay=false, debug=false).
    auto& settings = SettingsStore::instance();
    assert(settings.reload(&err) && settings.load(&err));
    {
        AppSettings def = settings.settings();
        assert(def.language == "auto");
        assert(def.startup_tab == "home");
        assert(def.home_kiosk == "recommended");
        assert(def.playback_quality == PlaybackQualityMode::BEST);
        assert(def.default_playback_speed == 1.0);
        assert(!def.decoder_software_only);
        assert(!def.hide_short_videos);
        assert(def.sponsorblock_enabled);
        assert(!def.autoplay_enabled);
        assert(!def.debug_logging);
    }

    // 2. preferred_height_for_quality covers all 6 modes including Auto (1080p handheld / 4K docked; host=2160).
    assert(preferred_height_for_quality(PlaybackQualityMode::BEST) == 2160);
    assert(preferred_height_for_quality(PlaybackQualityMode::HD_1080) == 1080);
    assert(preferred_height_for_quality(PlaybackQualityMode::HD_720) == 720);
    assert(preferred_height_for_quality(PlaybackQualityMode::LOW_320) == 360);
    assert(preferred_height_for_quality(PlaybackQualityMode::HD_1440) == 1440);
    assert(preferred_height_for_quality(PlaybackQualityMode::UHD_2160) == 2160);
    {
        std::ifstream rf("src/common/youtube_resolver.cpp");
        if (rf.good()) {
            std::string src((std::istreambuf_iterator<char>(rf)), std::istreambuf_iterator<char>());
            assert(src.find("AppletOperationMode_Console ? 2160 : 1080") != std::string::npos);
        }
    }

    // 3. Round-trip all new settings fields + speed sanitization through atomic disk persistence.
    assert(settings.update_language("it", &err));
    assert(settings.update_playback_quality(PlaybackQualityMode::UHD_2160, &err));
    assert(settings.update_default_playback_speed(9.9, &err));  // invalid -> sanitizes to 1.0
    assert(settings.settings().default_playback_speed == 1.0);
    assert(settings.update_default_playback_speed(1.5, &err));
    assert(settings.update_decoder_software_only(true, &err));
    assert(settings.update_sponsorblock_enabled(false, &err));
    assert(settings.update_autoplay_enabled(true, &err));
    assert(settings.update_debug_logging(true, &err));
    assert(is_debug_logging());
    assert(!fs::exists(default_settings_store_path() + ".tmp"));
    assert(!fs::exists(default_settings_store_path() + ".bak"));

    assert(settings.reload(&err) && settings.load(&err));
    {
        AppSettings loaded = settings.settings();
        assert(loaded.language == "it");
        assert(loaded.playback_quality == PlaybackQualityMode::UHD_2160);
        assert(loaded.default_playback_speed == 1.5);
        assert(loaded.decoder_software_only);
        assert(!loaded.sponsorblock_enabled);
        assert(loaded.autoplay_enabled);
        assert(loaded.debug_logging);
    }

    // 4. Atomic .bak recovery if primary settings file is missing.
    assert(std::rename(
        default_settings_store_path().c_str(),
        (default_settings_store_path() + ".bak").c_str()) == 0);
    assert(settings.reload(&err) && settings.load(&err));
    assert(settings.settings().playback_quality == PlaybackQualityMode::UHD_2160);
    assert(settings.settings().default_playback_speed == 1.5);
    assert(settings.settings().decoder_software_only);
    assert(settings.settings().autoplay_enabled);

    // 5. Backwards compatibility with legacy settings JSON missing new fields.
    {
        fs::remove(default_settings_store_path() + ".bak");
        std::ofstream legacy(default_settings_store_path(), std::ios::binary | std::ios::trunc);
        legacy << R"({"language":"fr","startup_tab":"search","home_kiosk":"music","playback_quality":4,"hide_short_videos":true})";
    }
    assert(settings.reload(&err) && settings.load(&err));
    {
        AppSettings legacy_loaded = settings.settings();
        assert(legacy_loaded.language == "fr");
        assert(legacy_loaded.startup_tab == "search");
        assert(legacy_loaded.home_kiosk == "music");
        assert(legacy_loaded.playback_quality == PlaybackQualityMode::HD_1440);
        assert(legacy_loaded.default_playback_speed == 1.0);  // default 1.0x
        assert(!legacy_loaded.decoder_software_only);         // default false (HW auto)
        assert(legacy_loaded.hide_short_videos);
        assert(legacy_loaded.sponsorblock_enabled);  // default true
        assert(!legacy_loaded.autoplay_enabled);     // default false
        assert(!legacy_loaded.debug_logging);        // default false
    }

    // 6. Concurrent access stress test on SettingsStore::settings() + LibraryStore (ensure_loaded race check).
    auto& lib = LibraryStore::instance();
    assert(lib.reload(&err));
    assert(settings.reload(&err));
    {
        std::vector<std::thread> workers;
        for (int t = 0; t < 4; ++t) {
            workers.emplace_back([&]() {
                for (int i = 0; i < 20; ++i) {
                    auto s = settings.settings();
                    assert(s.language == "fr");
                    auto h = lib.history_items();
                    (void)h;
                }
            });
        }
        for (auto& w : workers) w.join();
    }

    // 7. LibraryStore atomic write + .bak recovery.
    StreamItem item;
    item.id = "vid1";
    item.url = "https://www.youtube.com/watch?v=vid1";
    item.title = "Test Video";
    assert(lib.add_history(item, &err));
    bool is_fav = false;
    assert(lib.toggle_favorite(item, &is_fav, &err) && is_fav);
    assert(std::rename(
        default_library_store_path().c_str(),
        (default_library_store_path() + ".bak").c_str()) == 0);
    assert(lib.reload(&err) && lib.load(&err));
    assert(lib.history_items().size() == 1 && lib.history_items()[0].id == "vid1");
    assert(lib.is_favorite(item.url));

    // 8. Search history atomic write + .bak recovery + deduplication.
    save_search("switch 2");
    save_search("kaitube");
    save_search("switch 2");
    {
        auto recent = recent_searches();
        assert(recent.size() == 2);
        assert(recent[0] == "switch 2");
        assert(recent[1] == "kaitube");
    }
    assert(std::rename(
        search_history_path().c_str(),
        (search_history_path() + ".bak").c_str()) == 0);
    {
        auto recovered = recent_searches();
        assert(recovered.size() == 2 && recovered[0] == "switch 2");
    }

    // 9. Wave 7 Bug 2 & Bug 1 end-to-end Settings quality propagation + cache epoch + >1080p upgrade + UA alignment.
    {
        class Wave7MockHttpClient final : public HttpClient {
        public:
            bool saw_vision_manifest_ua = false;
            bool webm_audio_only = false;
            bool cap_1080_only = false;

            std::optional<std::string> get(
                const std::string& url,
                const std::vector<HttpHeader>& headers = {}) override {
                if (url.find("sw.js_data") != std::string::npos) {
                    return std::string(")]}'\n[[0,0,[[[0,1,2,3,4,5,6,7,8,9,10,11,12,\"Cgt3YXZlN1Zpc2l0b3I%3D\"]]]]]");
                }
                if (url == "https://example.invalid/vision/master.m3u8") {
                    for (const auto& h : headers) {
                        if (h.name == "User-Agent" && h.value.find("visionOS") != std::string::npos) {
                            saw_vision_manifest_ua = true;
                        }
                    }
                    // Realistic visionOS HLS master capped at 1080p (plus an unsupported 4K hvc1 variant
                    // when testing 1080p-max videos, which MUST be excluded from available_heights).
                    const std::string extra_unsupported = cap_1080_only
                        ? "#EXT-X-STREAM-INF:BANDWIDTH=9000000,RESOLUTION=3840x2160,CODECS=\"hvc1.1\",AUDIO=\"a\"\n4k-hevc.m3u8\n"
                        : "";
                    return std::string("#EXTM3U\n") + extra_unsupported +
                        "#EXT-X-STREAM-INF:BANDWIDTH=4200000,RESOLUTION=1920x1080,CODECS=\"avc1.640028\",AUDIO=\"a\"\n"
                        "1080.m3u8\n"
                        "#EXT-X-STREAM-INF:BANDWIDTH=2100000,RESOLUTION=1280x720,CODECS=\"avc1.64001f\",AUDIO=\"a\"\n"
                        "720.m3u8\n"
                        "#EXT-X-STREAM-INF:BANDWIDTH=900000,RESOLUTION=640x360,CODECS=\"avc1.64001e\",AUDIO=\"a\"\n"
                        "360.m3u8\n"
                        "#EXT-X-MEDIA:TYPE=AUDIO,GROUP-ID=\"a\",NAME=\"English\",LANGUAGE=\"en\",DEFAULT=YES,URI=\"audio.m3u8\"\n";
                }
                return std::nullopt;
            }

            std::optional<std::string> post(
                const std::string& url,
                const std::string& body,
                const std::vector<HttpHeader>& /*headers*/ = {}) override {
                if (url.find("/youtubei/v1/player") == std::string::npos) {
                    return std::nullopt;
                }
                if (body.find("\"VISIONOS\"") != std::string::npos) {
                    return std::string(R"({
                        "playabilityStatus": {"status": "OK"},
                        "streamingData": {
                            "hlsManifestUrl": "https://example.invalid/vision/master.m3u8"
                        }
                    })");
                }
                const std::string audio_entry = webm_audio_only
                    ? R"({"url":"https://example.invalid/android-audio.webm","mimeType":"audio/webm; codecs=\"opus\"","bitrate":160000})"
                    : R"({"url":"https://example.invalid/android-audio.m4a","mimeType":"audio/mp4; codecs=\"mp4a.40.2\"","bitrate":128000})";
                const std::string uhd_entries = cap_1080_only
                    ? ""
                    : R"({"url":"https://example.invalid/android-1440.webm","mimeType":"video/webm; codecs=\"vp09.00.50.08\"","width":2560,"height":1440,"bitrate":8000000},
                            {"url":"https://example.invalid/android-2160.webm","mimeType":"video/webm; codecs=\"vp09.00.51.08\"","width":3840,"height":2160,"bitrate":16000000},
                            )";
                return std::string(R"({
                    "playabilityStatus": {"status": "OK"},
                    "streamingData": {
                        "formats": [
                            {"url":"https://example.invalid/android-360.mp4","mimeType":"video/mp4; codecs=\"avc1.42001E, mp4a.40.2\"","width":640,"height":360,"qualityLabel":"360p","bitrate":600000}
                        ],
                        "adaptiveFormats": [
                            {"url":"https://example.invalid/android-720.mp4","mimeType":"video/mp4; codecs=\"avc1.4d401f\"","width":1280,"height":720,"bitrate":2000000},
                            {"url":"https://example.invalid/android-1080.mp4","mimeType":"video/mp4; codecs=\"avc1.640028\"","width":1920,"height":1080,"bitrate":4000000},
                            )") + uhd_entries + audio_entry + R"(
                        ]
                    }
                })";
            }
        };

        Wave7MockHttpClient mock;
        YouTubeResolver resolver(&mock);
        const std::string test_url = "https://www.youtube.com/watch?v=Wave7Test01";

        auto check_mode = [&](PlaybackQualityMode mode, int expected_height, const std::string& expected_url_sub,
                              const std::string& expected_ua_sub, const std::string& expected_fallback_sub) {
            const uint64_t epoch_before = settings_quality_epoch.load(std::memory_order_acquire);
            assert(settings.update_playback_quality(mode, &err));
            assert(settings_quality_epoch.load(std::memory_order_acquire) > epoch_before);
            YouTubeResolver::invalidate_cache();

            std::string resolve_err;
            auto playback = resolver.resolve(test_url, resolve_err);
            assert(playback.has_value());
            assert(playback->selected_height == expected_height);
            assert(playback->stream_url.find(expected_url_sub) != std::string::npos);
            assert(!playback->user_agent.empty() && playback->user_agent.find(expected_ua_sub) != std::string::npos);
            if (!expected_fallback_sub.empty()) {
                assert(playback->fallback_stream_url.find(expected_fallback_sub) != std::string::npos);
                assert(!playback->fallback_user_agent.empty());
            }
            return *playback;
        };

        // Switch through EVERY quality mode on the exact same 4K video URL:
        const std::vector<int> expected_4k_heights = {360, 720, 1080, 1440, 2160};
        auto p360 = check_mode(PlaybackQualityMode::LOW_320, 360, "android-360.mp4", "Android", "");
        // Wave 8: Resolving at LOW_320 (360p) MUST still report all playable heights up to 2160p!
        assert(p360.available_heights == expected_4k_heights);
        auto p720 = check_mode(PlaybackQualityMode::HD_720, 720, "720.m3u8", "visionOS", "android-360.mp4");
        assert(p720.available_heights == expected_4k_heights);
        auto p1080 = check_mode(PlaybackQualityMode::HD_1080, 1080, "1080.m3u8", "visionOS", "android-360.mp4");
        assert(p1080.available_heights == expected_4k_heights);
        // >1080p MUST NOT silently downgrade to 1080p visionOS HLS when 1440p/2160p adaptive is available!
        auto p1440 = check_mode(PlaybackQualityMode::HD_1440, 1440, "android-1440.webm", "Android", "1080.m3u8");
        assert(p1440.fallback_user_agent.find("visionOS") != std::string::npos);
        assert(p1440.external_audio_url.find("android-audio.m4a") != std::string::npos);
        assert(p1440.available_heights == expected_4k_heights);
        auto p2160 = check_mode(PlaybackQualityMode::UHD_2160, 2160, "android-2160.webm", "Android", "1080.m3u8");
        assert(p2160.fallback_user_agent.find("visionOS") != std::string::npos);
        assert(p2160.available_heights == expected_4k_heights);
        // BEST on host = 2160p -> also upgrades cleanly to 2160p adaptive with 1080p HLS fallback.
        auto pbest = check_mode(PlaybackQualityMode::BEST, 2160, "android-2160.webm", "Android", "1080.m3u8");
        assert(pbest.available_heights == expected_4k_heights);
        assert(mock.saw_vision_manifest_ua);

        // Wave 8: 1080p-max video MUST report ONLY {360, 720, 1080} (excluding 1440/2160 and unsupported hvc1).
        mock.cap_1080_only = true;
        const std::vector<int> expected_1080_heights = {360, 720, 1080};
        auto p1080_max_best = check_mode(PlaybackQualityMode::BEST, 1080, "1080.m3u8", "visionOS", "android-360.mp4");
        assert(p1080_max_best.available_heights == expected_1080_heights);
        auto p1080_max_low = check_mode(PlaybackQualityMode::LOW_320, 360, "android-360.mp4", "Android", "");
        assert(p1080_max_low.available_heights == expected_1080_heights);
        mock.cap_1080_only = false;

        // audio/webm fallback when audio/mp4 is absent.
        mock.webm_audio_only = true;
        auto p_webm_audio = check_mode(PlaybackQualityMode::UHD_2160, 2160, "android-2160.webm", "Android", "1080.m3u8");
        assert(p_webm_audio.external_audio_url.find("android-audio.webm") != std::string::npos);
        assert(p_webm_audio.available_heights == expected_4k_heights);

        // reset() and reload() also bump settings_quality_epoch.
        const uint64_t ep_reset = settings_quality_epoch.load(std::memory_order_acquire);
        assert(settings.reset(&err));
        assert(settings_quality_epoch.load(std::memory_order_acquire) > ep_reset);
        const uint64_t ep_reload = settings_quality_epoch.load(std::memory_order_acquire);
        assert(settings.reload(&err));
        assert(settings_quality_epoch.load(std::memory_order_acquire) > ep_reload);
    }

    fs::current_path(orig_cwd);
    fs::remove_all(dir);
    std::cout << "Store atomicity, .bak recovery, concurrency, settings defaults, and Wave 7 quality propagation tests passed\n";
    return 0;
}

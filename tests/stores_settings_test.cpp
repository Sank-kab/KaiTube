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

    fs::current_path(orig_cwd);
    fs::remove_all(dir);
    std::cout << "Store atomicity, .bak recovery, concurrency, and settings defaults tests passed\n";
    return 0;
}

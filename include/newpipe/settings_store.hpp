// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>

#include "newpipe/youtube_resolver.hpp"

namespace newpipe {

// Incremented whenever playback_quality is updated/reset/reloaded so resolver
// and player caches never serve stale stream resolutions across quality changes.
inline std::atomic<uint64_t> settings_quality_epoch{0};

struct AppSettings {
    std::string language = "auto";
    std::string startup_tab = "home";
    std::string home_kiosk = "recommended";
    PlaybackQualityMode playback_quality = PlaybackQualityMode::BEST;
    double default_playback_speed = 1.0;
    bool decoder_software_only = false;
    bool hide_short_videos = false;
    bool sponsorblock_enabled = true;
    bool autoplay_enabled = false;
    bool debug_logging = false;
    std::string theme_mode = "dark";
    std::string accent_color = "coral";
    int subtitle_size = 1;
    int subtitle_bg_opacity = 2;
    bool check_updates_enabled = true;
};

std::string default_settings_store_path();

class SettingsStore {
public:
    static SettingsStore& instance();

    bool load(std::string* error_message = nullptr);
    bool reload(std::string* error_message = nullptr);
    AppSettings settings();

    bool update_language(const std::string& language, std::string* error_message = nullptr);
    bool update_startup_tab(const std::string& startup_tab, std::string* error_message = nullptr);
    bool update_home_kiosk(const std::string& home_kiosk, std::string* error_message = nullptr);
    bool update_playback_quality(
        PlaybackQualityMode playback_quality,
        std::string* error_message = nullptr);
    bool update_default_playback_speed(double speed, std::string* error_message = nullptr);
    bool update_decoder_software_only(bool software_only, std::string* error_message = nullptr);
    bool update_hide_short_videos(bool hide_short_videos, std::string* error_message = nullptr);
    bool update_sponsorblock_enabled(bool enabled, std::string* error_message = nullptr);
    bool update_autoplay_enabled(bool enabled, std::string* error_message = nullptr);
    bool update_debug_logging(bool enabled, std::string* error_message = nullptr);
    bool update_theme_mode(const std::string& theme_mode, std::string* error_message = nullptr);
    bool update_accent_color(const std::string& accent_color, std::string* error_message = nullptr);
    bool update_subtitle_size(int subtitle_size, std::string* error_message = nullptr);
    bool update_subtitle_bg_opacity(int subtitle_bg_opacity, std::string* error_message = nullptr);
    bool update_check_updates_enabled(bool enabled, std::string* error_message = nullptr);
    bool reset(std::string* error_message = nullptr);

private:
    SettingsStore() = default;

    bool ensure_loaded(std::string* error_message);
    bool persist(std::string* error_message);

    mutable std::mutex mutex_;
    bool loaded_ = false;
    AppSettings settings_;
};

}  // namespace newpipe

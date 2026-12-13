// SPDX-License-Identifier: GPL-3.0-or-later
#include "newpipe/ui_text.hpp"
#include "newpipe/settings_store.hpp"

#include <cerrno>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <iterator>

#include "nlohmann/json.hpp"
#include "newpipe/log.hpp"

#ifdef __SWITCH__
#include <sys/stat.h>
#endif

namespace newpipe {
namespace {

using nlohmann::json;

std::string get_string(const json& node, const char* key) {
    if (!node.is_object() || !node.contains(key) || !node.at(key).is_string()) {
        return {};
    }

    return node.at(key).get<std::string>();
}

bool read_text_file(const std::string& path, std::string& out) {
    std::ifstream input(path, std::ios::binary);
    if (!input.good()) {
        return false;
    }

    out.assign(std::istreambuf_iterator<char>(input), std::istreambuf_iterator<char>());
    return true;
}

bool write_text_file(const std::string& path, const std::string& contents) {
#ifdef __SWITCH__
    mkdir("sdmc:/switch", 0777);
#endif
    const std::string temporary = path + ".tmp";
    const std::string backup = path + ".bak";
    std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
    if (!output.good()) {
        logf("settings-save: open temporary failed errno=%d", errno);
        return false;
    }
    output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    output.flush();
    bool ok = output.good();
    output.close();
    ok = ok && !output.fail();
    if (!ok) {
        logf("settings-save: write/close failed errno=%d", errno);
        std::remove(temporary.c_str());
        return false;
    }
    if (std::rename(temporary.c_str(), path.c_str()) == 0) {
        std::remove(backup.c_str());
        return true;
    }
    const int first_error = errno;
    std::string old_contents;
    if (!read_text_file(path, old_contents)) {
        logf("settings-save: commit failed errno=%d", first_error);
        std::remove(temporary.c_str());
        return false;
    }
    if (std::remove(backup.c_str()) != 0 && errno != ENOENT) {
        logf("settings-save: stale backup removal failed errno=%d", errno);
        std::remove(temporary.c_str());
        return false;
    }
    if (std::rename(path.c_str(), backup.c_str()) != 0) {
        logf("settings-save: backup rename failed errno=%d", errno);
        std::remove(temporary.c_str());
        return false;
    }
    if (std::rename(temporary.c_str(), path.c_str()) != 0) {
        const int commit_error = errno;
        const int rollback = std::rename(backup.c_str(), path.c_str());
        logf("settings-save: replacement failed errno=%d rollback=%d", commit_error, rollback);
        std::remove(temporary.c_str());
        return false;
    }
    std::remove(backup.c_str());
    return true;
}

std::string sanitize_startup_tab(std::string value) {
    for (const char* allowed : {"home", "search", "subscriptions", "library", "settings"}) {
        if (value == allowed) {
            return value;
        }
    }

    return "home";
}

std::string sanitize_language(std::string value) {
    for (const char* allowed : {"auto", "ko", "en-US", "it", "fr", "de", "es", "pt"}) {
        if (value == allowed) {
            return value;
        }
    }

    return "auto";
}

std::string sanitize_home_kiosk(std::string value) {
    for (const char* allowed : {"recommended", "live", "music", "gaming"}) {
        if (value == allowed) {
            return value;
        }
    }

    return "recommended";
}

PlaybackQualityMode sanitize_playback_quality(int value) {
    switch (value) {
        case static_cast<int>(PlaybackQualityMode::BEST):
            return PlaybackQualityMode::BEST;
        case static_cast<int>(PlaybackQualityMode::HD_1080):
            return PlaybackQualityMode::HD_1080;
        case static_cast<int>(PlaybackQualityMode::HD_720):
            return PlaybackQualityMode::HD_720;
        case static_cast<int>(PlaybackQualityMode::LOW_320):
            return PlaybackQualityMode::LOW_320;
        case static_cast<int>(PlaybackQualityMode::HD_1440):
            return PlaybackQualityMode::HD_1440;
        case static_cast<int>(PlaybackQualityMode::UHD_2160):
            return PlaybackQualityMode::UHD_2160;
        default:
            return PlaybackQualityMode::BEST;
    }
}

double sanitize_playback_speed(double value) {
    for (double allowed : {0.5, 0.75, 1.0, 1.25, 1.5, 1.75, 2.0}) {
        if (std::abs(value - allowed) < 0.01) {
            return allowed;
        }
    }
    return 1.0;
}

std::string sanitize_theme_mode(std::string value) {
    if (value == "light") {
        return "light";
    }
    return "dark";
}

std::string sanitize_accent_color(std::string value) {
    for (const char* allowed : {"coral", "blue", "emerald", "amber", "violet"}) {
        if (value == allowed) {
            return value;
        }
    }
    return "coral";
}

int sanitize_subtitle_size(int value) {
    if (value < 0) return 0;
    if (value > 2) return 2;
    return value;
}

int sanitize_subtitle_bg_opacity(int value) {
    if (value < 0) return 0;
    if (value > 3) return 3;
    return value;
}

json serialize_settings(const AppSettings& settings) {
    return {
        {"language", settings.language},
        {"startup_tab", settings.startup_tab},
        {"home_kiosk", settings.home_kiosk},
        {"playback_quality", static_cast<int>(settings.playback_quality)},
        {"default_playback_speed", settings.default_playback_speed},
        {"decoder_software_only", settings.decoder_software_only},
        {"hide_short_videos", settings.hide_short_videos},
        {"sponsorblock_enabled", settings.sponsorblock_enabled},
        {"autoplay_enabled", settings.autoplay_enabled},
        {"debug_logging", settings.debug_logging},
        {"theme_mode", settings.theme_mode},
        {"accent_color", settings.accent_color},
        {"subtitle_size", settings.subtitle_size},
        {"subtitle_bg_opacity", settings.subtitle_bg_opacity},
        {"check_updates_enabled", settings.check_updates_enabled},
    };
}

AppSettings deserialize_settings(const json& root) {
    AppSettings settings;
    settings.language = sanitize_language(get_string(root, "language"));
    settings.startup_tab = sanitize_startup_tab(get_string(root, "startup_tab"));
    settings.home_kiosk = sanitize_home_kiosk(get_string(root, "home_kiosk"));
    settings.playback_quality = sanitize_playback_quality(
        root.value("playback_quality", static_cast<int>(PlaybackQualityMode::BEST)));
    double raw_speed = 1.0;
    if (root.contains("default_playback_speed") && root.at("default_playback_speed").is_number()) {
        raw_speed = root.at("default_playback_speed").get<double>();
    }
    settings.default_playback_speed = sanitize_playback_speed(raw_speed);
    settings.decoder_software_only =
        (root.contains("decoder_software_only") && root.at("decoder_software_only").is_boolean())
            ? root.at("decoder_software_only").get<bool>()
            : false;
    settings.hide_short_videos = root.value("hide_short_videos", false);
    settings.sponsorblock_enabled = root.value("sponsorblock_enabled", true);
    settings.autoplay_enabled = root.value("autoplay_enabled", false);
    settings.debug_logging = root.value("debug_logging", false);
    settings.theme_mode = sanitize_theme_mode(get_string(root, "theme_mode"));
    settings.accent_color = sanitize_accent_color(get_string(root, "accent_color"));
    settings.subtitle_size = sanitize_subtitle_size(
        (root.contains("subtitle_size") && root.at("subtitle_size").is_number_integer())
            ? root.at("subtitle_size").get<int>()
            : 1);
    settings.subtitle_bg_opacity = sanitize_subtitle_bg_opacity(
        (root.contains("subtitle_bg_opacity") && root.at("subtitle_bg_opacity").is_number_integer())
            ? root.at("subtitle_bg_opacity").get<int>()
            : 2);
    settings.check_updates_enabled =
        (root.contains("check_updates_enabled") && root.at("check_updates_enabled").is_boolean())
            ? root.at("check_updates_enabled").get<bool>()
            : true;
    return settings;
}

}  // namespace

std::string default_settings_store_path() {
#ifdef __SWITCH__
    return "sdmc:/switch/kaitube_native_settings.json";
#else
    return "switch_newpipe_settings.json";
#endif
}

SettingsStore& SettingsStore::instance() {
    static SettingsStore store;
    return store;
}

bool SettingsStore::load(std::string* error_message) {
    std::lock_guard<std::mutex> lock(this->mutex_);
    if (this->loaded_) {
        if (error_message) {
            error_message->clear();
        }
        return true;
    }

    std::string raw;
    if (!read_text_file(default_settings_store_path(), raw)
        && !read_text_file(default_settings_store_path() + ".bak", raw)) {
        this->settings_ = AppSettings{};
        this->loaded_ = true;
        set_debug_logging(this->settings_.debug_logging);
        if (error_message) {
            error_message->clear();
        }
        return true;
    }

    const json root = json::parse(raw, nullptr, false);
    if (root.is_discarded() || !root.is_object()) {
        if (error_message) {
            *error_message = newpipe::ui("설정 파일 파싱 실패");
        }
        return false;
    }

    this->settings_ = deserialize_settings(root);
    this->loaded_ = true;
    set_debug_logging(this->settings_.debug_logging);
    if (error_message) {
        error_message->clear();
    }

    logf("settings: loaded language=%s startup=%s kiosk=%s quality=%d speed=%.2f sw=%d hide_shorts=%d sponsorblock=%d autoplay=%d debug=%d",
         this->settings_.language.c_str(),
         this->settings_.startup_tab.c_str(),
         this->settings_.home_kiosk.c_str(),
         static_cast<int>(this->settings_.playback_quality),
         this->settings_.default_playback_speed,
         this->settings_.decoder_software_only ? 1 : 0,
         this->settings_.hide_short_videos ? 1 : 0,
         this->settings_.sponsorblock_enabled ? 1 : 0,
         this->settings_.autoplay_enabled ? 1 : 0,
         this->settings_.debug_logging ? 1 : 0);
    return true;
}

bool SettingsStore::reload(std::string* error_message) {
    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        this->loaded_ = false;
        this->settings_ = AppSettings{};
    }
    settings_quality_epoch.fetch_add(1, std::memory_order_release);
    if (error_message) {
        error_message->clear();
    }
    return true;
}

AppSettings SettingsStore::settings() {
    std::string error;
    this->ensure_loaded(&error);
    std::lock_guard<std::mutex> lock(this->mutex_);
    return this->settings_;
}

bool SettingsStore::update_language(const std::string& language, std::string* error_message) {
    if (!this->ensure_loaded(error_message)) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        this->settings_.language = sanitize_language(language);
    }

    return this->persist(error_message);
}

bool SettingsStore::update_startup_tab(const std::string& startup_tab, std::string* error_message) {
    if (!this->ensure_loaded(error_message)) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        this->settings_.startup_tab = sanitize_startup_tab(startup_tab);
    }

    return this->persist(error_message);
}

bool SettingsStore::update_home_kiosk(const std::string& home_kiosk, std::string* error_message) {
    if (!this->ensure_loaded(error_message)) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        this->settings_.home_kiosk = sanitize_home_kiosk(home_kiosk);
    }

    return this->persist(error_message);
}

bool SettingsStore::update_playback_quality(
    PlaybackQualityMode playback_quality,
    std::string* error_message) {
    if (!this->ensure_loaded(error_message)) {
        return false;
    }

    const PlaybackQualityMode sanitized =
        sanitize_playback_quality(static_cast<int>(playback_quality));
    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        this->settings_.playback_quality = sanitized;
    }

    const bool ok = this->persist(error_message);
    settings_quality_epoch.fetch_add(1, std::memory_order_release);
    logf("settings: update playback_quality=%d ok=%d", static_cast<int>(sanitized), ok ? 1 : 0);
    return ok;
}

bool SettingsStore::update_default_playback_speed(double speed, std::string* error_message) {
    if (!this->ensure_loaded(error_message)) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        this->settings_.default_playback_speed = sanitize_playback_speed(speed);
    }

    return this->persist(error_message);
}

bool SettingsStore::update_decoder_software_only(bool software_only, std::string* error_message) {
    if (!this->ensure_loaded(error_message)) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        this->settings_.decoder_software_only = software_only;
    }

    return this->persist(error_message);
}

bool SettingsStore::update_hide_short_videos(bool hide_short_videos, std::string* error_message) {
    if (!this->ensure_loaded(error_message)) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        this->settings_.hide_short_videos = hide_short_videos;
    }

    return this->persist(error_message);
}

bool SettingsStore::update_sponsorblock_enabled(bool enabled, std::string* error_message) {
    if (!this->ensure_loaded(error_message)) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        this->settings_.sponsorblock_enabled = enabled;
    }

    return this->persist(error_message);
}

bool SettingsStore::update_autoplay_enabled(bool enabled, std::string* error_message) {
    if (!this->ensure_loaded(error_message)) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        this->settings_.autoplay_enabled = enabled;
    }

    return this->persist(error_message);
}

bool SettingsStore::update_debug_logging(bool enabled, std::string* error_message) {
    if (!this->ensure_loaded(error_message)) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        this->settings_.debug_logging = enabled;
    }
    set_debug_logging(enabled);

    return this->persist(error_message);
}

bool SettingsStore::update_theme_mode(const std::string& theme_mode, std::string* error_message) {
    if (!this->ensure_loaded(error_message)) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        this->settings_.theme_mode = sanitize_theme_mode(theme_mode);
    }

    return this->persist(error_message);
}

bool SettingsStore::update_accent_color(const std::string& accent_color, std::string* error_message) {
    if (!this->ensure_loaded(error_message)) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        this->settings_.accent_color = sanitize_accent_color(accent_color);
    }

    return this->persist(error_message);
}

bool SettingsStore::update_subtitle_size(int subtitle_size, std::string* error_message) {
    if (!this->ensure_loaded(error_message)) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        this->settings_.subtitle_size = sanitize_subtitle_size(subtitle_size);
    }

    return this->persist(error_message);
}

bool SettingsStore::update_subtitle_bg_opacity(int subtitle_bg_opacity, std::string* error_message) {
    if (!this->ensure_loaded(error_message)) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        this->settings_.subtitle_bg_opacity = sanitize_subtitle_bg_opacity(subtitle_bg_opacity);
    }

    return this->persist(error_message);
}

bool SettingsStore::update_check_updates_enabled(bool enabled, std::string* error_message) {
    if (!this->ensure_loaded(error_message)) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        this->settings_.check_updates_enabled = enabled;
    }

    return this->persist(error_message);
}

bool SettingsStore::reset(std::string* error_message) {
    if (!this->ensure_loaded(error_message)) {
        return false;
    }

    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        this->settings_ = AppSettings{};
    }
    set_debug_logging(false);
    settings_quality_epoch.fetch_add(1, std::memory_order_release);

    return this->persist(error_message);
}

bool SettingsStore::ensure_loaded(std::string* error_message) {
    {
        std::lock_guard<std::mutex> lock(this->mutex_);
        if (this->loaded_) {
            if (error_message) {
                error_message->clear();
            }
            return true;
        }
    }

    return this->load(error_message);
}

bool SettingsStore::persist(std::string* error_message) {
    std::lock_guard<std::mutex> lock(this->mutex_);
    const json root = serialize_settings(this->settings_);

    if (!write_text_file(default_settings_store_path(), root.dump(2))) {
        if (error_message) {
            *error_message = newpipe::ui("설정 저장 실패");
        }
        return false;
    }

    if (error_message) {
        error_message->clear();
    }
    return true;
}

}  // namespace newpipe

// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <memory>

#include <borealis.hpp>

#include "newpipe/ui_job.hpp"

class SettingsTab : public brls::Box {
public:
    SettingsTab();
    ~SettingsTab() override { life_->alive = false; }

    static brls::View* create() { return new SettingsTab(); }

private:
    void syncLocalizedText();
    void syncFromStore();
    void refreshCacheSizeLabel();
    void refreshUpdateCellLabel();
    void confirmClearCache();
    void confirmResetToDefaults();
    void resetToDefaults();
    void openSessionInfo();

    std::shared_ptr<newpipe::UiLifetime> life_ = std::make_shared<newpipe::UiLifetime>();

    BRLS_BIND(brls::SelectorCell, languageCell, "settings/language");
    BRLS_BIND(brls::SelectorCell, themeCell, "settings/theme");
    BRLS_BIND(brls::SelectorCell, accentCell, "settings/accent");
    BRLS_BIND(brls::SelectorCell, startupTabCell, "settings/startup_tab");
    BRLS_BIND(brls::BooleanCell, hideShortsCell, "settings/hide_shorts");
    BRLS_BIND(brls::SelectorCell, playbackQualityCell, "settings/playback_quality");
    BRLS_BIND(brls::SelectorCell, playbackSpeedCell, "settings/playback_speed");
    BRLS_BIND(brls::SelectorCell, subtitleSizeCell, "settings/subtitle_size");
    BRLS_BIND(brls::SelectorCell, subtitleBgCell, "settings/subtitle_bg");
    BRLS_BIND(brls::BooleanCell, sponsorblockCell, "settings/sponsorblock");
    BRLS_BIND(brls::BooleanCell, autoplayCell, "settings/autoplay");
    BRLS_BIND(brls::DetailCell, sessionCell, "settings/session");
    BRLS_BIND(brls::BooleanCell, checkUpdatesCell, "settings/check_updates");
    BRLS_BIND(brls::DetailCell, appUpdateCell, "settings/app_update");
    BRLS_BIND(brls::DetailCell, clearCacheCell, "settings/clear_cache");
    BRLS_BIND(brls::BooleanCell, debugLoggingCell, "settings/debug_logging");
    BRLS_BIND(brls::DetailCell, resetCell, "settings/reset");
};

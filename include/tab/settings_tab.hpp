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
    void confirmResetToDefaults();
    void resetToDefaults();
    void openSessionInfo();

    std::shared_ptr<newpipe::UiLifetime> life_ = std::make_shared<newpipe::UiLifetime>();

    BRLS_BIND(brls::SelectorCell, languageCell, "settings/language");
    BRLS_BIND(brls::SelectorCell, startupTabCell, "settings/startup_tab");
    BRLS_BIND(brls::BooleanCell, hideShortsCell, "settings/hide_shorts");
    BRLS_BIND(brls::SelectorCell, playbackQualityCell, "settings/playback_quality");
    BRLS_BIND(brls::SelectorCell, playbackSpeedCell, "settings/playback_speed");
    BRLS_BIND(brls::BooleanCell, sponsorblockCell, "settings/sponsorblock");
    BRLS_BIND(brls::BooleanCell, autoplayCell, "settings/autoplay");
    BRLS_BIND(brls::DetailCell, sessionCell, "settings/session");
    BRLS_BIND(brls::BooleanCell, debugLoggingCell, "settings/debug_logging");
    BRLS_BIND(brls::DetailCell, resetCell, "settings/reset");
};

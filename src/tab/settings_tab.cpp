// SPDX-License-Identifier: GPL-3.0-or-later
#include "tab/settings_tab.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

#include "activity/google_login.hpp"
#include "activity/updater_activity.hpp"
#include "newpipe/auth_store.hpp"
#include "newpipe/disk_cache.hpp"
#include "newpipe/i18n.hpp"
#include "newpipe/library_store.hpp"
#include "newpipe/log.hpp"
#include "newpipe/runtime.hpp"
#include "newpipe/settings_store.hpp"
#include "newpipe/ui_text.hpp"
#include "newpipe/youtube_catalog_service.hpp"
#include "newpipe/youtube_resolver.hpp"

namespace {

const std::vector<std::string> language_codes = {"auto", "it", "en-US", "fr", "de", "es", "pt", "ko"};
const std::vector<std::string> theme_codes = {"dark", "light"};
const std::vector<std::string> accent_codes = {"coral", "blue", "emerald", "amber", "violet"};
const std::vector<double> playback_speeds = {0.5, 0.75, 1.0, 1.25, 1.5, 1.75, 2.0};

int code_selection(const std::vector<std::string>& codes, const std::string& value) {
    auto i = std::find(codes.begin(), codes.end(), value);
    return i == codes.end() ? 0 : static_cast<int>(i - codes.begin());
}

std::string code_from_selection(const std::vector<std::string>& codes, int selection) {
    return selection >= 0 && selection < static_cast<int>(codes.size())
               ? codes[static_cast<size_t>(selection)]
               : codes.front();
}

int playback_quality_selection(newpipe::PlaybackQualityMode mode) {
    switch (mode) {
        case newpipe::PlaybackQualityMode::BEST:
            return 0;
        case newpipe::PlaybackQualityMode::LOW_320:
            return 1;
        case newpipe::PlaybackQualityMode::HD_720:
            return 2;
        case newpipe::PlaybackQualityMode::HD_1080:
            return 3;
        case newpipe::PlaybackQualityMode::HD_1440:
            return 4;
        case newpipe::PlaybackQualityMode::UHD_2160:
            return 5;
        default:
            return 0;
    }
}

newpipe::PlaybackQualityMode playback_quality_from_selection(int selection) {
    switch (selection) {
        case 1:
            return newpipe::PlaybackQualityMode::LOW_320;
        case 2:
            return newpipe::PlaybackQualityMode::HD_720;
        case 3:
            return newpipe::PlaybackQualityMode::HD_1080;
        case 4:
            return newpipe::PlaybackQualityMode::HD_1440;
        case 5:
            return newpipe::PlaybackQualityMode::UHD_2160;
        default:
            return newpipe::PlaybackQualityMode::BEST;
    }
}

int playback_speed_selection(double speed) {
    int best_idx = 2;  // 1.0x
    double best_diff = 1e9;
    for (size_t i = 0; i < playback_speeds.size(); ++i) {
        const double diff = std::fabs(playback_speeds[i] - speed);
        if (diff < best_diff) {
            best_diff = diff;
            best_idx = static_cast<int>(i);
        }
    }
    return best_idx;
}

double playback_speed_from_selection(int selection) {
    if (selection >= 0 && selection < static_cast<int>(playback_speeds.size())) {
        return playback_speeds[static_cast<size_t>(selection)];
    }
    return 1.0;
}

int startup_tab_selection(const std::string& value) {
    if (value == "search") return 1;
    if (value == "subscriptions") return 2;
    if (value == "library") return 3;
    if (value == "settings") return 4;
    return 0;
}

std::string startup_tab_from_selection(int selection) {
    switch (selection) {
        case 1: return "search";
        case 2: return "subscriptions";
        case 3: return "library";
        case 4: return "settings";
        default: return "home";
    }
}

std::string format_cache_size(uint64_t bytes) {
    char buf[32];
    if (bytes >= 1024ULL * 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.1f MB",
                      static_cast<double>(bytes) / (1024.0 * 1024.0));
    } else if (bytes >= 1024ULL) {
        std::snprintf(buf, sizeof(buf), "%.0f KB", static_cast<double>(bytes) / 1024.0);
    } else {
        std::snprintf(buf, sizeof(buf), "0 MB");
    }
    return buf;
}

}  // namespace

SettingsTab::SettingsTab() {
    this->inflateFromXMLRes("xml/tabs/settings.xml");

    this->registerAction(newpipe::tr("settings/reset_action"), brls::ControllerButton::BUTTON_X, [this](brls::View*) {
        this->confirmResetToDefaults();
        return true;
    });

    this->syncLocalizedText();

    this->languageCell->init(
        newpipe::tr("settings/language/title"),
        {
            newpipe::tr("settings/language/options/auto"),
            "Italiano", "English", "Français", "Deutsch", "Español", "Português", "한국어",
        },
        0,
        [this](int selection) {
            std::string error;
            if (!newpipe::SettingsStore::instance().update_language(
                    code_from_selection(language_codes, selection), &error)) {
                brls::Application::notify(
                    error.empty() ? newpipe::tr("settings/language/save_failed") : error);
                this->syncFromStore();
                return;
            }
            newpipe::YouTubeCatalogService::invalidate_all_caches();
            newpipe::invalidate_ui_caches();
            newpipe::ui_reload = true;
            newpipe::ui_tab = 4;
        });

    this->themeCell->init(
        newpipe::ui("Tema"),
        {
            newpipe::ui("Scuro"),
            newpipe::ui("Chiaro"),
        },
        0,
        [this](int selection) {
            std::string error;
            if (!newpipe::SettingsStore::instance().update_theme_mode(
                    code_from_selection(theme_codes, selection), &error)) {
                brls::Application::notify(
                    error.empty() ? newpipe::ui("Salvataggio tema non riuscito") : error);
                this->syncFromStore();
                return;
            }
            newpipe::ui_reload = true;
            newpipe::ui_tab = 4;
        });

    this->accentCell->init(
        newpipe::ui("Colore accento"),
        {
            newpipe::ui("Corallo"),
            newpipe::ui("Blu"),
            newpipe::ui("Smeraldo"),
            newpipe::ui("Ambra"),
            newpipe::ui("Viola"),
        },
        0,
        [this](int selection) {
            std::string error;
            if (!newpipe::SettingsStore::instance().update_accent_color(
                    code_from_selection(accent_codes, selection), &error)) {
                brls::Application::notify(
                    error.empty() ? newpipe::ui("Salvataggio colore non riuscito") : error);
                this->syncFromStore();
                return;
            }
            newpipe::ui_reload = true;
            newpipe::ui_tab = 4;
        });

    this->startupTabCell->init(
        newpipe::tr("settings/startup_tab/title"),
        {
            newpipe::tr("app/home"),
            newpipe::tr("app/search"),
            newpipe::tr("app/subscriptions"),
            newpipe::tr("app/library"),
            newpipe::tr("app/settings"),
        },
        0,
        [this](int selection) {
            std::string error;
            if (!newpipe::SettingsStore::instance().update_startup_tab(
                    startup_tab_from_selection(selection), &error)) {
                brls::Application::notify(
                    error.empty() ? newpipe::tr("settings/startup_tab/save_failed") : error);
                this->syncFromStore();
                return;
            }
            brls::Application::notify(newpipe::tr("settings/startup_tab/saved"));
        });

    this->hideShortsCell->init(newpipe::tr("settings/hide_shorts/title"), false, [this](bool value) {
        std::string error;
        if (!newpipe::SettingsStore::instance().update_hide_short_videos(value, &error)) {
            brls::Application::notify(
                error.empty() ? newpipe::tr("settings/hide_shorts/save_failed") : error);
            this->syncFromStore();
            return;
        }
        newpipe::YouTubeCatalogService::invalidate_all_caches();
        newpipe::invalidate_ui_caches();
        brls::Application::notify(
            value ? newpipe::tr("settings/hide_shorts/enabled")
                  : newpipe::tr("settings/hide_shorts/disabled"));
    });

    this->playbackQualityCell->init(
        newpipe::tr("settings/playback_quality/title"),
        {
            newpipe::tr("settings/playback_quality/options/best"),
            newpipe::tr("settings/playback_quality/options/low_320"),
            newpipe::tr("settings/playback_quality/options/hd_720"),
            newpipe::tr("settings/playback_quality/options/hd_1080"),
            newpipe::tr("settings/playback_quality/options/hd_1440"),
            newpipe::tr("settings/playback_quality/options/uhd_2160"),
        },
        0,
        [this](int selection) {
            const auto mode = playback_quality_from_selection(selection);
            std::string error;
            if (!newpipe::SettingsStore::instance().update_playback_quality(mode, &error)) {
                brls::Application::notify(
                    error.empty() ? newpipe::tr("settings/playback_quality/save_failed") : error);
                this->syncFromStore();
                return;
            }
            newpipe::logf("settings: playback_quality=%d", static_cast<int>(mode));
            newpipe::YouTubeResolver::invalidate_cache();
            brls::Application::notify(newpipe::tr("settings/playback_quality/saved"));
        });

    this->playbackSpeedCell->init(
        newpipe::tr("settings/playback_speed/title"),
        {"0.5x", "0.75x", "1.0x", "1.25x", "1.5x", "1.75x", "2.0x"},
        2,
        [this](int selection) {
            std::string error;
            if (!newpipe::SettingsStore::instance().update_default_playback_speed(
                    playback_speed_from_selection(selection), &error)) {
                brls::Application::notify(
                    error.empty() ? newpipe::tr("settings/playback_speed/save_failed") : error);
                this->syncFromStore();
                return;
            }
            brls::Application::notify(newpipe::tr("settings/playback_speed/saved"));
        });

    this->subtitleSizeCell->init(
        newpipe::ui("Dimensione sottotitoli"),
        {
            newpipe::ui("Piccoli"),
            newpipe::ui("Medi"),
            newpipe::ui("Grandi"),
        },
        1,
        [this](int selection) {
            std::string error;
            if (!newpipe::SettingsStore::instance().update_subtitle_size(selection, &error)) {
                brls::Application::notify(
                    error.empty() ? newpipe::ui("Salvataggio sottotitoli non riuscito") : error);
                this->syncFromStore();
                return;
            }
            brls::Application::notify(newpipe::ui("Stile sottotitoli salvato"));
        });

    this->subtitleBgCell->init(
        newpipe::ui("Sfondo sottotitoli"),
        {"0%", "50%", "75%", "100%"},
        2,
        [this](int selection) {
            std::string error;
            if (!newpipe::SettingsStore::instance().update_subtitle_bg_opacity(selection, &error)) {
                brls::Application::notify(
                    error.empty() ? newpipe::ui("Salvataggio sottotitoli non riuscito") : error);
                this->syncFromStore();
                return;
            }
            brls::Application::notify(newpipe::ui("Stile sottotitoli salvato"));
        });

    this->sponsorblockCell->init(newpipe::tr("settings/sponsorblock/title"), true, [this](bool value) {
        std::string error;
        if (!newpipe::SettingsStore::instance().update_sponsorblock_enabled(value, &error)) {
            brls::Application::notify(
                error.empty() ? newpipe::tr("settings/sponsorblock/save_failed") : error);
            this->syncFromStore();
            return;
        }
        brls::Application::notify(
            value ? newpipe::tr("settings/sponsorblock/enabled")
                  : newpipe::tr("settings/sponsorblock/disabled"));
    });

    this->autoplayCell->init(newpipe::tr("settings/autoplay/title"), false, [this](bool value) {
        std::string error;
        if (!newpipe::SettingsStore::instance().update_autoplay_enabled(value, &error)) {
            brls::Application::notify(
                error.empty() ? newpipe::tr("settings/autoplay/save_failed") : error);
            this->syncFromStore();
            return;
        }
        brls::Application::notify(
            value ? newpipe::tr("settings/autoplay/enabled")
                  : newpipe::tr("settings/autoplay/disabled"));
    });

    this->sessionCell->setText(newpipe::tr("settings/session/title"));
    this->sessionCell->registerClickAction([this](brls::View*) {
        this->openSessionInfo();
        return true;
    });

    this->checkUpdatesCell->init(newpipe::ui("Controllo aggiornamenti"), true, [this](bool value) {
        std::string error;
        if (!newpipe::SettingsStore::instance().update_check_updates_enabled(value, &error)) {
            brls::Application::notify(
                error.empty() ? newpipe::ui("Salvataggio impostazione non riuscito") : error);
            this->syncFromStore();
            return;
        }
        brls::Application::notify(
            value ? newpipe::ui("Controllo aggiornamenti attivo")
                  : newpipe::ui("Controllo aggiornamenti disattivo"));
    });

    this->appUpdateCell->setText(newpipe::ui("Aggiornamenti app"));
    this->appUpdateCell->registerClickAction([this](brls::View*) {
        brls::Application::pushActivity(new UpdaterActivity([this, life = life_]() {
            if (life->alive) {
                this->refreshUpdateCellLabel();
            }
        }));
        return true;
    });

    this->clearCacheCell->setText(newpipe::ui("Svuota cache SD"));
    this->clearCacheCell->registerClickAction([this](brls::View*) {
        this->confirmClearCache();
        return true;
    });

    this->debugLoggingCell->init(newpipe::tr("settings/debug_logging/title"), false, [this](bool value) {
        std::string error;
        if (!newpipe::SettingsStore::instance().update_debug_logging(value, &error)) {
            brls::Application::notify(
                error.empty() ? newpipe::tr("settings/debug_logging/save_failed") : error);
            this->syncFromStore();
            return;
        }
        newpipe::set_debug_logging(value);
        brls::Logger::setLogLevel(value ? brls::LogLevel::LOG_DEBUG : brls::LogLevel::LOG_INFO);
        brls::Application::notify(
            value ? newpipe::tr("settings/debug_logging/enabled")
                  : newpipe::tr("settings/debug_logging/disabled"));
    });

    this->resetCell->setText(newpipe::tr("settings/reset_title"));
    this->resetCell->setDetailText(newpipe::tr("settings/reset_action"));
    this->resetCell->registerClickAction([this](brls::View*) {
        this->confirmResetToDefaults();
        return true;
    });

    this->syncFromStore();
}

void SettingsTab::syncLocalizedText() {
    if (this->languageCell) {
        this->languageCell->setText(newpipe::tr("settings/language/title"));
    }
    if (this->themeCell) {
        this->themeCell->setText(newpipe::ui("Tema"));
    }
    if (this->accentCell) {
        this->accentCell->setText(newpipe::ui("Colore accento"));
    }
    if (this->startupTabCell) {
        this->startupTabCell->setText(newpipe::tr("settings/startup_tab/title"));
    }
    if (this->hideShortsCell) {
        this->hideShortsCell->setText(newpipe::tr("settings/hide_shorts/title"));
    }
    if (this->playbackQualityCell) {
        this->playbackQualityCell->setText(newpipe::tr("settings/playback_quality/title"));
    }
    if (this->playbackSpeedCell) {
        this->playbackSpeedCell->setText(newpipe::tr("settings/playback_speed/title"));
    }
    if (this->subtitleSizeCell) {
        this->subtitleSizeCell->setText(newpipe::ui("Dimensione sottotitoli"));
    }
    if (this->subtitleBgCell) {
        this->subtitleBgCell->setText(newpipe::ui("Sfondo sottotitoli"));
    }
    if (this->sponsorblockCell) {
        this->sponsorblockCell->setText(newpipe::tr("settings/sponsorblock/title"));
    }
    if (this->autoplayCell) {
        this->autoplayCell->setText(newpipe::tr("settings/autoplay/title"));
    }
    if (this->sessionCell) {
        this->sessionCell->setText(newpipe::tr("settings/session/title"));
    }
    if (this->checkUpdatesCell) {
        this->checkUpdatesCell->setText(newpipe::ui("Controllo aggiornamenti"));
    }
    if (this->appUpdateCell) {
        this->appUpdateCell->setText(newpipe::ui("Aggiornamenti app"));
    }
    if (this->clearCacheCell) {
        this->clearCacheCell->setText(newpipe::ui("Svuota cache SD"));
    }
    if (this->debugLoggingCell) {
        this->debugLoggingCell->setText(newpipe::tr("settings/debug_logging/title"));
    }
    if (this->resetCell) {
        this->resetCell->setText(newpipe::tr("settings/reset_title"));
        this->resetCell->setDetailText(newpipe::tr("settings/reset_action"));
    }
}

void SettingsTab::refreshCacheSizeLabel() {
    if (!this->clearCacheCell) {
        return;
    }
    this->clearCacheCell->setDetailText(format_cache_size(newpipe::disk_cache_size_bytes()));
}

void SettingsTab::refreshUpdateCellLabel() {
    if (!this->appUpdateCell) {
        return;
    }
    const auto info = newpipe::get_cached_update_info();
    if (info.has_value() && info->update_available && !info->latest_version.empty()) {
        this->appUpdateCell->setDetailText("v" + info->latest_version + " !");
    } else {
        this->appUpdateCell->setDetailText(std::string("v") + APP_VERSION);
    }
}

void SettingsTab::syncFromStore() {
    std::string error;
    newpipe::SettingsStore::instance().load(&error);
    const newpipe::AppSettings settings = newpipe::SettingsStore::instance().settings();

    this->languageCell->setSelection(code_selection(language_codes, settings.language), true);
    this->themeCell->setSelection(code_selection(theme_codes, settings.theme_mode), true);
    this->accentCell->setSelection(code_selection(accent_codes, settings.accent_color), true);
    this->startupTabCell->setSelection(startup_tab_selection(settings.startup_tab), true);
    this->hideShortsCell->setOn(settings.hide_short_videos, false);
    this->playbackQualityCell->setSelection(
        playback_quality_selection(settings.playback_quality), true);
    this->playbackSpeedCell->setSelection(
        playback_speed_selection(settings.default_playback_speed), true);
    this->subtitleSizeCell->setSelection(
        std::max(0, std::min(2, settings.subtitle_size)), true);
    this->subtitleBgCell->setSelection(
        std::max(0, std::min(3, settings.subtitle_bg_opacity)), true);
    this->sponsorblockCell->setOn(settings.sponsorblock_enabled, false);
    this->autoplayCell->setOn(settings.autoplay_enabled, false);
    this->checkUpdatesCell->setOn(settings.check_updates_enabled, false);
    this->debugLoggingCell->setOn(settings.debug_logging, false);

    if (newpipe::AuthStore::instance().is_tv_oauth()) {
        this->sessionCell->setDetailText(newpipe::ui("Connesso (YouTube TV)"));
    } else if (newpipe::AuthStore::instance().has_session()) {
        this->sessionCell->setDetailText(newpipe::tr("settings/session/saved"));
    } else {
        this->sessionCell->setDetailText(newpipe::tr("settings/session/signed_out"));
    }

    this->refreshUpdateCellLabel();
    this->refreshCacheSizeLabel();
}

void SettingsTab::confirmClearCache() {
    const std::string size_str = format_cache_size(newpipe::disk_cache_size_bytes());
    auto* dialog = new brls::Dialog(
        newpipe::ui("Svuotare la cache su SD?") + " (" + size_str + ")");
    dialog->addButton(newpipe::tr("hints/cancel"), []() {});
    dialog->addButton(newpipe::ui("Svuota"), [this, life = life_]() {
        if (!life->alive) return;
        std::string err;
        if (!newpipe::clear_disk_cache(&err)) {
            brls::Application::notify(
                err.empty() ? newpipe::ui("Impossibile svuotare la cache") : err);
            return;
        }
        newpipe::YouTubeCatalogService::invalidate_all_caches();
        this->refreshCacheSizeLabel();
        brls::Application::notify(newpipe::ui("Cache SD svuotata"));
    });
    dialog->setCancelable(true);
    dialog->open();
}

void SettingsTab::confirmResetToDefaults() {
    auto* dialog = new brls::Dialog(newpipe::tr("settings/reset_confirm"));
    dialog->addButton(newpipe::tr("hints/cancel"), []() {});
    dialog->addButton(newpipe::tr("settings/reset_action"), [this, life = life_]() {
        if (life->alive) {
            this->resetToDefaults();
        }
    });
    dialog->setCancelable(true);
    dialog->open();
}

void SettingsTab::resetToDefaults() {
    std::string error;
    if (!newpipe::SettingsStore::instance().reset(&error)) {
        brls::Application::notify(error.empty() ? newpipe::tr("settings/reset_failed") : error);
        return;
    }

    const newpipe::AppSettings settings = newpipe::SettingsStore::instance().settings();
    newpipe::set_debug_logging(settings.debug_logging);
    brls::Logger::setLogLevel(
        settings.debug_logging ? brls::LogLevel::LOG_DEBUG : brls::LogLevel::LOG_INFO);
    newpipe::YouTubeCatalogService::invalidate_all_caches();
    newpipe::YouTubeResolver::invalidate_cache();
    newpipe::invalidate_ui_caches();
    brls::Application::notify(newpipe::tr("settings/reset_done"));
    newpipe::ui_reload = true;
    newpipe::ui_tab = 4;
}

void SettingsTab::openSessionInfo() {
    show_google_login(false, [this, life = life_]() {
        if (life->alive) {
            this->syncFromStore();
        }
        newpipe::ui_tab = 4;
    });
}

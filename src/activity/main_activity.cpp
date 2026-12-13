// SPDX-License-Identifier: GPL-3.0-or-later
#include "newpipe/ui_text.hpp"
#include "activity/main_activity.hpp"
#include "activity/updater_activity.hpp"

#include "newpipe/auth_store.hpp"
#include "newpipe/http_client.hpp"
#include "newpipe/i18n.hpp"
#include "newpipe/runtime.hpp"
#include "newpipe/settings_store.hpp"
#include "newpipe/updater.hpp"

namespace {

size_t startup_tab_index(const std::string& tab_id) {
    if (tab_id == "search") {
        return 1;
    }
    if (tab_id == "subscriptions") {
        return 2;
    }
    if (tab_id == "library") {
        return 3;
    }
    if (tab_id == "settings") {
        return 4;
    }
    return 0;
}

}  // namespace

void MainActivity::applyUpdateBadge() {
    if (!this->updatePill || !this->updateLabel) {
        return;
    }
    const auto info = newpipe::get_cached_update_info();
    if (info.has_value() && info->update_available && !info->latest_version.empty()) {
        this->updateLabel->setText("v" + info->latest_version + " !");
        this->updatePill->setVisibility(brls::Visibility::VISIBLE);
    } else {
        this->updatePill->setVisibility(brls::Visibility::GONE);
    }
}

void MainActivity::checkForUpdatesOnStartup() {
    if (!newpipe::SettingsStore::instance().settings().check_updates_enabled) {
        return;
    }
    if (!newpipe::claim_startup_update_check()) {
        return;
    }
    newpipe::ui_job(
        life_,
        []() {
            newpipe::HttpsHttpClient client;
            std::string err;
            return newpipe::check_for_github_update(&client, APP_VERSION, &err);
        },
        [this](std::optional<newpipe::UpdateInfo> result, const std::string&) {
            if (!result.has_value()) {
                return;
            }
            newpipe::set_cached_update_info(*result);
            this->applyUpdateBadge();
            if (result->update_available && !result->latest_version.empty()) {
                brls::Application::notify(
                    newpipe::ui("Aggiornamento disponibile: ") + "v" + result->latest_version +
                    " - " + newpipe::ui("vai in Impostazioni"));
            }
        });
}

void MainActivity::onContentAvailable() {
    this->registerAction(newpipe::ui("Indietro"), brls::ControllerButton::BUTTON_B, [this](brls::View*) {
      if (tabsFrame) tabsFrame->focusTab(static_cast<int>(tabsFrame->getActiveIndex()));
      return true;
    });
    this->registerAction(newpipe::ui("Esci"), brls::ControllerButton::BUTTON_START, [](brls::View*) {
      auto* d = new brls::Dialog(newpipe::ui("Vuoi chiudere KaiTube?"));
      d->addButton(newpipe::ui("Annulla"), [] {});
      d->addButton(newpipe::ui("Esci"), [] {
        newpipe::ui_requests_cancel = true;
        newpipe::ui_reload = false;
        newpipe::clear_pending_playback();
        newpipe::clear_autoplay_queue();
        brls::Application::quit();
      });
      d->open();
      return true;
    });
    this->registerAction(newpipe::tr("common/info"), brls::ControllerButton::BUTTON_Y, [this](brls::View*) {
        auto* dialog = new brls::Dialog(newpipe::tr("app/info_body", APP_VERSION));
        dialog->addButton(newpipe::tr("hints/ok"), []() {});
        dialog->setCancelable(true);
        dialog->open();
        return true;
    });
    this->registerAction(
        newpipe::ui("Scheda prec."),
        brls::ControllerButton::BUTTON_LT,
        [this](brls::View*) {
            if (tabsFrame) tabsFrame->focus2LastTab();
            return true;
        },
        true);
    this->registerAction(
        newpipe::ui("Scheda succ."),
        brls::ControllerButton::BUTTON_RT,
        [this](brls::View*) {
            if (tabsFrame) tabsFrame->focus2NextTab();
            return true;
        },
        true);

    if (this->versionLabel) {
        this->versionLabel->setText(std::string("v") + APP_VERSION);
    }
    if (this->updatePill) {
        this->updatePill->addGestureRecognizer(new brls::TapGestureRecognizer([this](brls::TapGestureStatus status, brls::Sound*) {
            if (status.state == brls::GestureState::END) {
                brls::Application::pushActivity(new UpdaterActivity([this, life = life_]() {
                    if (life->alive) {
                        this->applyUpdateBadge();
                    }
                }));
            }
        }));
    }
    this->applyUpdateBadge();
    this->checkForUpdatesOnStartup();

    if (this->accountLabel) {
        brls::Theme theme = brls::Application::getTheme();
        const bool signed_in = newpipe::AuthStore::instance().has_session();
        const bool light_mode =
            (newpipe::SettingsStore::instance().settings().theme_mode == "light");
        if (signed_in) {
            const NVGcolor green = light_mode ? nvgRGB(22, 163, 74) : nvgRGB(74, 222, 128);
            if (this->accountDot) {
                this->accountDot->setBackgroundColor(green);
                this->accountDot->setVisibility(brls::Visibility::VISIBLE);
            }
            this->accountLabel->setText(newpipe::ui("Account connesso"));
            this->accountLabel->setTextColor(green);
        } else {
            if (this->accountDot) {
                this->accountDot->setVisibility(brls::Visibility::GONE);
            }
            this->accountLabel->setText(newpipe::ui("Ospite"));
            this->accountLabel->setTextColor(theme["color/newpipe_text_muted"]);
        }
    }

    if (this->tabsFrame) {
        const size_t index = newpipe::ui_tab >= 0
                                 ? static_cast<size_t>(newpipe::ui_tab)
                                 : startup_tab_index(newpipe::SettingsStore::instance().settings().startup_tab);
        newpipe::ui_tab = static_cast<int>(index);
        tabsFrame->setTabChangedAction([](size_t i) { newpipe::ui_tab = static_cast<int>(i); });
        this->tabsFrame->setDefaultTabIndex(index);
        this->tabsFrame->focusTab(static_cast<int>(index));
    }
}

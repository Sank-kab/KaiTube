// SPDX-License-Identifier: GPL-3.0-or-later
#include "newpipe/ui_text.hpp"
#if defined(__SWITCH__) && !defined(__SWITCH2__)
#error "KaiTube Native requires Switch 2 SDK. Use build-native.sh."
#endif
#if defined(__SWITCH__)
#include <switch.h>
#endif

#include <borealis.hpp>
#include <borealis/core/cache_helper.hpp>
#include <cstdlib>
#include <chrono>
#include <cstdio>
#include <exception>
#include <string>

#include "activity/main_activity.hpp"
#include "newpipe/auth_store.hpp"
#include "newpipe/image_loader.hpp"
#include "newpipe/i18n.hpp"
#include "newpipe/library_store.hpp"
#include "newpipe/log.hpp"
#include "newpipe/log_paths.h"
#include "newpipe/runtime.hpp"
#include "newpipe/http_client.hpp"
#include "newpipe/settings_store.hpp"
#include "newpipe/updater.hpp"
#if defined(__SWITCH__)
#include "newpipe/switch_player.hpp"
#endif
#include "tab/home_tab.hpp"
#include "tab/search_tab.hpp"
#include "tab/settings_tab.hpp"
#include "tab/subscriptions_tab.hpp"
#include "tab/library_tab.hpp"
#include "view/auto_tab_frame.hpp"
#include "view/tab_focus.hpp"
#include "view/svg_image.hpp"

namespace {

struct AccentPalette {
    NVGcolor dark;
    NVGcolor light;
    NVGcolor glow;
};

AccentPalette accent_palette_for(const std::string& name) {
    if (name == "blue") {
        return {nvgRGB(59, 130, 246), nvgRGB(37, 99, 235), nvgRGB(96, 165, 250)};
    }
    if (name == "emerald") {
        return {nvgRGB(16, 185, 129), nvgRGB(5, 150, 105), nvgRGB(52, 211, 153)};
    }
    if (name == "amber") {
        return {nvgRGB(245, 158, 11), nvgRGB(217, 119, 6), nvgRGB(251, 191, 36)};
    }
    if (name == "violet") {
        return {nvgRGB(139, 92, 246), nvgRGB(124, 58, 237), nvgRGB(167, 139, 250)};
    }
    return {nvgRGB(255, 82, 107), nvgRGB(225, 29, 72), nvgRGB(255, 133, 153)};
}

void configure_theme() {
    const auto settings = newpipe::SettingsStore::instance().settings();
    const bool light_mode = (settings.theme_mode == "light");
    const AccentPalette accent = accent_palette_for(settings.accent_color);

    brls::Application::getPlatform()->setThemeVariant(
        light_mode ? brls::ThemeVariant::LIGHT : brls::ThemeVariant::DARK);

    auto& dark = brls::Theme::getDarkTheme();
    dark.addColor("color/newpipe", accent.dark);
    dark.addColor("color/newpipe_bg", nvgRGB(10, 15, 26));
    dark.addColor("color/newpipe_header_bg", nvgRGB(7, 11, 19));
    dark.addColor("color/newpipe_sidebar_bg", nvgRGB(8, 12, 21));
    dark.addColor("color/newpipe_sidebar_active_bg", nvgRGB(27, 37, 58));
    dark.addColor("color/newpipe_card", nvgRGB(20, 27, 41));
    dark.addColor("color/newpipe_surface", nvgRGB(17, 24, 38));
    dark.addColor("color/newpipe_thumb_bg", nvgRGB(12, 17, 28));
    dark.addColor("color/newpipe_pill_bg", nvgRGB(26, 36, 56));
    dark.addColor("color/newpipe_border", nvgRGB(34, 46, 68));
    dark.addColor("color/newpipe_line", nvgRGB(26, 36, 56));
    dark.addColor("color/newpipe_text", nvgRGB(245, 247, 252));
    dark.addColor("color/newpipe_text_body", nvgRGB(226, 232, 245));
    dark.addColor("color/newpipe_text_muted", nvgRGB(154, 168, 194));
    dark.addColor("color/newpipe_text_subtle", nvgRGB(123, 139, 166));
    dark.addColor("color/newpipe_pill_text", nvgRGB(214, 224, 245));
    dark.addColor("color/grey_1", nvgRGB(20, 27, 41));
    dark.addColor("color/grey_2", nvgRGB(31, 41, 61));
    dark.addColor("color/grey_3", nvgRGBA(160, 175, 200, 160));
    dark.addColor("brls/clear", nvgRGB(10, 15, 26));
    dark.addColor("brls/background", nvgRGB(14, 20, 34));
    dark.addColor("brls/accent", accent.dark);
    dark.addColor("brls/sidebar/active_item", accent.dark);
    dark.addColor("brls/highlight/background", nvgRGB(27, 37, 58));
    dark.addColor("brls/highlight/color1", accent.dark);
    dark.addColor("brls/highlight/color2", accent.glow);
    dark.addColor("brls/button/primary_enabled_background", accent.dark);
    dark.addColor("brls/button/primary_enabled_text", nvgRGB(255, 255, 255));
    dark.addColor("brls/button/default_enabled_background", nvgRGB(27, 37, 58));
    dark.addColor("brls/button/default_disabled_background", nvgRGB(20, 27, 41));
    dark.addColor("brls/button/default_enabled_text", nvgRGB(245, 247, 252));
    dark.addColor("brls/button/highlight_enabled_text", accent.dark);
    dark.addColor("brls/button/enabled_border_color", nvgRGB(51, 68, 100));
    dark.addColor("brls/list/listItem_value_color", accent.glow);
    dark.addColor("brls/header/rectangle", accent.dark);
    dark.addColor("brls/header/border", nvgRGB(34, 46, 68));
    dark.addColor("brls/applet_frame/separator", nvgRGB(26, 36, 56));

    auto& light = brls::Theme::getLightTheme();
    light.addColor("color/newpipe", accent.light);
    light.addColor("color/newpipe_bg", nvgRGB(242, 245, 250));
    light.addColor("color/newpipe_header_bg", nvgRGB(255, 255, 255));
    light.addColor("color/newpipe_sidebar_bg", nvgRGB(232, 238, 247));
    light.addColor("color/newpipe_sidebar_active_bg", nvgRGB(218, 228, 245));
    light.addColor("color/newpipe_card", nvgRGB(255, 255, 255));
    light.addColor("color/newpipe_surface", nvgRGB(248, 250, 252));
    light.addColor("color/newpipe_thumb_bg", nvgRGB(226, 232, 240));
    light.addColor("color/newpipe_pill_bg", nvgRGB(226, 232, 240));
    light.addColor("color/newpipe_border", nvgRGB(203, 213, 225));
    light.addColor("color/newpipe_line", nvgRGB(214, 223, 236));
    light.addColor("color/newpipe_text", nvgRGB(15, 23, 42));
    light.addColor("color/newpipe_text_body", nvgRGB(30, 41, 59));
    light.addColor("color/newpipe_text_muted", nvgRGB(71, 85, 105));
    light.addColor("color/newpipe_text_subtle", nvgRGB(100, 116, 139));
    light.addColor("color/newpipe_pill_text", nvgRGB(30, 41, 59));
    light.addColor("color/grey_1", nvgRGB(255, 255, 255));
    light.addColor("color/grey_2", nvgRGB(235, 238, 245));
    light.addColor("color/grey_3", nvgRGBA(100, 116, 139, 96));
    light.addColor("brls/clear", nvgRGB(242, 245, 250));
    light.addColor("brls/background", nvgRGB(248, 250, 252));
    light.addColor("brls/text", nvgRGB(15, 23, 42));
    light.addColor("brls/accent", accent.light);
    light.addColor("brls/sidebar/active_item", accent.light);
    light.addColor("brls/highlight/background", nvgRGB(255, 255, 255));
    light.addColor("brls/highlight/color1", accent.light);
    light.addColor("brls/highlight/color2", accent.glow);
    light.addColor("brls/button/primary_enabled_background", accent.light);
    light.addColor("brls/button/primary_enabled_text", nvgRGB(255, 255, 255));
    light.addColor("brls/button/default_enabled_background", nvgRGB(226, 232, 240));
    light.addColor("brls/button/default_disabled_background", nvgRGB(241, 245, 249));
    light.addColor("brls/button/default_enabled_text", nvgRGB(15, 23, 42));
    light.addColor("brls/button/highlight_enabled_text", accent.light);
    light.addColor("brls/button/enabled_border_color", nvgRGB(148, 163, 184));
    light.addColor("brls/list/listItem_value_color", accent.light);
    light.addColor("brls/header/rectangle", accent.light);
    light.addColor("brls/header/border", nvgRGB(203, 213, 225));
    light.addColor("brls/applet_frame/separator", nvgRGB(203, 213, 225));

    brls::getStyle().addMetric("brls/tab_frame/sidebar_width", 252);
}

void register_views() {
    brls::Application::registerXMLView("AutoTabFrame", AutoTabFrame::create);
    brls::Application::registerXMLView("SVGImage", SVGImage::create);
    brls::Application::registerXMLView("HomeTab", HomeTab::create);
    brls::Application::registerXMLView("SearchTab", SearchTab::create);
    brls::Application::registerXMLView("SubscriptionsTab", SubscriptionsTab::create);
    brls::Application::registerXMLView("LibraryTab", LibraryTab::create);
    brls::Application::registerXMLView("SettingsTab", SettingsTab::create);
}

bool run_borealis_ui() {
    newpipe::ui_requests_cancel=false;
    bool image_loader_started = false;
    newpipe::log_line("main: borealis init begin");

    if (!brls::Application::init()) {
        newpipe::log_line("main: Application::init failed");
        return false;
    }

    // Clear stale NVG texture IDs from any previous Borealis session before creating
    // windows/widgets (prevents BottomBar Battery/Wi-Fi icons and SVG sidebar icons
    // from aliasing newly allocated video thumbnail textures after returning from playback).
    brls::TextureCache::instance().cache = brls::LRUCache<std::string, size_t>(200, 0);

    newpipe::load_ui_text(brls::Application::getLocale());
    newpipe::log_line("main: createWindow");
    brls::Application::createWindow(newpipe::tr("app/title"));
    brls::Application::setGlobalQuit(false);
    configure_theme();

    newpipe::log_line("main: register XML views");
    register_views();

    newpipe::log_line("main: start ImageLoader");
    newpipe::ImageLoader::instance().start();
    image_loader_started = true;

    auto close_sub = brls::Application::getWindowShouldCloseEvent()->subscribe(
        [&image_loader_started]() {
            newpipe::ui_requests_cancel = true;
            if (image_loader_started) {
                newpipe::ImageLoader::instance().stop();
                image_loader_started = false;
            }
        });

    newpipe::log_line("main: push MainActivity");
    brls::Application::pushActivity(new MainActivity());
    if(newpipe::restore_video_focus && newpipe::restore_activity) {
      auto restore=std::move(newpipe::restore_activity);newpipe::restore_activity={};restore();
    }

    const std::string playback_error = newpipe::take_last_playback_error();
    if (!playback_error.empty()) {
        brls::sync([playback_error]() {
            auto* dialog =
                new brls::Dialog(newpipe::tr("app/playback_failed", playback_error));
            dialog->addButton(newpipe::tr("hints/ok"), []() {});
            dialog->setCancelable(true);
            dialog->open();
        });
    }

#ifdef __SWITCH__
    static bool applet_warning_shown = false;
    if (!applet_warning_shown) {
        applet_warning_shown = true;
        const AppletType at = appletGetAppletType();
        if (at != AppletType_Application && at != AppletType_SystemApplication) {
            newpipe::logf("main: running in Applet Mode (AppletType=%d)", static_cast<int>(at));
            brls::delay(900, []() {
                brls::Application::notify(newpipe::ui(
                    "Modalità Applet rilevata: tieni premuto R all'avvio di un gioco per piena RAM e stabilità."));
            });
        }
    }
#endif

    newpipe::log_line("main: enter mainLoop");
    try {
        auto previous=std::chrono::steady_clock::now();
        unsigned slow_frames=0;long long worst_ms=0;
        while (brls::Application::mainLoop()) {
            if(newpipe::ui_reload && !brls::Application::isInputBlocks()) {newpipe::ui_requests_cancel=true;brls::Application::quit();}
            const auto now=std::chrono::steady_clock::now();
            const auto ms=std::chrono::duration_cast<std::chrono::milliseconds>(now-previous).count();
            if(ms>50)++slow_frames;
            worst_ms=std::max(worst_ms,static_cast<long long>(ms));previous=now;
        }
        newpipe::logf("timing: ui_frames_over_50ms=%u worst_ms=%lld",slow_frames,worst_ms);
    } catch (...) {
        brls::Application::getWindowShouldCloseEvent()->unsubscribe(close_sub);
        newpipe::ui_requests_cancel = true;
        if (image_loader_started) {
            newpipe::ImageLoader::instance().stop();
            image_loader_started = false;
        }
        throw;
    }
    brls::Application::getWindowShouldCloseEvent()->unsubscribe(close_sub);
    newpipe::log_line("main: mainLoop exit");

    if (image_loader_started) {
        newpipe::ImageLoader::instance().stop();
        image_loader_started = false;
    }
    brls::TextureCache::instance().cache = brls::LRUCache<std::string, size_t>(200, 0);
    return true;
}

}  // namespace

int main(int argc, char* argv[]) {
    newpipe::set_running_nro_path(argc > 0 && argv && argv[0] ? argv[0] : "");
    newpipe::init_log();
    newpipe::log_line("KaiTube " APP_VERSION " / Switch 2 SDK / audio-master + native video");
#ifdef __SWITCH__
    kaitubeInitAbortLog();
    if (std::freopen(KAITUBE_STDERR_LOG, "w", stderr))
        std::setvbuf(stderr, nullptr, _IONBF, 0);
    // Keep Borealis/SDL errors even when no window reaches the screen.
    FILE* ui_log = std::fopen(KAITUBE_UI_LOG, "w");
    if (ui_log) {
        std::setvbuf(ui_log, nullptr, _IONBF, 0);
        brls::Logger::setLogOutput(ui_log);
        brls::Logger::setLogLevel(brls::LogLevel::LOG_INFO);
    }
#endif
    newpipe::log_line("main: start");
    try {
        std::string auth_error;
        if (!newpipe::AuthStore::instance().load(&auth_error) && !auth_error.empty()) {
            newpipe::logf("main: auth load failed error=%s", auth_error.c_str());
        }
        std::string settings_error;
        if (!newpipe::SettingsStore::instance().load(&settings_error) && !settings_error.empty()) {
            newpipe::logf("main: settings load failed error=%s", settings_error.c_str());
        }
        const bool debug_logging = newpipe::SettingsStore::instance().settings().debug_logging;
        newpipe::set_debug_logging(debug_logging);
        brls::Logger::setLogLevel(
            debug_logging ? brls::LogLevel::LOG_DEBUG : brls::LogLevel::LOG_INFO);
        while (true) {
            brls::Platform::APP_LOCALE_DEFAULT = newpipe::locale_from_setting(
                newpipe::SettingsStore::instance().settings().language);
            newpipe::clear_pending_playback();
            if (!run_borealis_ui()) {
                newpipe::shutdown_log();
                return EXIT_FAILURE;
            }

#if defined(__SWITCH__)
            if (newpipe::ui_reload) {
                newpipe::ui_reload = false;
                continue;
            }
            std::optional<newpipe::PlaybackRequest> active_playback =
                newpipe::take_pending_playback();
            if (!active_playback.has_value()) {
                break;
            }

            // Reset UI-only cancellation flag before launching the native player so
            // playback resolution/streaming HTTP calls are never cancelled.
            newpipe::ui_requests_cancel = false;

            while (active_playback.has_value()) {
                const bool autoplay_on =
                    newpipe::SettingsStore::instance().settings().autoplay_enabled;
                bool autoplay_cancelled = false;
                active_playback->next_video_title.clear();
                active_playback->next_video_thumbnail_url.clear();
                active_playback->next_video_thumbnail_jpeg.clear();
                active_playback->autoplay_cancelled = nullptr;
                if (autoplay_on) {
                    if (const auto upcoming = newpipe::peek_next_autoplay_item(); upcoming.has_value()) {
                        active_playback->next_video_title = upcoming->title;
                        active_playback->next_video_thumbnail_url = upcoming->thumbnail_url;
                        active_playback->next_video_thumbnail_jpeg =
                            newpipe::ImageLoader::instance().cached_image(upcoming->thumbnail_url);
                        active_playback->autoplay_cancelled = &autoplay_cancelled;
                    }
                }
                newpipe::logf("main: launch player title=%s", active_playback->title.c_str());
                std::string playback_error;
                bool ended_naturally = false;
                if (!newpipe::run_switch_player(
                        *active_playback, playback_error, &ended_naturally)) {
                    newpipe::logf("main: player failed error=%s", playback_error.c_str());
                    newpipe::set_last_playback_error(
                        playback_error.empty() ? "unknown error" : playback_error);
                    newpipe::clear_autoplay_queue();
                    break;
                }
                newpipe::logf("main: player finished ended_naturally=%d autoplay_cancelled=%d",
                              ended_naturally ? 1 : 0, autoplay_cancelled ? 1 : 0);

                if (!ended_naturally || autoplay_cancelled ||
                    !newpipe::SettingsStore::instance().settings().autoplay_enabled) {
                    break;
                }

                const auto next_item = newpipe::take_next_autoplay_item();
                if (!next_item.has_value()) {
                    break;
                }

                newpipe::PlaybackRequest next_request;
                next_request.title = next_item->title;
                next_request.url = next_item->url;
                next_request.referer = next_item->url;
                next_request.thumbnail_jpeg =
                    newpipe::ImageLoader::instance().cached_image(next_item->thumbnail_url);

                std::string ignored_error;
                newpipe::LibraryStore::instance().add_history(*next_item, &ignored_error);
                newpipe::focused_video = next_item->url;
                newpipe::logf("main: autoplay next title=%s url=%s",
                              next_item->title.c_str(), next_item->url.c_str());
                active_playback = std::move(next_request);
            }
            continue;
#else
            break;
#endif
        }

        newpipe::ui_requests_cancel = true;
        newpipe::ImageLoader::instance().stop();
        newpipe::shutdown_http_client();
#ifdef __SWITCH__
        if (ui_log) {
            brls::Logger::setLogOutput(stdout);
            std::fclose(ui_log);
            ui_log = nullptr;
        }
#endif
        newpipe::shutdown_log();
        return EXIT_SUCCESS;
    } catch (const std::exception& ex) {
        newpipe::logf("main: exception: %s", ex.what());
    } catch (...) {
        newpipe::log_line("main: unknown exception");
    }

    newpipe::ui_requests_cancel = true;
    newpipe::ImageLoader::instance().stop();
    newpipe::shutdown_http_client();
#ifdef __SWITCH__
    if (ui_log) {
        brls::Logger::setLogOutput(stdout);
        std::fclose(ui_log);
        ui_log = nullptr;
    }
#endif
    newpipe::shutdown_log();
    return EXIT_FAILURE;
}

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

void configure_theme() {
    brls::Application::getPlatform()->setThemeVariant(brls::ThemeVariant::DARK);

    brls::Theme::getDarkTheme().addColor("color/newpipe", nvgRGB(255, 82, 107));
    brls::Theme::getDarkTheme().addColor("color/newpipe_bg", nvgRGB(10, 15, 26));
    brls::Theme::getDarkTheme().addColor("color/newpipe_card", nvgRGB(20, 27, 41));
    brls::Theme::getDarkTheme().addColor("color/grey_1", nvgRGB(20, 27, 41));
    brls::Theme::getDarkTheme().addColor("color/grey_2", nvgRGB(31, 41, 61));
    brls::Theme::getDarkTheme().addColor("color/grey_3", nvgRGBA(160, 175, 200, 160));

    brls::Theme::getLightTheme().addColor("color/newpipe", nvgRGB(216, 67, 21));
    brls::Theme::getLightTheme().addColor("color/newpipe_bg", nvgRGB(248, 248, 248));
    brls::Theme::getLightTheme().addColor("color/newpipe_card", nvgRGB(255, 255, 255));
    brls::Theme::getLightTheme().addColor("color/grey_1", nvgRGB(255, 255, 255));
    brls::Theme::getLightTheme().addColor("color/grey_2", nvgRGB(235, 236, 238));
    brls::Theme::getLightTheme().addColor("color/grey_3", nvgRGBA(200, 200, 200, 16));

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
    (void) argc;
    (void) argv;

    newpipe::init_log();
    newpipe::log_line("KaiTube 1.0.1 / Switch 2 SDK / audio-master + native video");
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
                newpipe::logf("main: player finished ended_naturally=%d",
                              ended_naturally ? 1 : 0);

                if (!ended_naturally ||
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

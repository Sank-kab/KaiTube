// SPDX-License-Identifier: GPL-3.0-or-later
#include "activity/updater_activity.hpp"

#include <algorithm>
#include <cstdio>
#include <mutex>

#if defined(__SWITCH__)
#include <switch.h>
#endif

#include "newpipe/http_client.hpp"
#include "newpipe/i18n.hpp"
#include "newpipe/log.hpp"
#include "newpipe/runtime.hpp"
#include "newpipe/ui_text.hpp"
#include "view/svg_image.hpp"

namespace newpipe {
namespace {

std::mutex g_update_cache_mutex;
std::optional<UpdateInfo> g_cached_update_info;
std::atomic<bool> g_startup_update_checked{false};

}  // namespace

void set_cached_update_info(std::optional<UpdateInfo> info) {
    std::lock_guard<std::mutex> lock(g_update_cache_mutex);
    g_cached_update_info = std::move(info);
}

std::optional<UpdateInfo> get_cached_update_info() {
    std::lock_guard<std::mutex> lock(g_update_cache_mutex);
    return g_cached_update_info;
}

bool claim_startup_update_check() {
    bool expected = false;
    return g_startup_update_checked.compare_exchange_strong(expected, true);
}

}  // namespace newpipe

namespace {

std::string format_mb(uint64_t bytes) {
    char buf[32];
    const double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
    std::snprintf(buf, sizeof(buf), "%.1f MB", mb);
    return buf;
}

std::string format_notes_summary(const std::string& raw) {
    const std::string clean = newpipe::sanitize_ui_text(raw);
    if (clean.empty()) {
        return newpipe::ui("Nessuna nota di rilascio disponibile.");
    }
    constexpr size_t kMaxBytes = 1800;
    if (clean.size() <= kMaxBytes) {
        return clean;
    }
    size_t cut = kMaxBytes;
    while (cut > 0 && (static_cast<unsigned char>(clean[cut]) & 0xC0) == 0x80) {
        --cut;
    }
    return clean.substr(0, cut) + "\n...";
}

}  // namespace

UpdaterActivity::UpdaterActivity(std::function<void()> on_checked)
    : on_checked_(std::move(on_checked)) {}

UpdaterActivity::~UpdaterActivity() {
    stopWorker();
}

void UpdaterActivity::stopWorker() {
    life_->alive = false;
    if (cancel_flag_) {
        cancel_flag_->store(true);
    }
    if (worker_.joinable() && worker_.get_id() != std::this_thread::get_id()) {
        worker_.join();
    }
}

brls::View* UpdaterActivity::createContentView() {
    brls::Theme theme = brls::Application::getTheme();

    auto* root = new brls::Box(brls::Axis::COLUMN);
    root->setWidthPercentage(100);
    root->setHeightPercentage(100);
    root->setBackgroundColor(theme["color/newpipe_bg"]);
    root->setAlignItems(brls::AlignItems::CENTER);
    root->setJustifyContent(brls::JustifyContent::CENTER);
    root->setPadding(24, 36, 24, 36);

    auto* card = new brls::Box(brls::Axis::COLUMN);
    card->setWidth(940);
    card->setClipsToBounds(true);
    card->setCornerRadius(18);
    card->setBackgroundColor(theme["color/newpipe_card"]);
    card->setBorderColor(theme["color/newpipe_border"]);
    card->setBorderThickness(1.0f);
    card->setPadding(26, 32, 26, 32);

    // Header
    auto* header = new brls::Box(brls::Axis::ROW);
    header->setAlignItems(brls::AlignItems::CENTER);
    header->setMarginBottom(16);

    auto* badge = new brls::Box(brls::Axis::ROW);
    badge->setCornerRadius(8);
    badge->setPadding(6, 8, 6, 8);
    badge->setMarginRight(12);
    badge->setBackgroundColor(theme["color/newpipe"]);
    auto* icon = new SVGImage();
    icon->setDimensions(18, 18);
    icon->setImageFromSVGRes("svg/update_badge.svg");
    badge->addView(icon);
    header->addView(badge);

    auto* title = new brls::Label();
    title->setText(newpipe::ui("Aggiornamenti app"));
    title->setFontSize(26);
    title->setTextColor(theme["color/newpipe_text"]);
    header->addView(title);
    card->addView(header);

    // Version row
    auto* verRow = new brls::Box(brls::Axis::ROW);
    verRow->setAlignItems(brls::AlignItems::CENTER);
    verRow->setJustifyContent(brls::JustifyContent::SPACE_BETWEEN);
    verRow->setMarginBottom(12);

    currentVersionLabel_ = new brls::Label();
    currentVersionLabel_->setText(
        newpipe::ui("Versione attuale: ") + std::string("v") + APP_VERSION);
    currentVersionLabel_->setFontSize(16);
    currentVersionLabel_->setTextColor(theme["color/newpipe_text_muted"]);
    verRow->addView(currentVersionLabel_);

    latestVersionLabel_ = new brls::Label();
    latestVersionLabel_->setText(newpipe::ui("Ultima versione: ") + std::string("..."));
    latestVersionLabel_->setFontSize(16);
    latestVersionLabel_->setTextColor(theme["color/newpipe"]);
    verRow->addView(latestVersionLabel_);
    card->addView(verRow);

    // Status label
    statusLabel_ = new brls::Label();
    statusLabel_->setText(newpipe::ui("Controllo aggiornamenti..."));
    statusLabel_->setFontSize(16);
    statusLabel_->setTextColor(theme["color/newpipe_text_body"]);
    statusLabel_->setMarginBottom(10);
    card->addView(statusLabel_);

    // Progress bar
    auto* progressTrack = new brls::Box(brls::Axis::ROW);
    progressTrack->setWidthPercentage(100);
    progressTrack->setHeight(10);
    progressTrack->setCornerRadius(5);
    progressTrack->setClipsToBounds(true);
    progressTrack->setBackgroundColor(theme["color/newpipe_pill_bg"]);
    progressTrack->setMarginBottom(16);

    progressFill_ = new brls::Box(brls::Axis::ROW);
    progressFill_->setWidthPercentage(0);
    progressFill_->setHeightPercentage(100);
    progressFill_->setCornerRadius(5);
    progressFill_->setBackgroundColor(theme["color/newpipe"]);
    progressTrack->addView(progressFill_);
    card->addView(progressTrack);

    // Release notes box
    auto* notesBox = new brls::Box(brls::Axis::COLUMN);
    notesBox->setWidthPercentage(100);
    notesBox->setHeight(210);
    notesBox->setCornerRadius(12);
    notesBox->setBackgroundColor(theme["color/newpipe_surface"]);
    notesBox->setBorderColor(theme["color/newpipe_border"]);
    notesBox->setBorderThickness(1.0f);
    notesBox->setPadding(14, 16, 14, 16);
    notesBox->setMarginBottom(18);
    notesBox->setClipsToBounds(true);

    auto* notesScroll = new brls::ScrollingFrame();
    notesScroll->setWidthPercentage(100);
    notesScroll->setGrow(1.0f);

    notesLabel_ = new brls::Label();
    notesLabel_->setFontSize(15);
    notesLabel_->setLineHeight(1.45f);
    notesLabel_->setTextColor(theme["color/newpipe_text_body"]);
    notesLabel_->setText(newpipe::ui("Controllo aggiornamenti..."));
    notesScroll->setContentView(notesLabel_);
    notesBox->addView(notesScroll);
    card->addView(notesBox);

    // Buttons row
    auto* btnRow = new brls::Box(brls::Axis::ROW);
    btnRow->setAlignItems(brls::AlignItems::CENTER);
    btnRow->setJustifyContent(brls::JustifyContent::FLEX_START);
    btnRow->setClipsToBounds(true);

    installButton_ = new brls::Button();
    installButton_->setStyle(&brls::BUTTONSTYLE_PRIMARY);
    installButton_->setText(newpipe::ui("Scarica e aggiorna"));
    installButton_->setFontSize(17);
    installButton_->setPadding(8, 18, 8, 18);
    installButton_->setHeight(44);
    installButton_->setMarginRight(12);
    installButton_->setClipsToBounds(true);
    installButton_->setState(brls::ButtonState::DISABLED);
    installButton_->registerClickAction([this](brls::View*) {
        startDownload();
        return true;
    });
    btnRow->addView(installButton_);

    recheckButton_ = new brls::Button();
    recheckButton_->setStyle(&brls::BUTTONSTYLE_DEFAULT);
    recheckButton_->setText(newpipe::ui("Ricontrolla"));
    recheckButton_->setFontSize(17);
    recheckButton_->setPadding(8, 18, 8, 18);
    recheckButton_->setHeight(44);
    recheckButton_->setMarginRight(12);
    recheckButton_->setClipsToBounds(true);
    recheckButton_->registerClickAction([this](brls::View*) {
        startCheck();
        return true;
    });
    btnRow->addView(recheckButton_);

    closeButton_ = new brls::Button();
    closeButton_->setStyle(&brls::BUTTONSTYLE_BORDERED);
    closeButton_->setText(newpipe::tr("common/close"));
    closeButton_->setFontSize(17);
    closeButton_->setPadding(8, 18, 8, 18);
    closeButton_->setHeight(44);
    closeButton_->setClipsToBounds(true);
    closeButton_->registerClickAction([this](brls::View*) {
        stopWorker();
        brls::Application::popActivity();
        return true;
    });
    btnRow->addView(closeButton_);

    card->addView(btnRow);
    root->addView(card);

    auto* frame = new brls::AppletFrame(root);
    frame->setHeaderVisibility(brls::Visibility::GONE);
    frame->setFooterVisibility(brls::Visibility::VISIBLE);
    return frame;
}

void UpdaterActivity::onContentAvailable() {
    this->registerAction(newpipe::tr("hints/back"), brls::BUTTON_B, [this](brls::View*) {
        stopWorker();
        brls::Application::popActivity();
        return true;
    });
    if (closeButton_) {
        brls::Application::giveFocus(closeButton_);
    }

    if (auto cached = newpipe::get_cached_update_info(); cached.has_value()) {
        applyUpdateInfo(*cached);
    }
    startCheck();
}

void UpdaterActivity::setProgress(float percent, const std::string& status) {
    const float clamped = std::max(0.0f, std::min(100.0f, percent));
    if (progressFill_) {
        progressFill_->setWidthPercentage(clamped);
    }
    if (statusLabel_) {
        statusLabel_->setText(status);
    }
}

void UpdaterActivity::applyUpdateInfo(const newpipe::UpdateInfo& info) {
    info_ = info;
    if (latestVersionLabel_) {
        latestVersionLabel_->setText(
            newpipe::ui("Ultima versione: ") +
            (info.latest_version.empty() ? std::string("-") : ("v" + info.latest_version)));
    }
    if (notesLabel_) {
        notesLabel_->setText(format_notes_summary(info.release_notes));
    }
    if (info.update_available && !info.nro_download_url.empty()) {
        std::string msg = newpipe::ui("Nuova versione disponibile: ") + "v" + info.latest_version;
        if (info.nro_size_bytes > 0) {
            msg += " (" + format_mb(info.nro_size_bytes) + ")";
        }
        setProgress(0.0f, msg);
        if (installButton_) {
            installButton_->setState(brls::ButtonState::ENABLED);
            brls::Application::giveFocus(installButton_);
        }
    } else {
        setProgress(100.0f, newpipe::ui("KaiTube è già aggiornato"));
        if (installButton_) {
            installButton_->setState(brls::ButtonState::DISABLED);
        }
    }
}

void UpdaterActivity::startCheck() {
    if (busy_) {
        return;
    }
    stopWorker();
    life_ = std::make_shared<newpipe::UiLifetime>();
    cancel_flag_ = std::make_shared<std::atomic<bool>>(false);
    busy_ = true;

    if (installButton_) installButton_->setState(brls::ButtonState::DISABLED);
    if (recheckButton_) recheckButton_->setState(brls::ButtonState::DISABLED);
    if (closeButton_) closeButton_->setText(newpipe::tr("hints/cancel"));
    setProgress(0.0f, newpipe::ui("Controllo aggiornamenti..."));

    auto life = life_;
    auto cancel = cancel_flag_;
    worker_ = std::thread([this, life, cancel]() {
        struct ThreadHttpCleanup {
            ~ThreadHttpCleanup() { newpipe::cleanup_thread_http_client(); }
        } http_cleanup_guard;
        newpipe::HttpCancelScope scope(cancel.get());
        newpipe::HttpsHttpClient client;
        std::string err;
        auto result = newpipe::check_for_github_update(&client, APP_VERSION, &err);
        if (cancel->load() || newpipe::ui_requests_cancel.load()) {
            return;
        }
        brls::sync([this, life, result, err]() {
            if (!life->alive) return;
            busy_ = false;
            if (recheckButton_) recheckButton_->setState(brls::ButtonState::ENABLED);
            if (closeButton_) closeButton_->setText(newpipe::tr("common/close"));
            if (!result.has_value()) {
                setProgress(
                    0.0f,
                    err.empty() ? newpipe::ui("Controllo aggiornamenti non riuscito") : err);
                return;
            }
            newpipe::set_cached_update_info(*result);
            applyUpdateInfo(*result);
            if (on_checked_) {
                on_checked_();
            }
        });
    });
}

void UpdaterActivity::startDownload() {
    if (busy_ || !info_.has_value() || !info_->update_available || info_->nro_download_url.empty()) {
        return;
    }
    stopWorker();
    life_ = std::make_shared<newpipe::UiLifetime>();
    cancel_flag_ = std::make_shared<std::atomic<bool>>(false);
    busy_ = true;

    if (installButton_) installButton_->setState(brls::ButtonState::DISABLED);
    if (recheckButton_) recheckButton_->setState(brls::ButtonState::DISABLED);
    if (closeButton_) closeButton_->setText(newpipe::tr("hints/cancel"));
    setProgress(0.0f, newpipe::ui("Download aggiornamento in corso..."));

    const newpipe::UpdateInfo info = *info_;
    const std::string target_path = newpipe::running_nro_path();
    auto life = life_;
    auto cancel = cancel_flag_;
    auto last_pct = std::make_shared<std::atomic<int>>(-1);
    auto last_stage = std::make_shared<std::string>();

    worker_ = std::thread([this, life, cancel, info, target_path, last_pct, last_stage]() {
        struct ThreadHttpCleanup {
            ~ThreadHttpCleanup() { newpipe::cleanup_thread_http_client(); }
        } http_cleanup_guard;
        newpipe::HttpCancelScope scope(cancel.get());
        std::string err;
        const bool ok = newpipe::download_and_apply_nro_update(
            info,
            target_path,
            [this, life, last_pct, last_stage](
                uint64_t downloaded, uint64_t total, const std::string& stage) {
                int pct = 0;
                if (stage == "verifying") {
                    pct = 92;
                } else if (stage == "installing") {
                    pct = 98;
                } else if (stage == "done") {
                    pct = 100;
                } else if (total > 0) {
                    pct = static_cast<int>((downloaded * 90ULL) / total);
                }
                const int prev = last_pct->load();
                if (pct == prev && stage == *last_stage) {
                    return;
                }
                last_pct->store(pct);
                *last_stage = stage;

                std::string label;
                if (stage == "verifying") {
                    label = newpipe::ui("Verifica integrità SHA-256...");
                } else if (stage == "installing") {
                    label = newpipe::ui("Installazione su SD in corso...");
                } else if (stage == "done") {
                    label = newpipe::ui("Aggiornamento completato!");
                } else if (total > 0) {
                    const int dl_pct = static_cast<int>((downloaded * 100ULL) / total);
                    label = newpipe::ui("Download: ") + std::to_string(dl_pct) + "% (" +
                            format_mb(downloaded) + " / " + format_mb(total) + ")";
                } else {
                    label = newpipe::ui("Download: ") + format_mb(downloaded);
                }
                brls::sync([this, life, pct, label]() {
                    if (!life->alive) return;
                    setProgress(static_cast<float>(pct), label);
                });
            },
            cancel.get(),
            &err);

        if (cancel->load() || newpipe::ui_requests_cancel.load()) {
            return;
        }
        brls::sync([this, life, ok, err, info, target_path]() {
            if (!life->alive) return;
            busy_ = false;
            if (recheckButton_) recheckButton_->setState(brls::ButtonState::ENABLED);
            if (closeButton_) closeButton_->setText(newpipe::tr("common/close"));
            if (!ok) {
                if (installButton_) installButton_->setState(brls::ButtonState::ENABLED);
                setProgress(
                    0.0f,
                    err.empty() ? newpipe::ui("Aggiornamento non riuscito") : err);
                return;
            }
            setProgress(100.0f, newpipe::ui("Aggiornamento completato!"));
            showInstallSuccessDialog(info.latest_version, target_path);
        });
    });
}

void UpdaterActivity::showInstallSuccessDialog(
    const std::string& version,
    const std::string& target_path) {
    const std::string msg =
        newpipe::ui("Aggiornamento installato! Riavvia KaiTube per applicarlo.") +
        "\n\nv" + version + "\n" + target_path;
    auto* dialog = new brls::Dialog(msg);
    dialog->addButton(newpipe::ui("Più tardi"), []() {});
    dialog->addButton(newpipe::ui("Riavvia ora"), [target_path]() {
#if defined(__SWITCH__)
        if (envHasNextLoad() && !target_path.empty()) {
            envSetNextLoad(target_path.c_str(), target_path.c_str());
        }
#else
        (void) target_path;
#endif
        newpipe::ui_requests_cancel = true;
        newpipe::ui_reload = false;
        newpipe::clear_pending_playback();
        newpipe::clear_autoplay_queue();
        brls::Application::quit();
    });
    dialog->setCancelable(true);
    dialog->open();
}

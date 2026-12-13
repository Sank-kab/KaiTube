// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <thread>

#include <borealis.hpp>

#include "newpipe/ui_job.hpp"
#include "newpipe/updater.hpp"

namespace newpipe {

void set_cached_update_info(std::optional<UpdateInfo> info);
std::optional<UpdateInfo> get_cached_update_info();
bool claim_startup_update_check();

}  // namespace newpipe

class UpdaterActivity : public brls::Activity {
public:
    explicit UpdaterActivity(std::function<void()> on_checked = {});
    ~UpdaterActivity() override;

    brls::View* createContentView() override;
    void onContentAvailable() override;

private:
    void stopWorker();
    void startCheck();
    void startDownload();
    void applyUpdateInfo(const newpipe::UpdateInfo& info);
    void setProgress(float percent, const std::string& status);
    void showInstallSuccessDialog(const std::string& version, const std::string& target_path);

    std::function<void()> on_checked_;
    std::optional<newpipe::UpdateInfo> info_;
    std::shared_ptr<newpipe::UiLifetime> life_ = std::make_shared<newpipe::UiLifetime>();
    std::shared_ptr<std::atomic<bool>> cancel_flag_ = std::make_shared<std::atomic<bool>>(false);
    std::thread worker_;
    bool busy_ = false;

    brls::Label* currentVersionLabel_ = nullptr;
    brls::Label* latestVersionLabel_ = nullptr;
    brls::Label* statusLabel_ = nullptr;
    brls::Label* notesLabel_ = nullptr;
    brls::Box* progressFill_ = nullptr;
    brls::Button* installButton_ = nullptr;
    brls::Button* recheckButton_ = nullptr;
    brls::Button* closeButton_ = nullptr;
};

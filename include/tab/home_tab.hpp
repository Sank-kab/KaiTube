// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <string>
#include <vector>

#include <borealis.hpp>
#include "newpipe/ui_job.hpp"

#include "newpipe/models.hpp"
#include "newpipe/settings_store.hpp"
#include "newpipe/youtube_catalog_service.hpp"
#include "view/auto_tab_frame.hpp"
#include "view/tab_focus.hpp"

class HomeTab : public AttachedView {
public:
    HomeTab();
    ~HomeTab() override { life_->alive = false; }

    void onCreate() override;

    static brls::View* create() { return new HomeTab(); }

private:
    void loadHome(bool forceRefresh = false);
    void loadMore();
    void scheduleLoadHome(long delay_ms);
    void updateSourceLabel();
    void updateStatusCount(const std::string& feedTitle, const std::string& kioskId);
    void buildGrid();
    brls::View* createCard(size_t idx);
    void openCardFeedbackMenu(size_t idx);
    void sendCardFeedback(size_t idx, bool hideChannel);
    void cycleKiosk();
    bool allowInitialInput() const;
    void playStream(size_t index);
    void openStream(const newpipe::StreamItem& item);

    BRLS_BIND(brls::Label, sourceLabel, "home/source");
    BRLS_BIND(brls::Label, statusLabel, "home/status");
    BRLS_BIND(brls::ProgressSpinner, spinner, "home/spinner");
    BRLS_BIND(brls::ScrollingFrame, scrollFrame, "home/scroll");
    BRLS_BIND(brls::Box, gridBox, "home/grid");

    std::shared_ptr<newpipe::UiLifetime> life_ = std::make_shared<newpipe::UiLifetime>();
    newpipe::YouTubeCatalogService service_;
    std::vector<newpipe::Kiosk> kiosks_;
    std::vector<newpipe::StreamItem> items_;
    std::string continuationToken_;
    std::string activeFeedTitle_;
    newpipe::GridLoadMoreState loadMoreState_;
    size_t kioskIndex_ = 0;
    bool initialLoadCompleted_ = false;
    bool loadingMore_ = false;
    int initialLoadAttempts_ = 0;
    std::atomic<bool> interactionReady_{false};
};

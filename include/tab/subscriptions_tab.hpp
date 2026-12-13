// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <string>
#include <vector>

#include <borealis.hpp>
#include "newpipe/ui_job.hpp"

#include "newpipe/models.hpp"
#include "newpipe/youtube_catalog_service.hpp"
#include "view/auto_tab_frame.hpp"
#include "view/tab_focus.hpp"

class SubscriptionsTab : public AttachedView {
public:
    SubscriptionsTab();
    ~SubscriptionsTab() override { life_->alive = false; }

    void onCreate() override;

    static brls::View* create() { return new SubscriptionsTab(); }

private:
    void refresh(bool forceRefresh = false);
    void loadMore();
    void buildGrid();
    brls::View* createCard(size_t idx);
    void clearGrid();
    void showSignedOutState();
    void openSessionDialog();
    bool allowInitialInput() const;
    void playStream(size_t index);
    void openStream(const newpipe::StreamItem& item);

    BRLS_BIND(brls::Label, statusLabel, "subscriptions/status");
    BRLS_BIND(brls::Label, bodyLabel, "subscriptions/body");
    BRLS_BIND(brls::ProgressSpinner, spinner, "subscriptions/spinner");
    BRLS_BIND(brls::ScrollingFrame, scrollFrame, "subscriptions/scroll");
    BRLS_BIND(brls::Box, gridBox, "subscriptions/grid");

    std::shared_ptr<newpipe::UiLifetime> life_ = std::make_shared<newpipe::UiLifetime>();
    newpipe::YouTubeCatalogService service_;
    std::vector<newpipe::StreamItem> items_;
    std::string continuationToken_;
    std::string feedTitle_;
    newpipe::GridLoadMoreState loadMoreState_;
    bool loadingMore_ = false;
    std::atomic<bool> interactionReady_{false};
};

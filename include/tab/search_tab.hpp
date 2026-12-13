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

class SearchTab : public AttachedView {
public:
    SearchTab();
    ~SearchTab() override { life_->alive = false; }

    void onCreate() override;

    static brls::View* create() { return new SearchTab(); }

private:
    void doSearch(const std::string& query);
    void openSuggestionsPicker(const std::string& prefix);
    void openFiltersMenu();
    void openFilterSubmenu(int category);
    void updateFilterBadge();
    void loadMore();
    void buildGrid();
    brls::View* createCard(size_t idx);
    bool allowInitialInput() const;
    void playStream(size_t index);
    void openStream(const newpipe::StreamItem& item);

    BRLS_BIND(brls::Box, filterPill, "search/filter_pill");
    BRLS_BIND(brls::Label, filterLabel, "search/filter_label");
    BRLS_BIND(brls::Label, statusLabel, "search/status");
    BRLS_BIND(brls::ProgressSpinner, spinner, "search/spinner");
    BRLS_BIND(brls::ScrollingFrame, scrollFrame, "search/scroll");
    BRLS_BIND(brls::Box, gridBox, "search/grid");

    std::shared_ptr<newpipe::UiLifetime> life_ = std::make_shared<newpipe::UiLifetime>();
    newpipe::YouTubeCatalogService service_;
    std::vector<newpipe::StreamItem> items_;
    std::string lastQuery_;
    std::string continuationToken_;
    newpipe::SearchFilters filters_;
    newpipe::GridLoadMoreState loadMoreState_;
    bool loadingMore_ = false;
    std::atomic<bool> interactionReady_{false};
};

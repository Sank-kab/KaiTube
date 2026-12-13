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

class LibraryTab : public AttachedView {
public:
    enum class Section {
        LocalHistory = 0,
        LocalFavorites = 1,
        YouTubeHistory = 2,
        WatchLater = 3,
        LikedVideos = 4,
        AccountPlaylist = 5,
    };

    LibraryTab();
    ~LibraryTab() override { life_->alive = false; }

    void onCreate() override;

    static brls::View* create() { return new LibraryTab(); }

private:
    void refresh(bool forceRefresh = false);
    void loadAccountSection(Section section, bool forceRefresh, std::string playlistId = {}, std::string playlistTitle = {});
    void openAccountPlaylistsPicker();
    void loadMore();
    void buildGrid();
    brls::View* createCard(size_t idx);
    void toggleSection();
    void clearCurrentSection();
    bool isAccountSection() const;
    bool allowInitialInput() const;
    void playStream(size_t index);
    void openStream(const newpipe::StreamItem& item);

    BRLS_BIND(brls::Label, statusLabel, "library/status");
    BRLS_BIND(brls::Label, bodyLabel, "library/body");
    BRLS_BIND(brls::ProgressSpinner, spinner, "library/spinner");
    BRLS_BIND(brls::ScrollingFrame, scrollFrame, "library/scroll");
    BRLS_BIND(brls::Box, gridBox, "library/grid");

    newpipe::YouTubeCatalogService service_;
    std::vector<newpipe::StreamItem> items_;
    std::string continuationToken_;
    std::string activeTitle_;
    std::string activePlaylistId_;
    std::string activePlaylistTitle_;
    newpipe::GridLoadMoreState loadMoreState_;
    std::shared_ptr<newpipe::UiLifetime> life_ = std::make_shared<newpipe::UiLifetime>();
    Section section_ = Section::LocalHistory;
    bool loadingMore_ = false;
    std::atomic<bool> interactionReady_{false};
};

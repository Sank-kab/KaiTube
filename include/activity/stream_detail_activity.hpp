// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <memory>
#include <optional>
#include <string>

#include <borealis.hpp>

#include "newpipe/models.hpp"
#include "newpipe/ui_job.hpp"
#include "newpipe/youtube_catalog_service.hpp"

class StreamDetailActivity : public brls::Activity {
public:
    explicit StreamDetailActivity(newpipe::StreamItem item);
    ~StreamDetailActivity() override {
        detail_life_->alive = false;
        action_life_->alive = false;
        like_life_->alive = false;
        subscribe_life_->alive = false;
        watch_later_life_->alive = false;
    }

    CONTENT_FROM_XML_RES("activity/stream_detail.xml");

    void onContentAvailable() override;

private:
    void applyDetail(const std::optional<newpipe::StreamDetail>& detail);
    void setSpinnerBusy(bool busy);
    void loadDetail();
    void updateFavoriteAction();
    void updateAccountActionButtons();
    void launchPlayback(const std::optional<newpipe::StreamDetail>& detail);
    void playStream();
    void openChannelFeed();
    void openRelatedFeed();
    void openExtrasMenu();
    void openPlaylistFeed();
    void openComments();
    void toggleFavorite();
    void toggleLike();
    void toggleSubscribe();
    void addToWatchLater();
    void sendFeedbackToken(const std::string& token, const std::string& success_msg);

    std::string resolvedVideoId() const;
    std::string resolvedChannelId() const;

    newpipe::StreamItem item_;
    std::optional<newpipe::StreamDetail> detail_;
    std::shared_ptr<newpipe::UiLifetime> detail_life_ = std::make_shared<newpipe::UiLifetime>();
    std::shared_ptr<newpipe::UiLifetime> action_life_ = std::make_shared<newpipe::UiLifetime>();
    std::shared_ptr<newpipe::UiLifetime> like_life_ = std::make_shared<newpipe::UiLifetime>();
    std::shared_ptr<newpipe::UiLifetime> subscribe_life_ = std::make_shared<newpipe::UiLifetime>();
    std::shared_ptr<newpipe::UiLifetime> watch_later_life_ = std::make_shared<newpipe::UiLifetime>();
    int activeRequests_ = 0;
    bool liked_ = false;
    bool subscribed_ = false;
    bool watchLaterAdded_ = false;

    BRLS_BIND(brls::Image, thumbnailImage, "detail/thumbnail");
    BRLS_BIND(brls::Label, titleLabel, "detail/title");
    BRLS_BIND(brls::Label, metaLabel, "detail/meta");
    BRLS_BIND(brls::Label, statusLabel, "detail/status");
    BRLS_BIND(brls::Label, bodyLabel, "detail/body");
    BRLS_BIND(brls::ProgressSpinner, spinner, "detail/spinner");
    BRLS_BIND(brls::Button, playButton, "detail/btn_play");
    BRLS_BIND(brls::Button, channelButton, "detail/btn_channel");
    BRLS_BIND(brls::Button, relatedButton, "detail/btn_related");
    BRLS_BIND(brls::Button, commentsButton, "detail/btn_comments");
    BRLS_BIND(brls::Button, favoriteButton, "detail/btn_favorite");
    BRLS_BIND(brls::Box, accountRow, "detail/account_row");
    BRLS_BIND(brls::Button, likeButton, "detail/btn_like");
    BRLS_BIND(brls::Button, subscribeButton, "detail/btn_subscribe");
    BRLS_BIND(brls::Button, watchLaterButton, "detail/btn_watch_later");
};

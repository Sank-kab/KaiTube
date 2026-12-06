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
    }

    CONTENT_FROM_XML_RES("activity/stream_detail.xml");

    void onContentAvailable() override;

private:
    void applyDetail(const std::optional<newpipe::StreamDetail>& detail);
    void setSpinnerBusy(bool busy);
    void loadDetail();
    void updateFavoriteAction();
    void launchPlayback(const std::optional<newpipe::StreamDetail>& detail);
    void playStream();
    void openChannelFeed();
    void openRelatedFeed();
    void openExtrasMenu();
    void openPlaylistFeed();
    void openComments();
    void toggleFavorite();

    newpipe::StreamItem item_;
    std::optional<newpipe::StreamDetail> detail_;
    std::shared_ptr<newpipe::UiLifetime> detail_life_ = std::make_shared<newpipe::UiLifetime>();
    std::shared_ptr<newpipe::UiLifetime> action_life_ = std::make_shared<newpipe::UiLifetime>();
    int activeRequests_ = 0;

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
};

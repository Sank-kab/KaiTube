// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <borealis.hpp>

#include "newpipe/models.hpp"

class StreamCard : public brls::Box {
public:
    StreamCard();

    void onFocusGained() override;
    void willAppear(bool resetState = false) override;
    std::string video_url_;
    void setData(const newpipe::StreamItem& item);

private:
    void ensureThumbnailLoaded();

    std::string thumbnail_url_;
    bool thumbnail_load_requested_ = false;
    bool thumbnail_retry_attempted_ = false;

    BRLS_BIND(brls::Image, thumbnail, "stream/thumbnail");
    BRLS_BIND(brls::Box, badgeBox, "stream/badge_box");
    BRLS_BIND(brls::Label, badgeLabel, "stream/badge_label");
    BRLS_BIND(brls::Label, titleLabel, "stream/title");
    BRLS_BIND(brls::Label, channelLabel, "stream/channel");
    BRLS_BIND(brls::Label, leftMetaLabel, "stream/left_meta");
    BRLS_BIND(brls::Label, rightMetaLabel, "stream/right_meta");
};

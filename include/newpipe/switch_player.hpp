// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>
#include <vector>

#include "newpipe/models.hpp"

namespace newpipe {

struct PlaybackRequest {
    double start_seconds = 0;
    std::string thumbnail_jpeg;
    std::string title;
    std::string url;
    std::string referer;
    std::string http_header_fields;
    std::vector<SponsorSegment> sponsor_segments;
    std::string next_video_title;
    std::string next_video_thumbnail_url;
    std::string next_video_thumbnail_jpeg;
    bool* ended_naturally = nullptr;
    bool* autoplay_cancelled = nullptr;
};

bool run_switch_player(
    const PlaybackRequest& request,
    std::string& error,
    bool* ended_naturally = nullptr);

}  // namespace newpipe

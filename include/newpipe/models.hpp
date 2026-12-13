// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <optional>
#include <string>
#include <vector>

namespace newpipe {

struct Kiosk {
    std::string id;
    std::string title;
};

struct StreamItem {
    std::string id;
    std::string url;
    std::string title;
    std::string channel_name;
    std::string channel_url;
    std::string channel_id;
    std::string thumbnail_url;
    std::string duration_text;
    std::string view_count_text;
    std::string published_text;
    std::string feedback_not_interested_token;
    std::string feedback_dont_recommend_token;
    bool is_live = false;
};

struct CommentItem {
    std::string author_name;
    std::string author_url;
    std::string author_thumbnail_url;
    std::string body;
    std::string published_text;
    std::string like_count_text;
    std::string reply_count_text;
    bool is_verified = false;
};

struct SponsorSegment {
    double start = 0.0;
    double end = 0.0;
    std::string category;
};

struct ChapterMarker {
    std::string title;
    double start_seconds = 0.0;
};

struct SearchFilters {
    std::string sort_by;
    std::string upload_date;
    std::string duration;
    std::string type;

    bool empty() const {
        return sort_by.empty() && upload_date.empty() && duration.empty() && type.empty();
    }
};

struct LiveChatMessage {
    std::string author;
    std::string text;
    bool is_owner = false;
    bool is_moderator = false;
};

struct LiveChatBatch {
    std::vector<LiveChatMessage> messages;
    std::string next_continuation;
    int poll_interval_ms = 3000;
};

struct PlaylistSummary {
    std::string id;
    std::string title;
    std::string thumbnail_url;
    std::string video_count_text;
};

struct HomeFeed {
    Kiosk kiosk;
    std::vector<StreamItem> items;
    std::string continuation_token;
};

struct SearchResults {
    std::string query;
    std::vector<StreamItem> items;
    bool used_fallback = false;
    std::string continuation_token;
};

struct StreamDetail {
    StreamItem item;
    std::string description;
    std::string channel_id;
    std::string channel_subscriber_count_text;
    bool is_liked = false;
    bool is_subscribed = false;
    std::vector<ChapterMarker> chapters;
    std::vector<StreamItem> related_items;
    std::optional<std::string> playback_url;
};

struct CommentPage {
    std::string title;
    std::vector<CommentItem> items;
};

}  // namespace newpipe

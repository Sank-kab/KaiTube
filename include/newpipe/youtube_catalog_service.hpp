// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <string>
#include <unordered_map>
#include <vector>

#include "newpipe/auth_store.hpp"
#include "newpipe/catalog_service.hpp"
#include "newpipe/http_client.hpp"
#include "newpipe/settings_store.hpp"

namespace newpipe {

std::string encode_search_filter_params(const SearchFilters& filters);

class YouTubeCatalogService final : public CatalogService {
public:
    explicit YouTubeCatalogService(HttpClient* client = nullptr, AuthStore* auth_store = nullptr);

    bool is_loaded() const { return true; }
    const std::string& error_message() const { return error_message_; }

    bool load_auth_session(std::string* error_message = nullptr);
    bool reload_auth_session(std::string* error_message = nullptr);
    bool has_auth_session() const;
    AuthSession auth_session() const;
    bool import_auth_session_from_file(
        const std::string& file_path = {},
        std::string* error_message = nullptr);
    bool update_auth_session_from_cookie(
        const std::string& cookie_header,
        const std::string& source_label,
        std::string* error_message = nullptr);
    bool clear_auth_session(std::string* error_message = nullptr);

    static void invalidate_all_caches();

    std::vector<Kiosk> list_kiosks() const override;
    std::optional<HomeFeed> experimental_account_feed(bool history, bool force_refresh = false) const;
    std::optional<HomeFeed> get_home_feed(const std::string& kiosk_id) const override;
    std::optional<HomeFeed> get_home_feed(const std::string& kiosk_id, bool force_refresh) const;
    std::optional<HomeFeed> get_subscriptions_feed(bool force_refresh = false) const;
    std::optional<HomeFeed> get_related_feed(const StreamItem& item) const;
    std::optional<HomeFeed> get_channel_feed(const StreamItem& item) const;
    std::optional<HomeFeed> get_playlist_feed(const StreamItem& item) const;
    std::optional<HomeFeed> get_playlist_feed_by_id(
        const std::string& playlist_id,
        bool force_refresh = false) const;
    std::optional<HomeFeed> get_watch_later_feed(bool force_refresh = false) const;
    std::optional<HomeFeed> get_liked_videos_feed(bool force_refresh = false) const;
    std::vector<PlaylistSummary> get_account_playlists(bool force_refresh = false) const;
    std::optional<HomeFeed> fetch_browse_continuation(
        const std::string& token,
        bool authenticated = false) const;
    SearchResults fetch_search_continuation(const std::string& token) const;
    std::vector<std::string> get_search_suggestions(const std::string& query) const;
    std::vector<SponsorSegment> fetch_sponsor_segments(const std::string& video_id) const;
    std::optional<CommentPage> get_comments(const StreamItem& item) const;
    SearchResults search(const std::string& query) const override;
    SearchResults search(const std::string& query, const SearchFilters& filters) const;
    std::optional<StreamDetail> get_stream_detail(const std::string& url) const override;

    bool set_video_like(
        const std::string& video_id,
        bool liked,
        std::string* error_message = nullptr) const;
    bool set_channel_subscribed(
        const std::string& channel_id,
        bool subscribed,
        std::string* error_message = nullptr) const;
    bool add_to_watch_later(
        const std::string& video_id,
        std::string* error_message = nullptr) const;
    bool send_feedback(
        const std::string& feedback_token,
        std::string* error_message = nullptr) const;

    std::string fetch_live_chat_continuation(const std::string& video_id) const;
    std::optional<LiveChatBatch> fetch_live_chat(const std::string& continuation) const;

private:
    std::optional<HomeFeed> fetch_home_feed(
        const std::string& kiosk_id,
        const std::string& title,
        const std::string& query,
        bool allow_short_videos,
        bool force_refresh) const;
    std::optional<HomeFeed> fetch_authenticated_browse_feed(
        const std::string& browse_id,
        const std::string& title,
        const std::string& referer,
        size_t limit,
        bool allow_short_videos,
        bool force_refresh) const;
    std::optional<StreamDetail> fetch_stream_detail_from_player(const std::string& url) const;
    std::optional<HomeFeed> fetch_channel_feed_from_browse(
        const StreamItem& item,
        const std::string& channel_id,
        size_t limit) const;
    std::optional<HomeFeed> fetch_channel_feed_from_rss(
        const StreamItem& item,
        const std::string& channel_id,
        size_t limit) const;
    std::optional<HomeFeed> fetch_playlist_feed_from_browse(
        const std::string& playlist_id,
        size_t limit,
        bool force_refresh) const;
    std::optional<CommentPage> fetch_comments_from_watch(
        const StreamItem& item,
        size_t limit) const;
    SearchResults fetch_search_results(
        const std::string& query,
        size_t limit,
        bool allow_short_videos,
        const SearchFilters& filters = {}) const;
    void cache_stream_details(const std::vector<StreamItem>& items) const;
    void cache_stream_detail(const StreamDetail& detail) const;
    void invalidate_auth_caches();

    HttpsHttpClient owned_client_;
    HttpClient* client_ = nullptr;
    AuthStore* auth_store_ = nullptr;
    mutable std::string error_message_;
};

}  // namespace newpipe

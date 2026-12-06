#include "activity/comment_feed_activity.hpp"
#include "activity/stream_detail_activity.hpp"

#include "activity/stream_feed_activity.hpp"
#include "newpipe/i18n.hpp"
#include "newpipe/image_loader.hpp"
#include "newpipe/library_store.hpp"
#include "newpipe/log.hpp"
#include "newpipe/playback_helper.hpp"
#include "newpipe/runtime.hpp"

StreamDetailActivity::StreamDetailActivity(newpipe::StreamItem item)
    : item_(std::move(item)) {
}

void StreamDetailActivity::onContentAvailable() {
    this->registerAction(newpipe::tr("hints/back"), brls::BUTTON_B, [](brls::View*) {
        brls::Application::popActivity();
        return true;
    });
    this->registerAction(newpipe::tr("detail/play_action"), brls::BUTTON_A, [this](brls::View*) {
        this->playStream();
        return true;
    });
    this->registerAction(newpipe::tr("detail/channel_action"), brls::BUTTON_X, [this](brls::View*) {
        this->openChannelFeed();
        return true;
    });
    this->registerAction(newpipe::tr("detail/related_action"), brls::BUTTON_Y, [this](brls::View*) {
        this->openRelatedFeed();
        return true;
    });
    this->registerAction(newpipe::tr("detail/more_action"), brls::BUTTON_LB, [this](brls::View*) {
        this->openExtrasMenu();
        return true;
    });
    this->registerAction(newpipe::tr("detail/favorite_action"), brls::BUTTON_RB, [this](brls::View*) {
        this->toggleFavorite();
        return true;
    });

    if (this->playButton) {
        this->playButton->registerClickAction([this](brls::View*) {
            this->playStream();
            return true;
        });
    }
    if (this->channelButton) {
        this->channelButton->registerClickAction([this](brls::View*) {
            this->openChannelFeed();
            return true;
        });
    }
    if (this->relatedButton) {
        this->relatedButton->registerClickAction([this](brls::View*) {
            this->openRelatedFeed();
            return true;
        });
    }
    if (this->commentsButton) {
        this->commentsButton->registerClickAction([this](brls::View*) {
            this->openComments();
            return true;
        });
    }
    if (this->favoriteButton) {
        this->favoriteButton->registerClickAction([this](brls::View*) {
            this->toggleFavorite();
            return true;
        });
    }

    this->applyDetail(std::nullopt);
    if (this->playButton) {
        brls::Application::giveFocus(this->playButton);
    }
    this->loadDetail();
}

void StreamDetailActivity::setSpinnerBusy(bool busy) {
    if (busy) {
        ++this->activeRequests_;
    } else if (this->activeRequests_ > 0) {
        --this->activeRequests_;
    }
    if (this->spinner) {
        this->spinner->setVisibility(
            this->activeRequests_ > 0 ? brls::Visibility::VISIBLE : brls::Visibility::GONE);
    }
}

void StreamDetailActivity::applyDetail(const std::optional<newpipe::StreamDetail>& detail) {
    if (detail.has_value()) {
        this->detail_ = detail;
        this->item_ = detail->item;
    }

    if (this->thumbnailImage && !this->item_.thumbnail_url.empty()) {
        newpipe::ImageLoader::instance().load(this->item_.thumbnail_url, this->thumbnailImage);
    }

    if (this->titleLabel) {
        this->titleLabel->setText(
            this->item_.title.empty() ? newpipe::tr("detail/default_title") : this->item_.title);
    }

    std::string meta;
    if (!this->item_.channel_name.empty()) {
        meta += this->item_.channel_name;
    }
    if (!this->item_.view_count_text.empty()) {
        if (!meta.empty()) {
            meta += " • ";
        }
        meta += this->item_.view_count_text;
    }
    if (!this->item_.published_text.empty()) {
        if (!meta.empty()) {
            meta += " • ";
        }
        meta += this->item_.published_text;
    }
    if (!this->item_.duration_text.empty()) {
        if (!meta.empty()) {
            meta += " • ";
        }
        meta += this->item_.duration_text;
    }
    if (this->metaLabel) {
        this->metaLabel->setText(meta);
    }

    std::string body;
    if (detail.has_value() && !detail->description.empty()) {
        body = detail->description;
    }
    if (body.empty()) {
        body = newpipe::tr("detail/no_description");
    }
    if (!this->item_.url.empty()) {
        body += "\n\n" + this->item_.url;
    }

    if (this->bodyLabel) {
        this->bodyLabel->setText(body);
    }
    if (this->statusLabel) {
        std::string status = newpipe::tr("detail/status_play");
        const bool has_channel = !this->item_.channel_id.empty() || !this->item_.channel_url.empty();
        const bool has_related = detail.has_value() && !detail->related_items.empty();
        const bool has_playlist = this->item_.url.find("list=") != std::string::npos;
        status += has_channel ? newpipe::tr("detail/status_channel") : "";
        status += has_related ? newpipe::tr("detail/status_related") : "";
        status += has_playlist ? newpipe::tr("detail/status_more") : newpipe::tr("detail/status_comments");
        status += newpipe::tr("detail/status_favorite");
        this->statusLabel->setText(status);

        if (this->getContentView()) {
            this->getContentView()->setActionAvailable(brls::BUTTON_X, has_channel);
            this->getContentView()->setActionAvailable(brls::BUTTON_Y, has_related);
            this->getContentView()->setActionAvailable(brls::BUTTON_LB, true);
        }
        if (this->channelButton) {
            this->channelButton->setState(
                has_channel ? brls::ButtonState::ENABLED : brls::ButtonState::DISABLED);
        }
        if (this->relatedButton) {
            this->relatedButton->setState(
                has_related ? brls::ButtonState::ENABLED : brls::ButtonState::DISABLED);
        }
    }

    this->updateFavoriteAction();
}

void StreamDetailActivity::loadDetail() {
    this->setSpinnerBusy(true);
    const std::string url = this->item_.url;
    newpipe::ui_job(
        this->detail_life_,
        [url]() {
            newpipe::YouTubeCatalogService service;
            auto detail = service.get_stream_detail(url);
            return std::make_pair(std::move(detail), service.error_message());
        },
        [this](auto result, const std::string&) {
            this->applyDetail(result.first);
            this->setSpinnerBusy(false);
        });
}

void StreamDetailActivity::updateFavoriteAction() {
    const bool favorite = newpipe::LibraryStore::instance().is_favorite(this->item_.url);
    const std::string label =
        favorite ? newpipe::tr("detail/unfavorite_action")
                 : newpipe::tr("detail/favorite_action");
    if (this->getContentView()) {
        this->getContentView()->updateActionHint(brls::BUTTON_RB, label);
    }
    if (this->favoriteButton) {
        this->favoriteButton->setText(label);
    }
}

void StreamDetailActivity::launchPlayback(const std::optional<newpipe::StreamDetail>& detail) {
    const auto request = newpipe::build_playback_request(this->item_, detail);
    if (!request.has_value()) {
        brls::Application::notify(newpipe::tr("detail/playback_url_failed"));
        return;
    }

    const newpipe::StreamItem history_item = detail.has_value() ? detail->item : this->item_;
    std::string ignored_error;
    newpipe::LibraryStore::instance().add_history(history_item, &ignored_error);
    if (detail.has_value() && !detail->related_items.empty()) {
        newpipe::set_autoplay_queue(detail->related_items, 0);
    } else {
        newpipe::clear_autoplay_queue();
    }
    newpipe::request_playback(*request);
}

void StreamDetailActivity::playStream() {
    if (this->detail_.has_value()) {
        this->launchPlayback(this->detail_);
        return;
    }

    // Launch immediately when the item already has a playable video URL instead
    // of blocking on a redundant get_stream_detail() network round-trip.
    if (newpipe::build_playback_request(this->item_, std::nullopt).has_value()) {
        this->launchPlayback(std::nullopt);
        return;
    }

    this->setSpinnerBusy(true);
    const std::string url = this->item_.url;
    newpipe::ui_job(
        this->action_life_,
        [url]() {
            newpipe::YouTubeCatalogService service;
            auto detail = service.get_stream_detail(url);
            return std::make_pair(std::move(detail), service.error_message());
        },
        [this](auto result, const std::string&) {
            this->setSpinnerBusy(false);
            if (result.first.has_value()) {
                this->applyDetail(result.first);
            }
            this->launchPlayback(result.first);
        });
}

void StreamDetailActivity::openChannelFeed() {
    this->setSpinnerBusy(true);
    const newpipe::StreamItem item = this->item_;
    newpipe::ui_job(
        this->action_life_,
        [item]() {
            newpipe::YouTubeCatalogService service;
            auto feed = service.get_channel_feed(item);
            return std::make_pair(std::move(feed), service.error_message());
        },
        [this](auto result, const std::string& exception) {
            this->setSpinnerBusy(false);
            const auto& feed = result.first;
            const std::string err = exception.empty() ? result.second : exception;
            if (!feed.has_value()) {
                brls::Application::notify(
                    err.empty() ? newpipe::tr("detail/channel_load_failed") : err);
                return;
            }
            brls::Application::pushActivity(new StreamFeedActivity(feed->kiosk.title, feed->items));
        });
}

void StreamDetailActivity::openRelatedFeed() {
    if (this->detail_.has_value() && !this->detail_->related_items.empty()) {
        brls::Application::pushActivity(
            new StreamFeedActivity(newpipe::tr("detail/related_action"), this->detail_->related_items));
        return;
    }

    this->setSpinnerBusy(true);
    const newpipe::StreamItem item = this->item_;
    newpipe::ui_job(
        this->action_life_,
        [item]() {
            newpipe::YouTubeCatalogService service;
            auto feed = service.get_related_feed(item);
            return std::make_pair(std::move(feed), service.error_message());
        },
        [this](auto result, const std::string& exception) {
            this->setSpinnerBusy(false);
            const auto& feed = result.first;
            const std::string err = exception.empty() ? result.second : exception;
            if (!feed.has_value()) {
                brls::Application::notify(
                    err.empty() ? newpipe::tr("detail/related_load_failed") : err);
                return;
            }
            brls::Application::pushActivity(new StreamFeedActivity(feed->kiosk.title, feed->items));
        });
}

void StreamDetailActivity::openExtrasMenu() {
    auto* dialog = new brls::Dialog(newpipe::tr("detail/extras_title"));

    if (this->item_.url.find("list=") != std::string::npos) {
        dialog->addButton(newpipe::tr("detail/playlist_action"), [this]() {
            this->openPlaylistFeed();
        });
    }

    dialog->addButton(newpipe::tr("detail/comments_action"), [this]() {
        this->openComments();
    });
    dialog->addButton(newpipe::tr("common/close"), []() {});
    dialog->setCancelable(true);
    dialog->open();
}

void StreamDetailActivity::openPlaylistFeed() {
    this->setSpinnerBusy(true);
    const newpipe::StreamItem item = this->item_;
    newpipe::ui_job(
        this->action_life_,
        [item]() {
            newpipe::YouTubeCatalogService service;
            auto feed = service.get_playlist_feed(item);
            return std::make_pair(std::move(feed), service.error_message());
        },
        [this](auto result, const std::string& exception) {
            this->setSpinnerBusy(false);
            const auto& feed = result.first;
            const std::string err = exception.empty() ? result.second : exception;
            if (!feed.has_value()) {
                brls::Application::notify(
                    err.empty() ? newpipe::tr("detail/playlist_load_failed") : err);
                return;
            }

            std::string title = feed->kiosk.title;
            if (title.empty() || title == "재생목록" || title == "Playlist") {
                title = newpipe::tr("detail/playlist_action");
            }

            brls::Application::pushActivity(new StreamFeedActivity(title, feed->items));
        });
}

void StreamDetailActivity::openComments() {
    this->setSpinnerBusy(true);
    const newpipe::StreamItem item = this->item_;
    newpipe::ui_job(
        this->action_life_,
        [item]() {
            newpipe::YouTubeCatalogService service;
            auto page = service.get_comments(item);
            return std::make_pair(std::move(page), service.error_message());
        },
        [this](auto result, const std::string& exception) {
            this->setSpinnerBusy(false);
            const auto& page = result.first;
            const std::string err = exception.empty() ? result.second : exception;
            if (!page.has_value()) {
                brls::Application::notify(
                    err.empty() ? newpipe::tr("detail/comments_load_failed") : err);
                return;
            }

            std::string title = page->title;
            if (title.empty() || title == "댓글" || title == "Comments") {
                title = newpipe::tr("comments/title");
            }

            brls::Application::pushActivity(new CommentFeedActivity(title, page->items));
        });
}

void StreamDetailActivity::toggleFavorite() {
    bool favorite = false;
    std::string error;
    if (!newpipe::LibraryStore::instance().toggle_favorite(this->item_, &favorite, &error)) {
        brls::Application::notify(error.empty() ? newpipe::tr("detail/favorite_save_failed") : error);
        return;
    }

    this->updateFavoriteAction();
    brls::Application::notify(
        favorite ? newpipe::tr("detail/favorite_added")
                 : newpipe::tr("detail/favorite_removed"));
}

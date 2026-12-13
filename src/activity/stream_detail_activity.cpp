// SPDX-License-Identifier: GPL-3.0-or-later
#include "activity/comment_feed_activity.hpp"
#include "activity/stream_detail_activity.hpp"

#include "activity/stream_feed_activity.hpp"
#include "newpipe/auth_store.hpp"
#include "newpipe/i18n.hpp"
#include "newpipe/image_loader.hpp"
#include "newpipe/library_store.hpp"
#include "newpipe/log.hpp"
#include "newpipe/playback_helper.hpp"
#include "newpipe/runtime.hpp"
#include "newpipe/ui_text.hpp"
#include "newpipe/youtube_resolver.hpp"

StreamDetailActivity::StreamDetailActivity(newpipe::StreamItem item)
    : item_(std::move(item)) {
}

std::string StreamDetailActivity::resolvedVideoId() const {
    if (!this->item_.id.empty()) {
        return this->item_.id;
    }
    if (auto id = newpipe::YouTubeResolver::extract_video_id(this->item_.url); id.has_value()) {
        return *id;
    }
    return {};
}

std::string StreamDetailActivity::resolvedChannelId() const {
    if (this->detail_.has_value() && !this->detail_->channel_id.empty()) {
        return this->detail_->channel_id;
    }
    if (!this->item_.channel_id.empty()) {
        return this->item_.channel_id;
    }
    const std::string& url = this->item_.channel_url;
    const size_t pos = url.find("/channel/");
    if (pos != std::string::npos) {
        std::string id = url.substr(pos + 9);
        const size_t end = id.find_first_of("/?#");
        if (end != std::string::npos) {
            id.resize(end);
        }
        if (id.rfind("UC", 0) == 0 && id.size() >= 16) {
            return id;
        }
    }
    return {};
}

void StreamDetailActivity::onContentAvailable() {
    this->registerAction(newpipe::tr("hints/back"), brls::BUTTON_B, [](brls::View*) {
        brls::Application::popActivity();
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
    if (this->likeButton) {
        this->likeButton->registerClickAction([this](brls::View*) {
            this->toggleLike();
            return true;
        });
    }
    if (this->subscribeButton) {
        this->subscribeButton->registerClickAction([this](brls::View*) {
            this->toggleSubscribe();
            return true;
        });
    }
    if (this->watchLaterButton) {
        this->watchLaterButton->registerClickAction([this](brls::View*) {
            this->addToWatchLater();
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

void StreamDetailActivity::updateAccountActionButtons() {
    const bool signed_in = newpipe::AuthStore::instance().has_session();
    if (this->accountRow) {
        this->accountRow->setVisibility(
            signed_in ? brls::Visibility::VISIBLE : brls::Visibility::GONE);
    }
    if (!signed_in) {
        return;
    }
    const bool has_video = !this->resolvedVideoId().empty();
    const bool has_channel = !this->resolvedChannelId().empty();
    if (this->likeButton) {
        this->likeButton->setText(
            this->liked_ ? newpipe::ui("Piaciuto") : newpipe::ui("Mi piace"));
        this->likeButton->setStyle(
            this->liked_ ? &brls::BUTTONSTYLE_PRIMARY : &brls::BUTTONSTYLE_BORDERED);
        this->likeButton->setState(
            has_video ? brls::ButtonState::ENABLED : brls::ButtonState::DISABLED);
    }
    if (this->subscribeButton) {
        this->subscribeButton->setText(
            this->subscribed_ ? newpipe::ui("Iscritto") : newpipe::ui("Iscriviti"));
        this->subscribeButton->setStyle(
            this->subscribed_ ? &brls::BUTTONSTYLE_PRIMARY : &brls::BUTTONSTYLE_BORDERED);
        this->subscribeButton->setState(
            has_channel ? brls::ButtonState::ENABLED : brls::ButtonState::DISABLED);
    }
    if (this->watchLaterButton) {
        this->watchLaterButton->setText(
            this->watchLaterAdded_ ? newpipe::ui("In Guarda dopo") : newpipe::ui("+ Guarda dopo"));
        this->watchLaterButton->setStyle(
            this->watchLaterAdded_ ? &brls::BUTTONSTYLE_PRIMARY : &brls::BUTTONSTYLE_BORDERED);
        this->watchLaterButton->setState(
            has_video ? brls::ButtonState::ENABLED : brls::ButtonState::DISABLED);
    }
    // Wire explicit UP/DOWN navigation between primary action row and account row.
    if (this->playButton && this->likeButton) {
        this->playButton->setCustomNavigationRoute(brls::FocusDirection::DOWN, this->likeButton);
        this->likeButton->setCustomNavigationRoute(brls::FocusDirection::UP, this->playButton);
    }
    if (this->channelButton && this->subscribeButton) {
        this->channelButton->setCustomNavigationRoute(brls::FocusDirection::DOWN, this->subscribeButton);
        this->subscribeButton->setCustomNavigationRoute(brls::FocusDirection::UP, this->channelButton);
    }
    if (this->relatedButton && this->watchLaterButton) {
        this->relatedButton->setCustomNavigationRoute(brls::FocusDirection::DOWN, this->watchLaterButton);
        this->watchLaterButton->setCustomNavigationRoute(brls::FocusDirection::UP, this->relatedButton);
    }
    if (this->commentsButton && this->watchLaterButton) {
        this->commentsButton->setCustomNavigationRoute(brls::FocusDirection::DOWN, this->watchLaterButton);
    }
    if (this->favoriteButton && this->watchLaterButton) {
        this->favoriteButton->setCustomNavigationRoute(brls::FocusDirection::DOWN, this->watchLaterButton);
    }
}

void StreamDetailActivity::applyDetail(const std::optional<newpipe::StreamDetail>& detail) {
    if (detail.has_value()) {
        const std::string saved_ni = this->item_.feedback_not_interested_token;
        const std::string saved_dr = this->item_.feedback_dont_recommend_token;
        this->detail_ = detail;
        this->item_ = detail->item;
        if (this->item_.feedback_not_interested_token.empty()) {
            this->item_.feedback_not_interested_token = saved_ni;
        }
        if (this->item_.feedback_dont_recommend_token.empty()) {
            this->item_.feedback_dont_recommend_token = saved_dr;
        }
        this->liked_ = detail->is_liked;
        this->subscribed_ = detail->is_subscribed;
    }

    if (this->thumbnailImage && !this->item_.thumbnail_url.empty()) {
        newpipe::ImageLoader::instance().load(this->item_.thumbnail_url, this->thumbnailImage);
    }

    if (this->titleLabel) {
        const std::string clean_title = newpipe::sanitize_ui_text(this->item_.title);
        this->titleLabel->setText(
            clean_title.empty() ? newpipe::tr("detail/default_title") : clean_title);
    }

    std::string meta;
    if (!this->item_.channel_name.empty()) {
        meta += newpipe::sanitize_ui_text(this->item_.channel_name);
    }
    if (!this->item_.view_count_text.empty()) {
        if (!meta.empty()) {
            meta += " | ";
        }
        meta += newpipe::sanitize_ui_text(this->item_.view_count_text);
    }
    if (!this->item_.published_text.empty()) {
        if (!meta.empty()) {
            meta += " | ";
        }
        meta += newpipe::sanitize_ui_text(this->item_.published_text);
    }
    if (!this->item_.duration_text.empty()) {
        if (!meta.empty()) {
            meta += " | ";
        }
        meta += newpipe::sanitize_ui_text(this->item_.duration_text);
    }
    if (this->metaLabel) {
        this->metaLabel->setText(meta);
    }

    std::string body;
    if (detail.has_value() && !detail->description.empty()) {
        body = newpipe::sanitize_ui_text(detail->description);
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
        const bool has_channel =
            !this->resolvedChannelId().empty() || !this->item_.channel_url.empty();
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
    this->updateAccountActionButtons();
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
    newpipe::StreamItem item = this->item_;
    if (item.channel_id.empty()) {
        item.channel_id = this->resolvedChannelId();
    }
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
    std::vector<std::string> options;
    std::vector<int> actions;

    if (this->item_.url.find("list=") != std::string::npos) {
        options.push_back(newpipe::tr("detail/playlist_action"));
        actions.push_back(0);
    }
    options.push_back(newpipe::tr("detail/comments_action"));
    actions.push_back(1);

    if (newpipe::AuthStore::instance().has_session()) {
        if (!this->item_.feedback_not_interested_token.empty()) {
            options.push_back(newpipe::ui("Non mi interessa"));
            actions.push_back(2);
        }
        if (!this->item_.feedback_dont_recommend_token.empty()) {
            options.push_back(newpipe::ui("Non consigliare canale"));
            actions.push_back(3);
        }
    }

    auto* menu = new brls::Dropdown(
        newpipe::tr("detail/extras_title"),
        options,
        [](int) {},
        0,
        [this, life = detail_life_, actions](int choice) {
            if (!life->alive || choice < 0 || choice >= static_cast<int>(actions.size())) {
                return;
            }
            const int action = actions[static_cast<size_t>(choice)];
            brls::sync([this, life, action]() {
                if (!life->alive) return;
                switch (action) {
                    case 0:
                        this->openPlaylistFeed();
                        break;
                    case 1:
                        this->openComments();
                        break;
                    case 2:
                        this->sendFeedbackToken(
                            this->item_.feedback_not_interested_token,
                            newpipe::ui("Video rimosso dai consigliati"));
                        break;
                    case 3:
                        this->sendFeedbackToken(
                            this->item_.feedback_dont_recommend_token,
                            newpipe::ui("Canale nascosto dai consigliati"));
                        break;
                }
            });
        });
    brls::Application::pushActivity(new brls::Activity(menu));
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

void StreamDetailActivity::toggleLike() {
    const std::string video_id = this->resolvedVideoId();
    if (video_id.empty()) {
        brls::Application::notify(newpipe::ui("ID video non disponibile"));
        return;
    }
    const bool next_liked = !this->liked_;
    this->setSpinnerBusy(true);
    newpipe::ui_job(
        this->like_life_,
        [video_id, next_liked]() {
            newpipe::YouTubeCatalogService service;
            std::string err;
            const bool ok = service.set_video_like(video_id, next_liked, &err);
            return std::make_pair(ok, err);
        },
        [this, next_liked](auto result, const std::string& exception) {
            this->setSpinnerBusy(false);
            const std::string err = exception.empty() ? result.second : exception;
            if (!result.first) {
                brls::Application::notify(
                    err.empty() ? newpipe::ui("Azione account non riuscita") : err);
                return;
            }
            this->liked_ = next_liked;
            this->updateAccountActionButtons();
            brls::Application::notify(
                next_liked ? newpipe::ui("Mi piace aggiunto") : newpipe::ui("Mi piace rimosso"));
        });
}

void StreamDetailActivity::toggleSubscribe() {
    const std::string channel_id = this->resolvedChannelId();
    if (channel_id.empty()) {
        brls::Application::notify(newpipe::ui("ID canale non disponibile"));
        return;
    }
    const bool next_sub = !this->subscribed_;
    this->setSpinnerBusy(true);
    newpipe::ui_job(
        this->subscribe_life_,
        [channel_id, next_sub]() {
            newpipe::YouTubeCatalogService service;
            std::string err;
            const bool ok = service.set_channel_subscribed(channel_id, next_sub, &err);
            return std::make_pair(ok, err);
        },
        [this, next_sub](auto result, const std::string& exception) {
            this->setSpinnerBusy(false);
            const std::string err = exception.empty() ? result.second : exception;
            if (!result.first) {
                brls::Application::notify(
                    err.empty() ? newpipe::ui("Azione account non riuscita") : err);
                return;
            }
            this->subscribed_ = next_sub;
            this->updateAccountActionButtons();
            brls::Application::notify(
                next_sub ? newpipe::ui("Iscritto al canale") : newpipe::ui("Iscrizione rimossa"));
        });
}

void StreamDetailActivity::addToWatchLater() {
    const std::string video_id = this->resolvedVideoId();
    if (video_id.empty()) {
        brls::Application::notify(newpipe::ui("ID video non disponibile"));
        return;
    }
    this->setSpinnerBusy(true);
    newpipe::ui_job(
        this->watch_later_life_,
        [video_id]() {
            newpipe::YouTubeCatalogService service;
            std::string err;
            const bool ok = service.add_to_watch_later(video_id, &err);
            return std::make_pair(ok, err);
        },
        [this](auto result, const std::string& exception) {
            this->setSpinnerBusy(false);
            const std::string err = exception.empty() ? result.second : exception;
            if (!result.first) {
                brls::Application::notify(
                    err.empty() ? newpipe::ui("Azione account non riuscita") : err);
                return;
            }
            this->watchLaterAdded_ = true;
            this->updateAccountActionButtons();
            brls::Application::notify(newpipe::ui("Aggiunto a Guarda più tardi"));
        });
}

void StreamDetailActivity::sendFeedbackToken(
    const std::string& token,
    const std::string& success_msg) {
    if (token.empty()) {
        return;
    }
    this->setSpinnerBusy(true);
    newpipe::ui_job(
        this->action_life_,
        [token]() {
            newpipe::YouTubeCatalogService service;
            std::string err;
            const bool ok = service.send_feedback(token, &err);
            return std::make_pair(ok, err);
        },
        [this, success_msg](auto result, const std::string& exception) {
            this->setSpinnerBusy(false);
            const std::string err = exception.empty() ? result.second : exception;
            if (!result.first) {
                brls::Application::notify(
                    err.empty() ? newpipe::ui("Azione account non riuscita") : err);
                return;
            }
            brls::Application::notify(success_msg);
        });
}

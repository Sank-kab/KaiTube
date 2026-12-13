// SPDX-License-Identifier: GPL-3.0-or-later
#include "newpipe/ui_text.hpp"
#include "tab/subscriptions_tab.hpp"
#include "activity/google_login.hpp"

#include <unordered_set>

#include "activity/stream_detail_activity.hpp"
#include "newpipe/auth_store.hpp"
#include "newpipe/i18n.hpp"
#include "newpipe/library_store.hpp"
#include "newpipe/log.hpp"
#include "newpipe/playback_helper.hpp"
#include "newpipe/runtime.hpp"
#include "view/stream_card.hpp"
#include "view/tab_focus.hpp"

namespace {
constexpr size_t kGridColumns = 3;
std::vector<newpipe::StreamItem> cached_items;
std::string cached_continuation;
std::string cached_feed_title;
uint64_t cached_epoch = 0;
}

SubscriptionsTab::SubscriptionsTab() : service_() {
  this->inflateFromXMLRes("xml/tabs/subscriptions.xml");
  newpipe::log_line("subscriptions: construct");
  brls::delay(50, [this, life = life_]() {
    if (life->alive)
      interactionReady_.store(true);
  });

  this->refresh(false);
}

void SubscriptionsTab::onCreate() {
  // Mirrored on the sidebar item: while signed out this tab has no focusable
  // child, so a content-only action could never be triggered.
  this->registerTabAction(newpipe::tr("common/refresh"),
                          brls::ControllerButton::BUTTON_X,
                          [this](brls::View *) {
                            this->refresh(true);
                            return true;
                          });
  this->registerTabAction(newpipe::tr("subscriptions/session_action"),
                          brls::ControllerButton::BUTTON_RB,
                          [this](brls::View *) {
                            this->openSessionDialog();
                            return true;
                          });
}

bool SubscriptionsTab::allowInitialInput() const {
  return interactionReady_.load();
}

void SubscriptionsTab::refresh(bool forceRefresh) {
  const uint64_t current_epoch = newpipe::ui_cache_epoch.load();
  if (forceRefresh) {
    newpipe::restore_video_focus = false;
    cached_items.clear();
    cached_continuation.clear();
    newpipe::log_line("subscriptions: explicit refresh, requesting fresh feed");
  }
  if (!forceRefresh && newpipe::restore_video_focus && !newpipe::restore_activity &&
      newpipe::ui_tab == 2 && cached_epoch == current_epoch && !cached_items.empty()) {
    items_ = cached_items;
    continuationToken_ = cached_continuation;
    feedTitle_ = cached_feed_title;
    loadingMore_ = false;
    interactionReady_ = true;
    if (this->statusLabel && !feedTitle_.empty()) {
      this->statusLabel->setText(
          newpipe::tr("common/count_with_title", feedTitle_, this->items_.size()));
    }
    buildGrid();
    if (spinner)
      spinner->setVisibility(brls::Visibility::GONE);
    return;
  }
  loadingMore_ = false;
  continuationToken_.clear();
  newpipe::logf("subscriptions: refresh force=%d", forceRefresh ? 1 : 0);
  if (this->spinner) {
    this->spinner->setVisibility(brls::Visibility::VISIBLE);
  }

  std::string auth_error;
  if (!this->service_.load_auth_session(&auth_error)) {
    if (this->statusLabel) {
      this->statusLabel->setText(
          auth_error.empty() ? newpipe::tr("subscriptions/session_load_failed")
                             : auth_error);
    }
    if (this->bodyLabel) {
      this->bodyLabel->setText(
          newpipe::tr("subscriptions/session_load_failed_body"));
    }
    this->clearGrid();
    if (this->spinner) {
      this->spinner->setVisibility(brls::Visibility::GONE);
    }
    return;
  }

  if (!this->service_.has_auth_session()) {
    this->showSignedOutState();
    if (this->spinner) {
      this->spinner->setVisibility(brls::Visibility::GONE);
    }
    return;
  }

  newpipe::ui_job(
      life_,
      [forceRefresh]() {
        newpipe::YouTubeCatalogService service;
        auto feed = service.get_subscriptions_feed(forceRefresh);
        return std::make_pair(std::move(feed), service.error_message());
      },
      [this, current_epoch](auto result, const std::string &exception) {
        const auto &feed = result.first;
        const std::string request_error =
            exception.empty() ? result.second : exception;
        if (!feed.has_value()) {
          if (this->statusLabel) {
            this->statusLabel->setText(
                request_error.empty()
                    ? newpipe::tr("subscriptions/feed_load_failed")
                    : request_error);
          }
          const auto session = this->service_.auth_session();
          if (this->bodyLabel) {
            std::string body =
                newpipe::tr("subscriptions/feed_load_failed_body");
            if (!session.source_path.empty()) {
              body += "\n\n" + newpipe::tr("subscriptions/current_source",
                                           session.source_path);
            }
            this->bodyLabel->setText(body);
          }
          this->clearGrid();
          if (this->spinner) {
            this->spinner->setVisibility(brls::Visibility::GONE);
          }
          return;
        }

        this->items_ = feed->items;
        this->continuationToken_ = feed->continuation_token;
        this->feedTitle_ = feed->kiosk.title;
        cached_items = this->items_;
        cached_continuation = this->continuationToken_;
        cached_feed_title = this->feedTitle_;
        cached_epoch = current_epoch;
        this->buildGrid();

        if (this->statusLabel) {
          this->statusLabel->setText(newpipe::tr("common/count_with_title",
                                                 feed->kiosk.title,
                                                 this->items_.size()));
        }
        if (this->bodyLabel) {
          const auto session = newpipe::AuthStore::instance().session();
          std::string session_name;
          if (!session.display_name.empty()) {
            session_name = session.display_name;
          } else if (newpipe::AuthStore::instance().is_tv_oauth()) {
            session_name = newpipe::ui("YouTube TV");
          } else if (!session.source_label.empty()) {
            session_name = session.source_label;
          } else if (!session.source_path.empty()) {
            session_name = session.source_path;
          } else {
            session_name = newpipe::tr("settings/session/saved");
          }
          std::string body =
              newpipe::tr("subscriptions/session_prefix", session_name);
          body += "\n" + newpipe::tr("subscriptions/controls");
          this->bodyLabel->setText(body);
        }
        if (this->spinner) {
          this->spinner->setVisibility(brls::Visibility::GONE);
        }
      });
}

void SubscriptionsTab::loadMore() {
  if (loadingMore_ || continuationToken_.empty()) {
    return;
  }
  loadingMore_ = true;
  if (this->spinner) {
    this->spinner->setVisibility(brls::Visibility::VISIBLE);
  }
  const std::string token = continuationToken_;
  const uint64_t current_epoch = newpipe::ui_cache_epoch.load();
  loadMoreState_.set_loading(newpipe::ui("Caricamento..."));

  newpipe::ui_job(
      life_,
      [token]() {
        newpipe::YouTubeCatalogService service;
        auto feed = service.fetch_browse_continuation(token, true);
        return std::make_pair(std::move(feed), service.error_message());
      },
      [this, token, current_epoch](auto result, const std::string &exception) {
        loadingMore_ = false;
        if (this->spinner) {
          this->spinner->setVisibility(brls::Visibility::GONE);
        }
        const auto &feed = result.first;
        const std::string err = exception.empty() ? result.second : exception;
        if (!feed.has_value() || feed->items.empty()) {
          continuationToken_.clear();
          cached_continuation.clear();
          newpipe::remove_load_more_row(this, this->gridBox, loadMoreState_);
          newpipe::wire_grid_navigation(this->gridBox);
          if (!err.empty()) {
            brls::Application::notify(err);
          }
          return;
        }

        const size_t oldCount = items_.size();
        std::unordered_set<std::string> seen;
        seen.reserve(items_.size() + feed->items.size());
        for (const auto &existing : items_) {
          seen.insert(existing.url);
        }
        for (const auto &item : feed->items) {
          if (seen.insert(item.url).second) {
            items_.push_back(item);
          }
        }
        const bool addedAny = items_.size() > oldCount;
        continuationToken_ =
            (!addedAny && feed->continuation_token == token) ? std::string() : feed->continuation_token;
        cached_items = items_;
        cached_continuation = continuationToken_;
        cached_epoch = current_epoch;

        const bool hadLoadMoreFocus =
            newpipe::remove_load_more_row(this, this->gridBox, loadMoreState_);
        brls::View *firstNewCard = newpipe::append_grid_cards(
            this->gridBox, kGridColumns, oldCount, items_.size(),
            [this](size_t idx) { return this->createCard(idx); });
        if (!continuationToken_.empty()) {
          newpipe::append_load_more_row(
              this->gridBox, loadMoreState_, newpipe::ui("Carica altri"), false,
              [this]() { this->loadMore(); });
        }
        newpipe::wire_grid_navigation(this->gridBox);
        if (hadLoadMoreFocus && firstNewCard) {
          brls::Application::giveFocus(firstNewCard);
        }
        if (this->statusLabel) {
          this->statusLabel->setText(newpipe::tr(
              "common/count_with_title",
              feedTitle_.empty() ? newpipe::tr("app/subscriptions") : feedTitle_,
              this->items_.size()));
        }
      });
}

brls::View* SubscriptionsTab::createCard(size_t idx) {
  auto *card = new StreamCard();
  card->setData(this->items_[idx]);
  card->registerClickAction([this, idx](brls::View *) {
    this->playStream(idx);
    return true;
  });
  card->registerAction(newpipe::tr("common/info"),
                       brls::ControllerButton::BUTTON_Y,
                       [this, idx](brls::View *) {
                         this->openStream(this->items_[idx]);
                         return true;
                       });
  card->addGestureRecognizer(new brls::TapGestureRecognizer(card));
  return card;
}

void SubscriptionsTab::buildGrid() {
  if (!this->gridBox) {
    return;
  }

  newpipe::release_grid_focus(this, this->gridBox);
  loadMoreState_.clear();
  this->gridBox->clearViews();
  newpipe::append_grid_cards(
      this->gridBox, kGridColumns, 0, this->items_.size(),
      [this](size_t idx) { return this->createCard(idx); });
  if (!continuationToken_.empty()) {
    newpipe::append_load_more_row(
        this->gridBox,
        loadMoreState_,
        loadingMore_ ? newpipe::ui("Caricamento...") : newpipe::ui("Carica altri"),
        loadingMore_,
        [this]() { this->loadMore(); });
  }
  newpipe::wire_grid_navigation(gridBox);
  if (newpipe::restore_video_focus && !newpipe::restore_activity && newpipe::ui_tab == 2) {
    for (auto *rowView : gridBox->getChildren()) {
      auto *row = dynamic_cast<brls::Box *>(rowView);
      if (!row)
        continue;
      for (auto *cardView : row->getChildren()) {
        auto *card = dynamic_cast<StreamCard *>(cardView);
        if (card && card->video_url_ == newpipe::focused_video) {
          newpipe::restore_video_focus = false;
          brls::delay(16, [this, life = life_, generation = life_->generation.load(), card] {
            if (life->alive && life->generation == generation)
              brls::Application::giveFocus(card);
          });
          return;
        }
      }
    }
  }
}

void SubscriptionsTab::clearGrid() {
  this->items_.clear();
  this->continuationToken_.clear();
  loadMoreState_.clear();
  if (this->gridBox) {
    newpipe::release_grid_focus(this, this->gridBox);
    this->gridBox->clearViews();
  }
}

void SubscriptionsTab::showSignedOutState() {
  ++life_->generation;
  this->clearGrid();
  if (this->statusLabel) {
    this->statusLabel->setText(newpipe::tr("subscriptions/signed_out_title"));
  }
  if (this->bodyLabel) {
    const std::string body =
        newpipe::ui("Accedi a YouTube con QR/codice (o importa i cookie dalla SD) per vedere i nuovi video delle tue iscrizioni. Premi R per accedere.");
    this->bodyLabel->setText(body);
  }
}

void SubscriptionsTab::openSessionDialog() {
  show_google_login(false, []() {
    newpipe::ui_tab = 2;
  });
}

void SubscriptionsTab::playStream(size_t index) {
  if (!allowInitialInput() || index >= this->items_.size()) {
    return;
  }
  const auto &item = this->items_[index];
  newpipe::logf("subscriptions: playStream url=%s", item.url.c_str());
  const std::optional<newpipe::StreamDetail> detail;
  const auto request = newpipe::build_playback_request(item, detail);
  if (!request.has_value()) {
    this->openStream(item);
    return;
  }

  std::string ignored_error;
  newpipe::LibraryStore::instance().add_history(
      detail.has_value() ? detail->item : item, &ignored_error);
  newpipe::restore_activity = {};
  newpipe::set_autoplay_queue(this->items_, index + 1);
  newpipe::request_playback(*request);
}

void SubscriptionsTab::openStream(const newpipe::StreamItem &item) {
  if (!allowInitialInput()) {
    return;
  }
  brls::Application::pushActivity(new StreamDetailActivity(item));
}

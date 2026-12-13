// SPDX-License-Identifier: GPL-3.0-or-later
#include "tab/home_tab.hpp"

#include <algorithm>
#include <unordered_set>

#include "activity/stream_detail_activity.hpp"
#include "newpipe/auth_store.hpp"
#include "newpipe/i18n.hpp"
#include "newpipe/library_store.hpp"
#include "newpipe/log.hpp"
#include "newpipe/playback_helper.hpp"
#include "newpipe/runtime.hpp"
#include "newpipe/settings_store.hpp"
#include "newpipe/ui_text.hpp"
#include "view/stream_card.hpp"
#include "view/tab_focus.hpp"

namespace {
constexpr size_t kGridColumns = 3;
std::vector<newpipe::StreamItem> cached_items;
std::string cached_continuation;
std::string cached_feed_title;
size_t cached_kiosk_index = 0;
uint64_t cached_epoch = 0;
}

HomeTab::HomeTab() : service_() {
  this->inflateFromXMLRes("xml/tabs/home.xml");
  newpipe::log_line("home: construct");

  kiosks_ = service_.list_kiosks();
  newpipe::logf("home: kiosks=%zu", kiosks_.size());
  kioskIndex_ = 0;

  updateSourceLabel();
  if (statusLabel) {
    statusLabel->setText(newpipe::tr("home/preparing"));
  }
  brls::delay(50, [this, life = life_]() {
    if (!life->alive)
      return;
    interactionReady_.store(true);
    newpipe::log_line("home: interaction ready");
  });
  loadHome(false);
}

void HomeTab::onCreate() {
  // Tab actions are mirrored on the sidebar item so they stay usable while the
  // sidebar holds focus, and when the feed is empty and nothing here is
  // focusable.
  this->registerTabAction(newpipe::tr("common/refresh"),
                          brls::ControllerButton::BUTTON_X,
                          [this](brls::View *) {
                            loadHome(true);
                            return true;
                          });
  this->registerTabAction(newpipe::tr("home/category_action"),
                          brls::ControllerButton::BUTTON_Y,
                          [this](brls::View *) {
                            cycleKiosk();
                            return true;
                          });
}

void HomeTab::updateSourceLabel() {
  if (!sourceLabel || kiosks_.empty()) {
    return;
  }
  const auto& kiosk = kiosks_[kioskIndex_ % kiosks_.size()];
  if (kiosk.id == "recommended") {
    if (newpipe::AuthStore::instance().has_session()) {
      sourceLabel->setText(newpipe::ui("Per te"));
      return;
    }
    sourceLabel->setText(newpipe::tr("settings/home_kiosk/options/recommended"));
    return;
  }
  const std::string option_key = "settings/home_kiosk/options/" + kiosk.id;
  const std::string translated = newpipe::tr(option_key);
  if (!translated.empty() && translated != option_key) {
    sourceLabel->setText(translated);
  } else {
    sourceLabel->setText(kiosk.title);
  }
}

void HomeTab::updateStatusCount(const std::string& feedTitle, const std::string& kioskId) {
  if (!statusLabel) {
    return;
  }
  std::string title = feedTitle;
  const std::string option_key = "settings/home_kiosk/options/" + kioskId;
  const std::string translated = newpipe::tr(option_key);
  if (kioskId == "recommended") {
    const bool generic_recommended =
        title.empty() || title == "Recommended" || title == "Public recommended" ||
        title == "Consigliati pubblici" || title == "Consigliati" || title == "Home" ||
        title == newpipe::ui("Recommended");
    if (generic_recommended) {
      title = newpipe::AuthStore::instance().has_session()
                  ? newpipe::ui("Per te")
                  : newpipe::tr("settings/home_kiosk/options/recommended");
    }
  } else if (!translated.empty() && translated != option_key) {
    title = translated;
  }
  statusLabel->setText(newpipe::tr("common/count_with_title", title, items_.size()));
}

void HomeTab::loadHome(bool forceRefresh) {
  const uint64_t current_epoch = newpipe::ui_cache_epoch.load();
  if (forceRefresh) {
    newpipe::restore_video_focus = false;
    cached_items.clear();
    cached_continuation.clear();
    newpipe::log_line("home: explicit refresh, requesting fresh feed");
  }
  if (!forceRefresh && newpipe::restore_video_focus && newpipe::ui_tab == 0 &&
      cached_epoch == current_epoch && !cached_items.empty()) {
    items_ = cached_items;
    continuationToken_ = cached_continuation;
    activeFeedTitle_ = cached_feed_title;
    if (!kiosks_.empty()) {
      kioskIndex_ = cached_kiosk_index % kiosks_.size();
    }
    initialLoadCompleted_ = true;
    loadingMore_ = false;
    interactionReady_ = true;
    updateSourceLabel();
    if (!kiosks_.empty()) {
      updateStatusCount(activeFeedTitle_, kiosks_[kioskIndex_].id);
    }
    buildGrid();
    if (spinner)
      spinner->setVisibility(brls::Visibility::GONE);
    return;
  }
  updateSourceLabel();
  loadingMore_ = false;
  continuationToken_.clear();
  newpipe::logf("home: loadHome index=%zu force=%d", kioskIndex_, forceRefresh ? 1 : 0);
  if (!initialLoadCompleted_) {
    initialLoadAttempts_++;
  }
  if (spinner) {
    spinner->setVisibility(brls::Visibility::VISIBLE);
  }

  if (!service_.is_loaded()) {
    if (statusLabel) {
      statusLabel->setText(
          newpipe::tr("common/service_init_failed", service_.error_message()));
    }
    if (spinner) {
      spinner->setVisibility(brls::Visibility::GONE);
    }
    return;
  }

  if (kiosks_.empty()) {
    if (statusLabel) {
      statusLabel->setText(newpipe::tr("home/no_kiosk"));
    }
    if (spinner) {
      spinner->setVisibility(brls::Visibility::GONE);
    }
    return;
  }

  kioskIndex_ %= kiosks_.size();
  const std::string kiosk = kiosks_[kioskIndex_].id;
  newpipe::ui_job(
      life_,
      [kiosk, forceRefresh]() {
        newpipe::YouTubeCatalogService service;
        auto feed = service.get_home_feed(kiosk, forceRefresh);
        return std::make_pair(std::move(feed), service.error_message());
      },
      [this, current_epoch](auto result, const std::string &exception) {
        const auto &feed = result.first;
        const std::string request_error =
            exception.empty() ? result.second : exception;
        if (!feed.has_value()) {
          if (statusLabel) {
            if (request_error.empty()) {
              statusLabel->setText(newpipe::tr("home/load_failed"));
            } else {
              statusLabel->setText(request_error);
            }
          }
          if (spinner) {
            spinner->setVisibility(brls::Visibility::GONE);
          }
          if (!initialLoadCompleted_ && items_.empty() &&
              initialLoadAttempts_ < 4) {
            if (statusLabel) {
              statusLabel->setText(newpipe::tr("home/preparing"));
            }
            newpipe::logf("home: auto retry attempt=%d", initialLoadAttempts_);
            scheduleLoadHome(350);
          }
          return;
        }

        initialLoadCompleted_ = true;
        items_ = feed->items;
        continuationToken_ = feed->continuation_token;
        activeFeedTitle_ = feed->kiosk.title;
        cached_items = items_;
        cached_continuation = continuationToken_;
        cached_feed_title = activeFeedTitle_;
        cached_kiosk_index = kioskIndex_;
        cached_epoch = current_epoch;
        newpipe::logf("home: feed=%s items=%zu cont=%d", feed->kiosk.id.c_str(),
                      items_.size(), continuationToken_.empty() ? 0 : 1);
        updateSourceLabel();
        buildGrid();
        updateStatusCount(feed->kiosk.title, feed->kiosk.id);
        if (spinner) {
          spinner->setVisibility(brls::Visibility::GONE);
        }
      });
}

void HomeTab::loadMore() {
  if (loadingMore_ || continuationToken_.empty() || kiosks_.empty()) {
    return;
  }
  loadingMore_ = true;
  if (spinner) {
    spinner->setVisibility(brls::Visibility::VISIBLE);
  }
  const std::string token = continuationToken_;
  const std::string kiosk = kiosks_[kioskIndex_ % kiosks_.size()].id;
  const uint64_t current_epoch = newpipe::ui_cache_epoch.load();
  loadMoreState_.set_loading(newpipe::ui("Caricamento..."));

  newpipe::ui_job(
      life_,
      [token, kiosk]() {
        newpipe::YouTubeCatalogService service;
        const bool authenticated = (kiosk == "recommended") && service.has_auth_session();
        auto feed = service.fetch_browse_continuation(token, authenticated);
        return std::make_pair(std::move(feed), service.error_message());
      },
      [this, token, kiosk, current_epoch](auto result, const std::string &exception) {
        loadingMore_ = false;
        if (spinner) {
          spinner->setVisibility(brls::Visibility::GONE);
        }
        const auto &feed = result.first;
        const std::string err = exception.empty() ? result.second : exception;
        if (!feed.has_value() || feed->items.empty()) {
          continuationToken_.clear();
          cached_continuation.clear();
          newpipe::remove_load_more_row(this, gridBox, loadMoreState_);
          newpipe::wire_grid_navigation(gridBox);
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
            newpipe::remove_load_more_row(this, gridBox, loadMoreState_);
        brls::View *firstNewCard = newpipe::append_grid_cards(
            gridBox, kGridColumns, oldCount, items_.size(),
            [this](size_t idx) { return createCard(idx); });
        if (!continuationToken_.empty()) {
          newpipe::append_load_more_row(
              gridBox, loadMoreState_, newpipe::ui("Carica altri"), false,
              [this]() { loadMore(); });
        }
        newpipe::wire_grid_navigation(gridBox);
        if (hadLoadMoreFocus && firstNewCard) {
          brls::Application::giveFocus(firstNewCard);
        }
        updateStatusCount(activeFeedTitle_, kiosk);
      });
}

void HomeTab::scheduleLoadHome(long delay_ms) {
  brls::delay(delay_ms, [this, life = life_]() {
    if (life->alive)
      loadHome();
  });
}

brls::View* HomeTab::createCard(size_t idx) {
  auto *card = new StreamCard();
  card->setData(items_[idx]);
  card->registerClickAction([this, idx](brls::View *) {
    playStream(idx);
    return true;
  });
  card->registerAction(newpipe::tr("common/info"),
                       brls::ControllerButton::BUTTON_Y,
                       [this, idx](brls::View *) {
                         openStream(items_[idx]);
                         return true;
                       });
  if (newpipe::AuthStore::instance().has_session() &&
      (!items_[idx].feedback_not_interested_token.empty() ||
       !items_[idx].feedback_dont_recommend_token.empty())) {
    card->registerAction(newpipe::ui("Opzioni"),
                         brls::ControllerButton::BUTTON_RB,
                         [this, idx](brls::View *) {
                           openCardFeedbackMenu(idx);
                           return true;
                         });
  }
  card->addGestureRecognizer(new brls::TapGestureRecognizer(card));
  return card;
}

void HomeTab::openCardFeedbackMenu(size_t idx) {
  if (!allowInitialInput() || idx >= items_.size()) {
    return;
  }
  const auto &item = items_[idx];
  std::vector<std::string> options;
  std::vector<int> actions;
  if (!item.feedback_not_interested_token.empty()) {
    options.push_back(newpipe::ui("Non mi interessa"));
    actions.push_back(0);
  }
  if (!item.feedback_dont_recommend_token.empty()) {
    options.push_back(newpipe::ui("Non consigliare canale"));
    actions.push_back(1);
  }
  if (options.empty()) {
    return;
  }

  auto *menu = new brls::Dropdown(
      newpipe::ui("Opzioni"),
      options,
      [](int) {},
      0,
      [this, life = life_, idx, actions](int choice) {
        if (!life->alive || choice < 0 || choice >= static_cast<int>(actions.size())) {
          return;
        }
        const bool hideChannel = (actions[static_cast<size_t>(choice)] == 1);
        brls::sync([this, life, idx, hideChannel]() {
          if (!life->alive) return;
          sendCardFeedback(idx, hideChannel);
        });
      });
  brls::Application::pushActivity(new brls::Activity(menu));
}

void HomeTab::sendCardFeedback(size_t idx, bool hideChannel) {
  if (idx >= items_.size()) {
    return;
  }
  const auto item = items_[idx];
  const std::string token = hideChannel
                                ? item.feedback_dont_recommend_token
                                : item.feedback_not_interested_token;
  if (token.empty()) {
    return;
  }

  // Immediately remove the video (or channel) from the current feed for instant feedback.
  if (hideChannel && !item.channel_id.empty()) {
    items_.erase(
        std::remove_if(items_.begin(), items_.end(), [&](const newpipe::StreamItem &x) {
          return x.url == item.url || (!x.channel_id.empty() && x.channel_id == item.channel_id);
        }),
        items_.end());
  } else {
    items_.erase(
        std::remove_if(items_.begin(), items_.end(), [&](const newpipe::StreamItem &x) {
          return x.url == item.url;
        }),
        items_.end());
  }
  cached_items = items_;
  buildGrid();
  if (!kiosks_.empty()) {
    updateStatusCount(activeFeedTitle_, kiosks_[kioskIndex_ % kiosks_.size()].id);
  }

  const std::string ok_msg = hideChannel
                                 ? newpipe::ui("Canale nascosto dai consigliati")
                                 : newpipe::ui("Video rimosso dai consigliati");
  newpipe::ui_job(
      life_,
      [token]() {
        newpipe::YouTubeCatalogService service;
        std::string err;
        const bool ok = service.send_feedback(token, &err);
        return std::make_pair(ok, err);
      },
      [ok_msg](auto result, const std::string &exception) {
        const std::string err = exception.empty() ? result.second : exception;
        if (!result.first) {
          brls::Application::notify(
              err.empty() ? newpipe::ui("Azione account non riuscita") : err);
          return;
        }
        brls::Application::notify(ok_msg);
      });
}

void HomeTab::buildGrid() {
  if (!gridBox) {
    newpipe::log_line("home: buildGrid gridBox missing");
    return;
  }

  newpipe::logf("home: buildGrid items=%zu", items_.size());
  newpipe::release_grid_focus(this, gridBox);
  loadMoreState_.clear();
  gridBox->clearViews();
  newpipe::append_grid_cards(
      gridBox, kGridColumns, 0, items_.size(),
      [this](size_t idx) { return createCard(idx); });
  if (!continuationToken_.empty()) {
    newpipe::append_load_more_row(
        gridBox,
        loadMoreState_,
        loadingMore_ ? newpipe::ui("Caricamento...") : newpipe::ui("Carica altri"),
        loadingMore_,
        [this]() { loadMore(); });
  }
  newpipe::wire_grid_navigation(gridBox);
  if (newpipe::restore_video_focus && !newpipe::restore_activity && newpipe::ui_tab == 0) {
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

void HomeTab::cycleKiosk() {
  if (!allowInitialInput()) {
    return;
  }
  if (kiosks_.empty()) {
    return;
  }

  kioskIndex_ = (kioskIndex_ + 1) % kiosks_.size();
  newpipe::logf("home: cycleKiosk newIndex=%zu id=%s", kioskIndex_,
                kiosks_[kioskIndex_].id.c_str());
  loadHome(true);
}

bool HomeTab::allowInitialInput() const {
  if (interactionReady_.load()) {
    return true;
  }

  newpipe::log_line("home: ignored startup input");
  return false;
}

void HomeTab::playStream(size_t index) {
  if (!allowInitialInput() || index >= items_.size()) {
    return;
  }
  const auto &item = items_[index];
  newpipe::logf("home: playStream url=%s", item.url.c_str());
  const std::optional<newpipe::StreamDetail> detail;
  const auto request = newpipe::build_playback_request(item, detail);
  if (!request.has_value()) {
    openStream(item);
    return;
  }

  std::string ignored_error;
  newpipe::LibraryStore::instance().add_history(
      detail.has_value() ? detail->item : item, &ignored_error);
  newpipe::logf("home: queue playback url=%s", request->url.c_str());
  newpipe::restore_activity = {};
  newpipe::set_autoplay_queue(items_, index + 1);
  newpipe::request_playback(*request);
}

void HomeTab::openStream(const newpipe::StreamItem &item) {
  if (!allowInitialInput()) {
    return;
  }
  newpipe::logf("home: openStream url=%s", item.url.c_str());
  brls::Application::pushActivity(new StreamDetailActivity(item));
}

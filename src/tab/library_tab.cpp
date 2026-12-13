// SPDX-License-Identifier: GPL-3.0-or-later
#include "newpipe/auth_store.hpp"
#include "newpipe/ui_text.hpp"
#include "tab/library_tab.hpp"

#include <unordered_set>

#include "activity/stream_detail_activity.hpp"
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
std::string cached_title;
std::string cached_playlist_id;
std::string cached_playlist_title;
LibraryTab::Section cached_section = LibraryTab::Section::LocalHistory;
uint64_t cached_epoch = 0;
}

LibraryTab::LibraryTab() : service_() {
  this->inflateFromXMLRes("xml/tabs/library.xml");
  brls::delay(50, [this, life = life_]() {
    if (life->alive)
      interactionReady_.store(true);
  });

  // Kept on the content only: clearing is destructive and needs no sidebar
  // shortcut, an empty section has nothing to clear anyway.
  this->registerAction(newpipe::tr("library/clear_action"),
                       brls::ControllerButton::BUTTON_RB, [this](brls::View *) {
                         this->clearCurrentSection();
                         return true;
                       });

  this->refresh(false);
}

bool LibraryTab::isAccountSection() const {
  return section_ != Section::LocalHistory && section_ != Section::LocalFavorites;
}

void LibraryTab::loadAccountSection(
    Section section,
    bool forceRefresh,
    std::string playlistId,
    std::string playlistTitle) {
  if (!newpipe::AuthStore::instance().has_session()) {
    brls::Application::notify(
        newpipe::ui("Accedi a YouTube nelle impostazioni account"));
    return;
  }

  const uint64_t current_epoch = newpipe::ui_cache_epoch.load();
  if (forceRefresh) {
    newpipe::restore_video_focus = false;
    cached_items.clear();
    cached_continuation.clear();
  }

  section_ = section;
  activePlaylistId_ = std::move(playlistId);
  activePlaylistTitle_ = std::move(playlistTitle);
  loadingMore_ = false;
  continuationToken_.clear();
  if (spinner)
    spinner->setVisibility(brls::Visibility::VISIBLE);

  const std::string pl_id = activePlaylistId_;
  const std::string pl_title = activePlaylistTitle_;
  newpipe::ui_job(
      life_,
      [section, forceRefresh, pl_id]() {
        newpipe::YouTubeCatalogService service;
        std::optional<newpipe::HomeFeed> feed;
        switch (section) {
          case Section::YouTubeHistory:
            feed = service.experimental_account_feed(true, forceRefresh);
            break;
          case Section::WatchLater:
            feed = service.get_watch_later_feed(forceRefresh);
            break;
          case Section::LikedVideos:
            feed = service.get_liked_videos_feed(forceRefresh);
            break;
          case Section::AccountPlaylist:
            feed = service.get_playlist_feed_by_id(pl_id, forceRefresh);
            break;
          default:
            break;
        }
        return std::make_pair(std::move(feed), service.error_message());
      },
      [this, section, pl_title, current_epoch](auto result, const std::string &error) {
        items_.clear();
        continuationToken_.clear();
        if (result.first) {
          items_ = result.first->items;
          continuationToken_ = result.first->continuation_token;
        }

        std::string fallback_title;
        switch (section) {
          case Section::YouTubeHistory:
            fallback_title = newpipe::ui("Cronologia YouTube");
            break;
          case Section::WatchLater:
            fallback_title = newpipe::ui("Guarda più tardi");
            break;
          case Section::LikedVideos:
            fallback_title = newpipe::ui("Video piaciuti");
            break;
          case Section::AccountPlaylist:
            fallback_title = pl_title.empty() ? newpipe::ui("Playlist") : pl_title;
            break;
          default:
            fallback_title = newpipe::tr("app/library");
            break;
        }

        activeTitle_ = (result.first && !result.first->kiosk.title.empty())
                           ? result.first->kiosk.title
                           : fallback_title;
        cached_items = items_;
        cached_continuation = continuationToken_;
        cached_title = activeTitle_;
        cached_section = section_;
        cached_playlist_id = activePlaylistId_;
        cached_playlist_title = activePlaylistTitle_;
        cached_epoch = current_epoch;

        buildGrid();
        if (spinner)
          spinner->setVisibility(brls::Visibility::GONE);
        if (statusLabel) {
          statusLabel->setText(
              newpipe::tr("common/count_with_title", activeTitle_, items_.size()));
        }
        if (bodyLabel) {
          const std::string err = !error.empty() ? error : result.second;
          if (!err.empty()) {
            bodyLabel->setText(err);
          } else {
            bodyLabel->setText(newpipe::tr("library/controls"));
          }
        }
      });
}

void LibraryTab::openAccountPlaylistsPicker() {
  if (!newpipe::AuthStore::instance().has_session()) {
    brls::Application::notify(
        newpipe::ui("Accedi a YouTube nelle impostazioni account"));
    return;
  }
  if (spinner)
    spinner->setVisibility(brls::Visibility::VISIBLE);

  newpipe::ui_job(
      life_,
      []() {
        newpipe::YouTubeCatalogService service;
        auto playlists = service.get_account_playlists(true);
        return std::make_pair(std::move(playlists), service.error_message());
      },
      [this](auto result, const std::string &exception) {
        if (spinner)
          spinner->setVisibility(brls::Visibility::GONE);
        const auto &playlists = result.first;
        const std::string err = exception.empty() ? result.second : exception;
        if (playlists.empty()) {
          brls::Application::notify(
              err.empty() ? newpipe::ui("Nessuna playlist trovata nell'account") : err);
          return;
        }

        std::vector<std::string> labels;
        labels.reserve(playlists.size());
        for (const auto &pl : playlists) {
          std::string label = newpipe::sanitize_ui_text(pl.title.empty() ? pl.id : pl.title);
          if (!pl.video_count_text.empty()) {
            label += " (" + newpipe::sanitize_ui_text(pl.video_count_text) + ")";
          }
          labels.push_back(std::move(label));
        }
        auto *menu = new brls::Dropdown(
            newpipe::ui("Le tue playlist YouTube"),
            labels,
            [this, life = life_, playlists](int choice) {
              if (!life->alive || choice < 0 ||
                  choice >= static_cast<int>(playlists.size())) {
                return;
              }
              const auto &pl = playlists[static_cast<size_t>(choice)];
              loadAccountSection(Section::AccountPlaylist, true, pl.id, pl.title);
            });
        brls::Application::pushActivity(new brls::Activity(menu));
      });
}

void LibraryTab::loadMore() {
  if (loadingMore_ || continuationToken_.empty() || !isAccountSection()) {
    return;
  }
  loadingMore_ = true;
  if (spinner)
    spinner->setVisibility(brls::Visibility::VISIBLE);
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
        if (spinner)
          spinner->setVisibility(brls::Visibility::GONE);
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
        if (!continuationToken_.empty() && isAccountSection()) {
          newpipe::append_load_more_row(
              this->gridBox, loadMoreState_, newpipe::ui("Carica altri"), false,
              [this]() { this->loadMore(); });
        }
        newpipe::wire_grid_navigation(this->gridBox);
        if (hadLoadMoreFocus && firstNewCard) {
          brls::Application::giveFocus(firstNewCard);
        }
        if (statusLabel) {
          statusLabel->setText(
              newpipe::tr("common/count_with_title", activeTitle_, items_.size()));
        }
      });
}

void LibraryTab::onCreate() {
  this->registerTabAction(
      newpipe::ui("Raccolta"), brls::ControllerButton::BUTTON_Y,
      [this](brls::View *) {
        const bool signed_in = newpipe::AuthStore::instance().has_session();
        std::vector<std::string> options;
        std::vector<int> actions;
        if (signed_in) {
          options.push_back(newpipe::ui("Cronologia YouTube"));
          actions.push_back(0);
          options.push_back(newpipe::ui("Guarda più tardi"));
          actions.push_back(1);
          options.push_back(newpipe::ui("Video piaciuti"));
          actions.push_back(2);
          options.push_back(newpipe::ui("Le tue playlist YouTube"));
          actions.push_back(3);
        } else {
          options.push_back(newpipe::ui("Cronologia YouTube"));
          actions.push_back(0);
        }
        options.push_back(newpipe::ui("Cronologia KaiTube (locale)"));
        actions.push_back(4);
        options.push_back(newpipe::ui("Salvati in KaiTube (locali)"));
        actions.push_back(5);

        auto *menu = new brls::Dropdown(
            newpipe::tr("app/library"), options,
            [](int) {},
            0,
            [this, life = life_, actions](int choice) {
              if (!life->alive || choice < 0 ||
                  choice >= static_cast<int>(actions.size()))
                return;
              const int action = actions[static_cast<size_t>(choice)];
              brls::sync([this, life, action]() {
                if (!life->alive) return;
                switch (action) {
                  case 0:
                    loadAccountSection(Section::YouTubeHistory, true);
                    break;
                  case 1:
                    loadAccountSection(Section::WatchLater, true);
                    break;
                  case 2:
                    loadAccountSection(Section::LikedVideos, true);
                    break;
                  case 3:
                    openAccountPlaylistsPicker();
                    break;
                  case 4:
                    section_ = Section::LocalHistory;
                    refresh(true);
                    break;
                  case 5:
                    section_ = Section::LocalFavorites;
                    refresh(true);
                    break;
                }
              });
            });
        brls::Application::pushActivity(new brls::Activity(menu));
        return true;
      });
  // Mirrored on the sidebar item: an empty history/favorites list has no
  // focusable child, so a content-only action could never be triggered.
  this->registerTabAction(newpipe::tr("common/refresh"),
                          brls::ControllerButton::BUTTON_X,
                          [this](brls::View *) {
                            this->refresh(true);
                            return true;
                          });
  this->registerTabAction(newpipe::tr("library/section_action"),
                          brls::ControllerButton::BUTTON_LB,
                          [this](brls::View *) {
                            this->toggleSection();
                            return true;
                          },
                          true);
}

bool LibraryTab::allowInitialInput() const { return interactionReady_.load(); }

void LibraryTab::refresh(bool forceRefresh) {
  const uint64_t current_epoch = newpipe::ui_cache_epoch.load();
  if (forceRefresh) {
    newpipe::restore_video_focus = false;
    cached_items.clear();
    cached_continuation.clear();
  }
  if (!forceRefresh && newpipe::restore_video_focus && !newpipe::restore_activity &&
      newpipe::ui_tab == 3 && cached_epoch == current_epoch && !cached_items.empty()) {
    items_ = cached_items;
    continuationToken_ = cached_continuation;
    activeTitle_ = cached_title;
    section_ = cached_section;
    activePlaylistId_ = cached_playlist_id;
    activePlaylistTitle_ = cached_playlist_title;
    loadingMore_ = false;
    interactionReady_ = true;
    if (statusLabel && !activeTitle_.empty()) {
      statusLabel->setText(
          newpipe::tr("common/count_with_title", activeTitle_, items_.size()));
    }
    buildGrid();
    if (spinner)
      spinner->setVisibility(brls::Visibility::GONE);
    return;
  }
  if (isAccountSection()) {
    loadAccountSection(section_, forceRefresh, activePlaylistId_, activePlaylistTitle_);
    return;
  }

  ++life_->generation;
  loadingMore_ = false;
  continuationToken_.clear();
  if (this->spinner) {
    this->spinner->setVisibility(brls::Visibility::VISIBLE);
  }

  std::string error;
  newpipe::LibraryStore::instance().load(&error);
  const bool showingFavorites = (section_ == Section::LocalFavorites);
  this->items_ = showingFavorites
                     ? newpipe::LibraryStore::instance().favorite_items()
                     : newpipe::LibraryStore::instance().history_items();
  activeTitle_ = showingFavorites
                     ? newpipe::ui("Salvati in KaiTube (locali)")
                     : newpipe::ui("Cronologia KaiTube (locale)");
  cached_items = this->items_;
  cached_continuation.clear();
  cached_title = activeTitle_;
  cached_section = section_;
  cached_epoch = current_epoch;
  this->buildGrid();

  if (this->statusLabel) {
    this->statusLabel->setText(
        newpipe::tr("common/count_with_title", activeTitle_, this->items_.size()));
  }
  if (this->bodyLabel) {
    if (this->items_.empty()) {
      this->bodyLabel->setText(showingFavorites
                                   ? newpipe::tr("library/favorites_empty")
                                   : newpipe::tr("library/history_empty"));
    } else {
      this->bodyLabel->setText(newpipe::tr("library/controls"));
    }
  }
  if (this->spinner) {
    this->spinner->setVisibility(brls::Visibility::GONE);
  }
}

brls::View* LibraryTab::createCard(size_t idx) {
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

void LibraryTab::buildGrid() {
  if (!this->gridBox) {
    return;
  }

  newpipe::release_grid_focus(this, this->gridBox);
  loadMoreState_.clear();
  this->gridBox->clearViews();
  newpipe::append_grid_cards(
      this->gridBox, kGridColumns, 0, this->items_.size(),
      [this](size_t idx) { return this->createCard(idx); });
  if (!continuationToken_.empty() && isAccountSection()) {
    newpipe::append_load_more_row(
        this->gridBox,
        loadMoreState_,
        loadingMore_ ? newpipe::ui("Caricamento...") : newpipe::ui("Carica altri"),
        loadingMore_,
        [this]() { this->loadMore(); });
  }
  newpipe::wire_grid_navigation(gridBox);
  if (newpipe::restore_video_focus && !newpipe::restore_activity && newpipe::ui_tab == 3) {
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

void LibraryTab::toggleSection() {
  if (section_ == Section::LocalHistory) {
    section_ = Section::LocalFavorites;
  } else {
    section_ = Section::LocalHistory;
  }
  this->refresh(true);
}

void LibraryTab::clearCurrentSection() {
  if (isAccountSection()) {
    brls::Application::notify(newpipe::ui("Le sezioni account YouTube sono in sola lettura"));
    return;
  }
  const bool showingFavorites = (section_ == Section::LocalFavorites);
  std::string error;
  const bool ok =
      showingFavorites
          ? newpipe::LibraryStore::instance().clear_favorites(&error)
          : newpipe::LibraryStore::instance().clear_history(&error);
  if (!ok) {
    brls::Application::notify(
        error.empty() ? newpipe::tr("library/clear_failed") : error);
    return;
  }

  brls::Application::notify(showingFavorites
                                ? newpipe::tr("library/favorites_cleared")
                                : newpipe::tr("library/history_cleared"));
  this->refresh(true);
}

void LibraryTab::playStream(size_t index) {
  if (!allowInitialInput() || index >= this->items_.size()) {
    return;
  }
  const auto &item = this->items_[index];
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

void LibraryTab::openStream(const newpipe::StreamItem &item) {
  if (!allowInitialInput()) {
    return;
  }
  brls::Application::pushActivity(new StreamDetailActivity(item));
}

// SPDX-License-Identifier: GPL-3.0-or-later
#include "newpipe/ui_text.hpp"
#include "tab/search_tab.hpp"
#include "newpipe/search_history.hpp"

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
std::string cached_query;
std::string cached_continuation;
newpipe::SearchFilters cached_filters;
uint64_t cached_epoch = 0;

std::string sort_label(const std::string &v) {
  if (v == "upload_date") return newpipe::ui("Data caricamento");
  if (v == "view_count") return newpipe::ui("Visualizzazioni");
  if (v == "rating") return newpipe::ui("Valutazione");
  return newpipe::ui("Rilevanza");
}

std::string date_label(const std::string &v) {
  if (v == "hour") return newpipe::ui("Ultima ora");
  if (v == "today") return newpipe::ui("Oggi");
  if (v == "week") return newpipe::ui("Settimana");
  if (v == "month") return newpipe::ui("Mese");
  if (v == "year") return newpipe::ui("Anno");
  return newpipe::ui("Qualsiasi");
}

std::string duration_label(const std::string &v) {
  if (v == "short") return "< 4 min";
  if (v == "medium") return "4-20 min";
  if (v == "long") return "> 20 min";
  return newpipe::ui("Qualsiasi");
}

std::string type_label(const std::string &v) {
  if (v == "video") return newpipe::ui("Video");
  if (v == "channel") return newpipe::tr("detail/channel_action");
  if (v == "playlist") return newpipe::ui("Playlist");
  if (v == "live") return newpipe::tr("settings/home_kiosk/options/live");
  return newpipe::ui("Tutti");
}

}  // namespace

SearchTab::SearchTab() : service_() {
  this->inflateFromXMLRes("xml/tabs/search.xml");
  newpipe::log_line("search: construct");
  if (statusLabel) {
    statusLabel->setText(newpipe::tr("search/prompt"));
  }
  updateFilterBadge();
  brls::delay(50, [this, life = life_]() {
    if (!life->alive)
      return;
    interactionReady_.store(true);
    newpipe::log_line("search: interaction ready");
  });
}

void SearchTab::onCreate() {
  const uint64_t current_epoch = newpipe::ui_cache_epoch.load();
  if (newpipe::restore_video_focus && !newpipe::restore_activity &&
      newpipe::ui_tab == 1 && cached_epoch == current_epoch && !cached_items.empty()) {
    items_ = cached_items;
    lastQuery_ = cached_query;
    continuationToken_ = cached_continuation;
    filters_ = cached_filters;
    loadingMore_ = false;
    interactionReady_ = true;
    updateFilterBadge();
    buildGrid();
    if (statusLabel)
      statusLabel->setText(
          newpipe::tr("search/results_count", lastQuery_, items_.size()));
  }

  this->registerTabAction(
      newpipe::ui("Recenti"), brls::ControllerButton::BUTTON_Y,
      [this](brls::View *) {
        auto history = newpipe::recent_searches();
        auto labels = history;
        labels.push_back(newpipe::ui("Cancella cronologia ricerche"));
        auto *dropdown = new brls::Dropdown(
            newpipe::ui("Ricerche recenti (solo KaiTube)"), labels,
            [this, life = life_, history](int selected) {
              if (!life->alive || selected < 0)
                return;
              if (selected == static_cast<int>(history.size()))
                std::remove(newpipe::search_history_path().c_str());
              else if (selected < static_cast<int>(history.size()))
                doSearch(history[selected]);
            });
        brls::Application::pushActivity(new brls::Activity(dropdown));
        return true;
      });
  this->registerTabAction(
      newpipe::ui("Suggerimenti"), brls::ControllerButton::BUTTON_LB,
      [this](brls::View *) {
        brls::Application::getImeManager()->openForText(
            [this](const std::string &text) { openSuggestionsPicker(text); },
            newpipe::ui("Suggerimenti di ricerca"),
            newpipe::tr("search/ime_subtitle"),
            80, lastQuery_);
        return true;
      });
  this->registerTabAction(
      newpipe::ui("Filtri"), brls::ControllerButton::BUTTON_RB,
      [this](brls::View *) {
        openFiltersMenu();
        return true;
      });
  // Registered on the sidebar item as well: until a query returns results this
  // tab has no focusable child, so focus can never leave the sidebar and a
  // content-only action would be unreachable.
  this->registerTabAction(
      newpipe::tr("search/action"), brls::ControllerButton::BUTTON_X,
      [this](brls::View *) {
        brls::Application::getImeManager()->openForText(
            [this](const std::string &text) { doSearch(text); },
            newpipe::tr("search/ime_title"), newpipe::tr("search/ime_subtitle"),
            80, lastQuery_);
        return true;
      });
}

void SearchTab::updateFilterBadge() {
  if (!filterPill || !filterLabel) {
    return;
  }
  int active_count = 0;
  if (!filters_.sort_by.empty()) ++active_count;
  if (!filters_.upload_date.empty()) ++active_count;
  if (!filters_.duration.empty()) ++active_count;
  if (!filters_.type.empty()) ++active_count;

  if (active_count == 0) {
    filterPill->setVisibility(brls::Visibility::GONE);
    return;
  }
  filterLabel->setText(newpipe::ui("Filtri") + " (" + std::to_string(active_count) + ")");
  filterPill->setVisibility(brls::Visibility::VISIBLE);
}

void SearchTab::openFiltersMenu() {
  std::vector<std::string> options = {
      newpipe::ui("Ordina per") + ": " + sort_label(filters_.sort_by),
      newpipe::ui("Data") + ": " + date_label(filters_.upload_date),
      newpipe::ui("Durata") + ": " + duration_label(filters_.duration),
      newpipe::ui("Tipo") + ": " + type_label(filters_.type),
  };
  const bool has_active = !filters_.empty();
  if (has_active) {
    options.push_back(newpipe::ui("Reimposta filtri"));
  }

  auto *menu = new brls::Dropdown(
      newpipe::ui("Filtri di ricerca"),
      options,
      [](int) {},
      0,
      [this, life = life_, has_active](int choice) {
        if (!life->alive || choice < 0) {
          return;
        }
        brls::sync([this, life, choice, has_active]() {
          if (!life->alive) return;
          if (has_active && choice == 4) {
            filters_ = {};
            cached_filters = filters_;
            updateFilterBadge();
            if (!lastQuery_.empty()) {
              doSearch(lastQuery_);
            }
            return;
          }
          if (choice >= 0 && choice <= 3) {
            openFilterSubmenu(choice);
          }
        });
      });
  brls::Application::pushActivity(new brls::Activity(menu));
}

void SearchTab::openFilterSubmenu(int category) {
  std::string title;
  std::vector<std::string> labels;
  std::vector<std::string> values;
  int current = 0;

  auto find_idx = [](const std::vector<std::string> &vals, const std::string &cur) {
    for (size_t i = 0; i < vals.size(); ++i) {
      if (vals[i] == cur) return static_cast<int>(i);
    }
    return 0;
  };

  if (category == 0) {
    title = newpipe::ui("Ordina per");
    values = {"", "upload_date", "view_count", "rating"};
    labels = {
        newpipe::ui("Rilevanza"),
        newpipe::ui("Data caricamento"),
        newpipe::ui("Visualizzazioni"),
        newpipe::ui("Valutazione"),
    };
    current = find_idx(values, filters_.sort_by);
  } else if (category == 1) {
    title = newpipe::ui("Data");
    values = {"", "hour", "today", "week", "month", "year"};
    labels = {
        newpipe::ui("Qualsiasi"),
        newpipe::ui("Ultima ora"),
        newpipe::ui("Oggi"),
        newpipe::ui("Settimana"),
        newpipe::ui("Mese"),
        newpipe::ui("Anno"),
    };
    current = find_idx(values, filters_.upload_date);
  } else if (category == 2) {
    title = newpipe::ui("Durata");
    values = {"", "short", "medium", "long"};
    labels = {newpipe::ui("Qualsiasi"), "< 4 min", "4-20 min", "> 20 min"};
    current = find_idx(values, filters_.duration);
  } else {
    title = newpipe::ui("Tipo");
    values = {"", "video", "channel", "playlist", "live"};
    labels = {
        newpipe::ui("Tutti"),
        newpipe::ui("Video"),
        newpipe::tr("detail/channel_action"),
        newpipe::ui("Playlist"),
        newpipe::tr("settings/home_kiosk/options/live"),
    };
    current = find_idx(values, filters_.type);
  }

  auto *submenu = new brls::Dropdown(
      title,
      labels,
      [](int) {},
      current,
      [this, life = life_, category, values](int choice) {
        if (!life->alive || choice < 0 || choice >= static_cast<int>(values.size())) {
          return;
        }
        const std::string chosen = values[static_cast<size_t>(choice)];
        brls::sync([this, life, category, chosen]() {
          if (!life->alive) return;
          if (category == 0) filters_.sort_by = chosen;
          else if (category == 1) filters_.upload_date = chosen;
          else if (category == 2) filters_.duration = chosen;
          else filters_.type = chosen;
          cached_filters = filters_;
          updateFilterBadge();
          if (!lastQuery_.empty()) {
            doSearch(lastQuery_);
          }
        });
      });
  brls::Application::pushActivity(new brls::Activity(submenu));
}

void SearchTab::openSuggestionsPicker(const std::string &prefix) {
  if (prefix.empty()) {
    return;
  }
  if (spinner) {
    spinner->setVisibility(brls::Visibility::VISIBLE);
  }
  newpipe::ui_job(
      life_,
      [prefix]() {
        newpipe::YouTubeCatalogService service;
        return service.get_search_suggestions(prefix);
      },
      [this, prefix](auto suggestions, const std::string &) {
        if (spinner) {
          spinner->setVisibility(brls::Visibility::GONE);
        }
        if (suggestions.empty()) {
          doSearch(prefix);
          return;
        }
        std::vector<std::string> choices;
        choices.reserve(suggestions.size() + 1);
        choices.push_back(prefix);
        for (const auto &s : suggestions) {
          if (!s.empty() && s != prefix) {
            choices.push_back(s);
          }
        }
        auto *dropdown = new brls::Dropdown(
            newpipe::ui("Suggerimenti di ricerca"), choices,
            [this, life = life_, choices](int selected) {
              if (!life->alive || selected < 0 ||
                  selected >= static_cast<int>(choices.size())) {
                return;
              }
              doSearch(choices[static_cast<size_t>(selected)]);
            });
        brls::Application::pushActivity(new brls::Activity(dropdown));
      });
}

void SearchTab::doSearch(const std::string &query) {
  newpipe::restore_video_focus = false;
  lastQuery_ = query;
  cached_query = query;
  cached_filters = filters_;
  continuationToken_.clear();
  cached_continuation.clear();
  loadingMore_ = false;
  newpipe::save_search(query);
  newpipe::logf("search: doSearch query=%s", query.c_str());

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

  if (query.empty()) {
    ++life_->generation;
    items_.clear();
    cached_items.clear();
    if (gridBox) {
      newpipe::release_grid_focus(this, gridBox);
      loadMoreState_.clear();
      gridBox->clearViews();
    }
    if (statusLabel) {
      statusLabel->setText(newpipe::tr("search/prompt"));
    }
    if (spinner) {
      spinner->setVisibility(brls::Visibility::GONE);
    }
    return;
  }

  const uint64_t current_epoch = newpipe::ui_cache_epoch.load();
  const newpipe::SearchFilters active_filters = filters_;
  newpipe::ui_job(
      life_,
      [query, active_filters]() {
        newpipe::YouTubeCatalogService service;
        auto results = active_filters.empty()
                           ? service.search(query)
                           : service.search(query, active_filters);
        return std::make_pair(std::move(results), service.error_message());
      },
      [this, query, current_epoch](auto result, const std::string &exception) {
        const auto &results = result.first;
        const std::string request_error =
            exception.empty() ? result.second : exception;
        items_ = results.items;
        continuationToken_ = results.continuation_token;
        cached_items = items_;
        cached_continuation = continuationToken_;
        cached_epoch = current_epoch;
        newpipe::logf("search: results=%zu cont=%d", items_.size(),
                      continuationToken_.empty() ? 0 : 1);
        buildGrid();

        if (statusLabel) {
          if (items_.empty()) {
            if (request_error.empty()) {
              statusLabel->setText(newpipe::tr("search/no_results", query));
            } else {
              statusLabel->setText(request_error);
            }
          } else {
            statusLabel->setText(
                newpipe::tr("search/results_count", query, items_.size()));
          }
        }
        if (spinner) {
          spinner->setVisibility(brls::Visibility::GONE);
        }
      });
}

void SearchTab::loadMore() {
  if (loadingMore_ || continuationToken_.empty()) {
    return;
  }
  loadingMore_ = true;
  if (spinner) {
    spinner->setVisibility(brls::Visibility::VISIBLE);
  }
  const std::string token = continuationToken_;
  const std::string query = lastQuery_;
  const uint64_t current_epoch = newpipe::ui_cache_epoch.load();
  loadMoreState_.set_loading(newpipe::ui("Caricamento..."));

  newpipe::ui_job(
      life_,
      [token]() {
        newpipe::YouTubeCatalogService service;
        auto results = service.fetch_search_continuation(token);
        return std::make_pair(std::move(results), service.error_message());
      },
      [this, token, query, current_epoch](auto result, const std::string &exception) {
        loadingMore_ = false;
        if (spinner) {
          spinner->setVisibility(brls::Visibility::GONE);
        }
        const auto &results = result.first;
        const std::string err = exception.empty() ? result.second : exception;
        if (results.items.empty()) {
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
        seen.reserve(items_.size() + results.items.size());
        for (const auto &existing : items_) {
          seen.insert(existing.url);
        }
        for (const auto &item : results.items) {
          if (seen.insert(item.url).second) {
            items_.push_back(item);
          }
        }
        const bool addedAny = items_.size() > oldCount;
        continuationToken_ =
            (!addedAny && results.continuation_token == token) ? std::string() : results.continuation_token;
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
        if (statusLabel) {
          statusLabel->setText(
              newpipe::tr("search/results_count", query, items_.size()));
        }
      });
}

brls::View* SearchTab::createCard(size_t idx) {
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
  card->addGestureRecognizer(new brls::TapGestureRecognizer(card));
  return card;
}

void SearchTab::buildGrid() {
  if (!gridBox) {
    newpipe::log_line("search: buildGrid gridBox missing");
    return;
  }

  newpipe::logf("search: buildGrid items=%zu", items_.size());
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
  if (newpipe::restore_video_focus && !newpipe::restore_activity && newpipe::ui_tab == 1) {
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

bool SearchTab::allowInitialInput() const {
  if (interactionReady_.load()) {
    return true;
  }

  newpipe::log_line("search: ignored startup input");
  return false;
}

void SearchTab::playStream(size_t index) {
  if (!allowInitialInput() || index >= items_.size()) {
    return;
  }
  const auto &item = items_[index];
  newpipe::logf("search: playStream url=%s", item.url.c_str());
  const std::optional<newpipe::StreamDetail> detail;
  const auto request = newpipe::build_playback_request(item, detail);
  if (!request.has_value()) {
    openStream(item);
    return;
  }

  std::string ignored_error;
  newpipe::LibraryStore::instance().add_history(
      detail.has_value() ? detail->item : item, &ignored_error);
  newpipe::logf("search: queue playback url=%s", request->url.c_str());
  newpipe::restore_activity = {};
  newpipe::set_autoplay_queue(items_, index + 1);
  newpipe::request_playback(*request);
}

void SearchTab::openStream(const newpipe::StreamItem &item) {
  if (!allowInitialInput()) {
    return;
  }
  newpipe::logf("search: openStream url=%s", item.url.c_str());
  brls::Application::pushActivity(new StreamDetailActivity(item));
}

// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <algorithm>
#include <functional>
#include <string>

#include <borealis.hpp>

#include "view/auto_tab_frame.hpp"

namespace newpipe {
inline std::string focused_video;
inline bool restore_video_focus = false;

struct GridLoadMoreState {
    brls::Box* row = nullptr;
    brls::Button* button = nullptr;

    void clear() {
        row = nullptr;
        button = nullptr;
    }

    void set_loading(const std::string& label) {
        if (button) {
            button->setText(label);
            button->setState(brls::ButtonState::DISABLED);
        }
    }
};

// Call this before clearing a card grid.
//
// borealis clears Application::currentFocus when the focused view is destroyed
// (View::~View focus sanity check), and Application::navigate() bails out while
// there is no focus, so deleting the focused card leaves the whole UI unable to
// move. Handing focus to the scrolling frame does not help: its default focus
// resolves through lastFocusedView back to the very card that is about to be
// deleted, which makes giveFocus() a no-op.
//
// The sidebar item is always focusable and never owned by the grid, so it is a
// safe place to park focus. Giving it focus does not switch tabs: the item is
// already the active one, and AutoSidebarItem::setActive() ignores no-op
// changes.
inline void release_grid_focus(AttachedView* tab, brls::Box* gridBox) {
    if (!gridBox) {
        return;
    }

    for (brls::View* view = brls::Application::getCurrentFocus(); view; view = view->getParent()) {
        if (view != gridBox) {
            continue;
        }

        brls::View* sidebarItem = tab ? tab->getTabBar() : nullptr;
        if (sidebarItem) {
            brls::Application::giveFocus(sidebarItem);
        }
        return;
    }
}

inline void wire_grid_navigation(brls::Box* grid) {
    if (!grid) {
        return;
    }
    const auto& rows = grid->getChildren();
    for (size_t r = 0; r < rows.size(); ++r) {
        auto* row = dynamic_cast<brls::Box*>(rows[r]);
        if (!row) continue;
        const auto& cards = row->getChildren();
        for (size_t c = 0; c < cards.size(); ++c) {
            if (!cards[c] || !cards[c]->isFocusable()) continue;
            if (r > 0) {
                auto* prev = dynamic_cast<brls::Box*>(rows[r - 1]);
                if (prev && !prev->getChildren().empty())
                    cards[c]->setCustomNavigationRoute(
                        brls::FocusDirection::UP,
                        prev->getChildren()[std::min(c, prev->getChildren().size() - 1)]);
            } else if (cards[c]->hasCustomNavigationRouteByPtr(brls::FocusDirection::UP)) {
                cards[c]->setCustomNavigationRoute(
                    brls::FocusDirection::UP, static_cast<brls::View*>(nullptr));
            }
            if (r + 1 < rows.size()) {
                auto* next = dynamic_cast<brls::Box*>(rows[r + 1]);
                if (next && !next->getChildren().empty())
                    cards[c]->setCustomNavigationRoute(
                        brls::FocusDirection::DOWN,
                        next->getChildren()[std::min(c, next->getChildren().size() - 1)]);
            } else if (cards[c]->hasCustomNavigationRouteByPtr(brls::FocusDirection::DOWN)) {
                cards[c]->setCustomNavigationRoute(
                    brls::FocusDirection::DOWN, static_cast<brls::View*>(nullptr));
            }
        }
    }
}

inline void append_load_more_row(
    brls::Box* gridBox,
    GridLoadMoreState& state,
    const std::string& label,
    bool loading,
    std::function<void()> on_click) {
    state.clear();
    if (!gridBox) {
        return;
    }
    auto* row = new brls::Box(brls::Axis::ROW);
    row->setJustifyContent(brls::JustifyContent::CENTER);
    row->setMarginTop(8);
    row->setMarginBottom(28);

    auto* button = new brls::Button();
    button->setStyle(&brls::BUTTONSTYLE_PRIMARY);
    button->setText(label);
    button->setMinWidth(280);
    button->setHeight(46);
    button->setCornerRadius(10);
    button->setHighlightCornerRadius(10);
    if (loading) {
        button->setState(brls::ButtonState::DISABLED);
    } else {
        button->registerClickAction([on_click = std::move(on_click)](brls::View*) {
            if (on_click) {
                on_click();
            }
            return true;
        });
    }
    row->addView(button);
    gridBox->addView(row);
    state.row = row;
    state.button = button;
}

// Removes ONLY the trailing Load More row without touching existing video cards.
// Returns true if focus was inside the Load More row so the caller can restore
// focus directly to the first newly appended card (or last remaining card).
inline bool remove_load_more_row(
    AttachedView* tab,
    brls::Box* gridBox,
    GridLoadMoreState& state) {
    if (!gridBox || !state.row) {
        state.clear();
        return false;
    }
    bool had_focus = false;
    for (brls::View* view = brls::Application::getCurrentFocus(); view; view = view->getParent()) {
        if (view == state.row) {
            had_focus = true;
            break;
        }
    }
    if (had_focus) {
        // Park focus safely before removing state.row so Borealis does not null currentFocus.
        brls::View* safe_target = nullptr;
        const auto& rows = gridBox->getChildren();
        for (auto it = rows.rbegin(); it != rows.rend(); ++it) {
            if (*it == state.row) continue;
            auto* r = dynamic_cast<brls::Box*>(*it);
            if (r && !r->getChildren().empty()) {
                safe_target = r->getChildren().back();
                break;
            }
        }
        if (!safe_target && tab) {
            safe_target = tab->getTabBar();
        }
        if (safe_target) {
            brls::Application::giveFocus(safe_target);
        }
    }
    gridBox->removeView(state.row, true);
    state.clear();
    return had_focus;
}

// Appends only the newly fetched cards [startIndex, totalCount) to gridBox,
// topping up the last partial row first so the 3-column grid stays seamless.
// Returns the first newly created card view (for smooth focus placement).
inline brls::View* append_grid_cards(
    brls::Box* gridBox,
    size_t columns,
    size_t startIndex,
    size_t totalCount,
    const std::function<brls::View*(size_t)>& makeCard) {
    if (!gridBox || columns == 0 || startIndex >= totalCount || !makeCard) {
        return nullptr;
    }

    brls::View* firstAdded = nullptr;
    size_t idx = startIndex;

    // Top up the last existing card row if it has fewer than `columns` cards.
    const auto& rows = gridBox->getChildren();
    if (!rows.empty()) {
        auto* lastRow = dynamic_cast<brls::Box*>(rows.back());
        if (lastRow && lastRow->getChildren().size() < columns) {
            while (idx < totalCount && lastRow->getChildren().size() < columns) {
                brls::View* card = makeCard(idx++);
                if (card) {
                    if (!firstAdded) firstAdded = card;
                    lastRow->addView(card);
                }
            }
        }
    }

    // Create new rows for remaining items.
    while (idx < totalCount) {
        auto* row = new brls::Box(brls::Axis::ROW);
        row->setMarginBottom(18);
        for (size_t c = 0; c < columns && idx < totalCount; ++c) {
            brls::View* card = makeCard(idx++);
            if (card) {
                if (!firstAdded) firstAdded = card;
                row->addView(card);
            }
        }
        gridBox->addView(row);
    }

    return firstAdded;
}

}  // namespace newpipe

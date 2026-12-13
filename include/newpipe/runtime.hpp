// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

#include "newpipe/models.hpp"
#include "newpipe/switch_player.hpp"

namespace newpipe {

inline std::function<void()> restore_activity;
inline bool ui_reload = false;
inline int ui_tab = -1;
inline std::atomic<uint64_t> ui_cache_epoch{0};

inline void invalidate_ui_caches() {
    ++ui_cache_epoch;
}

void queue_playback(PlaybackRequest request);
std::optional<PlaybackRequest> take_pending_playback();
void clear_pending_playback();

void set_autoplay_queue(std::vector<StreamItem> items, size_t next_index);
std::optional<StreamItem> peek_next_autoplay_item();
std::optional<StreamItem> take_next_autoplay_item();
void clear_autoplay_queue();

void set_last_playback_error(std::string error_message);
std::string take_last_playback_error();

}  // namespace newpipe

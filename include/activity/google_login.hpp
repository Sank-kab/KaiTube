// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <functional>

void show_google_login(
    bool expanded_youtube_scope = false,
    std::function<void()> on_changed = {});

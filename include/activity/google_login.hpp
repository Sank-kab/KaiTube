#pragma once

#include <functional>

void show_google_login(
    bool expanded_youtube_scope = false,
    std::function<void()> on_changed = {});

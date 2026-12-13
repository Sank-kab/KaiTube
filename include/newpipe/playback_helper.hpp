// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <cstdio>
#include <optional>
#include <string>

#include <borealis.hpp>

#include "newpipe/image_loader.hpp"
#include "newpipe/models.hpp"
#include "newpipe/resume_store.hpp"
#include "newpipe/runtime.hpp"
#include "newpipe/switch_player.hpp"
#include "newpipe/ui_text.hpp"
#include "view/tab_focus.hpp"

namespace newpipe {

inline std::string format_resume_time(double seconds) {
    const int total = seconds > 0.0 ? static_cast<int>(seconds) : 0;
    char buf[32];
    if (total >= 3600) {
        std::snprintf(buf, sizeof(buf), "%d:%02d:%02d",
                      total / 3600, (total % 3600) / 60, total % 60);
    } else {
        std::snprintf(buf, sizeof(buf), "%d:%02d", total / 60, total % 60);
    }
    return buf;
}

inline void request_playback(PlaybackRequest request) {
 const double saved=resume_position(request.url);
 auto launch=[](PlaybackRequest r){restore_video_focus=true;queue_playback(std::move(r));brls::Application::quit();};
 if(saved<10){launch(request);return;}
 const std::string time = format_resume_time(saved);
 auto* d=new brls::Dialog(std::string(newpipe::ui("Riprendere da "))+time+"?");
 d->addButton(newpipe::ui("Riprendi"),[request,saved,launch]() mutable {request.start_seconds=saved;launch(request);});
 d->addButton(newpipe::ui("Ricomincia"),[request,launch]{save_resume(request.url,0,0);launch(request);});
 d->addButton(newpipe::ui("Annulla"),[]{});d->open();
}
inline std::optional<PlaybackRequest> build_playback_request(
    const StreamItem& item,
    const std::optional<StreamDetail>& detail) {
    std::string url = item.url;
    if (url.empty() && detail.has_value() && detail->playback_url.has_value()) {
        url = *detail->playback_url;
    }

    if (url.empty()) {
        return std::nullopt;
    }

    PlaybackRequest request;
    request.title = item.title;
    request.thumbnail_jpeg=ImageLoader::instance().cached_image(item.thumbnail_url);
    request.url = url;
    request.referer = item.url;
    if (item.url.empty()) {
        request.http_header_fields =
            "Accept: */*,Accept-Encoding: identity,Connection: close,Cache-Control: no-cache";
    }
    return request;
}

}  // namespace newpipe

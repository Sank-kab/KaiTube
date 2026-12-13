// SPDX-License-Identifier: GPL-3.0-or-later
#include "view/stream_card.hpp"
#include "view/tab_focus.hpp"

#include "newpipe/image_loader.hpp"
#include "newpipe/i18n.hpp"
#include "newpipe/ui_text.hpp"

namespace {

std::string truncate_utf8(const std::string& s, size_t max_chars) {
    if (s.empty() || max_chars == 0) {
        return {};
    }
    size_t count = 0;
    size_t byte_pos = 0;
    while (byte_pos < s.size()) {
        if (count == max_chars) {
            return s.substr(0, byte_pos) + "...";
        }
        const unsigned char c = static_cast<unsigned char>(s[byte_pos]);
        size_t char_len = 1;
        if ((c & 0xE0) == 0xC0) char_len = 2;
        else if ((c & 0xF0) == 0xE0) char_len = 3;
        else if ((c & 0xF8) == 0xF0) char_len = 4;
        if (byte_pos + char_len > s.size()) {
            break;
        }
        byte_pos += char_len;
        ++count;
    }
    return s;
}

}  // namespace

StreamCard::StreamCard() {
    this->inflateFromXMLRes("xml/views/stream_card.xml");
}

void StreamCard::onFocusGained() {
    brls::Box::onFocusGained();
    newpipe::focused_video = video_url_;
    if (thumbnail && !thumbnail_url_.empty() && thumbnail->getTexture() == 0 && !thumbnail_retry_attempted_) {
        thumbnail_retry_attempted_ = true;
        thumbnail_load_requested_ = true;
        newpipe::ImageLoader::instance().load(thumbnail_url_, thumbnail);
    }
}

void StreamCard::willAppear(bool resetState) {
    brls::Box::willAppear(resetState);
    ensureThumbnailLoaded();
}

void StreamCard::ensureThumbnailLoaded() {
    if (!thumbnail || thumbnail_url_.empty()) {
        return;
    }
    if (thumbnail->getTexture() == 0 && !thumbnail_load_requested_) {
        thumbnail_load_requested_ = true;
        newpipe::ImageLoader::instance().load(thumbnail_url_, thumbnail);
    }
}

void StreamCard::setData(const newpipe::StreamItem& item) {
    video_url_ = item.url;
    thumbnail_url_ = item.thumbnail_url;
    thumbnail_load_requested_ = false;
    thumbnail_retry_attempted_ = false;
    if (titleLabel) {
        titleLabel->setText(truncate_utf8(newpipe::sanitize_ui_text(item.title), 54));
    }
    if (channelLabel) {
        channelLabel->setText(truncate_utf8(newpipe::sanitize_ui_text(item.channel_name), 28));
    }
    if (badgeBox && badgeLabel) {
        if (item.is_live) {
            badgeBox->setBackgroundColor(nvgRGB(229, 57, 53));
            badgeLabel->setText(newpipe::tr("stream/live_badge"));
            badgeBox->setVisibility(brls::Visibility::VISIBLE);
        } else if (!item.duration_text.empty()) {
            badgeBox->setBackgroundColor(nvgRGBA(10, 15, 26, 224));
            badgeLabel->setText(newpipe::sanitize_ui_text(item.duration_text));
            badgeBox->setVisibility(brls::Visibility::VISIBLE);
        } else {
            badgeBox->setVisibility(brls::Visibility::GONE);
        }
    }
    if (leftMetaLabel) {
        leftMetaLabel->setText(truncate_utf8(newpipe::sanitize_ui_text(item.view_count_text), 18));
    }
    if (rightMetaLabel) {
        rightMetaLabel->setText(
            item.is_live ? "" : truncate_utf8(newpipe::sanitize_ui_text(item.published_text), 16));
    }
    if (thumbnail) {
        thumbnail->clear();
        if (!thumbnail_url_.empty()) {
            thumbnail_load_requested_ = true;
            newpipe::ImageLoader::instance().load(thumbnail_url_, thumbnail);
        }
    }
}

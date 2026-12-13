// SPDX-License-Identifier: GPL-3.0-or-later
#include "activity/comment_feed_activity.hpp"

#include "newpipe/i18n.hpp"
#include "newpipe/ui_text.hpp"

CommentFeedActivity::CommentFeedActivity(std::string title, std::vector<newpipe::CommentItem> items)
    : title_(std::move(title))
    , items_(std::move(items)) {
}

void CommentFeedActivity::onContentAvailable() {
    this->registerAction(newpipe::tr("hints/back"), brls::BUTTON_B, [](brls::View*) {
        brls::Application::popActivity();
        return true;
    });

    if (this->titleLabel) {
        const std::string clean_title = newpipe::sanitize_ui_text(this->title_);
        this->titleLabel->setText(clean_title.empty() ? newpipe::tr("comments/title") : clean_title);
    }
    if (this->subtitleLabel) {
        this->subtitleLabel->setText(newpipe::tr("comments/subtitle"));
    }

    this->buildList();
}

void CommentFeedActivity::buildList() {
    if (!this->listBox) {
        return;
    }

    this->listBox->clearViews();
    brls::Theme theme = brls::Application::getTheme();
    brls::View* first_block = nullptr;
    for (const auto& item : this->items_) {
        auto* block = new brls::Box(brls::Axis::COLUMN);
        block->setFocusable(true);
        block->setMarginBottom(14);
        block->setPadding(16, 18, 16, 18);
        block->setCornerRadius(12);
        block->setHighlightCornerRadius(12);
        block->setClipsToBounds(true);
        block->setBackgroundColor(theme["color/newpipe_card"]);
        block->setBorderColor(theme["color/newpipe_border"]);
        block->setBorderThickness(1);
        if (!first_block) {
            first_block = block;
        }

        auto* author = new brls::Label();
        author->setFontSize(17);
        author->setTextColor(theme["color/newpipe_text"]);
        author->setMarginBottom(6);
        std::string author_text = newpipe::sanitize_ui_text(item.author_name);
        if (item.is_verified) {
            author_text += " | " + newpipe::tr("comments/verified");
        }
        if (!item.published_text.empty()) {
            if (!author_text.empty()) {
                author_text += " | ";
            }
            author_text += newpipe::sanitize_ui_text(item.published_text);
        }
        author->setText(author_text.empty() ? newpipe::tr("comments/unknown_author") : author_text);
        block->addView(author);

        auto* body = new brls::Label();
        body->setFontSize(16);
        body->setLineHeight(1.45f);
        body->setTextColor(theme["color/newpipe_text_body"]);
        body->setText(newpipe::sanitize_ui_text(item.body));
        block->addView(body);

        std::string meta_text;
        if (!item.like_count_text.empty()) {
            meta_text += newpipe::tr("comments/likes", newpipe::sanitize_ui_text(item.like_count_text));
        }
        if (!item.reply_count_text.empty()) {
            if (!meta_text.empty()) {
                meta_text += " | ";
            }
            meta_text += newpipe::tr("comments/replies", newpipe::sanitize_ui_text(item.reply_count_text));
        }
        if (!meta_text.empty()) {
            auto* meta = new brls::Label();
            meta->setFontSize(13);
            meta->setMarginTop(8);
            meta->setTextColor(theme["color/newpipe_text_subtle"]);
            meta->setText(meta_text);
            block->addView(meta);
        }

        this->listBox->addView(block);
    }
    if (first_block) {
        brls::Application::giveFocus(first_block);
    }
}

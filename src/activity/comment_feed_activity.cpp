#include "activity/comment_feed_activity.hpp"

#include "newpipe/i18n.hpp"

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
        this->titleLabel->setText(this->title_.empty() ? newpipe::tr("comments/title") : this->title_);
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
    brls::View* first_block = nullptr;
    for (const auto& item : this->items_) {
        auto* block = new brls::Box(brls::Axis::COLUMN);
        block->setFocusable(true);
        block->setMarginBottom(14);
        block->setPadding(16, 18, 16, 18);
        block->setCornerRadius(12);
        block->setHighlightCornerRadius(12);
        block->setClipsToBounds(true);
        block->setBackgroundColor(nvgRGB(20, 27, 41));
        block->setBorderColor(nvgRGB(34, 46, 68));
        block->setBorderThickness(1);
        if (!first_block) {
            first_block = block;
        }

        auto* author = new brls::Label();
        author->setFontSize(17);
        author->setTextColor(nvgRGB(245, 247, 252));
        author->setMarginBottom(6);
        std::string author_text = item.author_name;
        if (item.is_verified) {
            author_text += " · " + newpipe::tr("comments/verified");
        }
        if (!item.published_text.empty()) {
            if (!author_text.empty()) {
                author_text += " · ";
            }
            author_text += item.published_text;
        }
        author->setText(author_text.empty() ? newpipe::tr("comments/unknown_author") : author_text);
        block->addView(author);

        auto* body = new brls::Label();
        body->setFontSize(16);
        body->setLineHeight(1.45f);
        body->setTextColor(nvgRGB(215, 224, 240));
        body->setText(item.body);
        block->addView(body);

        std::string meta_text;
        if (!item.like_count_text.empty()) {
            meta_text += newpipe::tr("comments/likes", item.like_count_text);
        }
        if (!item.reply_count_text.empty()) {
            if (!meta_text.empty()) {
                meta_text += " · ";
            }
            meta_text += newpipe::tr("comments/replies", item.reply_count_text);
        }
        if (!meta_text.empty()) {
            auto* meta = new brls::Label();
            meta->setFontSize(13);
            meta->setMarginTop(8);
            meta->setTextColor(nvgRGB(133, 149, 176));
            meta->setText(meta_text);
            block->addView(meta);
        }

        this->listBox->addView(block);
    }
    if (first_block) {
        brls::Application::giveFocus(first_block);
    }
}

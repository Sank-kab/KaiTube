// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <memory>

#include <borealis.hpp>

#include "newpipe/ui_job.hpp"
#include "view/auto_tab_frame.hpp"

class MainActivity : public brls::Activity {
public:
    ~MainActivity() override { life_->alive = false; }

    CONTENT_FROM_XML_RES("activity/main.xml");

    void onContentAvailable() override;

private:
    void applyUpdateBadge();
    void checkForUpdatesOnStartup();

    std::shared_ptr<newpipe::UiLifetime> life_ = std::make_shared<newpipe::UiLifetime>();

    BRLS_BIND(AutoTabFrame, tabsFrame, "main/tabs");
    BRLS_BIND(brls::Box, updatePill, "main/update_pill");
    BRLS_BIND(brls::Label, updateLabel, "main/update_label");
    BRLS_BIND(brls::Box, accountDot, "main/account_dot");
    BRLS_BIND(brls::Label, accountLabel, "main/account_label");
    BRLS_BIND(brls::Label, versionLabel, "main/version_label");
};

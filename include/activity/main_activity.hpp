#pragma once

#include <borealis.hpp>

#include "view/auto_tab_frame.hpp"

class MainActivity : public brls::Activity {
public:
    CONTENT_FROM_XML_RES("activity/main.xml");

    void onContentAvailable() override;

private:
    BRLS_BIND(AutoTabFrame, tabsFrame, "main/tabs");
    BRLS_BIND(brls::Label, accountLabel, "main/account_label");
    BRLS_BIND(brls::Label, versionLabel, "main/version_label");
};

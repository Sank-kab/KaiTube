// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <borealis.hpp>
#include <string>
#include <utility>

namespace newpipe {

inline std::string locale_from_setting(const std::string& language) {
    if (language == "ko") {
        return brls::LOCALE_Ko;
    }
    if (language == "en-US") {
        return brls::LOCALE_EN_US;
    }
    for(const auto* code : {"it","fr","de","es","pt"}) if(language==code) return language;
    return brls::LOCALE_AUTO;
}

template <typename... Args>
inline std::string tr(const std::string& key, Args&&... args) {
    return brls::getStr(key, std::forward<Args>(args)...);
}

}  // namespace newpipe

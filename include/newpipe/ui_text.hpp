// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "nlohmann/json.hpp"
#include <cstdint>
#include <fstream>
#include <memory>
#include <mutex>
#include <string>

namespace newpipe {
inline std::mutex ui_dictionary_mutex;
inline std::shared_ptr<const nlohmann::json> ui_dictionary =
    std::make_shared<const nlohmann::json>(nlohmann::json::object());
inline std::string ui_locale = "en-US";

// Normalizes typographic/symbol characters to safe ASCII and strips emoji /
// invisible variation selectors / dingbats that render as missing-glyph squares
// on Switch shared fonts, while preserving Latin accented letters, CJK, and
// Korean Hangul.
inline std::string sanitize_ui_text(const std::string& input) {
    if (input.empty()) {
        return {};
    }
    std::string out;
    out.reserve(input.size());

    auto append_space_if_needed = [&]() {
        if (!out.empty() && out.back() != ' ' && out.back() != '\n' && out.back() != '\t') {
            out.push_back(' ');
        }
    };

    size_t i = 0;
    const size_t n = input.size();
    while (i < n) {
        const unsigned char b0 = static_cast<unsigned char>(input[i]);
        if (b0 < 0x80) {
            if (b0 == ' ') {
                if (out.empty() || out.back() != ' ') {
                    out.push_back(' ');
                }
            } else {
                out.push_back(static_cast<char>(b0));
            }
            ++i;
            continue;
        }

        uint32_t cp = 0;
        size_t len = 1;
        if ((b0 & 0xE0) == 0xC0 && i + 1 < n) {
            const unsigned char b1 = static_cast<unsigned char>(input[i + 1]);
            if ((b1 & 0xC0) == 0x80) {
                cp = ((b0 & 0x1Fu) << 6) | (b1 & 0x3Fu);
                len = 2;
            }
        } else if ((b0 & 0xF0) == 0xE0 && i + 2 < n) {
            const unsigned char b1 = static_cast<unsigned char>(input[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>(input[i + 2]);
            if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80) {
                cp = ((b0 & 0x0Fu) << 12) | ((b1 & 0x3Fu) << 6) | (b2 & 0x3Fu);
                len = 3;
            }
        } else if ((b0 & 0xF8) == 0xF0 && i + 3 < n) {
            const unsigned char b1 = static_cast<unsigned char>(input[i + 1]);
            const unsigned char b2 = static_cast<unsigned char>(input[i + 2]);
            const unsigned char b3 = static_cast<unsigned char>(input[i + 3]);
            if ((b1 & 0xC0) == 0x80 && (b2 & 0xC0) == 0x80 && (b3 & 0xC0) == 0x80) {
                cp = ((b0 & 0x07u) << 18) | ((b1 & 0x3Fu) << 12) |
                     ((b2 & 0x3Fu) << 6) | (b3 & 0x3Fu);
                len = 4;
            }
        }

        if (cp == 0) {
            ++i;
            continue;
        }

        // Normalize common typographic punctuation & symbols to safe ASCII.
        switch (cp) {
            case 0x00A0: case 0x2000: case 0x2001: case 0x2002: case 0x2003:
            case 0x2004: case 0x2005: case 0x2006: case 0x2007: case 0x2008:
            case 0x2009: case 0x200A: case 0x202F: case 0x3000:
                append_space_if_needed();
                i += len;
                continue;
            case 0x2018: case 0x2019: case 0x201A: case 0x201B: case 0x2032:
                out.push_back('\'');
                i += len;
                continue;
            case 0x201C: case 0x201D: case 0x201E: case 0x201F:
            case 0x00AB: case 0x00BB: case 0x2033:
                out.push_back('"');
                i += len;
                continue;
            case 0x2010: case 0x2011: case 0x2012: case 0x2013:
            case 0x2014: case 0x2015: case 0x2212:
                out.push_back('-');
                i += len;
                continue;
            case 0x2026:
                out.append("...");
                i += len;
                continue;
            case 0x2022: case 0x00B7: case 0x2219: case 0x25CF: case 0x25E6:
                out.push_back('|');
                i += len;
                continue;
            case 0x2192:
                out.append("->");
                i += len;
                continue;
            case 0x2190:
                out.append("<-");
                i += len;
                continue;
            case 0x2713: case 0x2714:
                out.push_back('+');
                i += len;
                continue;
            case 0x2715: case 0x2716: case 0x00D7:
                out.push_back('x');
                i += len;
                continue;
            default:
                break;
        }

        // Strip invisible formatting, variation selectors, emojis, arrows,
        // geometric shapes, and dingbats that render as missing-glyph squares.
        const bool strip =
            cp >= 0x1F000u ||
            (cp >= 0xFE00u && cp <= 0xFE0Fu) ||
            (cp >= 0x200Bu && cp <= 0x200Fu) ||
            (cp >= 0x202Au && cp <= 0x202Eu) ||
            (cp >= 0x2060u && cp <= 0x206Fu) ||
            cp == 0xFEFFu ||
            cp == 0x20E3u ||
            (cp >= 0x2190u && cp <= 0x21FFu) ||
            (cp >= 0x2300u && cp <= 0x27BFu) ||
            (cp >= 0x2900u && cp <= 0x2BFFu) ||
            (cp >= 0xE000u && cp <= 0xF8FFu);

        if (!strip) {
            out.append(input, i, len);
        }
        i += len;
    }

    // Trim leading/trailing spaces produced by stripped leading/trailing emojis.
    size_t start = 0;
    while (start < out.size() && out[start] == ' ') {
        ++start;
    }
    size_t end = out.size();
    while (end > start && out[end - 1] == ' ') {
        --end;
    }
    if (start > 0 || end < out.size()) {
        return out.substr(start, end - start);
    }
    return out;
}

inline void load_ui_text(std::string locale) {
#ifdef __SWITCH__
    const std::string root = "romfs:/i18n/";
#else
    const std::string root = "resources/i18n/";
#endif
    auto result = std::make_shared<nlohmann::json>(nlohmann::json::object());
    for (const auto& code : {std::string("en-US"), locale}) {
        std::ifstream f(root + code + "/extra.json");
        if (f) {
            auto j = nlohmann::json::parse(f, nullptr, false);
            if (j.is_object()) {
                result->update(j);
            }
        }
    }
    std::lock_guard<std::mutex> lock(ui_dictionary_mutex);
    ui_locale = std::move(locale);
    ui_dictionary = std::shared_ptr<const nlohmann::json>(std::move(result));
}

inline std::string ui(const std::string& source) {
    std::shared_ptr<const nlohmann::json> dict;
    {
        std::lock_guard<std::mutex> lock(ui_dictionary_mutex);
        dict = ui_dictionary;
    }
    auto it = dict->find(source);
    return it != dict->end() && it->is_string() ? it->get<std::string>() : source;
}
}  // namespace newpipe

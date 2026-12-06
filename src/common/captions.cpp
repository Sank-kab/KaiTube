// SPDX-License-Identifier: GPL-3.0-or-later
#include "newpipe/captions.hpp"
#include "nlohmann/json.hpp"
#include <algorithm>
#include <cctype>
#include <regex>
#include <sstream>
namespace newpipe {
namespace {
bool has_visible_text(const std::string &s) {
  return std::any_of(s.begin(), s.end(),
                     [](unsigned char ch) { return !std::isspace(ch); });
}
} // namespace
std::string caption_url_with_format(const std::string &url,
                                    const std::string &format) {
  auto q = url.find('?');
  std::string out = url.substr(0, q);
  std::vector<std::string> fields;
  if (q != std::string::npos) {
    std::istringstream query(url.substr(q + 1));
    std::string field;
    while (std::getline(query, field, '&'))
      if (!field.empty() && field.rfind("fmt=", 0) != 0)
        fields.push_back(field);
  }
  fields.push_back("fmt=" + format);
  for (size_t i = 0; i < fields.size(); ++i)
    out += (i ? "&" : "?") + fields[i];
  return out;
}
std::vector<CaptionCue> parse_captions(const std::string &text) {
  std::vector<CaptionCue> out;
  auto root = nlohmann::json::parse(text, nullptr, false);
  if (!root.is_discarded() && root.contains("events") &&
      root["events"].is_array()) {
    for (const auto &e : root["events"]) {
      if (!e.contains("segs") || !e["segs"].is_array())
        continue;
      CaptionCue cue;
      cue.start = e.value("tStartMs", 0.0) / 1000.0;
      cue.end = cue.start + e.value("dDurationMs", 3000.0) / 1000.0;
      for (const auto &s : e["segs"])
        cue.text += s.value("utf8", "");
      if (has_visible_text(cue.text) && cue.end > cue.start)
        out.push_back(std::move(cue));
    }
  } else {
    static const std::regex timing(
        R"((?:(\d+):)?(\d\d):(\d\d)[.,](\d\d\d)\s+-->\s+(?:(\d+):)?(\d\d):(\d\d)[.,](\d\d\d))");
    static const std::regex tag_regex("<[^>]*>");
    std::istringstream stream(text);
    std::string line;
    CaptionCue cue;
    bool reading = false;
    auto push = [&] {
      if (reading && has_visible_text(cue.text) && cue.end > cue.start)
        out.push_back(cue);
      reading = false;
    };
    while (std::getline(stream, line)) {
      if (!line.empty() && line.back() == '\r')
        line.pop_back();
      std::smatch m;
      if (std::regex_search(line, m, timing)) {
        push();
        cue = {};
        auto time = [&](int i) {
          return (m[i].matched ? std::stod(m[i]) * 3600 : 0) +
                 std::stod(m[i + 1]) * 60 + std::stod(m[i + 2]) +
                 std::stod(m[i + 3]) / 1000;
        };
        cue.start = time(1);
        cue.end = time(5);
        reading = true;
      } else if (line.empty())
        push();
      else if (reading) {
        line = std::regex_replace(line, tag_regex, "");
        cue.text += (cue.text.empty() ? "" : "\n") + line;
      }
    }
    push();
  }
  std::stable_sort(out.begin(), out.end(),
                   [](const CaptionCue &a, const CaptionCue &b) {
                     return a.start < b.start;
                   });
  return out;
}
std::string caption_at(const std::vector<CaptionCue> &cues, double time) {
  auto end_it = std::upper_bound(
      cues.begin(), cues.end(), time,
      [](double t, const CaptionCue &c) { return t < c.start; });
  if (end_it == cues.begin())
    return {};
  std::vector<const std::string *> active;
  auto it = end_it;
  int checked = 0;
  while (it != cues.begin() && checked < 64) {
    --it;
    ++checked;
    if (time < it->end && !it->text.empty()) {
      active.push_back(&it->text);
    }
  }
  if (active.empty())
    return {};
  std::reverse(active.begin(), active.end());
  std::string result;
  for (const std::string *text : active) {
    if (!result.empty()) {
      if (*text == result ||
          (text->size() > result.size() && text->rfind(result, 0) == 0)) {
        result = *text;
        continue;
      }
      if (result.size() >= text->size() &&
          result.compare(result.size() - text->size(), text->size(), *text) ==
              0) {
        continue;
      }
      result += '\n';
    }
    result += *text;
  }
  return result;
}
} // namespace newpipe

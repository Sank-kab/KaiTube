// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "nlohmann/json.hpp"
#include <algorithm>
#include <cerrno>
#include <cstdio>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>
#ifdef __SWITCH__
#include <sys/stat.h>
#endif

namespace newpipe {

inline std::string search_history_path() {
#ifdef __SWITCH__
  return "sdmc:/switch/KaiTube-Native/search-history.json";
#else
  return "search-history.json";
#endif
}

inline void ensure_search_history_directory() {
#ifdef __SWITCH__
  mkdir("sdmc:/switch", 0777);
  mkdir("sdmc:/switch/KaiTube-Native", 0777);
#endif
}

inline bool write_search_history_atomic(const std::string& path, const std::string& contents) {
  ensure_search_history_directory();
  const std::string temporary = path + ".tmp";
  const std::string backup = path + ".bak";
  std::ofstream output(temporary, std::ios::binary | std::ios::trunc);
  if (!output.good()) return false;
  output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
  output.flush();
  bool ok = output.good();
  output.close();
  ok = ok && !output.fail();
  if (!ok) {
    std::remove(temporary.c_str());
    return false;
  }
  if (std::rename(temporary.c_str(), path.c_str()) == 0) {
    std::remove(backup.c_str());
    return true;
  }
  std::ifstream existing(path, std::ios::binary);
  if (!existing.good()) {
    std::remove(temporary.c_str());
    return false;
  }
  existing.close();
  if (std::remove(backup.c_str()) != 0 && errno != ENOENT) {
    std::remove(temporary.c_str());
    return false;
  }
  if (std::rename(path.c_str(), backup.c_str()) != 0) {
    std::remove(temporary.c_str());
    return false;
  }
  if (std::rename(temporary.c_str(), path.c_str()) != 0) {
    std::rename(backup.c_str(), path.c_str());
    std::remove(temporary.c_str());
    return false;
  }
  std::remove(backup.c_str());
  return true;
}

inline std::vector<std::string> recent_searches() {
  std::ifstream f(search_history_path());
  if (!f.good()) {
    f.open(search_history_path() + ".bak");
  }
  auto j = nlohmann::json::parse(f, nullptr, false);
  std::vector<std::string> v;
  if (j.is_array())
    for (auto &s : j)
      if (s.is_string() && v.size() < 30)
        v.push_back(s.get<std::string>());
  return v;
}

inline void save_search(const std::string &query) {
  if (query.empty())
    return;
  auto v = recent_searches();
  v.erase(std::remove(v.begin(), v.end(), query), v.end());
  v.insert(v.begin(), query);
  if (v.size() > 30)
    v.resize(30);
  write_search_history_atomic(search_history_path(), nlohmann::json(v).dump(2));
}

} // namespace newpipe

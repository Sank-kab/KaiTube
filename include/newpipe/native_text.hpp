// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <SDL2/SDL.h>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>
namespace newpipe {
class NativeText {
  struct Impl;
  std::unique_ptr<Impl> impl_;

public:
  explicit NativeText(SDL_Renderer *renderer);
  ~NativeText();
  bool load(const std::string &path);
  SDL_Texture* thumbnail(const std::string& jpeg);
  static bool decode_image_rgba(const std::string &bytes,
                                std::vector<uint8_t> &rgba, int &w, int &h);
  SDL_Texture* texture_from_rgba(const uint8_t *rgba, int w, int h);
  int width(const std::string &text, int pixels);
  void draw(const std::string &text, int x, int y, int pixels, SDL_Color color,
            int max_width = 0);
  size_t cache_size() const;
  size_t rasterize_count() const;
};
} // namespace newpipe

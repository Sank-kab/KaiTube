// SPDX-License-Identifier: GPL-3.0-or-later
#include "newpipe/native_text.hpp"
#include "newpipe/ui_text.hpp"
#ifdef __SWITCH__
#include <switch.h>
#endif
#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#include <borealis/extern/nanovg/stb_image.h>
#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-function"
#include <borealis/extern/nanovg/stb_truetype.h>
#pragma GCC diagnostic pop
#include <algorithm>
#include <fstream>
#include <iterator>
#include <list>
#include <unordered_map>
#include <vector>
namespace newpipe {
namespace {
constexpr size_t kMaxTextCacheEntries = 128;

std::vector<int> resolve_glyphs(const std::string &s,
                                const stbtt_fontinfo &font) {
  std::vector<int> glyphs;
  glyphs.reserve(std::min<size_t>(s.size(), 240));

  auto push_cp = [&](int cp) {
    if (glyphs.size() >= 240)
      return;
    const int g = stbtt_FindGlyphIndex(&font, cp);
    if (g != 0)
      glyphs.push_back(g);
  };
  auto push_ascii = [&](const char *str) {
    for (const char *p = str; *p && glyphs.size() < 240; ++p) {
      push_cp(static_cast<unsigned char>(*p));
    }
  };

  for (size_t i = 0; i < s.size() && glyphs.size() < 240;) {
    const unsigned char c = static_cast<unsigned char>(s[i++]);
    int cp = c;
    int count = 0;
    if (c >= 0xF0) {
      cp = c & 0x07;
      count = 3;
    } else if (c >= 0xE0) {
      cp = c & 0x0F;
      count = 2;
    } else if (c >= 0xC0) {
      cp = c & 0x1F;
      count = 1;
    } else if (c >= 0x80) {
      continue;
    }
    bool valid = true;
    for (int k = 0; k < count; ++k) {
      if (i >= s.size() ||
          (static_cast<unsigned char>(s[i]) & 0xC0) != 0x80) {
        valid = false;
        break;
      }
      cp = (cp << 6) | (static_cast<unsigned char>(s[i++]) & 0x3F);
    }
    if (!valid || cp < 0x20 || cp == 0x7F || cp == 0xFFFD)
      continue;
    // Skip zero-width/invisible controls, variation selectors, and emojis.
    if (cp == 0x200B || cp == 0x200C || cp == 0x200D || cp == 0x200E ||
        cp == 0x200F || cp == 0x2060 || cp == 0xFEFF ||
        (cp >= 0xFE00 && cp <= 0xFE0F) ||
        (cp >= 0xE0100 && cp <= 0xE01EF) || cp >= 0x1F000) {
      continue;
    }
    // Map common tofu-prone punctuation and symbol glyphs to clean fallbacks.
    switch (cp) {
    case 0x00A0:
    case 0x202F:
    case 0x3000:
      push_cp(' ');
      continue;
    case 0x2013:
    case 0x2014:
    case 0x2015:
    case 0x2212:
      push_cp('-');
      continue;
    case 0x2018:
    case 0x2019:
    case 0x201A:
    case 0x2032:
      push_cp('\'');
      continue;
    case 0x201C:
    case 0x201D:
    case 0x201E:
    case 0x2033:
      push_cp('"');
      continue;
    case 0x2026:
      push_ascii("...");
      continue;
    case 0x2192:
      push_ascii("->");
      continue;
    case 0x2190:
      push_ascii("<-");
      continue;
    case 0x2191:
      push_cp('^');
      continue;
    case 0x2193:
      push_cp('v');
      continue;
    case 0x2713:
    case 0x2714:
      push_cp('+');
      continue;
    case 0x2715:
    case 0x2716:
      push_cp('x');
      continue;
    case 0x25B6:
    case 0x25BA:
      push_cp('>');
      continue;
    case 0x25C0:
    case 0x25C4:
      push_cp('<');
      continue;
    case 0x2022:
    case 0x25CF:
    case 0x25AA:
      push_cp('-');
      continue;
    default:
      break;
    }
    if (cp >= 0x2000 && cp <= 0x200A) {
      push_cp(' ');
      continue;
    }
    if (cp >= 0x2600 && cp <= 0x27BF)
      continue;
    // Never render glyph index 0 (.notdef tofu box): skip if missing in font.
    const int g = stbtt_FindGlyphIndex(&font, cp);
    if (g != 0) {
      glyphs.push_back(g);
    } else if (cp == 0x00B7) {
      push_cp('-');
    } else if (cp == 0x00D7) {
      push_cp('x');
    }
  }
  return glyphs;
}

int measure_glyphs(const std::vector<int> &glyphs, const stbtt_fontinfo &font,
                   int pixels) {
  if (glyphs.empty() || pixels <= 0)
    return 0;
  const float scale = stbtt_ScaleForPixelHeight(&font, static_cast<float>(pixels));
  float x = 0.0f;
  int previous = 0;
  for (int g : glyphs) {
    int advance = 0, bearing = 0;
    stbtt_GetGlyphHMetrics(&font, g, &advance, &bearing);
    if (previous != 0)
      x += stbtt_GetGlyphKernAdvance(&font, previous, g) * scale;
    x += advance * scale;
    previous = g;
  }
  return static_cast<int>(x + 0.5f);
}
} // namespace

struct NativeText::Impl {
  SDL_Renderer *renderer = nullptr;
  stbtt_fontinfo font{};
  std::vector<unsigned char> data{};
  struct Entry {
    std::string key;
    SDL_Texture *texture = nullptr;
    int w = 0, h = 0;
  };
  std::list<Entry> lru{};
  std::unordered_map<std::string, std::list<Entry>::iterator> cache{};
  size_t rasterize_count = 0;
  ~Impl() {
    for (auto &e : lru) {
      if (e.texture)
        SDL_DestroyTexture(e.texture);
    }
  }
};
NativeText::NativeText(SDL_Renderer *renderer) : impl_(new Impl()) {
  impl_->renderer = renderer;
}
NativeText::~NativeText() = default;
bool NativeText::load(const std::string &path) {
#ifdef __SWITCH__
  if (ui_locale == "ko" && R_SUCCEEDED(plInitialize(PlServiceType_User))) {
    PlFontData shared{};
    if (R_SUCCEEDED(plGetSharedFontByType(&shared, PlSharedFontType_KO))) {
      const auto *begin = static_cast<const unsigned char *>(shared.address);
      impl_->data.assign(begin, begin + shared.size);
    }
    plExit();
    if (!impl_->data.empty() &&
        stbtt_InitFont(&impl_->font, impl_->data.data(), 0))
      return true;
    impl_->data.clear();
  }
#endif
  std::ifstream f(path, std::ios::binary);
  if (!f)
    return false;
  impl_->data.assign(std::istreambuf_iterator<char>(f), {});
  return !impl_->data.empty() &&
         stbtt_InitFont(&impl_->font, impl_->data.data(), 0);
}
bool NativeText::decode_image_rgba(const std::string &bytes,
                                   std::vector<uint8_t> &rgba, int &w, int &h) {
  rgba.clear();
  w = 0;
  h = 0;
  if (bytes.empty() || bytes.size() > 4 * 1024 * 1024)
    return false;
  int n = 0;
  auto *pixels = stbi_load_from_memory(
      reinterpret_cast<const stbi_uc *>(bytes.data()),
      static_cast<int>(bytes.size()), &w, &h, &n, 4);
  if (!pixels || w <= 0 || h <= 0) {
    if (pixels)
      stbi_image_free(pixels);
    return false;
  }
  const size_t total = static_cast<size_t>(w) * static_cast<size_t>(h) * 4;
  rgba.assign(pixels, pixels + total);
  stbi_image_free(pixels);
  return true;
}
SDL_Texture *NativeText::texture_from_rgba(const uint8_t *rgba, int w, int h) {
  if (!rgba || w <= 0 || h <= 0)
    return nullptr;
  SDL_Texture *texture = nullptr;
  auto *surface = SDL_CreateRGBSurfaceWithFormatFrom(
      const_cast<uint8_t *>(rgba), w, h, 32, w * 4, SDL_PIXELFORMAT_RGBA32);
  if (surface) {
    texture = SDL_CreateTextureFromSurface(impl_->renderer, surface);
    SDL_FreeSurface(surface);
  }
  return texture;
}
SDL_Texture *NativeText::thumbnail(const std::string &jpeg) {
  if (jpeg.empty() || jpeg.size() > 2 * 1024 * 1024)
    return nullptr;
  int w = 0, h = 0, n = 0;
  auto *pixels = stbi_load_from_memory(
      reinterpret_cast<const stbi_uc *>(jpeg.data()),
      static_cast<int>(jpeg.size()), &w, &h, &n, 4);
  if (!pixels)
    return nullptr;
  SDL_Texture *texture = nullptr;
  auto *surface = SDL_CreateRGBSurfaceWithFormatFrom(
      pixels, w, h, 32, w * 4, SDL_PIXELFORMAT_RGBA32);
  if (surface) {
    texture = SDL_CreateTextureFromSurface(impl_->renderer, surface);
    SDL_FreeSurface(surface);
  }
  stbi_image_free(pixels);
  return texture;
}
int NativeText::width(const std::string &text, int pixels) {
  if (impl_->data.empty() || text.empty() || pixels <= 0)
    return 0;
  const auto glyphs = resolve_glyphs(text, impl_->font);
  return measure_glyphs(glyphs, impl_->font, pixels);
}
void NativeText::draw(const std::string &text, int x, int y, int pixels,
                      SDL_Color color, int max_width) {
  auto &p = *impl_;
  if (text.empty() || p.data.empty() || pixels <= 0)
    return;
  std::string key = std::to_string(pixels) + ':' + text;
  auto it = p.cache.find(key);
  std::list<Impl::Entry>::iterator entry_it;
  if (it != p.cache.end()) {
    entry_it = it->second;
    p.lru.splice(p.lru.begin(), p.lru, entry_it);
  } else {
    const auto glyphs = resolve_glyphs(text, p.font);
    if (glyphs.empty())
      return;
    if (p.lru.size() >= kMaxTextCacheEntries) {
      auto &victim = p.lru.back();
      if (victim.texture)
        SDL_DestroyTexture(victim.texture);
      p.cache.erase(victim.key);
      p.lru.pop_back();
    }
    const int measured = measure_glyphs(glyphs, p.font, pixels);
    const int w = std::clamp(measured + 8, 8, 3072);
    const int h = pixels + 12;
    std::vector<unsigned char> rgba(static_cast<size_t>(w) * h * 4, 0);
    const float scale =
        stbtt_ScaleForPixelHeight(&p.font, static_cast<float>(pixels));
    float cursor = 4.0f;
    int ascent = 0, descent = 0, gap = 0;
    stbtt_GetFontVMetrics(&p.font, &ascent, &descent, &gap);
    const int baseline = static_cast<int>(ascent * scale) + 4;
    int previous = 0;
    for (int g : glyphs) {
      if (previous != 0)
        cursor += stbtt_GetGlyphKernAdvance(&p.font, previous, g) * scale;
      int bw = 0, bh = 0, ox = 0, oy = 0;
      auto *bitmap = stbtt_GetGlyphBitmap(&p.font, scale, scale, g, &bw, &bh,
                                          &ox, &oy);
      if (bitmap) {
        for (int by = 0; by < bh; ++by) {
          for (int bx = 0; bx < bw; ++bx) {
            const int dx = static_cast<int>(cursor) + ox + bx;
            const int dy = baseline + oy + by;
            if (dx < 0 || dx >= w || dy < 0 || dy >= h)
              continue;
            auto *dest = &rgba[(static_cast<size_t>(dy) * w + dx) * 4];
            dest[0] = dest[1] = dest[2] = 255;
            dest[3] = std::max(dest[3], bitmap[by * bw + bx]);
          }
        }
        stbtt_FreeBitmap(bitmap, nullptr);
      }
      int advance = 0, bearing = 0;
      stbtt_GetGlyphHMetrics(&p.font, g, &advance, &bearing);
      cursor += advance * scale;
      previous = g;
    }
    SDL_Texture *texture = SDL_CreateTexture(p.renderer, SDL_PIXELFORMAT_RGBA32,
                                             SDL_TEXTUREACCESS_STATIC, w, h);
    if (!texture)
      return;
    SDL_UpdateTexture(texture, nullptr, rgba.data(), w * 4);
    SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
    p.lru.push_front(Impl::Entry{key, texture, w, h});
    entry_it = p.lru.begin();
    p.cache.emplace(std::move(key), entry_it);
    ++p.rasterize_count;
  }
  const auto &e = *entry_it;
  SDL_SetTextureColorMod(e.texture, color.r, color.g, color.b);
  SDL_SetTextureAlphaMod(e.texture, color.a);
  const int w = max_width > 0 ? std::min(e.w, max_width) : e.w;
  SDL_Rect source{0, 0, w, e.h}, target{x, y, w, e.h};
  SDL_RenderCopy(p.renderer, e.texture, &source, &target);
}
size_t NativeText::cache_size() const { return impl_->lru.size(); }
size_t NativeText::rasterize_count() const { return impl_->rasterize_count; }
} // namespace newpipe

// Draws the smooth fonts made by flasher/fontpack.py (built-in ones and the user's own).
// A pack is one typeface at the five sizes the screens use, read straight from flash.
// Each size is a normal LovyanGFX font, so canvas.setFont(fontpack::font(SMALL)) works.
#pragma once
#include <M5GFX.h>
#include <string.h>

namespace fontpack {

enum Role : uint8_t { SMALL, SMALL_BOLD, MEDIUM, LARGE, DIGITS, NUM_ROLES };
static const uint32_t MAGIC = 0x4647544D;   // "MTGF"

// Same layout as in fontpack.py; always copied out with memcpy, as packs may be unaligned.
struct Hdr     { uint32_t magic; uint16_t ver, roles; uint32_t len; uint16_t scale10, pad; char name[16]; };
struct RoleRec { uint32_t glyphs; uint8_t first, count, cap, base; uint16_t height, yadv; };
struct Glyph   { uint32_t off; uint8_t w, h; int16_t xo, top, adv; };
static_assert(sizeof(Hdr) == 32 && sizeof(RoleRec) == 12 && sizeof(Glyph) == 12, "pack layout");

class Font : public lgfx::IFont {
public:
  const uint8_t* blob = nullptr;
  uint32_t len = 0;
  RoleRec r = {};

  void getDefaultMetric(lgfx::FontMetrics* m) const override {
    m->width = m->x_advance = r.height / 2;
    m->x_offset = m->y_offset = 0;
    m->height = r.height;
    m->y_advance = r.yadv;
    m->baseline = r.base;
  }
  bool updateFontMetric(lgfx::FontMetrics* m, uint16_t c) const override {
    Glyph g = glyph(c);
    m->width = g.w;
    m->x_advance = g.adv;
    m->x_offset = g.xo;
    return true;
  }
  size_t drawChar(lgfx::LGFXBase* gfx, int32_t x, int32_t y, uint16_t c, const lgfx::TextStyle* style,
                  lgfx::FontMetrics*, int32_t&) const override {
    Glyph g = glyph(c);
    const float s = style->size_x;
    const uint32_t color = style->fore_rgb888;
    if (g.w && g.h) {
      gfx->startWrite();
      if (s > 0.999f && s < 1.001f) drawFull(gfx, x + g.xo, y + r.base - g.top, g, color);
      else drawScaled(gfx, x + g.xo * s, y + (r.base - g.top) * s, g, s, color);
      gfx->endWrite();
    }
    return (size_t)(((int32_t)(65536 * s) * g.adv) >> 16);
  }

private:
  Glyph glyph(uint16_t c) const {
    Glyph g;
    int i = (int)c - r.first;
    if (i < 0 || i >= r.count) i = 0;
    memcpy(&g, blob + r.glyphs + i * sizeof(Glyph), sizeof(g));
    return g;
  }
  // Calls run(x, row, n, level 0-15) for each stretch of equal pixels within a row.
  template <class F> void eachRun(const Glyph& g, F run) const {
    const uint8_t *p = blob + g.off, *end = blob + len;
    int x = 0, row = 0;
    while (row < g.h && p < end) {
      uint8_t b = *p++;
      int n = (b & 15) + 1;
      if (n == 16) { if (p >= end) return; n += *p++; }
      while (n > 0 && row < g.h) {
        int k = n < g.w - x ? n : g.w - x;
        run(x, row, k, b >> 4);
        n -= k;
        x += k;
        if (x == g.w) { x = 0; row++; }
      }
    }
  }
  static void span(lgfx::LGFXBase* gfx, int x, int y, int n, int alpha, uint32_t color) {
    if (alpha >= 250) gfx->fillRect(x, y, n, 1, color);
    else if (alpha > 5) gfx->fillRectAlpha(x, y, n, 1, (uint8_t)alpha, color);
  }
  void drawFull(lgfx::LGFXBase* gfx, int x0, int y0, const Glyph& g, uint32_t color) const {
    eachRun(g, [&](int x, int row, int n, int v) { if (v) span(gfx, x0 + x, y0 + row, n, v * 17, color); });
  }
  // Shrinks by averaging the pixels each screen pixel covers.
  void drawScaled(lgfx::LGFXBase* gfx, float fx, float fy, const Glyph& g, float s, uint32_t color) const {
    static float acc[260], line[260];
    const int x0 = (int)floorf(fx), y0 = (int)floorf(fy);
    const float ox = fx - x0, oy = fy - y0;
    const int dw = (int)ceilf(ox + g.w * s) + 1;
    if (s <= 0 || dw > 260) return;
    memset(acc, 0, dw * sizeof(float));
    memset(line, 0, dw * sizeof(float));
    int out = 0;
    auto flush = [&]() {
      for (int i = 0; i < dw; ) {
        int a = (int)(acc[i] * 17.0f + 0.5f), j = i + 1;
        while (j < dw && (int)(acc[j] * 17.0f + 0.5f) == a) j++;
        if (a) span(gfx, x0 + i, y0 + out, j - i, a, color);
        i = j;
      }
      memset(acc, 0, dw * sizeof(float));
      out++;
    };
    eachRun(g, [&](int x, int row, int n, int v) {
      if (v) {
        float a = ox + x * s, b = ox + (x + n) * s;
        for (int d = (int)a; d < b && d < dw; d++)
          line[d] += v * ((b < d + 1 ? b : d + 1) - (a > d ? a : d));
      }
      if (x + n < g.w) return;
      float a = oy + row * s, b = oy + (row + 1) * s;   // this row is complete: spread it down
      while (a < b - 1e-5f) {
        while (out + 1 <= a + 1e-5f) flush();
        float e = b < out + 1 ? b : (float)(out + 1);
        for (int d = 0; d < dw; d++) acc[d] += line[d] * (e - a);
        a = e;
      }
      memset(line, 0, dw * sizeof(float));
    });
    flush();
  }
};

static Font fonts_[NUM_ROLES];
static bool on = false;

static bool mine(const lgfx::IFont* f) {
  for (int i = 0; i < NUM_ROLES; i++) if (f == &fonts_[i]) return true;
  return false;
}
static bool active() { return on; }
static const lgfx::IFont* font(Role r) { return &fonts_[r]; }

// Is this a complete pack made for this screen size? Fills in its name.
static bool check(const uint8_t* p, uint32_t room, int scale10, char* name = nullptr) {
  if (!p || room < sizeof(Hdr)) return false;
  Hdr h;
  memcpy(&h, p, sizeof(h));
  if (h.magic != MAGIC || h.ver != 1 || h.roles != NUM_ROLES || h.scale10 != scale10) return false;
  if (h.len > room || h.len < sizeof(Hdr) + NUM_ROLES * sizeof(RoleRec)) return false;
  for (int i = 0; i < NUM_ROLES; i++) {
    RoleRec r;
    memcpy(&r, p + sizeof(Hdr) + i * sizeof(RoleRec), sizeof(r));
    if (!r.count || r.glyphs > h.len || r.count * sizeof(Glyph) > h.len - r.glyphs) return false;
    for (int k = 0; k < r.count; k++) {
      Glyph g;
      memcpy(&g, p + r.glyphs + k * sizeof(Glyph), sizeof(g));
      if (g.off > h.len || g.adv < 0 || g.adv > 300) return false;
    }
  }
  if (name) { memcpy(name, h.name, 15); name[15] = 0; }
  return true;
}

// Switches to a pack that passed check(), or back to the classic fonts with nullptr.
static void use(const uint8_t* p) {
  on = p != nullptr;
  if (!p) return;
  Hdr h;
  memcpy(&h, p, sizeof(h));
  for (int i = 0; i < NUM_ROLES; i++) {
    fonts_[i].blob = p;
    fonts_[i].len = h.len;
    memcpy(&fonts_[i].r, p + sizeof(Hdr) + i * sizeof(RoleRec), sizeof(RoleRec));
  }
}

// ---- the packs built into the firmware (fonts/*.bin, embedded by platformio.ini)
#if defined(BOARD_WAVESHARE_KNOB)
extern const uint8_t builtin[] asm("_binary_fonts_knob_bin_start");
#else
extern const uint8_t builtin[] asm("_binary_fonts_dial_bin_start");
#endif
static uint32_t word(int i) { uint32_t v; memcpy(&v, builtin + 4 * i, 4); return v; }
static int numBuiltin() { return (int)word(0); }
static const uint8_t* builtinPack(int i) { return builtin + word(1 + i); }

}  // namespace fontpack

#include "ui.h"
#include "ui_fonts.h"
#include <algorithm>
#include <math.h>
#include <string.h>

// ---------------------------------------------------------------------------
// Piksele

static inline uint16_t pack(int r, int g, int b) {
  return __builtin_bswap16((r & 0xF8) << 8 | (g & 0xFC) << 3 | b >> 3);
}

// Dithering Bayera 4x4 - bez niego gradienty w RGB565 mają widoczne pasy
static inline uint16_t packDither(int r, int g, int b, int x, int y) {
  static const uint8_t BAYER[4][4] = {
      {0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
  const int d = BAYER[y & 3][x & 3];
  return pack(std::min(255, r + d / 2), std::min(255, g + d / 4),
              std::min(255, b + d / 2));
}

void Canvas::set(int x, int y, uint32_t color) {
  if (x < 0 || x >= w || y < y0 || y >= y1)
    return;
  buf[(y - y0) * w + x] = pack(color >> 16, color >> 8 & 0xFF, color & 0xFF);
}

void Canvas::blend(int x, int y, uint32_t color, int alpha) {
  if (x < 0 || x >= w || y < y0 || y >= y1 || alpha <= 0)
    return;
  if (alpha >= 255) {
    set(x, y, color);
    return;
  }
  uint16_t &p = buf[(y - y0) * w + x];
  const uint16_t v = __builtin_bswap16(p);
  auto mix = [alpha](int from, int to) {
    return from + (to - from) * alpha / 255;
  };
  p = pack(mix(v >> 8 & 0xF8, color >> 16), mix(v >> 3 & 0xFC, color >> 8 & 0xFF),
           mix(v << 3 & 0xF8, color & 0xFF));
}

// ---------------------------------------------------------------------------
// Tło i karty

void uiFill(Canvas &c, uint32_t color) {
  for (int y = c.y0; y < c.y1; y++)
    for (int x = 0; x < c.w; x++)
      c.set(x, y, color);
}

void uiBackground(Canvas &c) {
  for (int y = c.y0; y < c.y1; y++) {
    const int Y = y + c.sy;
    const int fall = 34 - Y * 34 / 320; // baza: ciepła szarość -> grafit
    uint16_t *row = c.buf + (y - c.y0) * c.w;
    for (int x = 0; x < c.w; x++) {
      const int X = x + c.sx;
      int g = 256 - X * 256 / 430 - Y * 256 / 210; // poświata w rogu
      g = g > 0 ? g * g >> 8 : 0;
      row[x] = packDither(20 + fall + (g * 150 >> 8), 19 + fall * 7 / 8 + (g * 82 >> 8),
                          20 + fall * 3 / 4 + (g * 30 >> 8), X, Y);
    }
  }
}

// Krycie piksela przez zaokrąglony prostokąt (0..255)
static int roundCoverage(int px, int py, int w, int h, int r) {
  if (px < 0 || py < 0 || px >= w || py >= h)
    return 0;
  const int ix = std::min(px, w - 1 - px), iy = std::min(py, h - 1 - py);
  if (ix >= r || iy >= r)
    return 255;
  const float dx = r - ix - 0.5f, dy = r - iy - 0.5f;
  const float a = r + 0.5f - sqrtf(dx * dx + dy * dy);
  return a <= 0 ? 0 : a >= 1 ? 255 : (int)(a * 255);
}

void uiCard(Canvas &c, int x, int y, int w, int h, int r, bool active) {
  const int top = active ? 50 : 29, bottom = active ? 38 : 15;
  for (int py = std::max(y, c.y0); py < std::min(y + h, c.y1); py++) {
    const int v = top - (top - bottom) * (py - y) / h;
    for (int px = std::max(x, 0); px < std::min(x + w, c.w); px++) {
      const int cov = roundCoverage(px - x, py - y, w, h, r);
      if (cov == 255)
        c.buf[(py - c.y0) * c.w + px] =
            packDither(v, v - 1, v, px + c.sx, py + c.sy);
      else
        c.blend(px, py, v << 16 | v << 8 | v, cov);
    }
  }
  uiOutline(c, x, y, w, h, r, active ? 0x57504B : 0x302D2B);
}

void uiOutline(Canvas &c, int x, int y, int w, int h, int r, uint32_t color) {
  for (int py = std::max(y, c.y0); py < std::min(y + h, c.y1); py++) {
    const int iy = std::min(py - y, y + h - 1 - py);
    for (int px = x; px < x + w; px++) {
      if (iy >= r && px == x + 1)
        px = x + w - 1; // wiersz bez narożników: tylko dwa piksele krawędzi
      c.blend(px, py, color,
              roundCoverage(px - x, py - y, w, h, r) -
                  roundCoverage(px - x - 1, py - y - 1, w - 2, h - 2, r - 1));
    }
  }
}

// ---------------------------------------------------------------------------
// Kropki

void uiDot(Canvas &c, float cx, float cy, float r, uint32_t color) {
  uiRing(c, cx, cy, r, r + 1, color);
}

// r = promień zewnętrzny
void uiRing(Canvas &c, float cx, float cy, float r, float thick,
            uint32_t color) {
  const float R = r + 0.5f, inner = r - thick;
  const int ya = std::max((int)ceilf(cy - R), c.y0);
  const int yb = std::min((int)floorf(cy + R), c.y1 - 1);
  const int xa = (int)ceilf(cx - R), xb = (int)floorf(cx + R);
  for (int y = ya; y <= yb; y++)
    for (int x = xa; x <= xb; x++) {
      const float d = sqrtf((x - cx) * (x - cx) + (y - cy) * (y - cy));
      const float a = std::min(1.0f, R - d) -
                      std::max(0.0f, std::min(1.0f, inner + 0.5f - d));
      c.blend(x, y, color, (int)(a * 255));
    }
}

void DotPath::moveTo(float x, float y, uint32_t color) {
  px = x, py = y;
  left = step;
  uiDot(c, x, y, r, color);
}

void DotPath::lineTo(float x, float y, uint32_t color) {
  const float dx = x - px, dy = y - py, len = sqrtf(dx * dx + dy * dy);
  while (left <= len && len > 0) {
    uiDot(c, px + dx * left / len, py + dy * left / len, r, color);
    left += step;
  }
  left -= len;
  px = x, py = y;
}

// ---------------------------------------------------------------------------
// Tekst

static int glyphIndex(char ch) {
  const uint8_t u = (uint8_t)ch;
  return u >= 32 && u < 128 ? u - 32 : '?' - 32;
}

// Zakres kolumn znaku; wąskie znaki nie zajmują pełnych 5 kolumn
static void dotColumns(char ch, int &first, int &count) {
  first = 0, count = 5;
  if (ch == '.' || ch == ':')
    first = 1, count = 2;
  else if (ch == ' ')
    count = 2;
}

int uiDotTextWidth(const char *s, int pitch) {
  int cols = 0, first, count;
  for (; *s; s++) {
    dotColumns(*s, first, count);
    cols += count + 1;
  }
  return cols ? (cols - 1) * pitch : 0;
}

int uiDotText(Canvas &c, int x, int y, const char *s, int pitch,
              uint32_t color) {
  const float r = pitch * 0.42f;
  const bool visible = y < c.y1 && y + 7 * pitch > c.y0;
  for (; *s; s++) {
    int first, count;
    dotColumns(*s, first, count);
    const uint8_t *g = DOT_FONT[glyphIndex(*s)];
    for (int col = 0; visible && col < count; col++)
      for (int row = 0; row < 8; row++)
        if (g[first + col] >> row & 1)
          uiDot(c, x + col * pitch + pitch / 2, y + row * pitch + pitch / 2, r,
                color);
    x += (count + 1) * pitch;
  }
  return x - pitch;
}

int uiTextWidth(const char *s) { return (int)strlen(s) * MONO_W; }

void uiText(Canvas &c, int x, int y, const char *s, uint32_t color,
            Align align) {
  if (align != Align::Left)
    x -= align == Align::Right ? uiTextWidth(s) : uiTextWidth(s) / 2;
  y -= MONO_H / 2;
  if (y >= c.y1 || y + MONO_H <= c.y0)
    return;
  for (; *s; s++, x += MONO_W) {
    const uint8_t *g = MONO_FONT[glyphIndex(*s)];
    for (int i = 0; i < MONO_W * MONO_H; i++) {
      const int a = i & 1 ? g[i / 2] & 15 : g[i / 2] >> 4;
      if (a)
        c.blend(x + i % MONO_W, y + i / MONO_W, color, a * 17);
    }
  }
}

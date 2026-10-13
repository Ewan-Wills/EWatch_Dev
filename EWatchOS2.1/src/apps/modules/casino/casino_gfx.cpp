// Casino renderer. See casino_gfx.h.
#include <Arduino.h>
#include <esp_heap_caps.h>
#include <string.h>
#include <stdio.h>
#include "casino_gfx.h"
#include "casino_lcd.h"
#include "display.h"
#include "ewsim.h"
#include "ewlog.h"
#include "FreeSansBold12pt7b.h"
#include "FreeSansBold24pt7b.h"

namespace cz {

const GFXfont *const kFontB12 = &FreeSansBold12pt7b;
const GFXfont *const kFontB24 = &FreeSansBold24pt7b;

// ------------------------------------------------------------------ colours
uint16_t shade(uint16_t c, int f) {
  if (f == 256) return c;
  int r = ((c >> 11) & 31) * f >> 8, g = ((c >> 5) & 63) * f >> 8, b = (c & 31) * f >> 8;
  if (r > 31) r = 31;
  if (g > 63) g = 63;
  if (b > 31) b = 31;
  return (uint16_t)((r << 11) | (g << 5) | b);
}

uint16_t mix(uint16_t a, uint16_t b, int t) {
  if (t <= 0) return a;
  if (t >= 256) return b;
  int ar = (a >> 11) & 31, ag = (a >> 5) & 63, ab = a & 31;
  int br = (b >> 11) & 31, bg = (b >> 5) & 63, bb = b & 31;
  return (uint16_t)((((ar * (256 - t) + br * t) >> 8) << 11) |
                    (((ag * (256 - t) + bg * t) >> 8) << 5) | ((ab * (256 - t) + bb * t) >> 8));
}

// ------------------------------------------------------------------ StripGfx
void StripGfx::writePixelPreclipped(int16_t x, int16_t y, uint16_t c) {
  if (y < tg.y0 || y >= tg.y1 || x < 0 || x >= tg.xmax) return;
  tg.row(y)[x] = c;
}
void StripGfx::writeFillRectPreclipped(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t c) {
  cz::fillRect(tg, x, y, w, h, c);
}
void StripGfx::writeFastVLine(int16_t x, int16_t y, int16_t h, uint16_t c) { cz::fillRect(tg, x, y, 1, h, c); }
void StripGfx::writeFastHLine(int16_t x, int16_t y, int16_t w, uint16_t c) { cz::fillRect(tg, x, y, w, 1, c); }

// ------------------------------------------------------------------ text
void text(StripGfx &g, const GFXfont *font, int16_t x, int16_t y, const char *s,
          uint16_t color, Align a, uint8_t size) {
  const Target &t = g.target();
  int asc, desc;
  if (font) { asc = (font == kFontB24 ? 36 : 19) * size; desc = (font == kFontB24 ? 10 : 6) * size; }
  else { asc = 0; desc = 8 * size; }
  if (!t.rows(y - asc, y + desc)) return;
  int16_t w = (a == LEFT) ? 0 : textWidth(g, font, s, size);
  int16_t x0 = a == LEFT ? x : (a == CENTER ? x - w / 2 : x - w);
  g.setFont(font);
  g.setTextSize(size);
  g.setTextColor(color);
  g.setTextWrap(false);
  g.setCursor(x0, y);
  g.print(s);
}

int16_t textWidth(StripGfx &g, const GFXfont *font, const char *s, uint8_t size) {
  if (!font) return (int16_t)(strlen(s) * 6 * size);
  int w = 0;
  for (const char *p = s; *p; p++) {
    uint8_t c = (uint8_t)*p;
    if (c < font->first || c > font->last) continue;
    w += font->glyph[c - font->first].xAdvance;
  }
  return (int16_t)(w * size);
}

void fmtChips(char *out, int32_t v) {
  char tmp[16];
  bool neg = v < 0;
  uint32_t u = neg ? (uint32_t)(-v) : (uint32_t)v;
  int n = 0;
  do { if (n && n % 4 == 3) tmp[n++] = ','; tmp[n++] = (char)('0' + u % 10); u /= 10; } while (u);
  int k = 0;
  if (neg) out[k++] = '-';
  while (n) out[k++] = tmp[--n];
  out[k] = 0;
}

// ------------------------------------------------------------------ primitives
void fillRect(const Target &t, int x, int y, int w, int h, uint16_t c) {
  int xa = x < 0 ? 0 : x, xb = x + w > t.xmax ? t.xmax : x + w;
  int ya = y < t.y0 ? t.y0 : y, yb = y + h > t.y1 ? t.y1 : y + h;
  if (xa >= xb || ya >= yb) return;
  for (int yy = ya; yy < yb; yy++) {
    uint16_t *p = t.row(yy) + xa;
    for (int i = xa; i < xb; i++) *p++ = c;
  }
}

void fillRound(StripGfx &g, int x, int y, int w, int h, int r, uint16_t c) {
  if (!g.target().rows(y, y + h)) return;
  if (r * 2 > h) r = h / 2;
  if (r * 2 > w) r = w / 2;
  // AA corners: draw discs at the four corners and fill the rest.
  const Target &t = g.target();
  fillRect(t, x + r, y, w - 2 * r, h, c);
  fillRect(t, x, y + r, r, h - 2 * r, c);
  fillRect(t, x + w - r, y + r, r, h - 2 * r, c);
  // quarter discs (anti-aliased) - draw full discs clipped by spans
  for (int yy = y; yy < y + r; yy++) {
    if (yy < t.y0 || yy >= t.y1) continue;
    float dy = (y + r) - (yy + 0.5f);
    float hw = sqrtf(fmaxf(0.f, r * r - dy * dy));
    for (int side = 0; side < 2; side++) {
      float cx = side ? x + w - r : x + r;
      float xa = side ? cx : cx - hw, xb = side ? cx + hw : cx;
      uint16_t *row = t.row(yy);
      for (int xx = (int)floorf(xa); xx < (int)ceilf(xb); xx++) {
        if (xx < 0 || xx >= t.xmax) continue;
        float cov = fminf(xx + 1.f, xb) - fmaxf((float)xx, xa);
        row[xx] = cov >= 0.99f ? c : mix(row[xx], c, (int)(cov * 256));
      }
    }
  }
  for (int yy = y + h - r; yy < y + h; yy++) {
    if (yy < t.y0 || yy >= t.y1) continue;
    float dy = (yy + 0.5f) - (y + h - r);
    float hw = sqrtf(fmaxf(0.f, r * r - dy * dy));
    for (int side = 0; side < 2; side++) {
      float cx = side ? x + w - r : x + r;
      float xa = side ? cx : cx - hw, xb = side ? cx + hw : cx;
      uint16_t *row = t.row(yy);
      for (int xx = (int)floorf(xa); xx < (int)ceilf(xb); xx++) {
        if (xx < 0 || xx >= t.xmax) continue;
        float cov = fminf(xx + 1.f, xb) - fmaxf((float)xx, xa);
        row[xx] = cov >= 0.99f ? c : mix(row[xx], c, (int)(cov * 256));
      }
    }
  }
}

// Convex polygon scan conversion, sampled at pixel centres, rows clipped to t.
void fillPoly(const Target &t, const float *xs, const float *ys, int n, uint16_t c, int alpha) {
  float ymin = ys[0], ymax = ys[0];
  for (int i = 1; i < n; i++) { ymin = fminf(ymin, ys[i]); ymax = fmaxf(ymax, ys[i]); }
  int ya = (int)ceilf(ymin - 0.5f), yb = (int)ceilf(ymax - 0.5f);
  if (ya < t.y0) ya = t.y0;
  if (yb > t.y1) yb = t.y1;
  for (int y = ya; y < yb; y++) {
    float sy = y + 0.5f, xl = 1e9f, xr = -1e9f;
    for (int i = 0; i < n; i++) {
      int j = (i + 1) % n;
      float y0 = ys[i], y1 = ys[j];
      if ((sy < y0) == (sy < y1)) continue;
      float x = xs[i] + (sy - y0) * (xs[j] - xs[i]) / (y1 - y0);
      xl = fminf(xl, x); xr = fmaxf(xr, x);
    }
    if (xl > xr) continue;
    int xa = (int)ceilf(xl - 0.5f), xb = (int)ceilf(xr - 0.5f);
    if (xa < 0) xa = 0;
    if (xb > t.xmax) xb = t.xmax;
    uint16_t *row = t.row(y);
    if (alpha >= 256) for (int x = xa; x < xb; x++) row[x] = c;
    else for (int x = xa; x < xb; x++) row[x] = mix(row[x], c, alpha);
  }
}

void fillTri(const Target &t, float x0, float y0, float x1, float y1, float x2, float y2, uint16_t c) {
  float xs[3] = {x0, x1, x2}, ys[3] = {y0, y1, y2};
  fillPoly(t, xs, ys, 3, c);
}
void fillQuad(const Target &t, const float *xs, const float *ys, uint16_t c) { fillPoly(t, xs, ys, 4, c); }

void ellipse(const Target &t, float cx, float cy, float rx, float ry, uint16_t c, int alpha) {
  if (rx <= 0 || ry <= 0) return;
  int ya = (int)floorf(cy - ry), yb = (int)ceilf(cy + ry);
  if (ya < t.y0) ya = t.y0;
  if (yb > t.y1) yb = t.y1;
  for (int y = ya; y < yb; y++) {
    float dy = (y + 0.5f - cy) / ry;
    if (dy <= -1.f || dy >= 1.f) continue;
    float hw = rx * sqrtf(1.f - dy * dy);
    float xl = cx - hw, xr = cx + hw;
    int xa = (int)floorf(xl), xb = (int)ceilf(xr);
    if (xa < 0) xa = 0;
    if (xb > t.xmax) xb = t.xmax;
    uint16_t *row = t.row(y);
    for (int x = xa; x < xb; x++) {
      float cov = fminf(x + 1.f, xr) - fmaxf((float)x, xl);
      if (cov <= 0) continue;
      int a = cov >= 1.f ? alpha : (int)(cov * alpha);
      row[x] = a >= 256 ? c : mix(row[x], c, a);
    }
  }
}

void disc(const Target &t, float cx, float cy, float r, uint16_t c, int alpha) {
  ellipse(t, cx, cy, r, r, c, alpha);
}

void ring(const Target &t, float cx, float cy, float r0, float r1, uint16_t c) {
  int ya = (int)floorf(cy - r1), yb = (int)ceilf(cy + r1);
  if (ya < t.y0) ya = t.y0;
  if (yb > t.y1) yb = t.y1;
  for (int y = ya; y < yb; y++) {
    float dy = y + 0.5f - cy;
    if (fabsf(dy) >= r1) continue;
    float ho = sqrtf(r1 * r1 - dy * dy);
    float hi = fabsf(dy) < r0 ? sqrtf(r0 * r0 - dy * dy) : 0.f;
    uint16_t *row = t.row(y);
    for (int side = -1; side <= 1; side += 2) {
      float xa = side < 0 ? cx - ho : cx + hi, xb = side < 0 ? cx - hi : cx + ho;
      int ia = (int)floorf(xa), ib = (int)ceilf(xb);
      if (ia < 0) ia = 0;
      if (ib > t.xmax) ib = t.xmax;
      for (int x = ia; x < ib; x++) {
        float cov = fminf(x + 1.f, xb) - fmaxf((float)x, xa);
        if (cov <= 0) continue;
        row[x] = cov >= 1.f ? c : mix(row[x], c, (int)(cov * 256));
      }
    }
  }
}

void vgrad(const Target &t, int y0, int y1, uint16_t top, uint16_t bot) {
  int ya = y0 < t.y0 ? t.y0 : y0, yb = y1 > t.y1 ? t.y1 : y1;
  for (int y = ya; y < yb; y++) {
    uint16_t c = mix(top, bot, (y - y0) * 256 / (y1 - y0 > 0 ? y1 - y0 : 1));
    uint16_t *row = t.row(y);
    for (int x = 0; x < t.xmax; x++) row[x] = c;
  }
}

// A felt table: brighter in the middle (a lamp above it), with a little
// ordered dither so the 565 bands don't show.
void radialFelt(const Target &t, int cx, int cy, uint16_t inner, uint16_t outer, int radius) {
  static const uint8_t bayer[4][4] = {{0, 8, 2, 10}, {12, 4, 14, 6}, {3, 11, 1, 9}, {15, 7, 13, 5}};
  float inv = 256.f / (float)(radius * radius);
  for (int y = t.y0; y < t.y1; y++) {
    uint16_t *row = t.row(y);
    float dy = (float)(y - cy);
    for (int x = 0; x < t.xmax; x++) {
      float dx = (float)(x - cx);
      int f = (int)((dx * dx + dy * dy * 1.4f) * inv) + bayer[y & 3][x & 3] - 8;
      row[x] = mix(inner, outer, f < 0 ? 0 : (f > 256 ? 256 : f));
    }
  }
}

// ------------------------------------------------------------------ textures
bool texAlloc(Tex &t, int w, int h) {
  if (t.px) return true;
  size_t n = (size_t)w * h * 2;
  t.px = (uint16_t *)heap_caps_malloc(n, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!t.px) t.px = (uint16_t *)heap_caps_malloc(n, MALLOC_CAP_8BIT);
  if (!t.px) return false;
  t.w = (int16_t)w; t.h = (int16_t)h;
  for (size_t i = 0; i < (size_t)w * h; i++) t.px[i] = kKey;
  return true;
}

Target texTarget(const Tex &t) {
  Target g;
  g.px = t.px; g.stride = t.w; g.xmax = t.w; g.y0 = 0; g.y1 = t.h;
  return g;
}

// Homography from the unit square to the quad (Heckbert), inverted to map
// screen -> (u, v). Rows are clipped to the target.
void texQuad(const Target &t, const float *xs, const float *ys, const Tex &tex, int sh) {
  if (!tex.px) return;
  float ymin = fminf(fminf(ys[0], ys[1]), fminf(ys[2], ys[3]));
  float ymax = fmaxf(fmaxf(ys[0], ys[1]), fmaxf(ys[2], ys[3]));
  if (!t.rows((int)floorf(ymin), (int)ceilf(ymax) + 1)) return;
  float x0 = xs[0], y0 = ys[0], x1 = xs[1], y1 = ys[1], x2 = xs[2], y2 = ys[2], x3 = xs[3], y3 = ys[3];
  float sx = x0 - x1 + x2 - x3, sy = y0 - y1 + y2 - y3;
  float a, b, c, d, e, f, g, h;
  if (fabsf(sx) < 1e-4f && fabsf(sy) < 1e-4f) {
    a = x1 - x0; b = x2 - x1; c = x0; d = y1 - y0; e = y2 - y1; f = y0; g = 0; h = 0;
  } else {
    float dx1 = x1 - x2, dx2 = x3 - x2, dy1 = y1 - y2, dy2 = y3 - y2;
    float den = dx1 * dy2 - dx2 * dy1;
    if (fabsf(den) < 1e-6f) return;
    g = (sx * dy2 - dx2 * sy) / den;
    h = (dx1 * sy - sx * dy1) / den;
    a = x1 - x0 + g * x1; b = x3 - x0 + h * x3; c = x0;
    d = y1 - y0 + g * y1; e = y3 - y0 + h * y3; f = y0;
  }
  // forward: x = (a u + b v + c) / (g u + h v + 1), y likewise with d e f.
  // inverse (adjugate)
  float A = e - f * h, B = c * h - b, C = b * f - c * e;
  float D = f * g - d, E = a - c * g, F = c * d - a * f;
  float G = d * h - e * g, Hh = b * g - a * h, I = a * e - b * d;
  int ya = (int)ceilf(ymin - 0.5f), yb = (int)ceilf(ymax - 0.5f);
  if (ya < t.y0) ya = t.y0;
  if (yb > t.y1) yb = t.y1;
  const float tw = (float)tex.w, th = (float)tex.h;
  for (int y = ya; y < yb; y++) {
    float py = y + 0.5f, xl = 1e9f, xr = -1e9f;
    for (int i = 0; i < 4; i++) {
      int j = (i + 1) & 3;
      if ((py < ys[i]) == (py < ys[j])) continue;
      float x = xs[i] + (py - ys[i]) * (xs[j] - xs[i]) / (ys[j] - ys[i]);
      xl = fminf(xl, x); xr = fmaxf(xr, x);
    }
    if (xl > xr) continue;
    int xa = (int)ceilf(xl - 0.5f), xb = (int)ceilf(xr - 0.5f);
    if (xa < 0) xa = 0;
    if (xb > t.xmax) xb = t.xmax;
    uint16_t *row = t.row(y);
    float px = xa + 0.5f;
    float nu = A * px + B * py + C, nv = D * px + E * py + F, nw = G * px + Hh * py + I;
    for (int x = xa; x < xb; x++, nu += A, nv += D, nw += G) {
      if (fabsf(nw) < 1e-9f) continue;
      float iw = 1.f / nw;
      int u = (int)(nu * iw * tw), v = (int)(nv * iw * th);
      if (u < 0) u = 0; else if (u >= tex.w) u = tex.w - 1;
      if (v < 0) v = 0; else if (v >= tex.h) v = tex.h - 1;
      uint16_t c = tex.px[v * tex.w + u];
      if (c == kKey) continue;
      row[x] = sh == 256 ? c : shade(c, sh);
    }
  }
}

// ------------------------------------------------------------------ camera
V3 Cam::toCam(V3 p) const {
  V3 q = p - target;
  // pitch the world down (camera above, looking down at `pitch`)
  float y = q.y * cp - q.z * sp;
  float z = q.y * sp + q.z * cp;
  return {q.x, y, dist - z};
}

bool Cam::project(V3 p, float &sx, float &sy, float *depth) const {
  V3 c = toCam(p);
  if (c.z < 0.1f) return false;
  float k = focal / c.z;
  sx = cx + c.x * k;
  sy = cy - c.y * k;
  if (depth) *depth = c.z;
  return true;
}

// ------------------------------------------------------------------ frame
static uint16_t *sBuf[2] = {nullptr, nullptr};
static bool sDma = false;
static StripGfx sGfx;
static uint32_t sAccUs = 0, sN = 0;

bool frameBegin() {
  for (int i = 0; i < 2; i++)
    if (!sBuf[i]) sBuf[i] = (uint16_t *)heap_caps_malloc(W * kStripRows * 2, MALLOC_CAP_DMA | MALLOC_CAP_INTERNAL);
  if (!sBuf[0] || !sBuf[1]) return false;
  sDma = casinoLcdDmaBegin();
  EWLOGI("CASINO", "frame dma=%d", (int)sDma);
  return true;
}

void frameEnd() {
  casinoLcdDmaEnd();
  sDma = false;
  for (int i = 0; i < 2; i++) { if (sBuf[i]) heap_caps_free(sBuf[i]); sBuf[i] = nullptr; }
}

void frameDraw(StripFn fn, void *ctx) {
  if (!gfx || !sBuf[0] || !sBuf[1]) return;
  uint32_t t0 = micros();
  Arduino_DataBus *bus = displayBus();
  Arduino_TFT *tft = static_cast<Arduino_TFT *>(gfx);
  tft->startWrite();
  tft->writeAddrWindow(0, 0, W, H);
  int k = 0;
  for (int y = 0; y < H; y += kStripRows, k ^= 1) {
    int rows = H - y < kStripRows ? H - y : kStripRows;
    Target t;
    t.px = sBuf[k]; t.stride = W; t.xmax = W; t.y0 = (int16_t)y; t.y1 = (int16_t)(y + rows);
    // (ping-pong: this buffer's last push finished before the other one was sent)
    sGfx.bind(t);
    fn(sGfx, t, ctx);
#if EW_SIM
    ewsimTapRows(y, rows, sBuf[k]);             // the bus tap can't see DMA
#endif
    if (sDma) {
      uint32_t *w32 = (uint32_t *)sBuf[k];
      for (int i = 0; i < rows * W / 2; i++) {
        uint32_t v = w32[i];
        w32[i] = ((v & 0x00FF00FFu) << 8) | ((v >> 8) & 0x00FF00FFu);
      }
      casinoLcdDmaWait();                       // the other strip is out
      if (casinoLcdDmaSend(sBuf[k], rows * W * 2)) continue;
      sDma = false;                             // fall back for good; this strip was swapped
      for (int i = 0; i < rows * W / 2; i++) {
        uint32_t v = w32[i];
        w32[i] = ((v & 0x00FF00FFu) << 8) | ((v >> 8) & 0x00FF00FFu);
      }
    }
    bus->writePixels(sBuf[k], rows * W);
  }
  if (sDma) casinoLcdDmaWait();
  tft->endWrite();
  sAccUs += micros() - t0; sN++;
}

uint32_t frameStatsMs() {
  if (!sN) return 0;
  uint32_t ms = sAccUs / sN / 1000;
  sAccUs = 0; sN = 0;
  return ms;
}

}  // namespace cz

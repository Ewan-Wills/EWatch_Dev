// Casino renderer: the frame is drawn as 16-row strips in internal RAM and
// each strip is pushed to the panel by GDMA while the next one is drawn
// (the Hopper/Doom fast path, firmware/knowledge/ewatch-fast-display-push.md).
// A game draws its scene once per strip: 3D geometry is projected once per
// frame, then rasterised strip by strip with clipping; 2D overlays go
// through StripGfx (an Arduino_GFX whose primitives clip to the strip).
#pragma once
#include <Arduino_GFX_Library.h>
#include <stdint.h>
#include "casino_anim.h"

namespace cz {

constexpr int16_t W = 240, H = 280;
constexpr int16_t kStripRows = 16;

// ------------------------------------------------------------------ colours
constexpr uint16_t rgb(uint8_t r, uint8_t g, uint8_t b) {
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}
uint16_t shade(uint16_t c, int f256);            // scale brightness (f 0..256+)
uint16_t mix(uint16_t a, uint16_t b, int t256);  // a -> b by t/256

// ------------------------------------------------------------------ target
// A drawing target: a block of rows [y0, y1) of a buffer `stride` px wide,
// clipped to x in [0, xmax). Used for screen strips and for textures.
struct Target {
  uint16_t *px = nullptr;     // row y0 at px[0]
  int16_t stride = W, xmax = W, y0 = 0, y1 = 0;
  inline bool rows(int a, int b) const { return b > y0 && a < y1; }   // [a,b) overlaps
  inline uint16_t *row(int y) const { return px + (y - y0) * stride; }
};

class StripGfx : public Arduino_GFX {
public:
  StripGfx() : Arduino_GFX(W, H) {}
  bool begin(int32_t) override { return true; }
  void bind(const Target &t) { tg = t; _width = t.xmax; _height = H; }
  const Target &target() const { return tg; }
  void writePixelPreclipped(int16_t x, int16_t y, uint16_t c) override;
  void writeFillRectPreclipped(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t c) override;
  void writeFastVLine(int16_t x, int16_t y, int16_t h, uint16_t c) override;
  void writeFastHLine(int16_t x, int16_t y, int16_t w, uint16_t c) override;
private:
  Target tg;
};

// ------------------------------------------------------------------ fonts
extern const GFXfont *const kFontB12;   // FreeSansBold12pt7b
extern const GFXfont *const kFontB24;   // FreeSansBold24pt7b

enum Align : uint8_t { LEFT, CENTER, RIGHT };
// Text with a quick reject when its rows miss the target. font = nullptr
// uses the 6x8 built-in font at `size` (y is then the top, not the baseline).
void text(StripGfx &g, const GFXfont *font, int16_t x, int16_t y, const char *s,
          uint16_t color, Align a = CENTER, uint8_t size = 1);
int16_t textWidth(StripGfx &g, const GFXfont *font, const char *s, uint8_t size = 1);
void fmtChips(char *out, int32_t v);    // 12,345

// ------------------------------------------------------------------ primitives
void fillRect(const Target &t, int x, int y, int w, int h, uint16_t c);
void fillRound(StripGfx &g, int x, int y, int w, int h, int r, uint16_t c);
void fillTri(const Target &t, float x0, float y0, float x1, float y1, float x2, float y2, uint16_t c);
void fillQuad(const Target &t, const float *xs, const float *ys, uint16_t c);   // convex, 4 pts
void fillPoly(const Target &t, const float *xs, const float *ys, int n, uint16_t c, int alpha = 256);   // convex
// Anti-aliased disc; `alpha` 0..256 for translucent shadows.
void disc(const Target &t, float cx, float cy, float r, uint16_t c, int alpha = 256);
void ellipse(const Target &t, float cx, float cy, float rx, float ry, uint16_t c, int alpha = 256);
void ring(const Target &t, float cx, float cy, float r0, float r1, uint16_t c);
void vgrad(const Target &t, int y0, int y1, uint16_t top, uint16_t bot);   // full width
void radialFelt(const Target &t, int cx, int cy, uint16_t inner, uint16_t outer, int radius);

// ------------------------------------------------------------------ textures
struct Tex {
  uint16_t *px = nullptr;
  int16_t w = 0, h = 0;
  bool ok() const { return px != nullptr; }
};
constexpr uint16_t kKey = 0xF81F;       // transparent texel (magenta)
bool texAlloc(Tex &t, int w, int h);    // PSRAM if available
Target texTarget(const Tex &t);
// Perspective-correct textured convex quad: corners map to texture
// (0,0) (w,0) (w,h) (0,h). shade256 dims the texels (lighting).
void texQuad(const Target &t, const float *xs, const float *ys, const Tex &tex, int shade256 = 256);

// ------------------------------------------------------------------ camera
struct Cam {
  float pitch = 0.9f;        // radians down from horizontal
  float dist = 8.f;          // eye distance from the target
  float focal = 260.f;       // px
  float cx = 120.f, cy = 140.f;
  V3 target = {0, 0, 0};
  float cp = 1.f, sp = 0.f;
  void update() { cp = cosf(pitch); sp = sinf(pitch); }
  // world (y up) -> screen; returns false behind the camera. z = depth.
  bool project(V3 p, float &sx, float &sy, float *depth = nullptr) const;
  V3 toCam(V3 p) const;      // camera space (z forward)
};

// ------------------------------------------------------------------ frame
// Calls draw(target) for each strip top to bottom and pushes it.
typedef void (*StripFn)(StripGfx &g, const Target &t, void *ctx);
bool frameBegin();           // allocates the strip buffers + GDMA (first call)
void frameEnd();             // releases GDMA (view exit)
void frameDraw(StripFn fn, void *ctx);
uint32_t frameStatsMs();     // average ms per frame since the last call (0 = none)

}  // namespace cz

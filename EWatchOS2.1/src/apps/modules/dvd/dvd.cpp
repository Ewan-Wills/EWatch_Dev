// dvd: the "DVD player loading" bouncing logo (module `dvd`, launcher "DVD").
//
// Look: black screen, an ORIGINAL logo in the old DVD-player style (bold
// italic "EWATCH" wordmark over a flat disc with a centre hole; not the DVD
// Video trademark), ~80 px wide, travelling at 45 degrees. Every wall hit
// recolours it; a hit on two walls at once is a CORNER: confetti burst, a
// one-frame flash, a haptic double buzz, a "CORNER!" toast and +1 on the
// all-time count in NVS ("dvd"/"corners").
//
// Drawing: partial redraw straight to the panel, no canvas. Each frame only
// the dirty rectangles (the logo's old+new box, each confetti piece, the HUD
// or toast when they change) are composited in a small internal-RAM buffer
// (background, HUD, logo with anti-aliased alpha, confetti, toast) and sent
// with startWrite + writeAddrWindow + bus->writePixels. The logo box is about
// 85x38 px, so a frame is ~7 KB on the wire (~1 ms at 60 MHz) instead of the
// 134 KB full frame. Full-screen repaints happen only on entry and for the
// corner flash.
//
// Controls: tap = HUD on/off (counters + chips); with the HUD up, tap a chip
// (speed / tilt / saver). Double tap or long press = speed 1x/2x/4x.
// Side button or swipe right = back. Tilt nudge is off by default.

#include <Arduino.h>
#include <Arduino_GFX_Library.h>
#include <Preferences.h>
#include <esp_heap_caps.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "dvd.h"
#include "display.h"
#include "haptic.h"
#include "model.h"
#include "ewlog.h"
#include "ui_style.h"
#include "FreeSansBold12pt7b.h"

namespace {

constexpr int16_t W = 240, H = 280;
constexpr int16_t MARGIN = 10;          // keeps the box inside the rounded glass corners
constexpr int     TEXT_W = 78;          // wordmark width before the italic shear (px)
constexpr float   TEXT_STRETCH = 1.35f; // wordmark drawn taller than the font: chunky logo look
constexpr float   SHEAR = 0.24f;        // italic slant: x shift per px of height
constexpr int     GAP = 3, DISC_H = 14; // wordmark-to-disc gap, disc height
constexpr float   BASE_SPEED = 46.0f;   // px/s per axis at 1x (classic: ~5 s across)
constexpr float   CORNER_TOL_PX = 2.5f; // "exact": the other wall within 2.5 px of travel
constexpr int     STRIP_PX = W * 16;    // compositing buffer (7.5 KB)
constexpr int     NCONF = 40;
constexpr uint32_t TAP_MAX_MS = 350, DTAP_MS = 300, LONG_MS = 650;
constexpr int16_t MOVE_SLOP = 18;
constexpr uint32_t FLASH_MS = 90, TOAST_MS = 1800, SPEED_TOAST_MS = 900;

// Bright, mutually distinct colours (RGB565). A bounce never repeats the
// current one; the sequence walks round the wheel so neighbours differ.
const uint16_t kPalette[] = {
  RGB565(0xFF, 0x30, 0x30),   // red
  RGB565(0xFF, 0xA0, 0x10),   // orange
  RGB565(0xFF, 0xE8, 0x20),   // yellow
  RGB565(0x40, 0xFF, 0x50),   // green
  RGB565(0x20, 0xF0, 0xFF),   // cyan
  RGB565(0x40, 0x80, 0xFF),   // blue
  RGB565(0xB0, 0x50, 0xFF),   // violet
  RGB565(0xFF, 0x40, 0xD0),   // magenta
  RGB565(0xFF, 0xFF, 0xFF),   // white
};
constexpr int NPAL = sizeof(kPalette) / sizeof(kPalette[0]);
const uint8_t kSpeeds[] = { 1, 2, 4 };

struct Rect { int16_t x, y, w, h; };

inline bool overlap(const Rect &a, const Rect &b, Rect &o) {
  int16_t x0 = max(a.x, b.x), y0 = max(a.y, b.y);
  int16_t x1 = min(a.x + a.w, b.x + b.w), y1 = min(a.y + a.h, b.y + b.h);
  if (x1 <= x0 || y1 <= y0) return false;
  o = { x0, y0, (int16_t)(x1 - x0), (int16_t)(y1 - y0) };
  return true;
}
inline Rect unite(const Rect &a, const Rect &b) {
  int16_t x0 = min(a.x, b.x), y0 = min(a.y, b.y);
  int16_t x1 = max(a.x + a.w, b.x + b.w), y1 = max(a.y + a.h, b.y + b.h);
  return { x0, y0, (int16_t)(x1 - x0), (int16_t)(y1 - y0) };
}
inline uint16_t blend565(uint16_t d, uint16_t c, uint8_t a) {
  uint32_t ia = 255 - a;
  uint32_t r = (((c >> 11) & 31) * a + ((d >> 11) & 31) * ia) / 255;
  uint32_t g = (((c >> 5) & 63) * a + ((d >> 5) & 63) * ia) / 255;
  uint32_t b = ((c & 31) * a + (d & 31) * ia) / 255;
  return (uint16_t)((r << 11) | (g << 5) | b);
}
inline uint16_t dim565(uint16_t c, uint8_t a) { return blend565(0, c, a); }

// A GFX target that writes only the pixels inside the current compositing
// chunk, so HUD text and pills can use the normal GFX primitives in screen
// coordinates while we paint one small rectangle at a time.
class ChunkGfx : public Arduino_GFX {
public:
  ChunkGfx() : Arduino_GFX(W, H) {}
  uint16_t *buf = nullptr;
  int16_t rx = 0, ry = 0, rw = 0, rh = 0;
  bool begin(int32_t) override { return true; }
  void writePixelPreclipped(int16_t x, int16_t y, uint16_t c) override {
    x -= rx; y -= ry;
    if ((uint16_t)x < (uint16_t)rw && (uint16_t)y < (uint16_t)rh) buf[y * rw + x] = c;
  }
  void writeFillRectPreclipped(int16_t x, int16_t y, int16_t w, int16_t h, uint16_t c) override {
    Rect o;
    if (!overlap({ x, y, w, h }, { rx, ry, rw, rh }, o)) return;
    for (int16_t j = 0; j < o.h; j++) {
      uint16_t *p = buf + (o.y - ry + j) * rw + (o.x - rx);
      for (int16_t i = 0; i < o.w; i++) p[i] = c;
    }
  }
  void writeFastHLine(int16_t x, int16_t y, int16_t w, uint16_t c) override {
    writeFillRectPreclipped(x, y, w, 1, c);
  }
  void writeFastVLine(int16_t x, int16_t y, int16_t h, uint16_t c) override {
    writeFillRectPreclipped(x, y, 1, h, c);
  }
};

struct Conf {
  float x, y, vx, vy, life;
  uint16_t c;
  int16_t px, py;   // where it was last drawn
  bool live, drawn;
};

// ---------------------------------------------------------------- logo mask
int8_t   gSaverPref = -1;    // cached NVS "dvd"/"saver" (-1 = not read yet)
uint8_t *gLogo = nullptr;    // gLW x gLH alpha (0..255)
int16_t  gLW = 0, gLH = 0;

// Renders the logo once: the wordmark from FreeSansBold12pt7b (rasterised
// natively, then resampled 4x4 per pixel through a scale + italic shear) and
// an analytic disc with a centre hole, both anti-aliased.
bool buildLogo() {
  if (gLogo) return true;
  const GFXfont *f = &FreeSansBold12pt7b;
  const char *word = "EWATCH";
  int pen = 0, minX = 1000, maxX = -1000, minY = 1000, maxY = -1000;
  for (const char *p = word; *p; p++) {
    const GFXglyph &g = f->glyph[*p - f->first];
    minX = min(minX, pen + g.xOffset);
    maxX = max(maxX, pen + g.xOffset + g.width);
    minY = min(minY, (int)g.yOffset);
    maxY = max(maxY, g.yOffset + g.height);
    pen += g.xAdvance - 1;                       // tight tracking, logo-style
  }
  int nw = maxX - minX, nh = maxY - minY;
  uint8_t *nat = (uint8_t *)calloc((size_t)nw * nh, 1);
  if (!nat) return false;
  pen = -minX;
  for (const char *p = word; *p; p++) {
    const GFXglyph &g = f->glyph[*p - f->first];
    uint32_t bo = g.bitmapOffset;
    uint8_t bits = 0, bit = 0;
    for (int yy = 0; yy < g.height; yy++)
      for (int xx = 0; xx < g.width; xx++) {
        if (!(bit++ & 7)) bits = f->bitmap[bo++];
        if (bits & 0x80) {
          int X = pen + g.xOffset + xx, Y = g.yOffset - minY + yy;
          if (X >= 0 && X < nw && Y >= 0 && Y < nh) nat[Y * nw + X] = 1;
        }
        bits <<= 1;
      }
    pen += g.xAdvance - 1;
  }
  for (int y = 0; y < nh; y++)                   // embolden: 1 px horizontal dilation
    for (int x = nw - 1; x > 0; x--) nat[y * nw + x] |= nat[y * nw + x - 1];
  float s = (float)nw / TEXT_W;                  // native px per logo px (x)
  float sy = s / TEXT_STRETCH;                   // ... and (y)
  int textH = (int)ceilf(nh / sy);
  int slant = (int)ceilf(SHEAR * textH);
  gLW = TEXT_W + slant + 1;
  gLH = textH + GAP + DISC_H;
  gLogo = (uint8_t *)calloc((size_t)gLW * gLH, 1);
  if (!gLogo) { free(nat); return false; }

  for (int y = 0; y < textH; y++)
    for (int x = 0; x < gLW; x++) {
      int hits = 0;
      for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++) {
          float fx = x + (i + 0.5f) / 4, fy = y + (j + 0.5f) / 4;
          float ux = fx - SHEAR * (textH - fy);   // top leans right
          int nx = (int)floorf(ux * s), ny = (int)floorf(fy * sy);
          if (nx >= 0 && nx < nw && ny >= 0 && ny < nh && nat[ny * nw + nx]) hits++;
        }
      gLogo[y * gLW + x] = (uint8_t)(hits * 255 / 16);
    }
  free(nat);

  // Flat disc under the wordmark, centred under the slanted text.
  float cx = TEXT_W * 0.5f + SHEAR * textH * 0.5f, cy = textH + GAP + DISC_H * 0.5f;
  float rx = TEXT_W * 0.5f - 1, ry = DISC_H * 0.5f;
  float hx = 8.5f, hy = 2.4f;                    // centre hole
  for (int y = textH + GAP; y < gLH; y++)
    for (int x = 0; x < gLW; x++) {
      int hits = 0;
      for (int j = 0; j < 4; j++)
        for (int i = 0; i < 4; i++) {
          float dx = x + (i + 0.5f) / 4 - cx, dy = y + (j + 0.5f) / 4 - cy;
          bool disc = (dx * dx) / (rx * rx) + (dy * dy) / (ry * ry) <= 1.0f;
          bool hole = (dx * dx) / (hx * hx) + (dy * dy) / (hy * hy) <= 1.0f;
          if (disc && !hole) hits++;
        }
      gLogo[y * gLW + x] = (uint8_t)(hits * 255 / 16);
    }
  return true;
}

// ---------------------------------------------------------------- engine
class DvdEngine {
public:
  bool saver = false;

  void enter(bool saverMode) {
    saver = saverMode;
    buildLogo();
    if (!buf_) buf_ = (uint16_t *)heap_caps_malloc(STRIP_PX * 2, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
    if (!buf_) buf_ = (uint16_t *)malloc(STRIP_PX * 2);
    chunk_.buf = buf_;

    Preferences p;
    p.begin("dvd", true);
    cornersAll_ = p.getUInt("corners", 0);
    hud_   = p.getBool("hud", true);
    tilt_  = p.getBool("tilt", false);
    speedIdx_ = p.getUChar("speed", 0) % 3;
    p.end();
    if (saver) { hud_ = false; tilt_ = false; speedIdx_ = 0; }

    minX_ = MARGIN; maxX_ = W - MARGIN - gLW;
    minY_ = MARGIN; maxY_ = H - MARGIN - gLH;
    x_ = minX_ + random(0, 1000) * (maxX_ - minX_) / 1000.0f;
    y_ = minY_ + random(0, 1000) * (maxY_ - minY_) / 1000.0f;
    vx_ = random(2) ? 1.0f : -1.0f;
    vy_ = random(2) ? 1.0f : -1.0f;
    colorIdx_ = random(NPAL);
    bounces_ = corners_ = 0;
    t_ = 0; lastHitXT_ = lastHitYT_ = -10.0f; pendX_ = pendY_ = false;
    for (auto &c : conf_) c.live = c.drawn = false;
    toastUntil_ = 0; toastShown_ = false; flashUntil_ = 0; flashOn_ = false;
    bg_ = BLACK;
    lastMs_ = millis();
    drawn_ = false;
    pendingTap_ = false; down_ = false;
    fpsT0_ = millis(); fpsFrames_ = 0; busyUs_ = 0; pushedPx_ = 0;
    full_ = true;
    EWLOGI("DVD", "enter saver=%d logo=%dx%d field=%.0fx%.0f start=%.1f,%.1f dir=%+.0f,%+.0f all=%lu",
           saver, gLW, gLH, maxX_ - minX_, maxY_ - minY_, x_, y_, vx_, vy_,
           (unsigned long)cornersAll_);
  }

  void exit() {
    if (buf_) { heap_caps_free(buf_); buf_ = nullptr; chunk_.buf = nullptr; }
  }

  // Asked by the render task: aim the next frame 33 ms after this one began.
  uint16_t frameMs() const {
    int ms = 33 - (int)lastCostMs_ - 1;
    return (uint16_t)(ms < 4 ? 4 : ms);
  }

  void frame() {
    if (!gfx || !buf_) return;
    uint32_t t0 = micros();
    uint32_t now = millis();
    float dt = (now - lastMs_) / 1000.0f;
    lastMs_ = now;
    if (dt > 0.1f) dt = 0.1f;
    if (dt < 0) dt = 0;

    if (pendingTap_ && now - pendingTapMs_ >= DTAP_MS) {
      pendingTap_ = false;
      singleTap(tapX_, tapY_);
    }

    nd_ = 0;
    step(dt, now);

    Rect logo = { (int16_t)lroundf(x_), (int16_t)lroundf(y_), gLW, gLH };
    if (!drawn_) addDirty(logo);
    else if (logo.x != lx_ || logo.y != ly_ || colorChanged_) addDirty(unite(logo, { lx_, ly_, gLW, gLH }));
    lx_ = logo.x; ly_ = logo.y; drawn_ = true; colorChanged_ = false;

    for (auto &c : conf_) {
      if (!c.live && !c.drawn) continue;
      Rect old = { c.px, c.py, 3, 3 };
      if (c.live) {
        Rect cur = { (int16_t)c.x, (int16_t)c.y, 3, 3 };
        addDirty(c.drawn ? unite(old, cur) : cur);
        c.px = cur.x; c.py = cur.y; c.drawn = true;
      } else {
        addDirty(old); c.drawn = false;
      }
    }

    bool toastOn = now < toastUntil_;
    if (toastOn != toastShown_ || toastDirty_) { addDirty(toastRect()); toastShown_ = toastOn; toastDirty_ = false; }
    if (hudDirty_) { addDirty(hudTopRect()); addDirty(hudBottomRect()); hudDirty_ = false; }
    bool flashOn = now < flashUntil_;
    if (flashOn != flashOn_) { flashOn_ = flashOn; bg_ = flashOn ? dim565(kPalette[colorIdx_], 90) : BLACK; full_ = true; }

    if (full_) { nd_ = 0; addDirty({ 0, 0, W, H }); full_ = false; }
    for (int i = 0; i < nd_; i++) paint(dirty_[i]);

    uint32_t us = micros() - t0;
    busyUs_ += us;
    lastCostMs_ = us / 1000;
    fpsFrames_++;
    if (now - fpsT0_ >= 2000) {
      float secs = (now - fpsT0_) / 1000.0f;
      EWLOGI("DVD", "fps=%.1f busy_ms=%.2f px=%lu bounces=%lu corners=%lu all=%lu speed=%ux",
             fpsFrames_ / secs, busyUs_ / 1000.0f / fpsFrames_,
             (unsigned long)(pushedPx_ / fpsFrames_), (unsigned long)bounces_,
             (unsigned long)corners_, (unsigned long)cornersAll_, kSpeeds[speedIdx_]);
      fpsT0_ = now; fpsFrames_ = 0; busyUs_ = 0; pushedPx_ = 0;
    }
  }

  void onEvent(const Event &e) {
    uint32_t now = millis();
    switch (e.type) {
      case EventType::Touch:
        down_ = true; moved_ = false; longFired_ = false;
        downMs_ = now; downX_ = e.x; downY_ = e.y;
        break;
      case EventType::TouchHold:
        if (!down_) break;
        if (abs((int)e.x - downX_) > MOVE_SLOP || abs((int)e.y - downY_) > MOVE_SLOP) moved_ = true;
        if (!moved_ && !longFired_ && now - downMs_ >= LONG_MS) {
          longFired_ = true; pendingTap_ = false;
          cycleSpeed();
        }
        break;
      case EventType::TouchUp:
        if (!down_) break;
        down_ = false;
        if (moved_ || longFired_ || now - downMs_ > TAP_MAX_MS) break;
        if (pendingTap_ && now - pendingTapMs_ < DTAP_MS) {
          pendingTap_ = false;
          cycleSpeed();                                   // double tap
        } else {
          pendingTap_ = true; pendingTapMs_ = now; tapX_ = downX_; tapY_ = downY_;
        }
        break;
      default:
        break;   // chip gestures ignored: taps are timed here (sim and glass alike)
    }
  }

private:
  uint16_t *buf_ = nullptr;
  ChunkGfx chunk_;
  float x_ = 0, y_ = 0, vx_ = 1, vy_ = 1, t_ = 0;
  float minX_ = 0, maxX_ = 0, minY_ = 0, maxY_ = 0;
  float lastHitXT_ = -10, lastHitYT_ = -10;
  bool  pendX_ = false, pendY_ = false;   // a wall hit that may become a corner
  int   colorIdx_ = 0;
  bool  colorChanged_ = false;
  int16_t lx_ = 0, ly_ = 0;
  bool  drawn_ = false;
  uint32_t bounces_ = 0, corners_ = 0, cornersAll_ = 0;
  uint8_t speedIdx_ = 0;
  bool  hud_ = true, tilt_ = false, hudDirty_ = false;
  Conf  conf_[NCONF];
  uint32_t toastUntil_ = 0, flashUntil_ = 0;
  bool  toastShown_ = false, toastDirty_ = false, flashOn_ = false;
  char  toastText_[16] = "";
  uint16_t toastCol_ = 0;
  uint16_t bg_ = BLACK;
  uint32_t lastMs_ = 0, lastCostMs_ = 0;
  Rect  dirty_[NCONF + 8];
  int   nd_ = 0;
  bool  full_ = true;
  // touch
  bool  down_ = false, moved_ = false, longFired_ = false, pendingTap_ = false;
  uint32_t downMs_ = 0, pendingTapMs_ = 0;
  int16_t downX_ = 0, downY_ = 0, tapX_ = 0, tapY_ = 0;
  // stats
  uint32_t fpsT0_ = 0, fpsFrames_ = 0, busyUs_ = 0, pushedPx_ = 0;

  void addDirty(Rect r) {
    Rect o;
    if (!overlap(r, { 0, 0, W, H }, o)) return;
    if (nd_ < (int)(sizeof(dirty_) / sizeof(dirty_[0]))) dirty_[nd_++] = o;
    else full_ = true;
  }

  // ---- motion ----
  void step(float dt, uint32_t now) {
    float v = BASE_SPEED * kSpeeds[speedIdx_];
    float nx = 0, ny = 0;
    if (tilt_) {                         // gentle drift downhill; walls stay classic
      int16_t ax, ay;
      { ModelLock lk; ax = model.ax; ay = model.ay; }
      nx = constrain(-(float)ax / 4096.0f, -1.0f, 1.0f) * 30.0f;
      ny = constrain(-(float)ay / 4096.0f, -1.0f, 1.0f) * 30.0f;
    }
    t_ += dt;
    x_ += (vx_ * v + nx) * dt;
    y_ += (vy_ * v + ny) * dt;
    bool hx = false, hy = false;
    if (x_ <= minX_) { x_ = minX_ + (minX_ - x_); vx_ = 1;  hx = true; }
    if (x_ >= maxX_) { x_ = maxX_ - (x_ - maxX_); vx_ = -1; hx = true; }
    if (y_ <= minY_) { y_ = minY_ + (minY_ - y_); vy_ = 1;  hy = true; }
    if (y_ >= maxY_) { y_ = maxY_ - (y_ - maxY_); vy_ = -1; hy = true; }
    x_ = constrain(x_, minX_, maxX_);
    y_ = constrain(y_, minY_, maxY_);

    float tol = CORNER_TOL_PX / v;       // seconds of travel = 2.5 px
    if (hx && hy) {
      corner(now, false);
    } else if (hx) {
      if (pendY_ && t_ - lastHitYT_ <= tol) corner(now, true);
      else { wall(); lastHitXT_ = t_; pendX_ = true; }
    } else if (hy) {
      if (pendX_ && t_ - lastHitXT_ <= tol) corner(now, true);
      else { wall(); lastHitYT_ = t_; pendY_ = true; }
    }

    for (auto &c : conf_) {
      if (!c.live) continue;
      c.vy += 260.0f * dt;
      c.x += c.vx * dt; c.y += c.vy * dt;
      c.life -= dt;
      if (c.life <= 0 || c.x < -4 || c.x > W + 4 || c.y > H + 4) c.live = false;
    }
  }

  void nextColor() {
    colorIdx_ = (colorIdx_ + 1 + random(NPAL - 1)) % NPAL;   // never the same twice
    colorChanged_ = true;
  }

  void wall() {
    bounces_++;
    nextColor();
    if (hud_) hudDirty_ = true;
  }

  // halfCounted: the first wall of this corner was hit a frame earlier and
  // already counted + recoloured; a corner is one bounce, not two.
  void corner(uint32_t now, bool halfCounted) {
    pendX_ = pendY_ = false;
    if (!halfCounted) { bounces_++; nextColor(); }
    corners_++; cornersAll_++;
    if (!saver) {
      Preferences p;
      p.begin("dvd", false);
      p.putUInt("corners", cornersAll_);
      p.end();
      hapticBuzz(255, 90); hapticBuzz(0, 70); hapticBuzz(255, 160);
    }
    flashUntil_ = now + FLASH_MS;
    showToast("CORNER!", kPalette[colorIdx_], TOAST_MS, now);
    burst();
    if (hud_) hudDirty_ = true;
    EWLOGI("DVD", "CORNER t=%.2f at %.0f,%.0f bounces=%lu corners=%lu all=%lu",
           t_, x_, y_, (unsigned long)bounces_, (unsigned long)corners_,
           (unsigned long)cornersAll_);
  }

  void burst() {
    // From the corner the logo is in, spray into the screen.
    float cx = vx_ > 0 ? x_ : x_ + gLW, cy = vy_ > 0 ? y_ : y_ + gLH;
    for (int i = 0; i < NCONF; i++) {
      Conf &c = conf_[i];
      if (c.drawn) { addDirty({ c.px, c.py, 3, 3 }); c.drawn = false; }
      float a = random(0, 1000) / 1000.0f * 1.5708f;      // quarter circle
      float sp = 90.0f + random(0, 160);
      c.x = cx; c.y = cy;
      c.vx = vx_ * cosf(a) * sp;
      c.vy = vy_ * sinf(a) * sp - 60.0f;
      c.life = 1.0f + random(0, 600) / 1000.0f;
      c.c = kPalette[random(NPAL)];
      c.live = true;
    }
  }

  void cycleSpeed() {
    speedIdx_ = (speedIdx_ + 1) % 3;
    char b[16];
    snprintf(b, sizeof b, "%ux", kSpeeds[speedIdx_]);
    showToast(b, aura::kText, SPEED_TOAST_MS, millis());
    savePrefs();
    hudDirty_ = true;
    EWLOGI("DVD", "speed=%ux", kSpeeds[speedIdx_]);
  }

  void showToast(const char *s, uint16_t col, uint32_t ms, uint32_t now) {
    if (now < toastUntil_) toastDirty_ = true;     // replace an old one in place
    strncpy(toastText_, s, sizeof toastText_ - 1);
    toastCol_ = col;
    toastUntil_ = now + ms;
  }

  void savePrefs() {
    if (saver) return;
    Preferences p;
    p.begin("dvd", false);
    p.putBool("hud", hud_); p.putBool("tilt", tilt_); p.putUChar("speed", speedIdx_);
    p.end();
  }

  // ---- HUD ----
  static Rect hudTopRect()    { return { 40, 16, 160, 24 }; }
  static Rect hudBottomRect() { return { 18, 240, 204, 26 }; }
  static Rect chipRect(int i) { return { (int16_t)(22 + i * 68), 242, 60, 22 }; }
  static Rect toastRect()     { return { 36, 122, 168, 36 }; }

  void singleTap(int16_t x, int16_t y) {
    if (hud_) {
      for (int i = 0; i < 3; i++) {
        Rect r = chipRect(i);
        if (x >= r.x - 4 && x < r.x + r.w + 4 && y >= r.y - 10 && y < r.y + r.h + 10) {
          chipTap(i);
          return;
        }
      }
    }
    hud_ = !hud_;
    hudDirty_ = true;
    savePrefs();
    EWLOGI("DVD", "hud=%d", hud_);
  }

  void chipTap(int i) {
    if (i == 0) { cycleSpeed(); return; }
    if (i == 1) {
      tilt_ = !tilt_;
      showToast(tilt_ ? "TILT ON" : "TILT OFF", aura::kText, SPEED_TOAST_MS, millis());
      EWLOGI("DVD", "tilt=%d", tilt_);
    } else {
      bool on = !dvdSaverEnabled();
      Preferences p;
      p.begin("dvd", false); p.putBool("saver", on); p.end();
      gSaverPref = on ? 1 : 0;
      showToast(on ? "SAVER ON" : "SAVER OFF", aura::kText, SPEED_TOAST_MS, millis());
      EWLOGI("DVD", "saver=%d", on);
    }
    savePrefs();
    hudDirty_ = true;
  }

  void drawHud(Arduino_GFX *g) {
    char b[48];
    snprintf(b, sizeof b, "%lu bounce%s  %lu corner%s", (unsigned long)bounces_,
             bounces_ == 1 ? "" : "s", (unsigned long)corners_, corners_ == 1 ? "" : "s");
    auraTextCentered(g, W / 2, 18, b, 1, aura::kTextDim);
    snprintf(b, sizeof b, "all-time corners %lu", (unsigned long)cornersAll_);
    auraTextCentered(g, W / 2, 30, b, 1, aura::kLine);
    const char *lbl[3];
    char sp[8];
    snprintf(sp, sizeof sp, "%ux", kSpeeds[speedIdx_]);
    lbl[0] = sp; lbl[1] = "TILT"; lbl[2] = "SAVER";
    bool on[3] = { speedIdx_ > 0, tilt_, dvdSaverEnabled() };
    for (int i = 0; i < 3; i++) {
      Rect r = chipRect(i);
      auraPill(g, r.x, r.y, r.w, r.h, on[i] ? aura::kCardHi : aura::kCard,
               on[i] ? aura::kText : aura::kTextDim, lbl[i], 1);
    }
  }

  void drawToast(Arduino_GFX *g) {
    Rect r = toastRect();
    auraCard(g, r.x, r.y, r.w, r.h, r.h / 2, aura::kCard);
    g->drawRoundRect(r.x, r.y, r.w, r.h, r.h / 2, toastCol_);
    auraFontCentered(g, &FreeSansBold12pt7b, W / 2, r.y + 26, toastText_, toastCol_);
  }

  // ---- compositing ----
  void paint(const Rect &r) {
    int rowsMax = STRIP_PX / r.w;
    Arduino_DataBus *bus = displayBus();
    Arduino_TFT *tft = static_cast<Arduino_TFT *>(gfx);   // displayBegin() made an ST7789
    for (int16_t y = r.y; y < r.y + r.h; y += rowsMax) {
      int16_t rows = min((int)(r.y + r.h - y), rowsMax);
      Rect c = { r.x, y, r.w, rows };
      compose(c);
      uint32_t n = (uint32_t)c.w * c.h;
      tft->startWrite();
      tft->writeAddrWindow(c.x, c.y, c.w, c.h);
      if (bus) bus->writePixels(buf_, n);         // may byte-swap buf_ in place: fine
      tft->endWrite();
      pushedPx_ += n;
    }
  }

  void compose(const Rect &c) {
    uint32_t n = (uint32_t)c.w * c.h;
    for (uint32_t i = 0; i < n; i++) buf_[i] = bg_;
    chunk_.rx = c.x; chunk_.ry = c.y; chunk_.rw = c.w; chunk_.rh = c.h;
    Rect o;
    if (hud_ && (overlap(c, hudTopRect(), o) || overlap(c, hudBottomRect(), o))) drawHud(&chunk_);

    // Logo (alpha mask) in the current colour.
    uint16_t col = kPalette[colorIdx_];
    if (overlap(c, { lx_, ly_, gLW, gLH }, o)) {
      for (int16_t y = o.y; y < o.y + o.h; y++) {
        const uint8_t *m = gLogo + (y - ly_) * gLW + (o.x - lx_);
        uint16_t *d = buf_ + (y - c.y) * c.w + (o.x - c.x);
        for (int16_t x = 0; x < o.w; x++) {
          uint8_t a = m[x];
          if (a == 255) d[x] = col;
          else if (a) d[x] = blend565(d[x], col, a);
        }
      }
    }
    for (auto &k : conf_) {
      if (!k.live) continue;
      if (overlap(c, { (int16_t)k.x, (int16_t)k.y, 3, 3 }, o))
        for (int16_t y = o.y; y < o.y + o.h; y++)
          for (int16_t x = o.x; x < o.x + o.w; x++) buf_[(y - c.y) * c.w + (x - c.x)] = k.c;
    }
    if (millis() < toastUntil_ && overlap(c, toastRect(), o)) drawToast(&chunk_);
  }
};

DvdEngine gEngine;

}  // namespace

// ---------------------------------------------------------------- the app
class DvdView : public View {
public:
  void onEnter() override { gEngine.enter(false); }
  void onExit() override { gEngine.exit(); }
  void render() override { gEngine.frame(); }
  uint16_t desiredFrameMs() const override { return gEngine.frameMs(); }
  void onEvent(const Event &e) override {
    if (e.type == EventType::ButtonShort) { switchTo(Screen::AppList); return; }
    gEngine.onEvent(e);
  }
};

static DvdView gDvdView;
View *dvdViewPtr() { return &gDvdView; }

// ---------------------------------------------------------------- screensaver
bool dvdSaverEnabled() {
  if (gSaverPref < 0) {                 // read NVS once; chipTap() keeps it current
    Preferences p;
    p.begin("dvd", true);
    gSaverPref = p.getBool("saver", false) ? 1 : 0;
    p.end();
  }
  return gSaverPref == 1;
}
void     dvdSaverEnter()   { gEngine.enter(true); }
void     dvdSaverExit()    { gEngine.exit(); }
void     dvdSaverRender()  { gEngine.frame(); }
uint16_t dvdSaverFrameMs() { return 40; }   // 25 fps: lighter on the battery than the app

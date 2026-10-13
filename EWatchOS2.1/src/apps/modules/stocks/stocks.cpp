// stocks — see stocks.h for the overview and stocks_store.h for the protocol.
//
// Rendering: everything is drawn into the shared frame canvas (PSRAM) and only
// the bands that changed are pushed with startWrite + writeAddrWindow +
// bus->writePixels (a canvas flush() sends one pixel at a time: ~49 ms per
// frame). The header band (name, price, change, zoom chips) is pushed when
// its content changes; the chart band every frame while a live feed scrolls
// it (~20 fps), otherwise only when data or the scale changes.
//
// Serial ownership: while the Stocks screen is up it pauses the OS console
// (ewlogConsolePause) and the RX task reads; otherwise the RX task stays off
// Serial. With `keepcon 1` (ewt / ewsim_host) the console keeps Serial and
// forwards ">>" lines to stocksFeedLine() instead (ewlog.cpp).
#include <Arduino.h>
#include <Arduino_GFX_Library.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/semphr.h>
#include <esp_heap_caps.h>
#include <string.h>
#include <stdlib.h>
#include <math.h>
#include <stddef.h>

#include "stocks.h"
#include "stocks_store.h"
#include "display.h"   // gfx, frameCanvas, displayBus
#include "haptic.h"    // hapticBuzz
#include "model.h"     // model + ModelLock
#include "ewlog.h"     // ewlogConsolePause
#include "ui_style.h"  // aura palette + helpers
#include "safe_canvas.h"

#include "FreeSansBold24pt7b.h"
#include "FreeSansBold12pt7b.h"
#include "FreeSans12pt7b.h"

using namespace stk;

// ---------------------------------------------------------------------------
// Shared store. Written by the RX task / console, read by the render task.
// ---------------------------------------------------------------------------
static Store             g_st;
static Ticker           *g_mem    = nullptr;   // kMaxTick tickers (~104 KB, PSRAM)
static SemaphoreHandle_t g_mutex  = nullptr;
static TaskHandle_t      g_rxTask = nullptr;
static volatile bool     g_viewActive = false;
static portMUX_TYPE      g_initMux = portMUX_INITIALIZER_UNLOCKED;

static bool ensureStore() {
  if (g_mutex && g_mem) return true;
  SemaphoreHandle_t m = xSemaphoreCreateMutex();
  Ticker *mem = (Ticker *)heap_caps_malloc(sizeof(Ticker) * kMaxTick,
                                           MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!mem) mem = (Ticker *)malloc(sizeof(Ticker) * kMaxTick);
  bool used = false;
  portENTER_CRITICAL(&g_initMux);
  if (!g_mutex && m && mem) {
    storeInit(g_st, mem);
    g_mem = mem;
    g_mutex = m;
    used = true;
  }
  portEXIT_CRITICAL(&g_initMux);
  if (!used) {
    if (m) vSemaphoreDelete(m);
    if (mem) free(mem);
  }
  return g_mutex && g_mem;
}

static void nudgeRenderer() {
  if (!g_viewActive) return;       // don't wake other screens for data they don't show
  ModelLock lk;
  model.revision++;
}

// REPLAY (recorded real prices played back) is accepted only from the console
// in a simulator build; the RX task and every watch build reject it.
#if defined(EWSIM_HOST)
static const bool kReplayOk = true;
#else
static const bool kReplayOk = false;
#endif

static void feedLine(const char *line, bool fromConsole);

void stocksFeedLine(const char *line) { feedLine(line, true); }

static void feedLine(const char *line, bool fromConsole) {
  if (!line || line[0] != '>' || line[1] != '>') return;
  if (!ensureStore()) return;
  char buf[512];
  size_t n = strnlen(line, sizeof(buf));
  if (n >= sizeof(buf)) return;    // overlong: drop, never parse a cut line
  memcpy(buf, line, n + 1);
  xSemaphoreTake(g_mutex, portMAX_DELAY);
  bool ok = storeApplyLine(g_st, buf, millis(), kReplayOk && fromConsole);
  xSemaphoreGive(g_mutex);
  if (ok) nudgeRenderer();
}

// ---------------------------------------------------------------------------
// RX task: assembles lines from USB CDC while the Stocks screen owns Serial.
// ---------------------------------------------------------------------------
static void stocksRxTask(void *) {
  static char buf[512];
  size_t len = 0;
  bool over = false;
  for (;;) {
    if (!g_viewActive || !ewlogConsolePaused()) {
      len = 0; over = false;           // drop any half line
      vTaskDelay(pdMS_TO_TICKS(50));
      continue;
    }
    while (Serial.available() > 0) {
      int c = Serial.read();
      if (c < 0) break;
      if (c == '\n') {
        buf[len] = '\0';
        if (len > 0 && !over) feedLine(buf, false);  // a cut line is never parsed
        len = 0; over = false;
      } else if (c != '\r') {
        if (len < sizeof(buf) - 1) buf[len++] = (char)c;
        else over = true;
      }
    }
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

static void ensureStoreAndTask() {
  if (!ensureStore()) return;
  if (!g_rxTask) {
    xTaskCreatePinnedToCore(stocksRxTask, "stocksRx", 4096, nullptr, 2, &g_rxTask, 0);
  }
}

// ---------------------------------------------------------------------------
// Layout + colours
// ---------------------------------------------------------------------------
// EW_STOCKS_ROT (build flag): 0 = portrait (default), 3 = landscape turned
// 90 deg counter-clockwise (USB port up), 1 = landscape 90 deg clockwise.
// Landscape draws 280x240 into its own canvas and turns the panel only while
// Stocks is open (display.h displaySetRotation); the rest of the OS stays
// portrait. e.g. PLATFORMIO_BUILD_FLAGS=-DEW_STOCKS_ROT=3 EW_APPS=stocks ewt flash
#ifndef EW_STOCKS_ROT
#define EW_STOCKS_ROT 0
#endif
#if EW_STOCKS_ROT == 1 || EW_STOCKS_ROT == 3
#define STOCKS_LANDSCAPE 1
static const int16_t W = 280, H = 240;
static const int16_t BADGE_Y = 8, PRICE_Y = 64, ROW_Y = 72;   // header rows
static const int16_t HDR_H  = 114;             // header band rows [0, HDR_H)
static const int16_t CHIP_Y = 92, CHIP_H = 18;
static const int16_t CHIP_X0 = 4, CHIP_STEP = 46, CHIP_W = 42;
static const int16_t CH_X = 6, CH_W = 268;     // plot columns
static const int16_t CH_Y = 120, CH_H = 78;    // plot rows [CH_Y, CH_Y + CH_H)
static const int16_t DOT_Y = 228, AUTO_DY = 8;
static const int16_t WAIT_Y = -24;             // "Waiting for data" block shift
#else
#define STOCKS_LANDSCAPE 0
static const int16_t W = 240, H = 280;
static const int16_t BADGE_Y = 11, PRICE_Y = 76, ROW_Y = 87;
static const int16_t HDR_H  = 124;             // header band rows [0, HDR_H)
static const int16_t CHIP_Y = 104, CHIP_H = 18;
static const int16_t CHIP_X0 = 4, CHIP_STEP = 39, CHIP_W = 36;
static const int16_t CH_X = 6, CH_W = 228;     // plot columns
static const int16_t CH_Y = 132, CH_H = 92;    // plot rows [CH_Y, CH_Y + CH_H)
static const int16_t DOT_Y = 258, AUTO_DY = 10;
static const int16_t WAIT_Y = 0;
#endif
static const int16_t AX_Y = CH_Y + CH_H + 2;   // time-axis line

// The canvas Stocks draws into: the shared 240x280 frame canvas, or (landscape)
// a 280x240 one of its own (PSRAM, allocated on first use, kept).
static Arduino_Canvas *stocksCanvas() {
#if STOCKS_LANDSCAPE
  static Arduino_Canvas *cv = nullptr;
  if (!cv && gfx) {
    cv = new SafeCanvas(W, H, gfx, 0, 0);
    if (!cv->begin(GFX_SKIP_OUTPUT_BEGIN)) { delete cv; cv = nullptr; }
  }
  return cv;
#else
  return frameCanvas();
#endif
}

static const uint16_t C_UP     = aura::kGreen;
static const uint16_t C_DOWN   = aura::kRed;
static const uint16_t C_TEST   = 0xF81F;       // magenta: fixture data, never real

static inline uint16_t blend(uint16_t a, uint16_t b, uint8_t al) {   // al = weight of a
  uint32_t ra = a >> 11, ga = (a >> 5) & 63, ba = a & 31;
  uint32_t rb = b >> 11, gb = (b >> 5) & 63, bb = b & 31;
  uint32_t r = (ra * al + rb * (255 - al) + 127) / 255;
  uint32_t g = (ga * al + gb * (255 - al) + 127) / 255;
  uint32_t bl = (ba * al + bb * (255 - al) + 127) / 255;
  return (uint16_t)((r << 11) | (g << 5) | bl);
}

// fb pixel ops clipped to the current clip rect
static uint16_t *s_fb = nullptr;
static int16_t s_cx0 = 0, s_cy0 = 0, s_cx1 = W, s_cy1 = H;
static inline void plotA(int x, int y, uint16_t c, float a) {
  if (x < s_cx0 || x >= s_cx1 || y < s_cy0 || y >= s_cy1 || a <= 0.004f) return;
  uint16_t &p = s_fb[y * W + x];
  p = blend(c, p, (uint8_t)(a >= 1.f ? 255 : a * 255.f));
}

// Wu anti-aliased line (single pixel), alpha scales coverage.
static void wuLine(float x0, float y0, float x1, float y1, uint16_t c, float alpha) {
  bool steep = fabsf(y1 - y0) > fabsf(x1 - x0);
  if (steep) { float t = x0; x0 = y0; y0 = t; t = x1; x1 = y1; y1 = t; }
  if (x0 > x1) { float t = x0; x0 = x1; x1 = t; t = y0; y0 = y1; y1 = t; }
  float dx = x1 - x0, g = dx < 1e-4f ? 0.f : (y1 - y0) / dx;
  int xs = (int)floorf(x0 + 0.5f), xe = (int)floorf(x1 + 0.5f);
  float y = y0 + g * ((float)xs - x0);
  for (int x = xs; x <= xe; x++, y += g) {
    int iy = (int)floorf(y);
    float f = y - (float)iy;
    if (steep) { plotA(iy, x, c, (1.f - f) * alpha); plotA(iy + 1, x, c, f * alpha); }
    else       { plotA(x, iy, c, (1.f - f) * alpha); plotA(x, iy + 1, c, f * alpha); }
  }
}

// 2 px core with a soft glow either side.
static void thickLine(float x0, float y0, float x1, float y1, uint16_t c) {
  bool steep = fabsf(y1 - y0) > fabsf(x1 - x0);
  float ox = steep ? 1.f : 0.f, oy = steep ? 0.f : 1.f;
  wuLine(x0 - ox, y0 - oy, x1 - ox, y1 - oy, c, 0.28f);
  wuLine(x0, y0, x1, y1, c, 1.f);
  wuLine(x0 + ox, y0 + oy, x1 + ox, y1 + oy, c, 1.f);
  wuLine(x0 + 2 * ox, y0 + 2 * oy, x1 + 2 * ox, y1 + 2 * oy, c, 0.28f);
}

static void ringA(float cx, float cy, float r, uint16_t c, float a) {
  int n = (int)(r * 6.3f) + 8;
  for (int i = 0; i < n; i++) {
    float th = (float)i * 6.2831853f / (float)n;
    float x = cx + r * cosf(th), y = cy + r * sinf(th);
    int ix = (int)floorf(x), iy = (int)floorf(y);
    float fx = x - ix, fy = y - iy;
    plotA(ix, iy, c, a * (1 - fx) * (1 - fy));
    plotA(ix + 1, iy, c, a * fx * (1 - fy));
    plotA(ix, iy + 1, c, a * (1 - fx) * fy);
    plotA(ix + 1, iy + 1, c, a * fx * fy);
  }
}

static void discA(float cx, float cy, float r, uint16_t c) {
  for (int y = (int)floorf(cy - r - 1); y <= (int)ceilf(cy + r + 1); y++)
    for (int x = (int)floorf(cx - r - 1); x <= (int)ceilf(cx + r + 1); x++) {
      float d = sqrtf((x + 0.5f - cx) * (x + 0.5f - cx) + (y + 0.5f - cy) * (y + 0.5f - cy));
      float a = r + 0.5f - d;
      if (a > 0) plotA(x, y, c, a > 1 ? 1 : a);
    }
}

static void fillRows(uint16_t *fb, int y0, int y1, uint16_t c) {
  uint32_t c2 = ((uint32_t)c << 16) | c;
  uint32_t *p = (uint32_t *)(fb + y0 * W);
  for (int i = 0; i < (y1 - y0) * W / 2; i++) p[i] = c2;
}

static void pushRows(Arduino_Canvas *cv, int y0, int y1) {
  if (y1 <= y0) return;
  Arduino_DataBus *bus = displayBus();
  uint16_t *fb = cv->getFramebuffer();
  if (!bus || !fb) { cv->flush(); return; }
  Arduino_TFT *tft = static_cast<Arduino_TFT *>(gfx);   // displayBegin() made an ST7789
  tft->startWrite();
  tft->writeAddrWindow(0, y0, W, y1 - y0);
  bus->writePixels(fb + y0 * W, (uint32_t)W * (y1 - y0));
  tft->endWrite();
}

static void textAt(Arduino_GFX *g, const GFXfont *f, int16_t x, int16_t y, const char *s, uint16_t c) {
  g->setFont(f);
  g->setTextSize(1);
  g->setTextColor(c);
  g->setCursor(x, y);
  g->print(s);
  g->setFont(nullptr);
}

static int16_t smallW(const char *s) { return (int16_t)(strlen(s) * 6); }

// Status pill (outline + dot + label), right edge at xr. Returns its left x.
static int16_t statusPill(Arduino_GFX *g, int16_t xr, int16_t y, const char *label,
                          uint16_t c, bool dot, float pulse) {
  int16_t w = smallW(label) + (dot ? 18 : 12);
  int16_t x = xr - w;
  g->fillRoundRect(x, y, w, 15, 7, blend(c, aura::kBg, 46));
  g->drawRoundRect(x, y, w, 15, 7, blend(c, aura::kBg, 150));
  int16_t tx = x + 6;
  if (dot) {
    uint16_t dc = blend(c, aura::kBg, (uint8_t)(140 + 115 * pulse));
    g->fillCircle(x + 8, y + 7, 3, dc);
    tx = x + 14;
  }
  g->setFont(nullptr);
  g->setTextSize(1);
  g->setTextColor(c);
  g->setCursor(tx, y + 4);
  g->print(label);
  return x;
}

static uint32_t fnv(uint32_t h, const void *p, size_t n) {
  const uint8_t *b = (const uint8_t *)p;
  for (size_t i = 0; i < n; i++) h = (h ^ b[i]) * 16777619u;
  return h;
}

// ---------------------------------------------------------------------------
// View lifecycle
// ---------------------------------------------------------------------------
static int8_t  s_pendStep = 0, s_pendZoom = 0, s_pendRes = -1;
static bool    s_pendAuto = false;

void StocksView::onEnter() {
  ensureStoreAndTask();
  ewlogConsolePause(true);         // the RX task owns USB serial while we are up
  g_viewActive = true;
  full_ = true;
  lastRev_ = 0xFFFFFFFF;
  headerSig_ = 0;
  scaleInit_ = false;
  scaleKey_ = -1;
  frameMs_ = 0;
  fingerDown_ = false;
  s_pendStep = s_pendZoom = 0; s_pendRes = -1; s_pendAuto = false;
  autoMs_ = millis();
#if STOCKS_LANDSCAPE
  displaySetRotation(EW_STOCKS_ROT);
#endif
  if (gfx) gfx->fillScreen(aura::kBg);
}

void StocksView::onExit() {
  g_viewActive = false;
  frameMs_ = 0;
#if STOCKS_LANDSCAPE
  displaySetRotation(0);           // the next screen draws portrait
#endif
  ewlogConsolePause(false);
}

void StocksView::step(int dir) { s_pendStep += (int8_t)dir; }
void StocksView::zoom(int dir) { s_pendZoom += (int8_t)dir; }

void StocksView::onEvent(const Event &e) {
  if (e.type == EventType::ButtonShort) { switchTo(Screen::AppList); return; }   // also swipe right

  if (e.type == EventType::Touch) {
    fingerDown_ = true; longDone_ = false;
    downX_ = e.x; downY_ = e.y; downMs_ = millis();
    return;
  }
  if (e.type == EventType::TouchHold) {
    if (fingerDown_ && !longDone_ && millis() - downMs_ > 650 &&
        abs((int)e.x - downX_) < 16 && abs((int)e.y - downY_) < 16 &&
        !auraTappedBack(downX_, downY_)) {
      longDone_ = true;
      s_pendAuto = true;
      ModelLock lk; model.revision++;
    }
    return;
  }
  if (e.type == EventType::TouchUp) {
    bool tap = fingerDown_ && !longDone_ && millis() - downMs_ < 450 &&
               abs((int)e.x - downX_) < 16 && abs((int)e.y - downY_) < 16;
    fingerDown_ = false;
    if (!tap) return;
    if (auraTappedBack(downX_, downY_)) { switchTo(Screen::AppList); return; }
    if (downY_ >= CHIP_Y - 4 && downY_ < CHIP_Y + CHIP_H + 4) {
      int i = (downX_ - CHIP_X0) / CHIP_STEP;
      if (i >= 0 && i < kNumRes) s_pendRes = (int8_t)i;
    } else if (downY_ >= HDR_H) {
      step(downX_ < W / 2 ? -1 : +1);
    }
    autoMs_ = millis();
    ModelLock lk; model.revision++;
    return;
  }
  if (e.type == EventType::Gesture) {
    switch (e.gesture) {
      case Gesture::SwipeLeft: step(+1); break;
      case Gesture::SwipeUp:   zoom(-1); break;    // zoom in: shorter window
      case Gesture::SwipeDown: zoom(+1); break;    // zoom out: longer window
      default: return;
    }
    autoMs_ = millis();
    ModelLock lk; model.revision++;
  }
}

// ---------------------------------------------------------------------------
// Render
// ---------------------------------------------------------------------------
struct Hdr {                  // a ticker's header fields (no series)
  char     sym[12];
  char     name[20];
  uint16_t accent;
  uint8_t  dec, status, hasLegacyPct;
  float    price, legacyPct;
  uint32_t priceT;
};
struct Snap {                 // what one frame needs, copied under the lock
  int     count;
  int     cur;
  Hdr     hdr;
  Series  s;                  // the shown zoom level
  int     effRes;
  uint8_t nonEmpty[kNumRes];
  uint16_t accents[kMaxTick];
  double  end;
  bool    live;
  int32_t tz;
  uint32_t rev;
};
static Snap s_snap;           // ~1.6 KB: static, not on the render stack

static void drawWaiting(Arduino_Canvas *cv) {
  uint16_t *fb = cv->getFramebuffer();
  fillRows(fb, 0, H, aura::kBg);
  auraBackChevron(cv, aura::kTextDim);
  auraFontCentered(cv, &FreeSansBold12pt7b, W / 2, 96 + WAIT_Y, "STOCKS", aura::kText);
  auraFontCentered(cv, &FreeSans12pt7b, W / 2, 150 + WAIT_Y, "Waiting for data", aura::kTextDim);
  auraTextCentered(cv, W / 2, 176 + WAIT_Y, "run companions/stocks/", 1, aura::kTextDim);
  auraTextCentered(cv, W / 2, 188 + WAIT_Y, "stocks_feed.py on the Mac", 1, aura::kTextDim);
}

void StocksView::render() {
  if (!gfx) return;
  Arduino_Canvas *cv = stocksCanvas();
  if (!cv || !cv->getFramebuffer() || !ensureStore()) {
    gfx->fillScreen(aura::kBg);
    gfx->setTextColor(aura::kText);
    gfx->setCursor(20, 130);
    gfx->print("Stocks: no memory");
    return;
  }
  const uint32_t ms = millis();
  Snap &S = s_snap;

  // ---- copy what we need under the lock; apply navigation ----
  int quietStep = 0;                 // steps from >>VIEW +/- and auto-cycle
  xSemaphoreTake(g_mutex, portMAX_DELAY);
  S.count = g_st.count;
  if (g_st.nav.pending) {
    if (g_st.nav.pending & 1) {
      int t = g_st.nav.tick;
      if (t == -1) quietStep++;
      else if (t == -2) quietStep--;
      else if (t >= 0 && t < S.count) cur_ = t;
      if (g_st.nav.res >= 0) res_ = g_st.nav.res;
    }
    if (g_st.nav.pending & 2) { autoSecs_ = g_st.nav.autoSecs; autoMs_ = ms; }
    g_st.nav.pending = 0;
  }
  if (s_pendAuto) {
    autoSecs_ = autoSecs_ ? 0 : 5;
    autoMs_ = ms;
    s_pendAuto = false;
    hapticBuzz(60, 40);
  }
  if (autoSecs_ && S.count > 1 && ms - autoMs_ >= (uint32_t)autoSecs_ * 1000u) {
    quietStep++;                     // auto-cycle: no buzz every few seconds
    autoMs_ = ms;
  }
  if (S.count > 0) {
    int stepBy = s_pendStep + quietStep;
    if (stepBy) cur_ = ((cur_ + stepBy) % S.count + S.count) % S.count;
    if (s_pendStep) hapticBuzz(60, 25);   // touch-driven moves only
    if (cur_ >= S.count) cur_ = S.count - 1;
    if (cur_ < 0) cur_ = 0;
  }
  s_pendStep = 0;
  S.cur = cur_;
  if (S.count > 0) {
    const Ticker &T = g_mem[cur_];
    memcpy(S.hdr.sym, T.sym, sizeof(S.hdr.sym));
    memcpy(S.hdr.name, T.name, sizeof(S.hdr.name));
    S.hdr.accent = T.accent; S.hdr.dec = T.dec; S.hdr.status = T.status;
    S.hdr.hasLegacyPct = T.hasLegacyPct; S.hdr.price = T.price; S.hdr.legacyPct = T.legacyPct;
    S.hdr.priceT = T.priceT;
    for (int r = 0; r < kNumRes; r++) S.nonEmpty[r] = T.s[r].n > 0;
    // effective zoom level: the requested one, or the nearest with data
    auto effOf = [&](int want) {
      if (S.nonEmpty[want]) return want;
      for (int d = 1; d < kNumRes; d++) {
        if (want + d < kNumRes && S.nonEmpty[want + d]) return want + d;
        if (want - d >= 0 && S.nonEmpty[want - d]) return want - d;
      }
      return want;
    };
    if (s_pendRes >= 0) { res_ = s_pendRes; hapticBuzz(60, 20); }
    if (s_pendZoom) {
      int dir = s_pendZoom > 0 ? 1 : -1;
      int r = effOf(res_) + s_pendZoom;           // from what is on screen
      while (r >= 0 && r < kNumRes && !S.nonEmpty[r]) r += dir;   // skip empty levels
      if (r >= 0 && r < kNumRes) { res_ = r; hapticBuzz(60, 20); }
    }
    int eff = effOf(res_);
    S.effRes = eff;
    memcpy(&S.s, &T.s[eff], sizeof(Series));
    S.end = windowEnd(T, eff, g_st, ms, &S.live);
    for (int i = 0; i < S.count; i++) S.accents[i] = g_mem[i].accent;
  }
  s_pendRes = -1; s_pendZoom = 0;
  S.tz = g_st.tzOff;
  S.rev = g_st.rev;
  xSemaphoreGive(g_mutex);

  if (S.count == 0) {
    if (full_ || S.rev != lastRev_) {
      drawWaiting(cv);
      pushRows(cv, 0, H);
      full_ = false;
      lastRev_ = S.rev;
      headerSig_ = 0;
    }
    frameMs_ = 0;
    return;
  }

  const Hdr &T = S.hdr;
  const int res = S.effRes;
  {                                  // for ewt / ewsimrec `expect log`
    static int lc = -1, lr = -1, ln = -1;
    if (S.cur != lc || res != lr || S.count != ln) {
      EWLOGI("STOCKS", "show %s res=%s count=%d status=%u", T.sym, kRes[res].label, S.count, T.status);
      lc = S.cur; lr = res; ln = S.count;
    }
  }

  // ---- window, eased right edge and y scale ----
  int key = (int)(fnv(2166136261u, T.sym, strlen(T.sym)) & 0x7FFFFFFF);   // identity, not index
  bool tickerChanged = scaleKey_ != key;
  double target = S.end;
  double span = (double)kRes[res].span;
  if (S.live || tickerChanged || !scaleInit_ || fabs(target - dispEnd_) > span * 0.5) dispEnd_ = target;
  else dispEnd_ += (target - dispEnd_) * 0.3;
  bool endEasing = fabs(target - dispEnd_) > span * 0.002;

  Window w;
  bool haveWin = computeWindow(S.s, res, dispEnd_, w);
  float tLo = 0, tHi = 1;
  if (haveWin) {
    float lo = w.lo, hi = w.hi;
    float range = hi - lo;
    float minR = fabsf(w.last) * 2e-6f;
    float q = powf(10.f, -(float)T.dec);
    if (minR < q) minR = q;
    if (range < minR) { float mid = (hi + lo) * 0.5f; lo = mid - minR * 0.5f; hi = mid + minR * 0.5f; range = minR; }
    tLo = lo - range * 0.12f;
    tHi = hi + range * 0.12f;
  }
  if (tickerChanged || !scaleInit_) { dispLo_ = tLo; dispHi_ = tHi; scaleInit_ = true; }
  else { dispLo_ += (tLo - dispLo_) * 0.3f; dispHi_ += (tHi - dispHi_) * 0.3f; }
  float sr = tHi - tLo;
  bool scaleEasing = fabsf(tLo - dispLo_) > sr * 0.003f || fabsf(tHi - dispHi_) > sr * 0.003f;
  scaleKey_ = key;

  // ---- headline numbers ----
  float price = T.price;
  if (lastPrice_ != price) {
    if (!tickerChanged && lastPrice_ != 0) { flashMs_ = ms; flashUp_ = price > lastPrice_; }
    lastPrice_ = price;
  }
  if (tickerChanged) flashMs_ = 0;
  float pct = 0, chg = 0;
  bool havePct = false;
  if (S.s.untimed && T.hasLegacyPct) { pct = T.legacyPct; havePct = true; }
  else if (haveWin && w.first != 0) { chg = w.last - w.first; pct = chg / w.first * 100.f; havePct = true; }
  bool up = pct >= 0;
  uint16_t lineC = up ? C_UP : C_DOWN;

  char ptxt[24], pctTxt[16], chgTxt[24];
  formatPrice(price, T.dec, ',', ptxt, sizeof(ptxt));
  snprintf(pctTxt, sizeof(pctTxt), "%+.2f%%", (double)pct);
  {
    char a[20];
    formatPrice(fabsf(chg), T.dec, ',', a, sizeof(a));
    snprintf(chgTxt, sizeof(chgTxt), "%c%s", chg < 0 ? '-' : '+', a);
  }

  bool liveType = T.status == ST_LIVE || T.status == ST_PROXY || T.status == ST_TEST ||
                  T.status == ST_REPLAY;
  char replayLab[20] = "REPLAY";
  if (T.status == ST_REPLAY && T.priceT) {         // date of the recorded prices, local time
    char d[10];
    formatTime(T.priceT + (uint32_t)S.tz, LF_DMON, d, sizeof(d));
    snprintf(replayLab, sizeof(replayLab), "REPLAY %s", d);
    for (char *c = replayLab; *c; c++) if (*c >= 'a' && *c <= 'z') *c -= 32;
  }
  bool stale = liveType && !S.live;
  float flashT = flashMs_ ? (float)(ms - flashMs_) / 700.f : 1.f;
  if (flashT > 1.f) flashT = 1.f;
  float pulse = 0.5f + 0.5f * sinf((float)(ms % 1400) * 6.2831853f / 1400.f);

  // ---- header band ----
  uint32_t sig = 2166136261u;
  sig = fnv(sig, ptxt, strlen(ptxt));
  sig = fnv(sig, pctTxt, strlen(pctTxt));
  sig = fnv(sig, chgTxt, strlen(chgTxt));
  sig = fnv(sig, T.name, strlen(T.name));
  int sigv[8] = { S.cur, res, res_, T.status, stale, autoSecs_ != 0,
                  (int)(flashT * 4), S.live ? (int)(pulse * 2) : 0 };
  sig = fnv(sig, sigv, sizeof(sigv));
  sig = fnv(sig, &T.accent, sizeof(T.accent));
  bool headerDirty = full_ || sig != headerSig_;

  uint16_t *fb = cv->getFramebuffer();
  s_fb = fb;
  if (headerDirty) {
    fillRows(fb, 0, HDR_H, aura::kBg);
    auraBackChevron(cv, aura::kTextDim);
    // ticker badge + name
    int16_t bx = 38, by = BADGE_Y, bw = auraFontWidth(cv, &FreeSansBold12pt7b, T.sym) + 14, bh = 24;
    cv->fillRoundRect(bx, by, bw, bh, 9, T.accent);
    textAt(cv, &FreeSansBold12pt7b, bx + 7, by + 18, T.sym, aura::kBg);
    int16_t nx = bx + bw + 8;
    if (strcmp(T.name, T.sym) != 0) {
      int16_t room = W - 10 - nx;
      if (auraFontWidth(cv, &FreeSans12pt7b, T.name) <= room) {
        textAt(cv, &FreeSans12pt7b, nx, by + 18, T.name, aura::kText);
      } else {
        char nm[24];
        snprintf(nm, sizeof(nm), "%s", T.name);
        int maxc = room / 6;
        if (maxc < (int)strlen(nm) && maxc >= 0) nm[maxc] = '\0';
        cv->setFont(nullptr); cv->setTextSize(1); cv->setTextColor(aura::kText);
        cv->setCursor(nx, by + 9); cv->print(nm);
      }
    }
    // price (flashes green/red on a change)
    const GFXfont *pf = &FreeSansBold24pt7b;
    if (auraFontWidth(cv, pf, ptxt) > W - 14) formatPrice(price, T.dec, 0, ptxt, sizeof(ptxt));
    if (auraFontWidth(cv, pf, ptxt) > W - 14) pf = &FreeSansBold12pt7b;
    uint16_t pc = aura::kText;
    if (flashT < 1.f) pc = blend(aura::kText, flashUp_ ? C_UP : C_DOWN, (uint8_t)(255 * flashT));
    auraFontCentered(cv, pf, W / 2, PRICE_Y, ptxt, pc);
    // status pill (right) and change over the window (left)
    const char *lab = nullptr; uint16_t sc = aura::kTextDim; bool dot = false;
    if (T.status == ST_TEST)            { lab = "TEST DATA"; sc = C_TEST; dot = true; }   // always marked
    else if (T.status == ST_REPLAY)     { lab = replayLab;   sc = aura::kTeal; dot = true; }  // sim only
    else if (stale)                     { lab = "STALE";     sc = aura::kOrange; }
    else if (T.status == ST_LIVE)       { lab = "LIVE";      sc = C_UP;  dot = true; }
    else if (T.status == ST_PROXY)      { lab = "PROXY";     sc = aura::kPurple; dot = true; }
    else if (T.status == ST_DELAYED)    { lab = "DELAYED";   sc = aura::kOrange; }
    else if (T.status == ST_CLOSED)     { lab = "CLOSED";    sc = aura::kTextDim; }
    int16_t pillX = W - 10;
    if (lab) pillX = statusPill(cv, W - 10, ROW_Y, lab, sc, dot && S.live, pulse);
    if (havePct) {
      int16_t x = 14, ty = ROW_Y;
      if (up) cv->fillTriangle(x, ty + 11, x + 12, ty + 11, x + 6, ty + 1, lineC);
      else    cv->fillTriangle(x, ty + 1, x + 12, ty + 1, x + 6, ty + 11, lineC);
      textAt(cv, &FreeSansBold12pt7b, x + 17, ty + 13, pctTxt, lineC);
      int16_t px2 = x + 17 + auraFontWidth(cv, &FreeSansBold12pt7b, pctTxt) + 7;
      if (!S.s.untimed && px2 + smallW(chgTxt) < pillX - 4) {
        cv->setFont(nullptr); cv->setTextSize(1); cv->setTextColor(blend(lineC, aura::kBg, 170));
        cv->setCursor(px2, ty + 5); cv->print(chgTxt);
      }
    }
    // zoom chips
    for (int i = 0; i < kNumRes; i++) {
      int16_t x = CHIP_X0 + i * CHIP_STEP, cw = CHIP_W;
      bool act = i == res, req = i == res_ && res_ != res;
      uint16_t fill = act ? T.accent : aura::kCard;
      uint16_t tc = act ? aura::kBg : (S.nonEmpty[i] ? aura::kText : aura::kLine);
      cv->fillRoundRect(x, CHIP_Y, cw, CHIP_H, 8, fill);
      if (req) cv->drawRoundRect(x, CHIP_Y, cw, CHIP_H, 8, T.accent);
      cv->setFont(nullptr); cv->setTextSize(1); cv->setTextColor(tc);
      cv->setCursor(x + (cw - smallW(kRes[i].label)) / 2, CHIP_Y + 5);
      cv->print(kRes[i].label);
    }
    pushRows(cv, 0, HDR_H);
    headerSig_ = sig;
  }

  // ---- chart band ----
  bool chartDirty = full_ || headerDirty || S.live || scaleEasing || endEasing || S.rev != lastRev_ ||
                    autoSecs_ != 0;
  if (chartDirty) {
    fillRows(fb, HDR_H, H, aura::kBg);
    s_cx0 = 0; s_cy0 = HDR_H; s_cx1 = W; s_cy1 = H;
    // grid
    for (int k = 1; k <= 3; k++) {
      int y = CH_Y + CH_H * k / 4;
      for (int x = CH_X; x < CH_X + CH_W; x += 4) fb[y * W + x] = aura::kLine;
    }
    if (!haveWin) {
      const char *msg = S.s.n ? "No ticks in this window" : "No data at this zoom";
      auraTextCentered(cv, W / 2, CH_Y + CH_H / 2 - 4, msg, 1, aura::kTextDim);
    } else {
      float lo = dispLo_, hi = dispHi_;
      if (hi - lo < 1e-9f) hi = lo + 1e-6f;
      const float plotW = (float)CH_W;
      auto yOf = [&](float v) { return (float)CH_Y + (hi - v) / (hi - lo) * (float)(CH_H - 1); };
      // line samples per column for the gradient
      static float colY[CH_W];
      for (int x = 0; x < CH_W; x++) colY[x] = NAN;
      float px = 0, py = 0;
      float lastX = 0, lastY = 0;
      uint32_t dmin = 0xFFFFFFFFu;
      for (int i = w.i0 + 1; i <= w.i1; i++) {
        uint32_t d = S.s.t[i] - S.s.t[i - 1];
        if (d > 0 && d < dmin) dmin = d;
      }
      for (int i = w.i0; i <= w.i1; i++) {
        float x = pointX(S.s, w, i, plotW), y = yOf(S.s.v[i]);
        if (i > w.i0) {
          int xa = (int)ceilf(px), xb = (int)floorf(x);
          for (int xx = xa; xx <= xb; xx++) {
            if (xx < 0 || xx >= CH_W) continue;
            float f = (x - px) > 1e-4f ? ((float)xx - px) / (x - px) : 1.f;
            colY[xx] = py + (y - py) * f;
          }
        }
        px = x; py = y;
      }
      lastX = px; lastY = py;
      // live: hold the latest price to the right edge ("now")
      if (S.live && !w.compressed)
        for (int xx = (int)ceilf(lastX); xx < CH_W; xx++) if (xx >= 0) colY[xx] = lastY;
      // gradient fill under the line
      const int bottom = CH_Y + CH_H;
      for (int xx = 0; xx < CH_W; xx++) {
        float ly = colY[xx];
        if (isnan(ly)) continue;
        int y0 = (int)ceilf(ly);
        if (y0 < CH_Y) y0 = CH_Y;
        float inv = 1.f / (float)(bottom - y0 + 1);
        for (int y = y0; y < bottom; y++) {
          float a = 0.42f * (1.f - (float)(y - y0) * inv);
          uint16_t &p = fb[y * W + CH_X + xx];
          p = blend(lineC, p, (uint8_t)(a * a * 255.f * 2.2f > 255.f ? 255 : a * a * 255.f * 2.2f));
        }
      }
      // session gaps (compressed x): faint separators
      if (w.compressed && dmin != 0xFFFFFFFFu) {
        for (int i = w.i0 + 1; i <= w.i1; i++)
          if (S.s.t[i] - S.s.t[i - 1] > 3 * dmin) {
            int x = CH_X + (int)pointX(S.s, w, i, plotW);
            for (int y = CH_Y; y < bottom; y += 3) plotA(x, y, aura::kTextDim, 0.5f);
          }
      }
      // current price dashed line
      {
        int y = (int)(lastY + 0.5f);
        if (y >= CH_Y && y < bottom)
          for (int x = CH_X; x < CH_X + CH_W; x++) if ((x / 3) % 2 == 0) plotA(x, y, T.accent, 0.55f);
      }
      // the line (clip to the plot so the off-edge continuity point is cut)
      s_cx0 = CH_X; s_cx1 = CH_X + CH_W; s_cy0 = CH_Y - 2; s_cy1 = bottom + 1;
      bool first = true;
      for (int i = w.i0; i <= w.i1; i++) {
        float x = CH_X + pointX(S.s, w, i, plotW), y = yOf(S.s.v[i]);
        if (!first) thickLine(px, py, x, y, lineC);
        px = x; py = y; first = false;
      }
      if (S.live && !w.compressed) thickLine(px, py, (float)(CH_X + CH_W - 1), py, blend(lineC, aura::kBg, 110));
      // live dot with a pulsing halo
      s_cx0 = 0; s_cx1 = W; s_cy0 = HDR_H; s_cy1 = H;
      float dx = CH_X + lastX, dy = lastY;
      if (S.live) {
        float ph = (float)(ms % 1200) / 1200.f;
        ringA(dx, dy, 4.f + 7.f * ph, lineC, 0.75f * (1.f - ph));
      }
      discA(dx, dy, 3.6f, lineC);
      discA(dx, dy, 1.6f, aura::kText);
      // high / low
      char hl[28], num[20];
      formatPrice(w.hi, T.dec, ',', num, sizeof(num));
      snprintf(hl, sizeof(hl), "H %s", num);
      cv->setFont(nullptr); cv->setTextSize(1);
      cv->setTextColor(aura::kTextDim, aura::kBg);
      cv->setCursor(CH_X + 2, HDR_H + 1); cv->print(hl);
      formatPrice(w.lo, T.dec, ',', num, sizeof(num));
      snprintf(hl, sizeof(hl), "L %s", num);
      cv->setCursor(W - 8 - smallW(hl), HDR_H + 1); cv->print(hl);
      // time axis
      for (int x = CH_X; x < CH_X + CH_W; x++) fb[AX_Y * W + x] = aura::kLine;
      AxisLabel labs[10];
      int nl = axisLabels(S.s, w, res, S.tz, plotW, labs, 10, axisMinGap(res));
      int16_t lastRight = -100;
      for (int i = 0; i < nl; i++) {
        int x = CH_X + (int)(labs[i].x + 0.5f);
        int16_t tw = smallW(labs[i].text);
        int16_t tx = x - tw / 2;
        if (tx < 4) tx = 4;
        if (tx > W - 4 - tw) tx = W - 4 - tw;
        if (tx < lastRight + 5) continue;          // a clamped edge label would touch its neighbour
        lastRight = tx + tw;
        for (int y = AX_Y + 1; y <= AX_Y + 3; y++) if (x >= 0 && x < W) fb[y * W + x] = aura::kTextDim;
        cv->setTextColor(aura::kTextDim);
        cv->setCursor(tx, AX_Y + 6);
        cv->print(labs[i].text);
      }
      if (T.status == ST_CLOSED) auraTextCentered(cv, W / 2, AX_Y + 17, "last session", 1, aura::kLine);
    }
    // page dots in each ticker's accent, auto-cycle progress underneath
    {
      int shown = S.count > kMaxTick ? kMaxTick : S.count;
      int gap = 14, sx = (W - (shown - 1) * gap) / 2;
      for (int i = 0; i < shown && shown > 1; i++) {
        bool on = i == S.cur;
        cv->fillCircle(sx + i * gap, DOT_Y, on ? 4 : 2,
                       on ? S.accents[i] : blend(S.accents[i], aura::kBg, 110));
      }
      if (autoSecs_) {
        float f = (float)(ms - autoMs_) / (autoSecs_ * 1000.f);
        if (f > 1) f = 1;
        int x0 = W / 2 - 40;
        cv->drawFastHLine(x0, DOT_Y + AUTO_DY, 80, aura::kCard);
        cv->drawFastHLine(x0, DOT_Y + AUTO_DY, (int)(80 * f), T.accent);
      }
    }
    pushRows(cv, HDR_H, H);
  }

  full_ = false;
  lastRev_ = S.rev;
  if (S.live) frameMs_ = 50;                    // scrolls with the clock (~20 fps)
  else frameMs_ = (scaleEasing || endEasing || flashT < 1.f) ? 33 : (autoSecs_ ? 100 : 0);
}

// Steps app: see pedometer_view.h. Paints whole frames into the shared PSRAM
// canvas (flicker-free, and slide transitions work), only when something
// shown changed: the step count, the page, or the minute in the corner.
#include <Arduino_GFX_Library.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "pedometer_view.h"
#include "pedometer.h"
#include "display.h"
#include "haptic.h"
#include "ui_kit.h"
#include "ui_style.h"
#include "FreeSansBold24pt7b.h"

using namespace aura;

static PedometerView sView;
View *pedometerViewPtr() { return &sView; }

static const int kPages = 3;

// Ring geometry (page 0).
static const int16_t RCX = 120, RCY = 116, R_OUT = 80, R_IN = 68;
// Goal page controls.
static const int16_t BTN_Y = 128, BTN_H = 46, BTN_W = 96, BTN1_X = 18, BTN2_X = 126;
static const int16_t TOG_CARD_Y = 192, TOG_CARD_H = 56;
static const int16_t TOG_X = 178, TOG_Y = TOG_CARD_Y + 15;

static void fmtThousands(uint32_t v, char *out, size_t n) {
  char tmp[16];
  snprintf(tmp, sizeof tmp, "%lu", (unsigned long)v);
  int len = (int)strlen(tmp), o = 0;
  for (int i = 0; i < len && o < (int)n - 1; i++) {
    out[o++] = tmp[i];
    int rest = len - 1 - i;
    if (rest > 0 && rest % 3 == 0 && o < (int)n - 1) out[o++] = ',';
  }
  out[o] = 0;
}

static void fmtShort(uint32_t v, char *out, size_t n) {   // 9.1k, 12k, 870
  if (v >= 10000) snprintf(out, n, "%luk", (unsigned long)(v / 1000));
  else if (v >= 1000) snprintf(out, n, "%lu.%luk", (unsigned long)(v / 1000), (unsigned long)(v % 1000 / 100));
  else snprintf(out, n, "%lu", (unsigned long)v);
}

// Arc from `from` degrees clockwise from 12 o'clock, `sweep` degrees long.
static void ringArc(Arduino_GFX *d, float from, float sweep, uint16_t c) {
  if (sweep <= 0) return;
  if (sweep > 360) sweep = 360;
  float a0 = from - 90.0f, a1 = a0 + sweep;          // GFX: 0 deg = 3 o'clock, clockwise
  if (a0 < 0) { a0 += 360; a1 += 360; }
  if (a1 > 360.0f) {
    d->fillArc(RCX, RCY, R_OUT, R_IN, a0, 360.0f, c);
    d->fillArc(RCX, RCY, R_OUT, R_IN, 0.0f, a1 - 360.0f, c);
  } else {
    d->fillArc(RCX, RCY, R_OUT, R_IN, a0, a1, c);
  }
}

static void ringCap(Arduino_GFX *d, float deg, uint16_t c) {
  float a = (deg - 90.0f) * (float)M_PI / 180.0f;
  int16_t rm = (R_OUT + R_IN) / 2, rr = (R_OUT - R_IN) / 2;
  d->fillCircle(RCX + (int16_t)lroundf(cosf(a) * rm), RCY + (int16_t)lroundf(sinf(a) * rm), rr, c);
}

static void header(Arduino_GFX *d, const AuraTheme &th, const char *label, uint16_t dot) {
  d->setFont(nullptr);
  d->setTextSize(1);
  d->fillCircle(18, 15, 4, dot);
  d->setTextColor(th.textDim);
  d->setCursor(28, 11);
  d->print(label);
  uint8_t hh, mm;
  { ModelLock lk; hh = model.hour; mm = model.minute; }
  char b[8];
  snprintf(b, sizeof b, "%02u:%02u", hh, mm);
  d->setCursor(W - kGutter - auraTextWidth(b, 1), 11);
  d->print(b);
}

static void pageDots(Arduino_GFX *d, int page) {
  for (int i = 0; i < kPages; i++) {
    int16_t y = H / 2 - 12 + i * 12;
    if (i == page) d->fillRoundRect(W - 7, y - 4, 4, 9, 2, kText);
    else d->fillCircle(W - 5, y, 2, kLine);
  }
}

// ---------------------------------------------------------------- pages
static void drawToday(Arduino_GFX *d, const AuraTheme &th, const PedoSnap &s) {
  header(d, th, s.walking ? "STEPS  \x07 walking" : "STEPS", s.walking ? kGreen : kTeal);

  float frac = s.goal ? (float)s.today / (float)s.goal : 0;
  uint16_t col = s.today >= s.goal ? kGreen : kTeal;
  ringArc(d, 0, 360, th.card);                          // track
  if (frac > 0) {
    float sweep = frac >= 1 ? 360 : 360 * frac;
    ringArc(d, 0, sweep, col);
    if (frac < 1) { ringCap(d, 0, col); ringCap(d, sweep, col); }
  }

  char big[16], sub[32], g[16];
  fmtThousands(s.today, big, sizeof big);
  auraFontCentered(d, &FreeSansBold24pt7b, RCX, RCY + 12, big, kText);
  fmtThousands(s.goal, g, sizeof g);
  if (s.today >= s.goal) snprintf(sub, sizeof sub, "goal %s  done", g);
  else snprintf(sub, sizeof sub, "of %s  %u%%", g, (unsigned)(frac * 100));
  auraTextCentered(d, RCX, RCY + 26, sub, 1, s.today >= s.goal ? kGreen : th.textDim);

  // distance + kcal cards
  uint32_t cm = s.today * PEDO_STRIDE_CM;
  uint32_t kcal = (s.today * PEDO_KCAL_X1000 + 500) / 1000;
  char dist[16], kc[16];
  snprintf(dist, sizeof dist, "%lu.%02lu", (unsigned long)(cm / 100000), (unsigned long)(cm % 100000 / 1000));
  snprintf(kc, sizeof kc, "%lu", (unsigned long)kcal);
  const int16_t cy = 210, ch = 58, cw = (W - 2 * kGutter - 8) / 2;
  const char *lbl[2] = { "DISTANCE", "ENERGY" };
  const char *val[2] = { dist, kc };
  const char *unit[2] = { "km", "kcal" };
  const uint16_t acc[2] = { kBlue, kOrange };
  for (int i = 0; i < 2; i++) {
    int16_t x = kGutter + i * (cw + 8);
    auraCard(d, x, cy, cw, ch, 14, th.card);
    d->setFont(nullptr);
    d->setTextSize(1);
    d->setTextColor(acc[i]);
    d->setCursor(x + 12, cy + 10);
    d->print(lbl[i]);
    d->setTextSize(2);
    d->setTextColor(kText);
    d->setCursor(x + 12, cy + 28);
    d->print(val[i]);
    int16_t vx = x + 12 + auraTextWidth(val[i], 2) + 4;
    d->setTextSize(1);
    d->setTextColor(th.textDim);
    d->setCursor(vx, cy + 35);
    d->print(unit[i]);
  }
}

static void drawWeek(Arduino_GFX *d, const AuraTheme &th, const PedoSnap &s) {
  header(d, th, "LAST 7 DAYS", kPurple);
  uint32_t tot = 0, best = 0, mx = s.goal;
  int days = 0;
  for (int i = 0; i < 7; i++) {
    uint32_t v = s.hist[i];
    tot += v;
    if (v > best) best = v;
    if (v > mx) mx = v;
    if (v) days++;
  }
  mx = mx + mx / 8;                                   // headroom over the tallest
  char b[32], n1[16], n2[16];
  fmtThousands(tot, n1, sizeof n1);
  auraFontCentered(d, &FreeSansBold24pt7b, W / 2, 66, n1, kText);
  auraTextCentered(d, W / 2, 76, "steps in 7 days", 1, th.textDim);

  const int16_t x0 = 20, slot = 29, bw = 19, top = 96, base = 214;
  const int16_t span = base - top;
  // goal line (dashed)
  int16_t gy = base - (int16_t)((uint64_t)s.goal * span / mx);
  for (int16_t x = x0 - 4; x < x0 + 7 * slot - 6; x += 8) d->drawFastHLine(x, gy, 4, kLine);
  static const char kWd[] = "SMTWTFS";
  for (int i = 0; i < 7; i++) {
    int idx = 6 - i;                                    // bar i: oldest left, today right
    uint32_t v = s.hist[idx];
    int16_t x = x0 + i * slot;
    int16_t h = (int16_t)((uint64_t)v * span / mx);
    if (v && h < 4) h = 4;
    bool today = idx == 0;
    uint16_t c = v >= s.goal ? kGreen : (today ? kTeal : 0x3A8B);   // dim teal for past days
    if (h > 0) d->fillRoundRect(x, base - h, bw, h, h >= 8 ? 5 : 2, c);
    else d->drawFastHLine(x, base - 1, bw, kLine);
    if (s.dayKey) {
      char wd[2] = { kWd[(s.weekday + 7 - idx % 7) % 7], 0 };
      d->setFont(nullptr);
      d->setTextSize(1);
      d->setTextColor(today ? kText : th.textDim);
      d->setCursor(x + (bw - 6) / 2 + 1, base + 7);
      d->print(wd);
    }
    if (today && v) {
      fmtShort(v, b, sizeof b);
      int16_t tx = x + bw / 2 - auraTextWidth(b, 1) / 2;
      if (tx + auraTextWidth(b, 1) > W - 12) tx = W - 12 - auraTextWidth(b, 1);
      int16_t ty = base - h - 11;
      if (ty < top - 10) ty = top - 10;
      d->setTextColor(kText);
      d->setCursor(tx, ty);
      d->print(b);
    }
  }
  fmtThousands(days ? tot / (uint32_t)days : 0, n1, sizeof n1);
  fmtThousands(best, n2, sizeof n2);
  snprintf(b, sizeof b, "avg %s   best %s", n1, n2);
  auraTextCentered(d, W / 2, 240, b, 1, th.textDim);
  fmtThousands(s.goal, n1, sizeof n1);
  snprintf(b, sizeof b, "- - goal %s", n1);       // the dashed line (a label on it hit today's value)
  auraTextCentered(d, W / 2, 254, b, 1, kLine);
}

static void drawGoal(Arduino_GFX *d, const AuraTheme &th, const PedoSnap &s, int pressed) {
  header(d, th, "DAILY GOAL", kOrange);
  char g[16];
  fmtThousands(s.goal, g, sizeof g);
  auraFontCentered(d, &FreeSansBold24pt7b, W / 2, 92, g, kText);
  auraTextCentered(d, W / 2, 104, "steps a day", 1, th.textDim);

  const char *lab[2] = { "- 500", "+ 500" };
  const int16_t bx[2] = { BTN1_X, BTN2_X };
  for (int i = 0; i < 2; i++) {
    auraCard(d, bx[i], BTN_Y, BTN_W, BTN_H, BTN_H / 2, pressed == i ? th.cardHi : th.card);
    auraTextCentered(d, bx[i] + BTN_W / 2, BTN_Y + 15, lab[i], 2, i ? kGreen : kText);
  }

  auraCard(d, kGutter, TOG_CARD_Y, W - 2 * kGutter, TOG_CARD_H, 16, th.card);
  d->setFont(nullptr);
  d->setTextSize(1);
  d->setTextColor(kText);
  d->setCursor(kGutter + 12, TOG_CARD_Y + 16);
  d->print("Count with screen off");
  d->setTextColor(th.textDim);
  d->setCursor(kGutter + 12, TOG_CARD_Y + 32);
  d->print(s.sleepCounting ? "wakes ~2x/s, small cost" : "awake only");
  auraToggle(d, TOG_X, TOG_Y, s.sleepCounting ? 1.0f : 0.0f, kGreen);

  char hint[48];
  snprintf(hint, sizeof hint, "stride %d cm   %d.%02d kcal/step", PEDO_STRIDE_CM,
           PEDO_KCAL_X1000 / 1000, PEDO_KCAL_X1000 % 1000 / 10);
  auraTextCentered(d, W / 2, 262, hint, 1, kLine);
}

// ---------------------------------------------------------------- view
void PedometerView::draw(Arduino_GFX *d) {
  AuraTheme th = auraTheme();
  PedoSnap s;
  pedoGetSnap(&s);
  d->fillScreen(th.bg);
  if (page == 0) drawToday(d, th, s);
  else if (page == 1) drawWeek(d, th, s);
  else drawGoal(d, th, s, pressed);
  pageDots(d, page);
}

bool PedometerView::paintTo(Arduino_Canvas *cv) {
  if (!cv) return false;
  draw(cv);
  return true;
}

void PedometerView::onEnter() {
  shownVersion = 0;
  shownPage = 0xFF;
  shownMinute = 0xFF;
  pressed = -1;
}

void PedometerView::setPage(int p) {
  page = (uint8_t)((p + kPages) % kPages);
  pressed = -1;
  hapticBuzz(30, 20);
}

void PedometerView::render() {
  if (!gfx) return;
  if (pressed >= 0 && millis() - pressedAt > 150) { pressed = -1; shownVersion = 0; }
  uint8_t mm;
  { ModelLock lk; mm = model.minute; }
  uint32_t v = pedoVersion();
  if (v == shownVersion && page == shownPage && mm == shownMinute) return;
  shownVersion = v; shownPage = page; shownMinute = mm;
  Arduino_Canvas *cv = frameCanvas();
  if (cv) { draw(cv); cv->flush(); }
  else draw(gfx);                                     // no PSRAM canvas: draw direct
}

void PedometerView::onEvent(const Event &e) {
  if (e.type == EventType::ButtonShort) { switchToAnimated(Screen::AppList, Trans::PopRight); return; }
  if (e.type == EventType::Gesture) {
    if (e.gesture == Gesture::SwipeUp)   { setPage(page + 1); return; }
    if (e.gesture == Gesture::SwipeDown) { setPage(page - 1); return; }
    if (e.gesture == Gesture::SingleTap && page < 2) { setPage(page + 1); return; }
    return;
  }
  if (e.type != EventType::Touch || page != 2) return;
  PedoSnap s;
  pedoGetSnap(&s);
  if (uiInRect(e.x, e.y, BTN1_X, BTN_Y, BTN_W, BTN_H)) {
    pedoSetGoal(s.goal > 1000 ? s.goal - 500 : 500);
    pressed = 0; pressedAt = millis(); hapticBuzz(35, 40);
  } else if (uiInRect(e.x, e.y, BTN2_X, BTN_Y, BTN_W, BTN_H)) {
    pedoSetGoal(s.goal + 500);
    pressed = 1; pressedAt = millis(); hapticBuzz(35, 40);
  } else if (uiInRect(e.x, e.y, kGutter, TOG_CARD_Y, W - 2 * kGutter, TOG_CARD_H)) {
    pedoSetSleepCounting(!s.sleepCounting);
    hapticBuzz(40, 40);
  }
}

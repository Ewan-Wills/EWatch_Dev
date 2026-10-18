// Casino app shell: chip bank + NVS, menu, stats, bankrupt/refill page,
// shared widgets, event routing and the console test hooks.
#include <Arduino.h>
#include <Preferences.h>
#include <esp_random.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include "casino_view.h"
#include "casino_app.h"
#include "haptic.h"
#include "ewlog.h"
#include "power_mgr.h"
#include "model.h"
#include "power_mgr.h"

namespace cz {

App app;

// ------------------------------------------------------------------ bank / NVS
static const uint8_t kSaveVer = 1;

static void load() {
  Preferences p;
  if (!p.begin("ewcasino", true)) return;
  if (p.getUChar("ver", 0) == kSaveVer && p.getBytesLength("bank") == sizeof(Bank))
    p.getBytes("bank", &app.bank, sizeof(Bank));
  if (p.getBytesLength("bets") == sizeof app.betIdx) p.getBytes("bets", app.betIdx, sizeof app.betIdx);
  p.end();
  for (int i = 0; i < kGames; i++) if (app.betIdx[i] >= kBetSteps) app.betIdx[i] = 1;
}

void save() {
  Preferences p;
  if (!p.begin("ewcasino", false)) return;
  p.putUChar("ver", kSaveVer);
  p.putBytes("bank", &app.bank, sizeof(Bank));
  p.putBytes("bets", app.betIdx, sizeof app.betIdx);
  p.end();
}

int32_t shownTarget() { return app.bank.chips - app.hidden; }
void reveal(int32_t amount) {
  app.hidden -= amount;
  if (app.hidden < 0) app.hidden = 0;
}

uint32_t today() {
  ModelLock lk;
  return (uint32_t)model.year * 10000u + model.month * 100u + model.day;
}

void buzz(uint8_t s, uint16_t ms) { hapticBuzz(s, ms); }
void bigWinBuzz() { hapticBuzz(230, 90); hapticBuzz(0, 60); hapticBuzz(230, 90); hapticBuzz(255, 160); }

// ------------------------------------------------------------------ pages
enum class Page : uint8_t { Menu, Game, Stats, Bankrupt };
static Page sPage = Page::Menu;
static GameView *sGame = nullptr;
static uint32_t sPageMs = 0;         // when the page opened
static bool sRefilled = false;       // bankrupt page: refill granted this visit
static bool sNoRefillLogged = false;
static bool sWantBankrupt = false;
static int16_t sPressX = 0, sPressY = 0;

static GameView *gameFor(int i) {
  switch (i) {
    case G_SLOTS: return slotsGame();
    case G_BLACKJACK: return blackjackGame();
    case G_ROULETTE: return rouletteGame();
    case G_COIN: return coinGame();
    default: return diceGame();
  }
}
static const char *const kGameName[kGames] = {"SLOTS", "BLACKJACK", "ROULETTE", "COIN FLIP", "DICE"};

void requestBankrupt() { sWantBankrupt = true; }

static void openPage(Page p) {
  sPage = p;
  sPageMs = millis();
  app.pressed = -1;
  if (p == Page::Bankrupt) { sRefilled = false; sNoRefillLogged = false; }
}

static void openGame(int i) {
  sGame = gameFor(i);
  if (app.bank.broke() && sGame->idle()) { openPage(Page::Bankrupt); return; }
  sGame->enter();
  openPage(Page::Game);
  EWLOGI("CASINO", "open %s", kGameName[i]);
}

// ------------------------------------------------------------------ widgets
void drawChipIcon(const Target &t, float cx, float cy, float r, uint16_t c) {
  if (!t.rows((int)(cy - r - 1), (int)(cy + r + 1))) return;
  disc(t, cx, cy, r, c);
  for (int i = 0; i < 6; i++) {               // edge stripes
    float a = i * kTau / 6;
    disc(t, cx + cosf(a) * r * 0.78f, cy + sinf(a) * r * 0.78f, r * 0.17f, kCream);
  }
  disc(t, cx, cy, r * 0.55f, shade(c, 200));
  ring(t, cx, cy, r * 0.5f, r * 0.58f, kCream);
}

static bool sFilm = false, sFilmArmedOnce = false;   // film mode (see filmArm)
static uint32_t sFilmSeed[kGames] = {0};              // per game, used by that game's first round after arming

// Film mode: dice (the last game of the take) is always all-in, so the take ends on exactly 0 tokens even if
// an extra round happened earlier (a second wrist flick, a resent shake).
int32_t App::bet(Game g) const {
  if (sFilm && g == G_DICE && bank.chips >= kBets[0]) return bank.chips;
  return kBets[betIdx[g]];
}

void drawHeader(StripGfx &g, const Target &t, const char *title) {
  if (!t.rows(0, 44)) return;
  char buf[20];
  fmtChips(buf, (int32_t)lroundf(app.shown));
  int16_t w = textWidth(g, kFontB12, buf);
  int16_t x0 = 120 - (w + 22) / 2;
  if (sFilm) x0 -= 21;                               // room for " TOKENS" (6 x 6 px + gap)
  if (title) {
    text(g, nullptr, 120, 4, title, kDim, CENTER, 1);
    drawChipIcon(t, x0 + 8, 25, 8, kRed);
    text(g, kFontB12, x0 + 22, 33, buf, kCream, LEFT);
    if (sFilm) text(g, nullptr, x0 + 26 + w, 25, "TOKENS", kGold, LEFT, 1);
  } else {
    drawChipIcon(t, x0 + 8, 20, 8, kRed);
    text(g, kFontB12, x0 + 22, 28, buf, kCream, LEFT);
    if (sFilm) text(g, nullptr, x0 + 26 + w, 20, "TOKENS", kGold, LEFT, 1);
  }
}

void pill(StripGfx &g, const Rect &r, const char *label, uint16_t bg, uint16_t fg, bool pressed,
          bool on, bool dim, const GFXfont *font) {
  if (!g.target().rows(r.y - 3, r.y + r.h + 3)) return;
  if (dim) { bg = shade(bg, 110); fg = shade(fg, 120); }
  if (pressed) bg = mix(bg, 0xFFFF, 70);
  if (on) fillRound(g, r.x - 3, r.y - 3, r.w + 6, r.h + 6, r.h / 2 + 3, kGold);
  fillRound(g, r.x, r.y + 2, r.w, r.h, r.h / 2, shade(bg, 120));          // bevel shadow
  fillRound(g, r.x, r.y, r.w, r.h - 2, r.h / 2, bg);
  if (font) text(g, font, r.x + r.w / 2, r.y + r.h / 2 + 7, label, fg);
  else text(g, nullptr, r.x + r.w / 2, r.y + r.h / 2 - 4, label, fg, CENTER, 1);
}

void drawBetRow(StripGfx &g, const Target &t, Game game, const char *action, bool en, uint16_t ac) {
  if (!t.rows(210, 266)) return;
  bool canDown = app.betIdx[game] > 0;
  bool canUp = app.betIdx[game] + 1 < kBetSteps && kBets[app.betIdx[game] + 1] <= shownTarget();
  // - and + : round buttons
  const Rect *rs[2] = {&kMinus, &kPlus};
  for (int i = 0; i < 2; i++) {
    const Rect &r = *rs[i];
    bool ok = en && (i ? canUp : canDown);
    uint16_t bg = app.pressed == (i ? B_PLUS : B_MINUS) ? kBtnHi : kBtn;
    if (!ok) bg = shade(bg, 140);
    float cx = r.x + r.w / 2.f, cy = r.y + r.h / 2.f;
    disc(t, cx, cy + 1.5f, 21, shade(bg, 110));
    disc(t, cx, cy, 21, bg);
    uint16_t fg = ok ? kCream : kDim;
    fillRect(t, (int)cx - 8, (int)cy - 1, 16, 3, fg);
    if (i) fillRect(t, (int)cx - 1, (int)cy - 8, 3, 16, fg);
  }
  // the bet: a chip with the amount under it
  char buf[12];
  fmtChips(buf, app.bet(game));
  drawChipIcon(t, 84, 228, 9, kRed);
  text(g, kFontB12, 84, 258, buf, en ? kGold : shade(kGold, 150));
  pill(g, kAction, action, ac, kCream, app.pressed == B_ACTION, false, !en, kFontB12);
}

int hitBetRow(int x, int y) {
  if (kMinus.in(x, y)) return B_MINUS;
  if (kPlus.in(x, y)) return B_PLUS;
  if (kAction.in(x, y)) return B_ACTION;
  return -1;
}

void betStep(Game game, int dir) {
  int i = app.betIdx[game] + dir;
  if (i < 0 || i >= kBetSteps) return;
  if (dir > 0 && kBets[i] > shownTarget()) { buzz(40, 15); return; }
  app.betIdx[game] = (uint8_t)i;
  buzz(70, 12);
}

void banner(StripGfx &g, const Target &t, int y, const char *s, uint16_t color, uint32_t age) {
  if (!t.rows(y - 22, y + 8)) return;
  int a = age > 200 ? 256 : (int)(age * 256 / 200);
  int dy = age > 200 ? 0 : (int)((200 - age) / 25);
  text(g, kFontB12, 121, y + dy + 1, s, kInk);
  text(g, kFontB12, 120, y + dy, s, mix(kInk, color, a));
}

// Test hook: `casino seed A,B,C` reseeds the PRNG at the start of each of
// the next rounds (one seed per round), so a scripted demo is repeatable.
static uint32_t sSeedQ[8];
static volatile int sSeedQn = 0, sSeedQi = 0;

// Film mode (video shoot, Ewan 2026-10-13): `casino film` arms a scripted run so the rounds land on the
// script whatever is tapped: 960 tokens; slots bet 10 -> three bells (seed 38) = 1,250; blackjack 500 ->
// dealer blackjack (45) = 750; roulette 500 -> 0 (11) = 250; dice 250 -> 2+4 (7, loses on SEVEN/HIGH) = 0 ->
// BROKE -> free refill 500. Play the games in that order. Seeds found with the host logic
// (casino_logic.cpp). While armed: balance labelled TOKENS, screen kept awake. Long-press the menu header
// re-arms it for another take (only after a `casino film` since boot, so normal play can't trigger it).
static void filmArm() {
  app.bank = Bank();
  app.bank.chips = 960;
  app.bank.refillDay = 0;
  app.betIdx[G_SLOTS] = 1;       // 10
  app.betIdx[G_BLACKJACK] = 6;   // 500
  app.betIdx[G_ROULETTE] = 6;    // 500
  app.betIdx[G_DICE] = 5;        // 250
  // One seed per game (not one queue), so a stray extra round of one game doesn't shift the others.
  sFilmSeed[G_SLOTS] = 38; sFilmSeed[G_BLACKJACK] = 45; sFilmSeed[G_ROULETTE] = 11;
  sFilmSeed[G_COIN] = 0;   sFilmSeed[G_DICE] = 7;
  sSeedQi = sSeedQn = 0;
  app.hidden = 0; app.shown = (float)app.bank.chips;
  save();
  sFilm = sFilmArmedOnce = true;
  EWLOGI("CASINO", "film armed chips=%ld", (long)app.bank.chips);
}

bool stake(Game game, int32_t amount) {
  if (app.bank.broke()) { requestBankrupt(); return false; }
  if (sSeedQi < sSeedQn) { app.rng.seed(sSeedQ[sSeedQi++]); app.shoe.pos = kShoeCards; }
  else if (sFilm && sFilmSeed[game]) { app.rng.seed(sFilmSeed[game]); sFilmSeed[game] = 0; app.shoe.pos = kShoeCards; }
  if (amount > app.bank.chips) {               // clamp the bet to what's left
    app.betIdx[game] = (uint8_t)betIndexFor(app.bank.chips);
    amount = app.bet(game);
    buzz(60, 20);
  }
  if (!app.bank.take(amount)) return false;
  return true;
}

// ------------------------------------------------------------------ menu
struct Tile { Rect r; uint16_t c; };
static const Tile kTiles[6] = {
  {{14, 66, 102, 60}, rgb(120, 20, 40)},  {{124, 66, 102, 60}, rgb(16, 90, 54)},
  {{14, 132, 102, 60}, rgb(30, 40, 110)}, {{124, 132, 102, 60}, rgb(120, 84, 10)},
  {{14, 198, 102, 60}, rgb(90, 30, 110)}, {{124, 198, 102, 60}, rgb(50, 50, 58)},
};
static const char *const kTileName[6] = {"SLOTS", "BLACKJACK", "ROULETTE", "COIN FLIP", "DICE", "STATS"};

static void rotQuad(float cx, float cy, float w, float h, float a, float *xs, float *ys) {
  float c = cosf(a), s = sinf(a);
  float px[4] = {-w / 2, w / 2, w / 2, -w / 2}, py[4] = {-h / 2, -h / 2, h / 2, h / 2};
  for (int i = 0; i < 4; i++) { xs[i] = cx + px[i] * c - py[i] * s; ys[i] = cy + px[i] * s + py[i] * c; }
}

static void tileIcon(const Target &t, int i, float cx, float cy) {
  float xs[4], ys[4];
  switch (i) {
    case 0:
      drawSymbolSmall(t, CHERRY, cx - 35, cy - 9, 23, 19);
      drawSymbolSmall(t, SEVEN, cx - 11, cy - 9, 23, 19);
      drawSymbolSmall(t, BELL, cx + 13, cy - 9, 23, 19);
      break;
    case 1:
      rotQuad(cx - 9, cy + 1, 22, 31, -0.2f, xs, ys); texQuad(t, xs, ys, cardTex(0));
      rotQuad(cx + 9, cy, 22, 31, 0.18f, xs, ys); texQuad(t, xs, ys, cardTex(13 + 12));
      break;
    case 2:
      for (int k = 0; k < 37; k++) {
        float a0 = k * kTau / 37, a1 = (k + 1) * kTau / 37;
        float qx[4] = {cx + cosf(a0) * 16, cx + cosf(a1) * 16, cx + cosf(a1) * 9, cx + cosf(a0) * 9};
        float qy[4] = {cy + sinf(a0) * 16, cy + sinf(a1) * 16, cy + sinf(a1) * 9, cy + sinf(a0) * 9};
        RColor col = rouletteColor(kWheelOrder[k]);
        fillQuad(t, qx, qy, col == RColor::Red ? kRed : (col == RColor::Black ? kInk : kGreen));
      }
      ring(t, cx, cy, 16, 18.5f, rgb(120, 70, 30));
      disc(t, cx, cy, 8, kGoldDk);
      disc(t, cx, cy, 4, kGold);
      break;
    case 3:
      rotQuad(cx, cy, 34, 34, 0, xs, ys); texQuad(t, xs, ys, gCoin[0]);
      break;
    case 4:
      rotQuad(cx - 11, cy + 1, 22, 22, -0.25f, xs, ys); texQuad(t, xs, ys, gDie[5]);
      rotQuad(cx + 12, cy - 1, 22, 22, 0.3f, xs, ys); texQuad(t, xs, ys, gDie[3]);
      break;
    default: {
      const int hgt[4] = {10, 18, 13, 24};
      for (int k = 0; k < 4; k++) fillRect(t, (int)cx - 20 + k * 11, (int)cy + 12 - hgt[k], 8, hgt[k], kGold);
      break;
    }
  }
}

static void drawMenu(StripGfx &g, const Target &t) {
  radialFelt(t, 120, 120, rgb(70, 10, 24), rgb(14, 2, 6), 200);
  if (t.rows(0, 60)) {
    text(g, kFontB12, 121, 27, "CASINO", kGoldDk);
    text(g, kFontB12, 120, 26, "CASINO", kGold);
    char buf[20];
    fmtChips(buf, (int32_t)lroundf(app.shown));
    int16_t w = textWidth(g, kFontB12, buf);
    int16_t x0 = 120 - (w + 22) / 2 - (sFilm ? 21 : 0);
    drawChipIcon(t, x0 + 8, 46, 8, kRed);
    text(g, kFontB12, x0 + 22, 54, buf, kCream, LEFT);
    if (sFilm) text(g, nullptr, x0 + 26 + w, 46, "TOKENS", kGold, LEFT, 1);
  }
  for (int i = 0; i < 6; i++) {
    const Rect &r = kTiles[i].r;
    if (!t.rows(r.y - 2, r.y + r.h + 4)) continue;
    uint16_t c = kTiles[i].c;
    if (app.pressed == i) c = mix(c, 0xFFFF, 60);
    fillRound(g, r.x, r.y + 2, r.w, r.h, 12, shade(c, 110));
    fillRound(g, r.x, r.y, r.w, r.h, 12, c);
    tileIcon(t, i, r.x + r.w / 2.f, r.y + 24);
    text(g, nullptr, r.x + r.w / 2, r.y + 46, kTileName[i], kCream, CENTER, 1);
  }
}

static int hitMenu(int x, int y) {
  for (int i = 0; i < 6; i++) if (kTiles[i].r.in(x, y, 2)) return i;
  return -1;
}

// ------------------------------------------------------------------ stats
static void drawStats(StripGfx &g, const Target &t) {
  vgrad(t, 0, H, rgb(30, 30, 40), rgb(6, 6, 10));
  drawHeader(g, t, "STATS");
  char buf[40], n[20];
  const Bank &b = app.bank;
  int y = 66;
  fmtChips(n, b.biggestWin);
  text(g, nullptr, 26, y - 10, "BIGGEST WIN", kDim, LEFT, 1);
  text(g, kFontB12, 214, y + 4, n, kGold, RIGHT);
  y += 26;
  uint32_t total = 0;
  for (int i = 0; i < kGames; i++) {
    total += b.played[i];
    snprintf(buf, sizeof buf, "%lu", (unsigned long)b.played[i]);
    text(g, nullptr, 26, y, kGameName[i], kCream, LEFT, 1);
    text(g, nullptr, 214, y, buf, kCream, RIGHT, 1);
    y += 16;
  }
  snprintf(buf, sizeof buf, "%lu", (unsigned long)total);
  text(g, nullptr, 26, y + 2, "ROUNDS PLAYED", kDim, LEFT, 1);
  text(g, kFontB12, 214, y + 12, buf, kCream, RIGHT);
  y += 30;
  snprintf(buf, sizeof buf, "%lld", (long long)b.wagered);
  text(g, nullptr, 26, y, "CHIPS BET", kDim, LEFT, 1);
  text(g, nullptr, 214, y, buf, kCream, RIGHT, 1);
  y += 16;
  snprintf(buf, sizeof buf, "%lld", (long long)b.returned);
  text(g, nullptr, 26, y, "CHIPS WON BACK", kDim, LEFT, 1);
  text(g, nullptr, 214, y, buf, kCream, RIGHT, 1);
  y += 16;
  if (b.wagered > 0) snprintf(buf, sizeof buf, "%.1f %%", 100.0 * (double)b.returned / (double)b.wagered);
  else snprintf(buf, sizeof buf, "-");
  text(g, nullptr, 26, y, "YOUR RETURN", kDim, LEFT, 1);
  text(g, nullptr, 214, y, buf, kGold, RIGHT, 1);
  text(g, nullptr, 120, 252, "virtual chips only", shade(kDim, 180), CENTER, 1);
}

// ------------------------------------------------------------------ bankrupt
static const uint32_t kBrokeMs = 2400;

static void drawBankrupt(StripGfx &g, const Target &t, uint32_t now) {
  radialFelt(t, 120, 130, rgb(40, 4, 8), rgb(4, 0, 0), 190);
  uint32_t age = now - sPageMs;
  if (!sRefilled || age < kBrokeMs) {
    // an empty chip tray, then the verdict
    for (int i = 0; i < 5; i++) {
      float x = 64 + i * 28;
      if (t.rows(96, 140)) {
        ellipse(t, x, 128, 12, 5, rgb(60, 20, 20));
        ellipse(t, x, 126, 11, 4, rgb(30, 8, 8));
      }
    }
    text(g, kFontB24, 121, 91, "BROKE", kRedDk);
    text(g, kFontB24, 120, 90, "BROKE", kRed);
    text(g, nullptr, 120, 150, "NO CHIPS LEFT", kCream, CENTER, 1);
    if (!sRefilled && age >= kBrokeMs) {
      text(g, kFontB12, 120, 196, "Come back", kCream);
      text(g, kFontB12, 120, 222, "tomorrow", kCream);
      text(g, nullptr, 120, 238, "for 500 free chips", kDim, CENTER, 1);
    }
    return;
  }
  // refill: chips rain down onto the balance
  uint32_t a = age - kBrokeMs;
  for (int i = 0; i < 14; i++) {
    float fall = (a * 0.00055f - i * 0.07f);
    if (fall < 0) continue;
    float y = -20 + fall * fall * 420.f;
    if (y > 200) y = 200 - (i % 4) * 7;
    float x = 50 + ((i * 37) % 140);
    drawChipIcon(t, x, y, 11, (i & 1) ? kRed : rgb(30, 90, 200));
  }
  text(g, kFontB12, 120, 70, "DAILY REFILL", kGold);
  text(g, kFontB24, 120, 128, "+500", kCream);
  drawHeader(g, t, nullptr);
  text(g, nullptr, 120, 244, "tap to play", kDim, CENTER, 1);
}

// ------------------------------------------------------------------ frame
struct DrawCtx { uint32_t now; };
static void drawStrip(StripGfx &g, const Target &t, void *ctx) {
  uint32_t now = ((DrawCtx *)ctx)->now;
  switch (sPage) {
    case Page::Menu: drawMenu(g, t); break;
    case Page::Stats: drawStats(g, t); break;
    case Page::Bankrupt: drawBankrupt(g, t, now); break;
    case Page::Game: if (sGame) sGame->draw(g, t); break;
  }
}

// console mailbox (console task -> render task)
static volatile int32_t sCmdChips = -1;
static volatile uint32_t sCmdSeed = 0;
static volatile bool sCmdSeedSet = false, sCmdPlay = false, sCmdReset = false, sCmdFilm = false;
static volatile bool sActive = false;

static void runConsoleCmds() {
  if (sCmdSeedSet) { app.rng.seed(sCmdSeed); app.shoe.pos = kShoeCards; sCmdSeedSet = false; }
  if (sCmdReset) { app.bank = Bank(); app.hidden = 0; app.shown = (float)app.bank.chips; save(); sCmdReset = false; }
  if (sCmdChips >= 0) {
    app.bank.chips = sCmdChips; app.hidden = 0; app.shown = (float)sCmdChips; save();
    sCmdChips = -1;
  }
  if (sCmdFilm) { sCmdFilm = false; filmArm(); }
  if (sCmdPlay) { sCmdPlay = false; if (sPage == Page::Game && sGame && sGame->idle()) sGame->autoplay(); }
}

}  // namespace cz

using namespace cz;

bool casinoConsole(const char *line) {
  if (strncmp(line, "casino", 6) != 0) return false;
  const char *a = line + 6;
  while (*a == ' ') a++;
  if (!strncmp(a, "seed ", 5)) {
    const char *p = a + 5;
    if (strchr(p, ',')) {                         // a queue: one seed per round
      int n = 0;
      while (*p && n < 8) { sSeedQ[n++] = (uint32_t)strtoul(p, (char **)&p, 10); if (*p == ',') p++; else break; }
      sSeedQi = 0; sSeedQn = n;
    } else { sCmdSeed = (uint32_t)strtoul(p, nullptr, 10); sCmdSeedSet = true; }
  }
  else if (!strncmp(a, "chips ", 6)) sCmdChips = atol(a + 6);
  else if (!strcmp(a, "play")) sCmdPlay = true;
  else if (!strcmp(a, "film")) sCmdFilm = true;
  else if (!strcmp(a, "reset")) sCmdReset = true;
  else if (!strcmp(a, "state")) {
    Serial.printf("CASINO: active=%d page=%d chips=%ld hidden=%ld big=%ld played=%lu,%lu,%lu,%lu,%lu\n",
                  (int)sActive, (int)sPage, (long)app.bank.chips, (long)app.hidden, (long)app.bank.biggestWin,
                  (unsigned long)app.bank.played[0], (unsigned long)app.bank.played[1],
                  (unsigned long)app.bank.played[2], (unsigned long)app.bank.played[3],
                  (unsigned long)app.bank.played[4]);
    return true;
  } else { Serial.println("usage: casino seed N[,N..] | chips N | state | play | reset | film"); return true; }
  Serial.println("casino ok");
  return true;
}

void CasinoView::onEnter() {
  static bool first = true;
  if (first) {
    load();
    app.rng.seed(esp_random() ^ ((uint32_t)esp_random() << 1));
    first = false;
  }
  app.hidden = 0;
  app.shown = (float)app.bank.chips;
  app.lastMs = millis();
  artInit();
  frameBegin();
  openPage(Page::Menu);
  sActive = true;
  animating = false;
  EWLOGI("CASINO", "enter chips=%ld", (long)app.bank.chips);
}

void CasinoView::onExit() {
  if (app.hidden) { app.hidden = 0; }
  frameEnd();
  sActive = false;
  save();
  EWLOGI("CASINO", "exit chips=%ld", (long)app.bank.chips);
}

void CasinoView::onEvent(const Event &e) {
  runConsoleCmds();                  // a `casino seed` sent before this input applies first
  switch (e.type) {
    case EventType::ButtonShort:
      if (sPage == Page::Menu) { switchTo(Screen::AppList); return; }
      if (sPage == Page::Game) { app.hidden = 0; }     // leaving: show the real balance
      openPage(Page::Menu);
      buzz(60, 12);
      return;
    case EventType::Gesture:
      if (e.gesture == Gesture::LongPress && sFilmArmedOnce && sPage == Page::Menu && e.y < 64) {
        app.pressed = -1;                         // don't also open a tile on release
        filmArm(); bigWinBuzz();
      }
      return;
    case EventType::ImuMotion:
      if (sPage == Page::Game && sGame) sGame->shake();
      return;
    case EventType::Touch: {
      sPressX = (int16_t)e.x; sPressY = (int16_t)e.y;
      switch (sPage) {
        case Page::Menu: app.pressed = hitMenu(e.x, e.y); break;
        case Page::Game: app.pressed = sGame ? sGame->hit(e.x, e.y) : -1; break;
        default: app.pressed = -2; break;               // any tap
      }
      return;
    }
    case EventType::TouchHold:
      if (app.pressed != -1 && (abs((int)e.x - sPressX) > 18 || abs((int)e.y - sPressY) > 18)) app.pressed = -1;
      return;
    case EventType::TouchUp: {
      int id = app.pressed;
      app.pressed = -1;
      if (id == -1) return;
      switch (sPage) {
        case Page::Menu:
          buzz(80, 14);
          if (id == 5) openPage(Page::Stats);
          else openGame(id);
          break;
        case Page::Game: if (sGame) sGame->fire(id); break;
        case Page::Stats: openPage(Page::Menu); break;
        case Page::Bankrupt:
          if (millis() - sPageMs > kBrokeMs) openPage(Page::Menu);
          break;
      }
      return;
    }
    default:
      return;
  }
}

void CasinoView::render() {
  if (getCpuFrequencyMhz() < 240) {          // see ewatch-fast-display-push.md
    powerPerfDemand(true);
    if (getCpuFrequencyMhz() < 240) setCpuFrequencyMhz(240);
  }
  uint32_t now = millis();
  float dt = (float)(now - app.lastMs);
  app.lastMs = now;
  runConsoleCmds();
  if (sFilm) powerOnActivity();               // film mode: never dim mid-take

  bool anim = false;
  if (sPage == Page::Game && sGame) {
    anim = sGame->update(now);
    if (sWantBankrupt && sGame->idle() && !anim) { sWantBankrupt = false; openPage(Page::Bankrupt); }
  } else sWantBankrupt = false;
  if (sPage == Page::Bankrupt) {
    uint32_t age = now - sPageMs;
    if (!sRefilled && age >= kBrokeMs) {
      if (app.bank.refill(today())) {
        sRefilled = true; app.hidden = 0; app.shown = 0; save();
        bigWinBuzz();
        EWLOGI("CASINO", "refill chips=%ld day=%lu", (long)app.bank.chips, (unsigned long)app.bank.refillDay);
      } else if (!sNoRefillLogged) {
        sNoRefillLogged = true;
        EWLOGI("CASINO", "broke no_refill_until_tomorrow");
      }
    }
    anim = age < kBrokeMs + 2600;
  }
  // balance roll-up (with a tick every so often)
  float target = (float)shownTarget();
  if (fabsf(app.shown - target) > 0.5f) {
    float diff = target - app.shown;
    float rate = fmaxf(fabsf(diff) / 900.f, 0.06f) * dt;   // chips per ms
    float before = app.shown;
    app.shown += diff > 0 ? fminf(diff, rate) : fmaxf(diff, -rate);
    if (diff > 0 && (int)(app.shown / 25) != (int)(before / 25)) buzz(35, 6);
    anim = true;
  } else app.shown = target;

  if (sPage == Page::Game && sGame) sGame->prepare(now);
  DrawCtx c{now};
  frameDraw(drawStrip, &c);
  animating = anim;
  static uint32_t sStatMs = 0;
  if (anim && now - sStatMs > 2000) {
    sStatMs = now;
    EWLOGI("CASINO", "frame_ms=%lu", (unsigned long)frameStatsMs());
  }
}

static CasinoView sCasinoView;
View *casinoViewPtr() { return &sCasinoView; }

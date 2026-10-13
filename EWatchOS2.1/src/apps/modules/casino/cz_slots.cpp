// Slots: three reels drawn as lit cylinders (each screen row maps to an angle
// on the drum), spun towards stops decided by slotsSpin() before they move.
// Reels stop left to right with an ease-out overshoot ("clunk"); a win
// flashes the pay line and rolls the balance up. Shake or tap SPIN.
#include <Arduino.h>
#include <stdio.h>
#include "casino_app.h"
#include "ewlog.h"

namespace cz {

static const int kReelX[kReels] = {22, 90, 158};
static const int kReelW = 60;
static const int kWinTop = 54, kWinBot = 184;
static const float kCy = 119.f;
static const uint32_t kFlashMs = 1500;

class Slots : public GameView {
public:
  Game id() const override { return G_SLOTS; }

  void enter() override {
    if (!tablesReady) buildTables();
    showPay = false;
  }

  bool idle() const override { return !spinning; }

  void fire(int id) override {
    if (id == B_MINUS && !spinning) betStep(G_SLOTS, -1);
    else if (id == B_PLUS && !spinning) betStep(G_SLOTS, +1);
    else if (id == B_ACTION) spin();
    else if (id == 1 && !spinning) { showPay = !showPay; buzz(50, 10); }
  }
  void shake() override { spin(); }

  int hit(int x, int y) override {
    int b = hitBetRow(x, y);
    if (b >= 0) return b;
    if (x >= 16 && x < 224 && y >= 50 && y < 190) return 1;      // reels: paytable
    return -1;
  }

  bool update(uint32_t now) override {
    if (!spinning) return now - stopMs < kFlashMs && res.mult > 0;
    uint32_t el = now - t0;
    for (int i = 0; i < kReels; i++) {
      if (!stopped[i] && el >= path[i].durMs) {
        stopped[i] = true;
        buzz(i == kReels - 1 && res.mult ? 140 : 90, 18);        // the clunk
      }
    }
    if (stopped[kReels - 1]) {
      spinning = false;
      stopMs = now;
      reveal(payout);
      if (res.mult >= 20) bigWinBuzz();
      else if (res.mult > 1) buzz(200, 110);
      if (app.bank.broke()) requestBankrupt();
    }
    return true;
  }

  void prepare(uint32_t now) override {
    for (int i = 0; i < kReels; i++) {
      float p = spinning ? path[i].at(now - t0) : pos[i];
      speed[i] = fabsf(p - pos[i]);
      pos[i] = p;
    }
    flashOn = !spinning && res.mult > 0 && (now - stopMs) < kFlashMs && ((now - stopMs) / 150) % 2 == 0;
    resultAge = now - stopMs;
  }

  void draw(StripGfx &g, const Target &t) override {
    vgrad(t, 0, H, rgb(56, 8, 40), rgb(10, 2, 12));
    drawHeader(g, t, nullptr);
    // cabinet
    if (t.rows(44, 196)) {
      fillRound(g, 10, 44, 220, 152, 16, kGoldDk);
      fillRound(g, 12, 46, 216, 148, 14, kGold);
      fillRound(g, 16, 50, 208, 140, 10, kInk);
    }
    if (showPay) drawPaytable(g, t);
    else drawReels(g, t);
    // pay line arrows
    if (t.rows((int)kCy - 7, (int)kCy + 8)) {
      fillTri(t, 12, kCy - 6, 12, kCy + 6, 20, kCy, kRed);
      fillTri(t, 228, kCy - 6, 228, kCy + 6, 220, kCy, kRed);
    }
    // message
    char buf[32];
    if (spinning) text(g, nullptr, 120, 200, "GOOD LUCK!", kDim, CENTER, 1);
    else if (res.mult > 0 && played) {
      char n[16]; fmtChips(n, payout);
      snprintf(buf, sizeof buf, "WIN %s", n);
      banner(g, t, 214, buf, kGold, resultAge);
    } else if (played) text(g, nullptr, 120, 200, "NO WIN - SHAKE AGAIN", kDim, CENTER, 1);
    else text(g, nullptr, 120, 200, showPay ? "TAP REELS TO CLOSE" : "SHAKE OR TAP SPIN", kDim, CENTER, 1);
    drawBetRow(g, t, G_SLOTS, "SPIN", !spinning, kRed);
  }

  void autoplay() override { spin(); }

private:
  ReelPath path[kReels];
  float pos[kReels] = {0, 0, 0}, speed[kReels] = {0, 0, 0};
  bool stopped[kReels] = {true, true, true};
  bool spinning = false, showPay = false, flashOn = false, played = false;
  uint32_t t0 = 0, stopMs = 0, resultAge = 0;
  SlotResult res = {};
  int32_t payout = 0;
  // per screen row of the window: drum angle in stops, and lighting
  float rowOff[kWinBot - kWinTop];
  int16_t rowShade[kWinBot - kWinTop];
  bool tablesReady = false;

  void buildTables() {
    const float R = 65.f / sinf(1.08f);
    const float seg = 48.f / R;                 // radians per symbol at the centre
    for (int y = kWinTop; y < kWinBot; y++) {
      float s = (y + 0.5f - kCy) / R;
      if (s > 0.999f) s = 0.999f;
      if (s < -0.999f) s = -0.999f;
      float phi = asinf(s);
      rowOff[y - kWinTop] = phi / seg;
      float c = cosf(phi);
      float spec = expf(-((phi + 0.38f) / 0.16f) * ((phi + 0.38f) / 0.16f));   // light strip
      rowShade[y - kWinTop] = (int16_t)(40 + 216 * c * c + 70 * spec);
    }
    tablesReady = true;
  }

  void spin() {
    if (spinning) return;
    if (!stake(G_SLOTS, app.bet(G_SLOTS))) return;
    int32_t bet = app.bet(G_SLOTS);            // (stake() may have clamped it)
    res = slotsSpin(app.rng);                    // the outcome, before anything moves
    payout = bet * res.mult;
    app.bank.pay(G_SLOTS, bet, payout);
    app.hidden += payout;
    save();
    showPay = false;
    played = true;
    t0 = millis();
    for (int i = 0; i < kReels; i++) {
      path[i].plan(pos[i], res.stop[i], 2 + i, kStops, reelStopMs(i));
      stopped[i] = false;
    }
    spinning = true;
    buzz(70, 25);
    EWLOGI("CASINO", "slots bet=%ld stops=%d,%d,%d syms=%d,%d,%d mult=%u pay=%ld chips=%ld",
           (long)bet, res.stop[0], res.stop[1], res.stop[2], res.sym[0], res.sym[1], res.sym[2],
           (unsigned)res.mult, (long)payout, (long)app.bank.chips);
  }

  void drawReels(StripGfx &g, const Target &t) {
    int ya = t.y0 > kWinTop ? t.y0 : kWinTop, yb = t.y1 < kWinBot ? t.y1 : kWinBot;
    for (int y = ya; y < yb; y++) {
      int r = y - kWinTop;
      uint16_t *row = t.row(y);
      bool lineBand = fabsf(y + 0.5f - kCy) < 25.f;
      for (int i = 0; i < kReels; i++) {
        int sh = rowShade[r];
        if (flashOn && lineBand) sh += 70;
        float tt = pos[i] - rowOff[r];
        uint16_t *dst = row + kReelX[i];
        if (speed[i] < 0.3f) {
          const uint16_t *src = texRow(i, tt);
          if (!src) continue;
          for (int x = 0; x < kReelW; x++) dst[x] = shade(src[x], sh);
        } else {                                  // motion blur: 3 samples along the spin
          float d = fminf(speed[i], 1.2f) / 3.f;
          const uint16_t *s0 = texRow(i, tt), *s1 = texRow(i, tt + d), *s2 = texRow(i, tt + 2 * d);
          if (!s0 || !s1 || !s2) continue;
          for (int x = 0; x < kReelW; x++) {
            uint16_t a = s0[x], b = s1[x], c = s2[x];
            int rr = ((a >> 11) + (b >> 11) + (c >> 11)) * sh / 768;
            int gg = (((a >> 5) & 63) + ((b >> 5) & 63) + ((c >> 5) & 63)) * sh / 768;
            int bb = ((a & 31) + (b & 31) + (c & 31)) * sh / 768;
            dst[x] = (uint16_t)(((rr > 31 ? 31 : rr) << 11) | ((gg > 63 ? 63 : gg) << 5) | (bb > 31 ? 31 : bb));
          }
        }
      }
    }
    // separators between reels and the pay line
    if (t.rows(kWinTop, kWinBot)) {
      fillRect(t, 82, kWinTop, 8, kWinBot - kWinTop, kInk);
      fillRect(t, 150, kWinTop, 8, kWinBot - kWinTop, kInk);
    }
    uint16_t lc = flashOn ? 0xFFFF : rgb(200, 30, 40);
    if (!spinning && res.mult > 0 && played && resultAge < kFlashMs) {
      fillRect(t, 16, (int)kCy - 26, 208, 2, flashOn ? kGold : kGoldDk);
      fillRect(t, 16, (int)kCy + 25, 208, 2, flashOn ? kGold : kGoldDk);
    }
    fillRect(t, 16, (int)kCy, 208, 1, lc);
  }

  // Texture row for drum position tt on reel i.
  const uint16_t *texRow(int i, float tt) const {
    float k = floorf(tt + 0.5f);
    float vt = k + 0.5f - tt;
    int row = (int)(vt * 48.f);
    if (row < 0) row = 0;
    if (row > 47) row = 47;
    int stop = (int)k % kStops;
    if (stop < 0) stop += kStops;
    const Tex &tx = gSym[kReelStrip[i][stop]];
    return tx.px ? tx.px + row * tx.w : nullptr;
  }

  void drawPaytable(StripGfx &g, const Target &t) {
    if (!t.rows(50, 190)) return;
    fillRound(g, 16, 50, 208, 140, 10, rgb(24, 10, 30));
    text(g, nullptr, 120, 55, "PAYS (x BET)", kGold, CENTER, 1);
    char buf[12];
    for (int s = kSymCount - 1; s >= 0; s--) {
      int y = 66 + (kSymCount - 1 - s) * 13;
      if (!t.rows(y, y + 13)) continue;
      for (int k = 0; k < 3; k++) drawSymbolSmall(t, s, 42 + k * 20, y, 16, 12);
      snprintf(buf, sizeof buf, "x%u", (unsigned)kPay3[s]);
      text(g, nullptr, 196, y + 2, buf, kCream, RIGHT, 1);
    }
    int y = 66 + kSymCount * 13;
    drawSymbolSmall(t, CHERRY, 42, y, 16, 12);
    drawSymbolSmall(t, CHERRY, 62, y, 16, 12);
    text(g, nullptr, 92, y + 3, "any", kDim, LEFT, 1);
    text(g, nullptr, 196, y + 3, "x4", kCream, RIGHT, 1);
    y += 13;
    drawSymbolSmall(t, CHERRY, 42, y, 16, 12);
    text(g, nullptr, 66, y + 3, "any any", kDim, LEFT, 1);
    text(g, nullptr, 196, y + 3, "x1", kCream, RIGHT, 1);
  }
};

static Slots sSlots;
GameView *slotsGame() { return &sSlots; }

}  // namespace cz

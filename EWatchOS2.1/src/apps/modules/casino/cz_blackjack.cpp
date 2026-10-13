// Blackjack: 6-deck shoe, dealer stands on all 17s, blackjack pays 3:2,
// double down on the first two cards (casino_logic). Each card flies in from
// the shoe and turns over in 3D (a perspective-correct textured quad rotating
// about its long axis); the dealer's hole card turns over when revealed.
// The whole dealer turn is decided when you stand and then dealt card by card.
#include <Arduino.h>
#include <stdio.h>
#include "casino_app.h"
#include "ewlog.h"

namespace cz {

enum : int { B_HIT = 1, B_STAND = 2, B_DOUBLE = 3 };
static const Rect kHit = {14, 218, 60, 44}, kStand = {78, 218, 84, 44}, kDouble = {166, 218, 60, 44};
static const float kDealerY = 86.f, kPlayerY = 166.f;
static const float kShoeX = 262.f, kShoeY = 18.f;
static const uint32_t kGap = 260;          // between dealt cards
static const uint32_t kHoleFlipMs = 380;

class BlackjackGame : public GameView {
public:
  Game id() const override { return G_BLACKJACK; }

  bool idle() const override {
    return bj.phase == BjPhase::Idle || (bj.phase == BjPhase::Done && millis() >= resultAt);
  }

  int hit(int x, int y) override {
    if (bj.phase == BjPhase::PlayerTurn) {
      if (kHit.in(x, y)) return B_HIT;
      if (kStand.in(x, y)) return B_STAND;
      if (kDouble.in(x, y)) return B_DOUBLE;
      return -1;
    }
    return hitBetRow(x, y);
  }

  void fire(int id) override {
    uint32_t now = millis();
    if (bj.phase == BjPhase::PlayerTurn) {
      if (now < busyUntil) return;                 // let the last card land
      if (id == B_HIT) {
        bj.hit(app.shoe, app.rng);
        pStart[bj.player.n - 1] = now;
        busyUntil = now + kDealMs;
        buzz(60, 12);
        EWLOGI("CASINO", "bj hit player=%d", bj.player.value());
        if (bj.phase == BjPhase::Done) finishRound(now + kDealMs + 120);
        else if (bj.phase == BjPhase::DealerTurn) dealerPlays(now + kDealMs + 150);   // 21
      } else if (id == B_STAND) {
        buzz(60, 12);
        bj.stand();
        dealerPlays(now);
      } else if (id == B_DOUBLE) {
        if (!bj.canDouble() || app.bank.chips < bj.bet) { buzz(40, 30); return; }
        app.bank.take(bj.bet);
        bj.doubleDown(app.shoe, app.rng);
        pStart[bj.player.n - 1] = now;
        busyUntil = now + kDealMs;
        buzz(90, 20);
        if (bj.phase == BjPhase::Done) finishRound(now + kDealMs + 120);
        else dealerPlays(now + kDealMs + 150);
      }
      return;
    }
    if (!idle()) return;
    if (id == B_MINUS) betStep(G_BLACKJACK, -1);
    else if (id == B_PLUS) betStep(G_BLACKJACK, +1);
    else if (id == B_ACTION) deal();
  }

  void autoplay() override {
    if (idle()) deal();
  }

  bool update(uint32_t now) override {
    if (bj.phase == BjPhase::Done && !revealed && now >= resultAt) {
      revealed = true;
      reveal(bj.payout);
      switch (bj.outcome) {
        case BjOutcome::PlayerBlackjack: bigWinBuzz(); break;
        case BjOutcome::PlayerWin: case BjOutcome::DealerBust: buzz(200, 110); break;
        case BjOutcome::Push: case BjOutcome::BothBlackjack: buzz(90, 30); break;
        default: buzz(50, 60); break;
      }
      if (app.bank.broke()) requestBankrupt();
    }
    return now < busyUntil || (bj.phase == BjPhase::Done && now < resultAt + 400) ||
           (holeFlip && now < holeFlip + kHoleFlipMs);
  }

  void prepare(uint32_t now) override { tNow = now; }

  void draw(StripGfx &g, const Target &t) override {
    radialFelt(t, 120, 130, rgb(20, 132, 70), rgb(2, 40, 22), 190);
    drawHeader(g, t, nullptr);
    if (bj.phase == BjPhase::Idle) {
      if (t.rows(100, 140)) {
        text(g, nullptr, 120, 104, "BLACKJACK PAYS 3 TO 2", rgb(150, 210, 160), CENTER, 1);
        text(g, nullptr, 120, 118, "DEALER STANDS ON 17", rgb(110, 170, 125), CENTER, 1);
      }
      drawBetRow(g, t, G_BLACKJACK, "DEAL", true, rgb(20, 110, 60));
      return;
    }
    drawHand(g, t, bj.dealer, dStart, kDealerY, true);
    drawHand(g, t, bj.player, pStart, kPlayerY, false);
    if (bj.phase == BjPhase::Done && tNow >= resultAt) drawResult(g, t);
    if (bj.phase == BjPhase::PlayerTurn) {
      bool en = tNow >= busyUntil;
      bool dbl = bj.canDouble() && app.bank.chips >= bj.bet;
      pill(g, kHit, "HIT", rgb(20, 110, 60), kCream, app.pressed == B_HIT, false, !en, kFontB12);
      pill(g, kStand, "STAND", rgb(170, 30, 40), kCream, app.pressed == B_STAND, false, !en, kFontB12);
      pill(g, kDouble, "x2", rgb(30, 70, 170), kCream, app.pressed == B_DOUBLE, false, !en || !dbl, kFontB12);
      if (t.rows(206, 216)) text(g, nullptr, 196, 207, "DOUBLE", en && dbl ? kCream : kDim, CENTER, 1);
    } else {
      drawBetRow(g, t, G_BLACKJACK, "DEAL", idle(), rgb(20, 110, 60));
    }
  }

private:
  Blackjack bj;
  uint32_t pStart[kMaxHand] = {0}, dStart[kMaxHand] = {0};
  uint32_t holeFlip = 0;          // 0 = hole card still face down
  uint32_t busyUntil = 0, resultAt = 0, tNow = 0;
  bool revealed = true;

  void deal() {
    if (!stake(G_BLACKJACK, app.bet(G_BLACKJACK))) return;
    int32_t bet = app.bet(G_BLACKJACK);
    uint32_t now = millis();
    bj.deal(app.shoe, app.rng, bet);
    pStart[0] = now; dStart[0] = now + kGap; pStart[1] = now + 2 * kGap; dStart[1] = now + 3 * kGap;
    holeFlip = 0;
    busyUntil = dStart[1] + kDealMs;
    revealed = true;
    buzz(60, 15);
    EWLOGI("CASINO", "bj deal bet=%ld player=%d dealer_up=%d", (long)bet, bj.player.value(),
           cardPoints(bj.dealer.c[0]));
    if (bj.phase == BjPhase::Done) {                 // a blackjack: the dealer peeks
      holeFlip = busyUntil + 150;
      finishRound(holeFlip + kHoleFlipMs + 150);
    }
  }

  // The dealer's whole turn is decided now; the cards are then dealt out.
  void dealerPlays(uint32_t from) {
    int before = bj.dealer.n;
    while (bj.dealerStep(app.shoe, app.rng)) {}
    holeFlip = from;
    uint32_t t = from + kHoleFlipMs + 200;
    for (int i = before; i < bj.dealer.n; i++) { dStart[i] = t; t += kDealMs + 200; }
    busyUntil = t;
    finishRound(t + 100);
  }

  void finishRound(uint32_t at) {
    if (!holeFlip) holeFlip = at - kHoleFlipMs - 50 > busyUntil ? at - kHoleFlipMs - 50 : busyUntil;
    app.bank.pay(G_BLACKJACK, bj.bet, bj.payout);
    app.hidden += bj.payout;
    save();
    resultAt = at > holeFlip + kHoleFlipMs ? at : holeFlip + kHoleFlipMs + 50;
    if (resultAt < busyUntil) resultAt = busyUntil;
    busyUntil = resultAt;
    revealed = false;
    EWLOGI("CASINO", "bj result outcome=%d player=%d dealer=%d bet=%ld pay=%ld chips=%ld",
           (int)bj.outcome, bj.player.value(), bj.dealer.value(), (long)bj.bet, (long)bj.payout,
           (long)app.bank.chips);
  }

  // Draws one card: slides in from the shoe while turning over in 3D.
  void drawCard(const Target &t, uint8_t card, float cx, float cy, uint32_t start, bool hole) {
    if (tNow < start) return;
    uint32_t el = tNow - start;
    float u = clamp01((float)el / kDealMs);
    float e = easeOutCubic(u);
    float x = kShoeX + (cx - kShoeX) * e, y = kShoeY + (cy - kShoeY) * e;
    float flip;
    if (hole) flip = holeFlip && tNow >= holeFlip ? cardFlipAt(tNow - holeFlip, kHoleFlipMs) : kPi;
    else flip = cardFlipAt(el, kDealMs);
    float spin = (1.f - e) * 0.7f;                    // tumbles flat as it lands
    float lift = sinf(kPi * u) * 70.f;
    if (hole && holeFlip && tNow >= holeFlip) lift += sinf(kPi * clamp01((float)(tNow - holeFlip) / kHoleFlipMs)) * 40.f;
    const float hw = 22.f, hh = 31.f, D = 420.f;
    float lx[4] = {-hw, hw, hw, -hw}, ly[4] = {-hh, -hh, hh, hh};
    float sx[4], sy[4];
    float cf = cosf(flip), sf = sinf(flip), cs = cosf(spin), ss = sinf(spin);
    for (int i = 0; i < 4; i++) {
      float px = lx[i] * cs - ly[i] * ss, py = lx[i] * ss + ly[i] * cs;   // in-plane spin
      float qx = px * cf, qz = px * sf + lift;                            // turn about the long axis
      float k = D / (D - qz);
      sx[i] = x + qx * k; sy[i] = y + py * k;
    }
    // soft shadow on the felt
    float shx[4], shy[4];
    float off = 3.f + lift * 0.12f;
    for (int i = 0; i < 4; i++) { shx[i] = sx[i] + off; shy[i] = sy[i] + off * 1.2f; }
    fillPoly(t, shx, shy, 4, 0, 90);
    int sh = 150 + (int)(106 * fabsf(cf));
    if (cf >= 0) texQuad(t, sx, sy, cardTex(card), sh);
    else {
      float bx[4] = {sx[1], sx[0], sx[3], sx[2]}, by[4] = {sy[1], sy[0], sy[3], sy[2]};
      texQuad(t, bx, by, gCardBack, sh);
    }
  }

  void drawHand(StripGfx &g, const Target &t, const Hand &h, const uint32_t *start, float cy, bool dealer) {
    if (!t.rows((int)cy - 75, (int)cy + 45)) return;
    int n = h.n;
    if (!n) return;
    float dx = n > 1 ? fminf(30.f, 150.f / (n - 1)) : 0;
    float x0 = 120.f - (n - 1) * dx * 0.5f;
    Hand vis;                                             // landed, face-up cards
    for (int i = 0; i < n; i++) {
      bool hole = dealer && i == 1;
      drawCard(t, h.c[i], x0 + i * dx, cy, start[i], hole);
      bool landed = tNow >= start[i] + kDealMs;
      if (hole) landed = holeFlip && tNow >= holeFlip + kHoleFlipMs / 2;
      if (landed) vis.add(h.c[i]);
    }
    if (!vis.n) return;
    char buf[8];
    bool soft;
    int v = vis.value(&soft);
    snprintf(buf, sizeof buf, "%d", v);
    float bx = x0 + (n - 1) * dx + 22 + 17, by = cy - 18;
    if (bx > 222) bx = 222;
    uint16_t bc = v > 21 ? kRed : (v == 21 ? kGold : rgb(250, 250, 250));
    disc(t, bx, by, 15, kInk, 210);
    ring(t, bx, by, 13.5f, 15, bc);
    text(g, nullptr, (int16_t)bx + 1, (int16_t)by - 7, buf, bc, CENTER, 2);
    if (t.rows((int)cy - 46, (int)cy - 36))
      text(g, nullptr, (int16_t)(x0 - 22), (int16_t)cy - 43, dealer ? "DEALER" : "YOU", rgb(170, 220, 180), LEFT, 1);
  }

  void drawResult(StripGfx &g, const Target &t) {
    if (!t.rows(110, 146)) return;
    const char *msg = "";
    uint16_t c = kCream;
    char buf[32], n[16];
    fmtChips(n, bj.payout - bj.bet);
    switch (bj.outcome) {
      case BjOutcome::PlayerBlackjack: snprintf(buf, sizeof buf, "BLACKJACK! +%s", n); msg = buf; c = kGold; break;
      case BjOutcome::DealerBust: snprintf(buf, sizeof buf, "DEALER BUST +%s", n); msg = buf; c = kGold; break;
      case BjOutcome::PlayerWin: snprintf(buf, sizeof buf, "YOU WIN +%s", n); msg = buf; c = kGold; break;
      case BjOutcome::Push: case BjOutcome::BothBlackjack: msg = "PUSH"; break;
      case BjOutcome::PlayerBust: msg = "BUST"; c = rgb(255, 120, 120); break;
      case BjOutcome::DealerBlackjack: msg = "DEALER BLACKJACK"; c = rgb(255, 120, 120); break;
      default: msg = "DEALER WINS"; c = rgb(255, 120, 120); break;
    }
    float ys[4] = {112, 112, 142, 142}, xs[4] = {0, 240, 240, 0};
    fillPoly(t, xs, ys, 4, 0, 170);
    banner(g, t, 134, msg, c, tNow - resultAt);
  }
};

static BlackjackGame sBj;
GameView *blackjackGame() { return &sBj; }

}  // namespace cz

// Coin flip: a 3D coin (two textured faces + a milled edge of 32 quads,
// back faces culled) tossed end over end. The side is drawn first; CoinPath
// turns the coin so that it lands, rocks and settles on that face.
#include <Arduino.h>
#include <stdio.h>
#include "casino_app.h"
#include "ewlog.h"

namespace cz {

static const Rect kHeads = {14, 176, 102, 34}, kTails = {124, 176, 102, 34};
enum : int { B_HEADS = 1, B_TAILS = 2 };
static const float kHt = 0.075f;           // half thickness (radius 1)

class CoinGame : public GameView {
public:
  CoinGame() {
    cam.pitch = 0.75f; cam.dist = 7.f; cam.focal = 300.f; cam.cx = 120.f; cam.cy = 112.f;
    cam.target = v3(0, 0.5f, 0);
    cam.update();
    camPos = cam.target + v3(0, cam.dist * cam.sp, cam.dist * cam.cp);
  }
  Game id() const override { return G_COIN; }
  bool idle() const override { return !flipping; }

  int hit(int x, int y) override {
    if (kHeads.in(x, y, 2)) return B_HEADS;
    if (kTails.in(x, y, 2)) return B_TAILS;
    return hitBetRow(x, y);
  }
  void fire(int id) override {
    if (flipping) return;
    if (id == B_HEADS || id == B_TAILS) { call = id - B_HEADS; buzz(60, 10); }
    else if (id == B_MINUS) betStep(G_COIN, -1);
    else if (id == B_PLUS) betStep(G_COIN, +1);
    else if (id == B_ACTION) flip();
  }
  void shake() override { flip(); }
  void autoplay() override { flip(); }

  bool update(uint32_t now) override {
    if (!flipping) return now - endMs < 600;
    uint32_t el = now - t0;
    if (!landed && el > kCoinMs * 72 / 100) { landed = true; buzz(110, 25); }
    if (el >= kCoinMs) {
      flipping = false;
      endMs = now;
      angle = path.angleAt(kCoinMs);
      reveal(payout);
      if (payout) buzz(200, 110); else buzz(50, 40);
      if (app.bank.broke()) requestBankrupt();
    }
    return true;
  }

  void prepare(uint32_t now) override {
    tNow = now;
    float h = 0;
    if (flipping) { angle = path.angleAt(now - t0); h = path.heightAt(now - t0); }
    height = h;
    build();
  }

  void draw(StripGfx &g, const Target &t) override {
    radialFelt(t, 120, 150, rgb(30, 110, 130), rgb(4, 24, 34), 200);
    drawHeader(g, t, nullptr);
    if (t.rows(36, 176)) {
      ellipse(t, shX, shY, shRx, shRy, 0, shA);
      for (int i = 0; i < nPoly; i++) {
        const Poly &p = polys[i];
        if (p.tex) texQuad(t, p.x, p.y, *p.tex, p.sh);
        else fillQuad(t, p.x, p.y, p.c);
      }
    }
    if (!flipping && played) {
      char buf[32], n[16];
      const char *side = result ? "TAILS" : "HEADS";
      if (payout) { fmtChips(n, payout - staked); snprintf(buf, sizeof buf, "%s! +%s", side, n); }
      else snprintf(buf, sizeof buf, "%s - NO WIN", side);
      if (t.rows(146, 174)) {
        float xs[4] = {0, 240, 240, 0}, ys[4] = {150, 150, 172, 172};
        fillPoly(t, xs, ys, 4, 0, 120);
      }
      banner(g, t, 168, buf, payout ? kGold : kCream, tNow - endMs);
    } else if (!flipping && t.rows(150, 172)) {
      text(g, nullptr, 120, 158, "CALL IT - PAYS x1.95", kDim, CENTER, 1);
    }
    pill(g, kHeads, "HEADS", rgb(170, 120, 20), kCream, app.pressed == B_HEADS, call == 0, flipping, kFontB12);
    pill(g, kTails, "TAILS", rgb(100, 100, 115), kCream, app.pressed == B_TAILS, call == 1, flipping, kFontB12);
    drawBetRow(g, t, G_COIN, "FLIP", !flipping, rgb(170, 120, 20));
  }

private:
  struct Poly { float x[4], y[4]; const Tex *tex; uint16_t c; int sh; };
  Poly polys[40];
  int nPoly = 0;
  Cam cam;
  V3 camPos;
  CoinPath path;
  float angle = 0.f, height = 0.f;
  float shX = 120, shY = 150, shRx = 30, shRy = 10;
  int shA = 100;
  int call = 0, result = 0;
  bool flipping = false, played = false, landed = false;
  uint32_t t0 = 0, endMs = 0, tNow = 0;
  int32_t payout = 0, staked = 0;

  void flip() {
    if (flipping) return;
    if (!stake(G_COIN, app.bet(G_COIN))) return;
    staked = app.bet(G_COIN);
    result = coinFlip(app.rng);                       // decided before the toss
    payout = coinPayout(staked, call, result);
    app.bank.pay(G_COIN, staked, payout);
    app.hidden += payout;
    save();
    path.plan(angle, result, 10 + 2 * (int)app.rng.below(3));
    t0 = millis();
    flipping = true; played = true; landed = false;
    buzz(120, 30);
    EWLOGI("CASINO", "coin bet=%ld call=%d result=%d pay=%ld chips=%ld", (long)staked, call, result,
           (long)payout, (long)app.bank.chips);
  }

  // Front-facing polygons of the coin at the current pose.
  void build() {
    nPoly = 0;
    M3 R = m3RotY(0.3f) * m3RotX(angle);
    V3 c = v3(0, kHt + height * 2.0f, 0);
    auto P = [&](V3 l) { return c + R * l; };
    auto facing = [&](V3 n, V3 at) { return dot(n, camPos - at) > 0; };
    auto add = [&](V3 a, V3 b, V3 d, V3 e, const Tex *tx, uint16_t col, V3 n) {
      if (nPoly >= 40) return;
      Poly &p = polys[nPoly];
      V3 q[4] = {a, b, d, e};
      for (int i = 0; i < 4; i++) if (!cam.project(q[i], p.x[i], p.y[i])) return;
      p.tex = tx; p.sh = lightShade(n, 130); p.c = shade(col, p.sh);
      nPoly++;
    };
    // edge
    const int N = 32;
    for (int i = 0; i < N; i++) {
      float a0 = i * kTau / N, a1 = (i + 1) * kTau / N, am = (a0 + a1) * 0.5f;
      V3 n = R * v3(cosf(am), 0, sinf(am));
      V3 mid = P(v3(cosf(am), 0, sinf(am)));
      if (!facing(n, mid)) continue;
      add(P(v3(cosf(a0), kHt, sinf(a0))), P(v3(cosf(a1), kHt, sinf(a1))),
          P(v3(cosf(a1), -kHt, sinf(a1))), P(v3(cosf(a0), -kHt, sinf(a0))),
          nullptr, (i & 1) ? rgb(170, 120, 30) : rgb(120, 84, 20), n);
    }
    V3 nh = R * v3(0, 1, 0);
    if (facing(nh, P(v3(0, kHt, 0))))
      add(P(v3(-1, kHt, -1)), P(v3(1, kHt, -1)), P(v3(1, kHt, 1)), P(v3(-1, kHt, 1)), &gCoin[0], 0, nh);
    else
      add(P(v3(-1, -kHt, 1)), P(v3(1, -kHt, 1)), P(v3(1, -kHt, -1)), P(v3(-1, -kHt, -1)), &gCoin[1], 0, nh * -1.f);
    // shadow on the table
    float sx, sy, d;
    cam.project(v3(0, 0, 0), sx, sy, &d);
    float k = cam.focal / d;
    float spread = 1.f + height * 0.5f;
    shX = sx; shY = sy; shRx = k * spread; shRy = k * spread * cam.sp;
    shA = (int)(110 / (1.f + height * 1.5f));
  }
};

static CoinGame sCoin;
GameView *coinGame() { return &sCoin; }

}  // namespace cz

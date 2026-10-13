// Dice: two textured cubes thrown across the felt. The roll is drawn first
// (diceRoll); each DiePath tumbles its die about a random axis while it
// bounces in, and unwinds to a rest pose with the decided face on top.
// Shake the wrist or tap ROLL. Bets: LOW 2-6, SEVEN, HIGH 8-12.
#include <Arduino.h>
#include <stdio.h>
#include "casino_app.h"
#include "ewlog.h"

namespace cz {

static const Rect kBets3[3] = {{14, 178, 68, 32}, {86, 178, 68, 32}, {158, 178, 68, 32}};
static const int B_DBET = 10;

class DiceGame : public GameView {
public:
  DiceGame() {
    cam.pitch = 1.0f; cam.dist = 8.f; cam.focal = 330.f; cam.cx = 120.f; cam.cy = 100.f;
    cam.target = v3(0, 0.3f, 0.5f);
    cam.update();
    camPos = cam.target + v3(0, cam.dist * cam.sp, cam.dist * cam.cp);
    for (int i = 0; i < 2; i++) path[i].plan(i ? 3 : 5, 1, i);
  }
  Game id() const override { return G_DICE; }
  bool idle() const override { return !rolling; }

  int hit(int x, int y) override {
    for (int i = 0; i < 3; i++) if (kBets3[i].in(x, y, 2)) return B_DBET + i;
    return hitBetRow(x, y);
  }
  void fire(int id) override {
    if (rolling) return;
    if (id >= B_DBET && id < B_DBET + 3) { bet = (DBet)(id - B_DBET); buzz(60, 10); }
    else if (id == B_MINUS) betStep(G_DICE, -1);
    else if (id == B_PLUS) betStep(G_DICE, +1);
    else if (id == B_ACTION) roll();
  }
  void shake() override { roll(); }
  void autoplay() override { roll(); }

  bool update(uint32_t now) override {
    if (!rolling) return now - endMs < 600;
    uint32_t el = now - t0;
    for (int i = 0; i < 2; i++) {        // a knock each time a die hits the felt
      float y = path[i].posAt(el).y;
      if (lastY[i] > 0.56f && y <= 0.56f) buzz(70, 10);
      lastY[i] = y;
    }
    if (el >= kDiceMs) {
      rolling = false;
      endMs = now;
      reveal(payout);
      if (payout) buzz(200, 110); else buzz(50, 40);
      if (app.bank.broke()) requestBankrupt();
    }
    return true;
  }

  void prepare(uint32_t now) override {
    tNow = now;
    uint32_t el = rolling ? now - t0 : kDiceMs;
    nPoly = 0;
    // farther die first
    V3 p0 = path[0].posAt(el), p1 = path[1].posAt(el);
    float d0 = cam.toCam(p0).z, d1 = cam.toCam(p1).z;
    int order[2] = {d0 >= d1 ? 0 : 1, d0 >= d1 ? 1 : 0};
    for (int k = 0; k < 2; k++) {
      int i = order[k];
      V3 p = path[i].posAt(el);
      // shadow
      float sx, sy, d;
      cam.project(v3(p.x, 0, p.z), sx, sy, &d);
      float s = cam.focal / d * (0.62f + (p.y - 0.5f) * 0.25f);
      shadow[k][0] = sx; shadow[k][1] = sy + 2; shadow[k][2] = s; shadow[k][3] = s * cam.sp;
      shadowA[k] = (int)(130 / (1.f + (p.y - 0.5f) * 1.2f));
      addDie(p, path[i].orientAt(el));
    }
  }

  void draw(StripGfx &g, const Target &t) override {
    radialFelt(t, 120, 110, rgb(120, 24, 40), rgb(26, 4, 10), 190);
    drawHeader(g, t, nullptr);
    if (t.rows(36, 178)) {
      for (int k = 0; k < 2; k++) ellipse(t, shadow[k][0], shadow[k][1], shadow[k][2], shadow[k][3], 0, shadowA[k]);
      for (int i = 0; i < nPoly; i++) texQuad(t, polys[i].x, polys[i].y, gDie[polys[i].face], polys[i].sh);
    }
    char buf[32], n[16];
    if (!rolling && played) {
      if (payout) { fmtChips(n, payout - staked); snprintf(buf, sizeof buf, "%d! WIN +%s", d1 + d2, n); }
      else snprintf(buf, sizeof buf, "%d - NO WIN", d1 + d2);
      if (t.rows(146, 174)) {
        float xs[4] = {0, 240, 240, 0}, ys[4] = {150, 150, 172, 172};
        fillPoly(t, xs, ys, 4, 0, 120);
      }
      banner(g, t, 168, buf, payout ? kGold : kCream, tNow - endMs);
    } else if (t.rows(160, 172)) {
      text(g, nullptr, 48, 162, "x2.3", kDim, CENTER, 1);
      text(g, nullptr, 120, 162, "x5.7", kDim, CENTER, 1);
      text(g, nullptr, 192, 162, "x2.3", kDim, CENTER, 1);
    }
    static const char *const kLab[3] = {"LOW 2-6", "SEVEN", "HIGH 8-12"};
    for (int i = 0; i < 3; i++)
      pill(g, kBets3[i], kLab[i], i == 1 ? rgb(160, 30, 50) : kBtn, kCream, app.pressed == B_DBET + i,
           (int)bet == i, rolling, nullptr);
    drawBetRow(g, t, G_DICE, "ROLL", !rolling, rgb(160, 30, 50));
  }

private:
  struct Poly { float x[4], y[4]; uint8_t face; int sh; };
  Poly polys[8];
  int nPoly = 0;
  float shadow[2][4] = {{0}};
  int shadowA[2] = {0, 0};
  Cam cam;
  V3 camPos;
  DiePath path[2];
  float lastY[2] = {0.5f, 0.5f};
  DBet bet = DBet::Seven;
  int d1 = 5, d2 = 3;
  bool rolling = false, played = false;
  uint32_t t0 = 0, endMs = 0, tNow = 0;
  int32_t payout = 0, staked = 0;

  void addDie(V3 c, const M3 &R) {
    for (int f = 1; f <= 6; f++) {
      V3 nl = dieFaceNormal(f);
      V3 n = R * nl;
      V3 fc = c + n * 0.5f;
      if (dot(n, camPos - fc) <= 0) continue;     // back face
      // tangents in the face plane
      V3 u = fabsf(nl.y) > 0.5f ? v3(1, 0, 0) : v3(0, 1, 0);
      V3 v = cross(nl, u);
      V3 uw = R * u * 0.5f, vw = R * v * 0.5f;
      V3 q[4] = {fc - uw - vw, fc + uw - vw, fc + uw + vw, fc - uw + vw};
      if (nPoly >= 8) return;
      Poly &p = polys[nPoly];
      bool ok = true;
      for (int i = 0; i < 4; i++) ok &= cam.project(q[i], p.x[i], p.y[i]);
      if (!ok) continue;
      p.face = (uint8_t)f;
      p.sh = lightShade(n, 120);
      nPoly++;
    }
  }

  void roll() {
    if (rolling) return;
    if (!stake(G_DICE, app.bet(G_DICE))) return;
    staked = app.bet(G_DICE);
    diceRoll(app.rng, d1, d2);                    // decided before the throw
    payout = dicePayout(staked, bet, d1, d2);
    app.bank.pay(G_DICE, staked, payout);
    app.hidden += payout;
    save();
    uint32_t seed = app.rng.next();
    path[0].plan(d1, seed, 0);
    path[1].plan(d2, seed, 1);
    lastY[0] = lastY[1] = 3.f;
    t0 = millis();
    rolling = true; played = true;
    buzz(100, 25);
    EWLOGI("CASINO", "dice bet=%ld kind=%d roll=%d+%d pay=%ld chips=%ld", (long)staked, (int)bet, d1, d2,
           (long)payout, (long)app.bank.chips);
  }
};

static DiceGame sDice;
GameView *diceGame() { return &sDice; }

}  // namespace cz

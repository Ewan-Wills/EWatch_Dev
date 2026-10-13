// Roulette: a European wheel in perspective (rim, ball track, 37 pockets,
// cone and turret, flat-shaded quads). The winning number is drawn first;
// RoulettePath then runs the ball against the wheel, drops it off the track
// and lets it rattle into exactly that pocket. Bets: red/black, odd/even or
// one number (tap the number chip again for the grid).
#include <Arduino.h>
#include <stdio.h>
#include <esp_heap_caps.h>
#include "casino_app.h"
#include "ewlog.h"

namespace cz {

static const Rect kKinds[5] = {{14, 178, 40, 30}, {57, 178, 40, 30}, {100, 178, 40, 30},
                               {143, 178, 40, 30}, {186, 178, 40, 30}};
static const int B_KIND = 10, B_NUM = 200;

static uint16_t pocketColor(int n) {
  RColor c = rouletteColor(n);
  return c == RColor::Red ? rgb(200, 24, 32) : (c == RColor::Black ? rgb(22, 22, 26) : rgb(20, 150, 70));
}

class RouletteGame : public GameView {
public:
  RouletteGame() {
    cam.pitch = 0.66f; cam.dist = 10.f; cam.focal = 300.f; cam.cx = 120.f; cam.cy = 106.f;
    cam.update();
  }
  Game id() const override { return G_ROULETTE; }
  bool idle() const override { return !spinning; }
  void enter() override {
    grid = false;
    if (!quads) {
      quads = (Quad *)heap_caps_malloc(sizeof(Quad) * kMaxQ, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
      if (!quads) quads = (Quad *)heap_caps_malloc(sizeof(Quad) * kMaxQ, MALLOC_CAP_8BIT);
    }
  }

  int hit(int x, int y) override {
    if (grid && !spinning) {
      if (x >= 14 && x < 226 && y >= 46 && y < 72) return B_NUM + 0;
      if (x >= 15 && x < 225 && y >= 76 && y < 208) {
        int c = (x - 15) / 35, r = (y - 76) / 22;
        return B_NUM + 1 + r * 6 + c;
      }
    }
    if (!(grid && !spinning))
      for (int i = 0; i < 5; i++) if (kKinds[i].in(x, y, 2)) return B_KIND + i;
    return hitBetRow(x, y);
  }

  void fire(int id) override {
    if (spinning) return;
    if (id >= B_NUM && id <= B_NUM + 36) {
      pick = id - B_NUM; kind = RBet::Number; grid = false; buzz(70, 12);
    } else if (id >= B_KIND && id < B_KIND + 5) {
      RBet k = (RBet)(id - B_KIND);
      if (k == RBet::Number && kind == RBet::Number) grid = !grid;
      else { kind = k; grid = k == RBet::Number; }
      buzz(60, 10);
    } else if (id == B_MINUS) betStep(G_ROULETTE, -1);
    else if (id == B_PLUS) betStep(G_ROULETTE, +1);
    else if (id == B_ACTION) spin();
  }
  void shake() override { spin(); }

  bool update(uint32_t now) override {
    if (!spinning) return now - endMs < 600;
    uint32_t el = now - t0;
    float r = path.radiusAt(el);
    if (r < 0.5f && !dropped) { dropped = true; buzz(50, 15); }
    float hop = path.hopAt(el);
    if (hop > 0.02f && lastHop <= 0.02f) buzz(45, 8);      // each bounce off a fret
    lastHop = hop;
    if (el >= kRouletteMs) {
      spinning = false;
      endMs = now;
      wheelAng = path.wheelAt(kRouletteMs);
      ballAng = path.ballAt(kRouletteMs);
      reveal(payout);
      if (payout > 0) { if (payout >= app.bet(G_ROULETTE) * 36) bigWinBuzz(); else buzz(200, 110); }
      else buzz(60, 40);
      if (app.bank.broke()) requestBankrupt();
    }
    return true;
  }

  void prepare(uint32_t now) override {
    tNow = now;
    float ballR, ballY;
    if (spinning) {
      uint32_t el = now - t0;
      wheelAng = path.wheelAt(el);
      ballAng = path.ballAt(el);
      ballR = 2.24f + (2.82f - 2.24f) * path.radiusAt(el);
      ballY = 0.1f + 0.06f * path.radiusAt(el) + 0.32f * path.hopAt(el);
    } else {
      ballR = played ? 2.24f : 2.82f;
      ballY = played ? 0.1f : 0.16f;
    }
    buildWheel();
    V3 bp = v3(ballR * cosf(ballAng), ballY, ballR * sinf(ballAng));
    float d;
    ballOk = cam.project(bp, ballX, ballY2, &d);
    ballRad = 0.19f * cam.focal / d;
    cam.project(v3(bp.x, -0.02f, bp.z), shadowX, shadowY);
  }

  void draw(StripGfx &g, const Target &t) override {
    radialFelt(t, 120, 110, rgb(24, 120, 70), rgb(2, 34, 18), 200);
    drawHeader(g, t, nullptr);
    if (t.rows(28, 178)) {
      for (int i = 0; i < nq; i++) {
        const Quad &q = quads[i];
        if (!t.rows((int)q.ymin, (int)q.ymax + 1)) continue;
        fillQuad(t, q.x, q.y, q.c);
      }
      if (ballOk) {
        disc(t, shadowX + 1, shadowY + 1, ballRad, 0, 90);
        disc(t, ballX, ballY2, ballRad, rgb(235, 235, 240));
        disc(t, ballX - ballRad * 0.3f, ballY2 - ballRad * 0.35f, ballRad * 0.4f, 0xFFFF);
      }
    }
    if (!spinning && played) drawResult(g, t);
    if (grid && !spinning) drawGrid(g, t);
    // bet kinds (hidden while the number grid is open)
    if (!(grid && !spinning) && t.rows(172, 214)) {
      static const char *const kName[4] = {"RED", "BLACK", "ODD", "EVEN"};
      for (int i = 0; i < 5; i++) {
        uint16_t bg = i == 0 ? rgb(190, 24, 32) : (i == 1 ? rgb(24, 24, 28) : (i == 4 ? rgb(16, 110, 60) : kBtn));
        char nb[8];
        const char *lab = i < 4 ? kName[i] : nb;
        if (i == 4) snprintf(nb, sizeof nb, "#%d", pick);
        pill(g, kKinds[i], lab, bg, kCream, app.pressed == B_KIND + i, (int)kind == i, spinning, nullptr);
      }
    }
    drawBetRow(g, t, G_ROULETTE, "SPIN", !spinning, rgb(16, 110, 60));
  }

  void autoplay() override { spin(); }

private:
  struct Quad { float x[4], y[4], ymin, ymax; uint16_t c; };
  static const int kMaxQ = 260;
  Quad *quads = nullptr;          // PSRAM (11 KB), allocated on first entry
  int nq = 0;
  Cam cam;
  RoulettePath path;
  RBet kind = RBet::Red;
  int pick = 17, result = 0;
  bool spinning = false, played = false, grid = false, dropped = false, ballOk = false;
  float wheelAng = 0.f, ballAng = 1.f, lastHop = 0.f;
  float ballX = 0, ballY2 = 0, ballRad = 4, shadowX = 0, shadowY = 0;
  uint32_t t0 = 0, endMs = 0, tNow = 0;
  int32_t payout = 0, staked = 0;

  void addQuad(V3 a, V3 b, V3 c, V3 d, uint16_t col, V3 normal) {
    if (!quads || nq >= kMaxQ) return;
    Quad &q = quads[nq];
    V3 p[4] = {a, b, c, d};
    for (int i = 0; i < 4; i++) if (!cam.project(p[i], q.x[i], q.y[i])) return;
    q.ymin = fminf(fminf(q.y[0], q.y[1]), fminf(q.y[2], q.y[3]));
    q.ymax = fmaxf(fmaxf(q.y[0], q.y[1]), fmaxf(q.y[2], q.y[3]));
    q.c = shade(col, lightShade(normal, 120));
    nq++;
  }

  static V3 polar(float r, float a, float y) { return v3(r * cosf(a), y, r * sinf(a)); }

  // Wheel geometry for this frame, back to front (painter's order).
  void buildWheel() {
    nq = 0;
    const int seg = 36;
    const uint16_t wood = rgb(120, 62, 26), woodDk = rgb(70, 34, 12), track = rgb(150, 92, 44);
    const float up = 0.f;
    // rim top (wood) and the inner wall facing the camera (far half)
    for (int i = 0; i < seg; i++) {
      float a0 = i * kTau / seg, a1 = (i + 1) * kTau / seg;
      addQuad(polar(3.45f, a0, 0.22f), polar(3.45f, a1, 0.22f), polar(3.05f, a1, 0.22f), polar(3.05f, a0, 0.22f),
              (i & 1) ? wood : shade(wood, 235), v3(0, 1, 0));
    }
    for (int i = 0; i < seg; i++) {
      float a0 = i * kTau / seg, a1 = (i + 1) * kTau / seg, am = (a0 + a1) * 0.5f;
      if (sinf(am) > 0.1f) continue;                 // near half: wall faces away
      addQuad(polar(3.05f, a0, 0.22f), polar(3.05f, a1, 0.22f), polar(3.05f, a1, 0.02f), polar(3.05f, a0, 0.02f),
              woodDk, v3(-cosf(am), 0.2f, -sinf(am)));
    }
    // ball track, sloping in
    for (int i = 0; i < seg; i++) {
      float a0 = i * kTau / seg, a1 = (i + 1) * kTau / seg, am = (a0 + a1) * 0.5f;
      addQuad(polar(3.05f, a0, 0.08f), polar(3.05f, a1, 0.08f), polar(2.55f, a1, up), polar(2.55f, a0, up),
              track, normalize(v3(-0.2f * cosf(am), 1, -0.2f * sinf(am))));
    }
    // pockets (frets show as the silver gaps between them)
    const float fret = 0.018f;
    for (int i = 0; i < kPockets; i++) {
      float ac = wheelAng + pocketAngle(i), h = kTau / 74.f;
      addQuad(polar(2.55f, ac - h, -0.02f), polar(2.55f, ac + h, -0.02f), polar(1.95f, ac + h, -0.02f),
              polar(1.95f, ac - h, -0.02f), rgb(200, 200, 205), v3(0, 1, 0));
      addQuad(polar(2.52f, ac - h + fret, -0.02f), polar(2.52f, ac + h - fret, -0.02f),
              polar(1.98f, ac + h - fret * 1.3f, -0.02f), polar(1.98f, ac - h + fret * 1.3f, -0.02f),
              pocketColor(kWheelOrder[i]), v3(0, 1, 0));
    }
    // cone (turns with the wheel: alternating wood shades show the spin)
    const int cs = 16;
    for (int i = 0; i < cs; i++) {
      float a0 = wheelAng + i * kTau / cs, a1 = wheelAng + (i + 1) * kTau / cs, am = (a0 + a1) * 0.5f;
      addQuad(polar(1.95f, a0, 0.0f), polar(1.95f, a1, 0.0f), polar(0.75f, a1, 0.34f), polar(0.75f, a0, 0.34f),
              (i & 1) ? rgb(150, 82, 34) : rgb(130, 68, 26), normalize(v3(0.28f * cosf(am), 1, 0.28f * sinf(am))));
    }
    // turret: a gold cap and four arms
    for (int i = 0; i < cs; i++) {
      float a0 = i * kTau / cs, a1 = (i + 1) * kTau / cs;
      addQuad(polar(0.75f, a0, 0.34f), polar(0.75f, a1, 0.34f), polar(0.3f, a1, 0.5f), polar(0.3f, a0, 0.5f),
              kGoldDk, v3(0, 1, 0));
    }
    for (int k = 0; k < 4; k++) {
      float a = wheelAng + k * kPi * 0.5f + 0.4f;
      V3 dir = v3(cosf(a), 0, sinf(a)), side = v3(-sinf(a), 0, cosf(a)) * 0.07f;
      V3 p0 = v3(0, 0.62f, 0), p1 = dir * 0.95f + v3(0, 0.5f, 0);
      addQuad(p0 + side, p1 + side, p1 - side, p0 - side, kGold, v3(0, 1, 0));
    }
    for (int i = 0; i < 8; i++) {
      float a0 = i * kTau / 8, a1 = (i + 1) * kTau / 8;
      addQuad(polar(0.3f, a0, 0.5f), polar(0.3f, a1, 0.5f), polar(0.12f, a1, 0.68f), polar(0.12f, a0, 0.68f),
              kGold, v3(0, 1, 0));
    }
  }

  void spin() {
    if (spinning) return;
    if (!stake(G_ROULETTE, app.bet(G_ROULETTE))) return;
    staked = app.bet(G_ROULETTE);
    result = rouletteSpin(app.rng);                 // decided before the ball moves
    payout = staked * rouletteMultiplier(kind, pick, result);
    app.bank.pay(G_ROULETTE, staked, payout);
    app.hidden += payout;
    save();
    path.plan(wheelAng, ballAng, wheelIndexOf(result), app.rng.next());
    t0 = millis();
    spinning = true; played = true; grid = false; dropped = false; lastHop = 0;
    buzz(90, 30);
    EWLOGI("CASINO", "roulette bet=%ld kind=%d pick=%d result=%d pay=%ld chips=%ld", (long)staked, (int)kind,
           pick, result, (long)payout, (long)app.bank.chips);
  }

  void drawResult(StripGfx &g, const Target &t) {
    // the number on the turret, then the verdict
    float cx, cy;
    cam.project(v3(0, 0.7f, 0), cx, cy);
    char buf[24];
    snprintf(buf, sizeof buf, "%d", result);
    if (t.rows((int)cy - 20, (int)cy + 20)) {
      disc(t, cx, cy, 17, kGold);
      disc(t, cx, cy, 15, pocketColor(result));
      text(g, kFontB12, (int16_t)cx, (int16_t)cy + 8, buf, kCream);
    }
    if (!t.rows(146, 174)) return;
    float xs[4] = {0, 240, 240, 0}, ys[4] = {150, 150, 174, 174};
    fillPoly(t, xs, ys, 4, 0, 150);
    char n[16];
    if (payout > 0) { fmtChips(n, payout - staked); snprintf(buf, sizeof buf, "WIN +%s", n); }
    else snprintf(buf, sizeof buf, "%s %d - NO WIN", result == 0 ? "ZERO" :
                  (rouletteColor(result) == RColor::Red ? "RED" : "BLACK"), result);
    banner(g, t, 169, buf, payout > 0 ? kGold : kCream, tNow - endMs);
  }

  void drawGrid(StripGfx &g, const Target &t) {
    if (!t.rows(42, 212)) return;
    fillRound(g, 10, 42, 220, 170, 12, rgb(10, 40, 24));
    fillRound(g, 14, 46, 212, 26, 8, pick == 0 ? kGold : pocketColor(0));
    text(g, nullptr, 120, 52, "0", kCream, CENTER, 2);
    char b[4];
    for (int n = 1; n <= 36; n++) {
      int c = (n - 1) % 6, r = (n - 1) / 6;
      int x = 15 + c * 35, y = 76 + r * 22;
      if (!t.rows(y, y + 21)) continue;
      if (n == pick) fillRound(g, x, y, 33, 20, 5, kGold);
      fillRound(g, x + 2, y + 2, 29, 16, 4, pocketColor(n));
      snprintf(b, sizeof b, "%d", n);
      text(g, nullptr, x + 17, y + 6, b, kCream, CENTER, 1);
    }
  }
};

static RouletteGame sRoulette;
GameView *rouletteGame() { return &sRoulette; }

}  // namespace cz

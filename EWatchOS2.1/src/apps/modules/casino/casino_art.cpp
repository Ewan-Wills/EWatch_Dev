// Casino art: textures drawn once into PSRAM at first entry (slot symbols,
// playing cards, coin faces, dice faces) and small vector glyphs (suits).
#include <Arduino.h>
#include <string.h>
#include "casino_app.h"

namespace cz {

Tex gSym[kSymCount];
Tex gCardBack;
Tex gCoin[2];
Tex gDie[7];
static Tex sCard[52];
static StripGfx sTg;   // a StripGfx bound to a texture while it is drawn

static void bindTex(const Tex &t) { sTg.bind(texTarget(t)); }

// Thick line as a quad.
static void thick(const Target &t, float x0, float y0, float x1, float y1, float w, uint16_t c) {
  float dx = x1 - x0, dy = y1 - y0, l = sqrtf(dx * dx + dy * dy);
  if (l < 1e-3f) return;
  float nx = -dy / l * w * 0.5f, ny = dx / l * w * 0.5f;
  float xs[4] = {x0 + nx, x1 + nx, x1 - nx, x0 - nx}, ys[4] = {y0 + ny, y1 + ny, y1 - ny, y0 - ny};
  fillQuad(t, xs, ys, c);
}

// ------------------------------------------------------------------ suits
void drawSuit(const Target &t, int suit, float cx, float cy, float s, uint16_t c) {
  switch (suit) {
    case 1: {  // hearts
      disc(t, cx - s * 0.24f, cy - s * 0.14f, s * 0.27f, c);
      disc(t, cx + s * 0.24f, cy - s * 0.14f, s * 0.27f, c);
      fillTri(t, cx - s * 0.5f, cy - s * 0.06f, cx + s * 0.5f, cy - s * 0.06f, cx, cy + s * 0.48f, c);
      break;
    }
    case 2: {  // diamonds
      float xs[4] = {cx, cx + s * 0.38f, cx, cx - s * 0.38f}, ys[4] = {cy - s * 0.5f, cy, cy + s * 0.5f, cy};
      fillQuad(t, xs, ys, c);
      break;
    }
    case 0: {  // spades
      disc(t, cx - s * 0.24f, cy + s * 0.1f, s * 0.26f, c);
      disc(t, cx + s * 0.24f, cy + s * 0.1f, s * 0.26f, c);
      fillTri(t, cx - s * 0.49f, cy + s * 0.04f, cx + s * 0.49f, cy + s * 0.04f, cx, cy - s * 0.5f, c);
      fillTri(t, cx, cy + s * 0.08f, cx - s * 0.17f, cy + s * 0.5f, cx + s * 0.17f, cy + s * 0.5f, c);
      break;
    }
    default: {  // clubs
      disc(t, cx, cy - s * 0.25f, s * 0.22f, c);
      disc(t, cx - s * 0.25f, cy + s * 0.07f, s * 0.22f, c);
      disc(t, cx + s * 0.25f, cy + s * 0.07f, s * 0.22f, c);
      disc(t, cx, cy - s * 0.02f, s * 0.12f, c);
      fillTri(t, cx, cy + s * 0.02f, cx - s * 0.17f, cy + s * 0.5f, cx + s * 0.17f, cy + s * 0.5f, c);
      break;
    }
  }
}

// ------------------------------------------------------------------ slot symbols
static const int kSymW = 60, kSymH = 48;

static void symBackground(const Tex &tx) {
  for (int y = 0; y < tx.h; y++)
    for (int x = 0; x < tx.w; x++) {
      // ivory reel paper, a little darker at the left and right (drum edge)
      float ex = fabsf(x - tx.w * 0.5f) / (tx.w * 0.5f);
      tx.px[y * tx.w + x] = shade(kCream, 256 - (int)(ex * ex * 60));
    }
}

static void drawSym(int s) {
  Tex &tx = gSym[s];
  if (!texAlloc(tx, kSymW, kSymH)) return;
  symBackground(tx);
  Target t = texTarget(tx);
  bindTex(tx);
  const float cx = kSymW * 0.5f, cy = kSymH * 0.5f;
  switch (s) {
    case CHERRY: {
      uint16_t stem = rgb(40, 120, 30);
      thick(t, 21, 31, 33, 8, 2.6f, stem);
      thick(t, 39, 32, 33, 8, 2.6f, stem);
      ellipse(t, 41, 11, 9, 4, rgb(60, 170, 50));
      disc(t, 21, 33, 10, rgb(150, 0, 20));
      disc(t, 20, 32, 9, rgb(225, 20, 40));
      disc(t, 39, 34, 10, rgb(150, 0, 20));
      disc(t, 38, 33, 9, rgb(225, 20, 40));
      disc(t, 17, 29, 2.6f, rgb(255, 200, 200));
      disc(t, 35, 30, 2.6f, rgb(255, 200, 200));
      break;
    }
    case LEMON: {
      ellipse(t, cx, cy + 1, 22, 15, rgb(200, 160, 0));
      ellipse(t, cx - 1, cy, 21, 14, rgb(255, 220, 30));
      disc(t, cx - 21, cy, 4, rgb(255, 220, 30));
      disc(t, cx + 21, cy, 4, rgb(240, 200, 20));
      ellipse(t, cx - 7, cy - 6, 8, 3.5f, rgb(255, 250, 190));
      break;
    }
    case PLUM: {
      ellipse(t, 39, 9, 9, 4, rgb(60, 170, 50));
      disc(t, cx, cy + 3, 17, rgb(80, 20, 100));
      disc(t, cx - 1, cy + 2, 16, rgb(140, 50, 190));
      thick(t, cx + 1, cy - 12, cx + 2, cy + 16, 1.4f, rgb(100, 30, 130));
      disc(t, cx - 7, cy - 4, 4, rgb(220, 170, 255));
      break;
    }
    case BELL: {
      uint16_t g1 = rgb(250, 200, 40), g2 = rgb(170, 110, 10);
      float xs[6] = {cx - 6, cx + 6, cx + 12, cx + 19, cx - 19, cx - 12};
      float ys[6] = {7, 7, 16, 36, 36, 16};
      fillPoly(t, xs, ys, 6, g2);
      float xs2[6] = {cx - 5, cx + 4, cx + 10, cx + 16, cx - 17, cx - 11};
      float ys2[6] = {8, 8, 17, 35, 35, 17};
      fillPoly(t, xs2, ys2, 6, g1);
      ellipse(t, cx, 37, 21, 4, g2);
      disc(t, cx, 41, 4.5f, g2);
      disc(t, cx, 4.5f, 3.2f, g2);
      ellipse(t, cx - 7, 20, 2.5f, 8, rgb(255, 245, 190));
      break;
    }
    case BAR: {
      sTg.fillRoundRect(5, 12, 50, 24, 5, kGold);
      sTg.fillRoundRect(7, 14, 46, 20, 4, kInk);
      text(sTg, nullptr, 30, 17, "BAR", kCream, CENTER, 2);
      break;
    }
    case SEVEN: {
      text(sTg, kFontB24, (int16_t)cx + 2, 44, "7", rgb(110, 0, 10));
      text(sTg, kFontB24, (int16_t)cx, 42, "7", rgb(235, 25, 35));
      break;
    }
    case DIAMOND: {
      uint16_t a = rgb(120, 230, 255), b = rgb(40, 160, 230), c = rgb(20, 90, 190), d = rgb(210, 250, 255);
      float tx1[4] = {cx - 12, cx + 12, cx + 21, cx - 21}, ty1[4] = {8, 8, 18, 18};
      fillQuad(t, tx1, ty1, a);
      fillTri(t, cx - 21, 18, cx + 21, 18, cx, 42, b);
      fillTri(t, cx - 7, 18, cx + 7, 18, cx, 42, c);
      fillTri(t, cx - 12, 8, cx - 4, 8, cx - 8, 18, d);
      fillTri(t, cx + 2, 8, cx + 10, 8, cx + 7, 18, d);
      break;
    }
  }
}

void drawSymbolSmall(const Target &t, int sym, float x, float y, float w, float h) {
  float xs[4] = {x, x + w, x + w, x}, ys[4] = {y, y, y + h, y + h};
  texQuad(t, xs, ys, gSym[sym]);
}

// ------------------------------------------------------------------ cards
static const int kCardW = 44, kCardH = 62;

static void cardBase(Tex &tx, uint16_t face, uint16_t edge) {
  bindTex(tx);
  sTg.fillRoundRect(0, 0, kCardW, kCardH, 5, edge);
  sTg.fillRoundRect(1, 1, kCardW - 2, kCardH - 2, 4, face);
}

const Tex &cardTex(uint8_t card) {
  card %= 52;
  Tex &tx = sCard[card];
  if (tx.px) return tx;
  if (!texAlloc(tx, kCardW, kCardH)) return tx;
  cardBase(tx, rgb(252, 252, 248), rgb(160, 160, 160));
  Target t = texTarget(tx);
  int r = cardRank(card), s = cardSuit(card);
  uint16_t col = suitRed(s) ? rgb(210, 20, 30) : kInk;
  static const char *kRank[13] = {"A", "2", "3", "4", "5", "6", "7", "8", "9", "10", "J", "Q", "K"};
  bool ten = r == 9;
  // rank top-left (condensed "10"), small suit under it, big suit in the middle
  if (ten) {
    text(sTg, kFontB12, 3, 19, "1", col, LEFT);
    text(sTg, kFontB12, 12, 19, "0", col, LEFT);
  } else {
    text(sTg, kFontB12, 4, 19, kRank[r], col, LEFT);
  }
  drawSuit(t, s, 10.5f, 27.5f, 9, col);
  if (r >= 10) {          // court card: framed letter + suit
    sTg.drawRoundRect(15, 22, 26, 36, 3, col);
    text(sTg, kFontB12, 28, 46, kRank[r], col, CENTER);
    drawSuit(t, s, 28, 53, 7, col);
  } else {
    drawSuit(t, s, 28, 44, 20, col);
  }
  return tx;
}

static void drawBack() {
  Tex &tx = gCardBack;
  if (!texAlloc(tx, kCardW, kCardH)) return;
  cardBase(tx, rgb(252, 252, 248), rgb(160, 160, 160));
  bindTex(tx);
  sTg.fillRoundRect(3, 3, kCardW - 6, kCardH - 6, 3, rgb(160, 20, 30));
  Target t = texTarget(tx);
  for (int y = 5; y < kCardH - 5; y++) {
    uint16_t *row = t.row(y);
    for (int x = 5; x < kCardW - 5; x++)
      if (((x + y) % 6 == 0) || ((x - y + 60) % 6 == 0)) row[x] = rgb(220, 70, 70);
  }
  sTg.drawRoundRect(5, 5, kCardW - 10, kCardH - 10, 2, rgb(255, 210, 120));
}

// ------------------------------------------------------------------ coin
static void drawCoinFace(int side) {
  Tex &tx = gCoin[side];
  const int N = 64;
  if (!texAlloc(tx, N, N)) return;
  const float c = (N - 1) * 0.5f, R = N * 0.5f - 0.5f;
  uint16_t base = side ? rgb(214, 214, 222) : rgb(236, 186, 60);
  uint16_t dark = side ? rgb(120, 120, 135) : rgb(150, 100, 20);
  uint16_t hi   = side ? rgb(255, 255, 255) : rgb(255, 238, 160);
  for (int y = 0; y < N; y++)
    for (int x = 0; x < N; x++) {
      float dx = x - c, dy = y - c, r = sqrtf(dx * dx + dy * dy);
      if (r > R) continue;
      float lit = (-dx - dy) / (R * 1.6f);       // lit from the top left
      uint16_t col = lit > 0 ? mix(base, hi, (int)(lit * 200)) : mix(base, dark, (int)(-lit * 200));
      if (r > R - 3.5f) col = dark;                // milled rim
      else if (r > R - 6.f) col = mix(base, hi, 90);
      else if (r > R - 7.5f) col = dark;
      tx.px[y * N + x] = col;
    }
  bindTex(tx);
  const char *glyph = side ? "T" : "H";
  text(sTg, kFontB24, 33, 50, glyph, dark);
  text(sTg, kFontB24, 32, 49, glyph, side ? rgb(250, 250, 255) : rgb(255, 230, 120));
  // ring of dots
  Target t = texTarget(tx);
  for (int i = 0; i < 16; i++) {
    float a = i * kTau / 16;
    t.row((int)(c + sinf(a) * (R - 10)))[(int)(c + cosf(a) * (R - 10))] = dark;
  }
}

// ------------------------------------------------------------------ dice
static void drawDie(int f) {
  Tex &tx = gDie[f];
  const int N = 40;
  if (!texAlloc(tx, N, N)) return;
  for (int y = 0; y < N; y++)
    for (int x = 0; x < N; x++) {
      int e = x < y ? x : y;
      int e2 = (N - 1 - x) < (N - 1 - y) ? (N - 1 - x) : (N - 1 - y);
      if (e2 < e) e = e2;
      tx.px[y * N + x] = e < 2 ? rgb(200, 196, 186) : (e < 4 ? rgb(236, 232, 222) : rgb(250, 248, 242));
    }
  Target t = texTarget(tx);
  const float a = 10.5f, m = 19.5f, b = 28.5f;
  auto pip = [&](float x, float y) { disc(t, x, y, 4.2f, kInk); };
  if (f == 1) { disc(t, m, m, 6.5f, rgb(200, 20, 30)); return; }
  if (f == 2 || f == 3) { pip(a, a); pip(b, b); }
  if (f == 3 || f == 5) pip(m, m);
  if (f >= 4) { pip(a, a); pip(b, a); pip(a, b); pip(b, b); }
  if (f == 6) { pip(a, m); pip(b, m); }
}

bool artInit() {
  static bool done = false;
  if (done) return true;
  for (int s = 0; s < kSymCount; s++) drawSym(s);
  drawBack();
  drawCoinFace(0);
  drawCoinFace(1);
  for (int f = 1; f <= 6; f++) drawDie(f);
  done = gSym[kSymCount - 1].ok() && gCardBack.ok() && gCoin[1].ok() && gDie[6].ok();
  return done;
}

int lightShade(V3 n, int ambient) {
  static const V3 L = normalize(v3(-0.35f, 1.0f, 0.55f));
  float d = dot(n, L);
  if (d < 0) d = 0;
  return ambient + (int)((280 - ambient) * d);
}

}  // namespace cz

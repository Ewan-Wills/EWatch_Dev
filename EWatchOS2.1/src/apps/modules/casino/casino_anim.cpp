// Casino animation paths. See casino_anim.h.
// CASINO_MUTANT (host tests only) plants known bugs; see casino_logic.cpp.
#include "casino_anim.h"

#ifndef CASINO_MUTANT
#define CASINO_MUTANT 0
#endif

namespace cz {

// ------------------------------------------------------------------ 3D math
M3 m3Identity() { return {{{1, 0, 0}, {0, 1, 0}, {0, 0, 1}}}; }

M3 m3Axis(V3 a, float ang) {
  a = normalize(a);
  float c = cosf(ang), s = sinf(ang), t = 1.f - c;
  return {{{t * a.x * a.x + c,       t * a.x * a.y - s * a.z, t * a.x * a.z + s * a.y},
           {t * a.x * a.y + s * a.z, t * a.y * a.y + c,       t * a.y * a.z - s * a.x},
           {t * a.x * a.z - s * a.y, t * a.y * a.z + s * a.x, t * a.z * a.z + c}}};
}
M3 m3RotX(float a) { float c = cosf(a), s = sinf(a); return {{{1, 0, 0}, {0, c, -s}, {0, s, c}}}; }
M3 m3RotY(float a) { float c = cosf(a), s = sinf(a); return {{{c, 0, s}, {0, 1, 0}, {-s, 0, c}}}; }
M3 m3RotZ(float a) { float c = cosf(a), s = sinf(a); return {{{c, -s, 0}, {s, c, 0}, {0, 0, 1}}}; }

static uint32_t hash32(uint32_t x) {
  x ^= x >> 16; x *= 0x7FEB352Du; x ^= x >> 15; x *= 0x846CA68Bu; x ^= x >> 16;
  return x;
}
static float rnd01(uint32_t &s) { s = hash32(s + 0x9E3779B9u); return (s >> 8) * (1.f / 16777216.f); }

// ------------------------------------------------------------------ slots
void ReelPath::plan(float fromPos, int target, int laps, int stops, uint32_t ms) {
  from = fromPos;
  float base = fmodf(fromPos, (float)stops);
  if (base < 0) base += stops;
  float delta = fmodf((float)target - base + 2.f * stops, (float)stops);
#if CASINO_MUTANT == 8
  delta += 1.f;                                    // lands one stop late
#endif
  dist = (float)(laps * stops) + delta;
  durMs = ms;
}

float ReelPath::at(uint32_t ms) const {
  if (ms >= durMs) return from + dist;
  return from + dist * easeOutBack((float)ms / (float)durMs, 0.9f);
}

uint32_t reelStopMs(int reel) { return 1300u + 480u * (uint32_t)reel; }

int reelStopUnder(float pos, int stops) {
  long p = lroundf(pos);
  int r = (int)(p % stops);
  return r < 0 ? r + stops : r;
}

// ------------------------------------------------------------------ roulette
void RoulettePath::plan(float wheelNow, float ballNow, int target, uint32_t seed) {
  uint32_t s = seed;
  wheel0 = wheelNow;
  wheelTurn = kTau * (1.2f + 0.5f * rnd01(s));   // wheel turns 1.2-1.7 times
  float relNow = ballNow - wheelNow;
  float relEnd = pocketAngle(target);
  // The ball runs against the wheel: its relative angle falls by whole turns
  // plus whatever brings it onto the target pocket.
  relTurn = kTau * 5.f + wrapTau(relNow - relEnd);
  rel0 = relEnd + relTurn;                       // == relNow (mod tau)
  bounceAmp = 1.2f + 1.0f * rnd01(s);
}

float RoulettePath::wheelAt(uint32_t ms) const {
  float u = clamp01((float)ms / kRouletteMs);
  float v = 1.f - u;
  return wheel0 + wheelTurn * (1.f - v * v);
}

float RoulettePath::ballRelAt(uint32_t ms) const {
  float u = clamp01((float)ms / kRouletteMs);
  float g = easeOutCubic(u);
  float rel = rel0 - relTurn * g;
  if (u > 0.6f) {                                // rattles between pockets, fading out
    float w = (u - 0.6f) / 0.4f;
    float fade = (1.f - w) * (1.f - w);
    rel += bounceAmp * (kTau / 37.f) * sinf(w * kPi * 3.f) * fade;
  }
#if CASINO_MUTANT == 9
  rel += kTau / 37.f;                            // settles one pocket over
#endif
  return rel;
}

float RoulettePath::radiusAt(uint32_t ms) const {
  float u = clamp01((float)ms / kRouletteMs);
  if (u < 0.45f) return 1.f;
  if (u < 0.68f) return 1.f - easeInOutCubic((u - 0.45f) / 0.23f);
  return 0.f;
}

float RoulettePath::hopAt(uint32_t ms) const {
  float u = clamp01((float)ms / kRouletteMs);
  if (u < 0.6f) return 0.f;
  float w = (u - 0.6f) / 0.4f;
  return fabsf(sinf(w * kPi * 3.f)) * (1.f - w) * (1.f - w);
}

int pocketUnderBall(float rel) {
  float a = wrapTau(rel);
  int i = (int)lroundf(a / (kTau / 37.f));
  return i % 37;
}

// ------------------------------------------------------------------ coin
void CoinPath::plan(float angleNow, int result, int halfTurns) {
  angle0 = angleNow;
  float target = result ? kPi : 0.f;
  float delta = wrapTau(target - wrapTau(angleNow));
  turn = kTau * (float)(halfTurns / 2) + delta;
#if CASINO_MUTANT == 10
  turn += kPi;                                   // lands on the other face
#endif
}

static const float kCoinAir = 0.72f;             // share of the time in the air

float CoinPath::angleAt(uint32_t ms) const {
  float u = clamp01((float)ms / kCoinMs);
  if (u >= 1.f) return angle0 + turn;
  if (u < kCoinAir) {
    float s = u / kCoinAir;
    return angle0 + turn * (s * (1.15f - 0.15f * s));   // spins slightly slower as it falls
  }
  float w = (u - kCoinAir) / (1.f - kCoinAir);   // rocks on the table, settling flat
  return angle0 + turn + 0.32f * sinf(w * kPi * 3.f) * (1.f - w) * (1.f - w);
}

float CoinPath::heightAt(uint32_t ms) const {
  float u = clamp01((float)ms / kCoinMs);
  if (u < kCoinAir) { float s = u / kCoinAir; return 4.f * s * (1.f - s); }
  float w = (u - kCoinAir) / (1.f - kCoinAir);
  return 0.12f * fabsf(sinf(w * kPi * 2.f)) * (1.f - w) * (1.f - w);
}

int coinFaceUp(float angle) { return cosf(angle) >= 0.f ? 0 : 1; }

// ------------------------------------------------------------------ dice
V3 dieFaceNormal(int f) {
  switch (f) {
    case 1: return {0, 1, 0};
    case 6: return {0, -1, 0};
    case 3: return {1, 0, 0};
    case 4: return {-1, 0, 0};
    case 2: return {0, 0, 1};
    default: return {0, 0, -1};                  // 5
  }
}

M3 dieRestOrientation(int face, float yaw) {
  M3 q;
  switch (face) {
    case 1: q = m3Identity(); break;
    case 6: q = m3RotX(kPi); break;
    case 3: q = m3RotZ(kPi * 0.5f); break;
    case 4: q = m3RotZ(-kPi * 0.5f); break;
    case 2: q = m3RotX(-kPi * 0.5f); break;
    default: q = m3RotX(kPi * 0.5f); break;      // 5
  }
#if CASINO_MUTANT == 11
  q = m3Identity();                              // always shows a 1
#endif
  return m3RotY(yaw) * q;
}

int dieFaceUp(const M3 &r) {
  int best = 1; float by = -2.f;
  for (int f = 1; f <= 6; f++) {
    float y = (r * dieFaceNormal(f)).y;
    if (y > by) { by = y; best = f; }
  }
  return best;
}

void DiePath::plan(int face, uint32_t seed, int which) {
  uint32_t s = seed * 2654435761u + (uint32_t)which * 977u;
  float yaw = (rnd01(s) - 0.5f) * 0.9f;
  rest = dieRestOrientation(face, yaw);
  axis = normalize(v3(rnd01(s) - 0.5f, 0.3f * (rnd01(s) - 0.5f), 1.f));
  spin = kTau * (2.5f + 1.5f * rnd01(s));
  float side = which ? 1.f : -1.f;
  x0 = side * (0.6f + 0.5f * rnd01(s)); z0 = 3.2f;   // thrown from the near edge
  x1 = side * (0.85f + 0.25f * rnd01(s)); z1 = -0.1f + 0.5f * (rnd01(s) - 0.5f);
}

M3 DiePath::orientAt(uint32_t ms) const {
  float u = clamp01((float)ms / kDiceMs);
  if (u >= 1.f) return rest;
  float left = spin * (1.f - easeOutCubic(u));
  return m3Axis(axis, left) * rest;
}

V3 DiePath::posAt(uint32_t ms) const {
  float u = clamp01((float)ms / kDiceMs);
  float e = easeOutCubic(u);
  float x = x0 + (x1 - x0) * e, z = z0 + (z1 - z0) * e;
  float s = powf(u, 0.75f);
  float y = 0.5f + 2.2f * fabsf(cosf(kPi * 2.5f * s)) * (1.f - s) * (1.f - s);
  return {x, y, z};
}

}  // namespace cz

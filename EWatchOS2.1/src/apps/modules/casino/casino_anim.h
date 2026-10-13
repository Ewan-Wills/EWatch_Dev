// Casino animation paths: pure math (no drawing), host-testable.
// Each game's outcome is decided first (casino_logic); the path functions
// here take that outcome and are built so that at t = duration the object
// rests exactly on it (reel stop, wheel pocket, coin face, die face).
#pragma once
#include <stdint.h>
#include <math.h>

namespace cz {

constexpr float kPi = 3.14159265358979f;
constexpr float kTau = 6.28318530717959f;

inline float clamp01(float u) { return u < 0.f ? 0.f : (u > 1.f ? 1.f : u); }
inline float easeOutCubic(float u) { u = clamp01(u); float v = 1.f - u; return 1.f - v * v * v; }
inline float easeInOutCubic(float u) {
  u = clamp01(u);
  return u < 0.5f ? 4.f * u * u * u : 1.f - powf(-2.f * u + 2.f, 3.f) * 0.5f;
}
// Ease-out with a small overshoot that settles back (s ~ 0.6..1.7).
inline float easeOutBack(float u, float s) {
  u = clamp01(u); float v = u - 1.f;
  return 1.f + (s + 1.f) * v * v * v + s * v * v;
}
inline float wrapTau(float a) { a = fmodf(a, kTau); return a < 0 ? a + kTau : a; }

// ------------------------------------------------------------------ 3D math
struct V3 { float x, y, z; };
inline V3 v3(float x, float y, float z) { return {x, y, z}; }
inline V3 operator+(V3 a, V3 b) { return {a.x + b.x, a.y + b.y, a.z + b.z}; }
inline V3 operator-(V3 a, V3 b) { return {a.x - b.x, a.y - b.y, a.z - b.z}; }
inline V3 operator*(V3 a, float s) { return {a.x * s, a.y * s, a.z * s}; }
inline float dot(V3 a, V3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline V3 cross(V3 a, V3 b) { return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x}; }
inline V3 normalize(V3 a) { float l = sqrtf(dot(a, a)); return l > 1e-9f ? a * (1.f / l) : a; }

struct M3 {                     // row-major rotation
  float m[3][3];
  V3 operator*(V3 v) const {
    return {m[0][0] * v.x + m[0][1] * v.y + m[0][2] * v.z,
            m[1][0] * v.x + m[1][1] * v.y + m[1][2] * v.z,
            m[2][0] * v.x + m[2][1] * v.y + m[2][2] * v.z};
  }
  M3 operator*(const M3 &b) const {
    M3 r;
    for (int i = 0; i < 3; i++)
      for (int j = 0; j < 3; j++)
        r.m[i][j] = m[i][0] * b.m[0][j] + m[i][1] * b.m[1][j] + m[i][2] * b.m[2][j];
    return r;
  }
};
M3 m3Identity();
M3 m3Axis(V3 axis, float angle);       // Rodrigues, axis need not be unit
M3 m3RotX(float a);
M3 m3RotY(float a);
M3 m3RotZ(float a);

// ------------------------------------------------------------------ slots
// Reel position in stops (float, grows while spinning). Reel i stops at
// spinMs(i); at and after that, the position is exactly the target stop.
struct ReelPath {
  float from;          // position at spin start
  float dist;          // total stops travelled (whole laps + offset to target)
  uint32_t durMs;
  void plan(float fromPos, int targetStop, int laps, int stops, uint32_t ms);
  float at(uint32_t ms) const;                   // position at time ms since start
};
uint32_t reelStopMs(int reel);                   // staggered left to right
int reelStopUnder(float pos, int stops);         // stop index on the pay line

// ------------------------------------------------------------------ roulette
// Wheel angle and ball angle (world, radians) plus the ball's radius
// (1 = rim track, 0 = pocket ring) and hop height while it settles.
constexpr uint32_t kRouletteMs = 4600;
struct RoulettePath {
  float wheel0, wheelTurn;   // wheel angle: wheel0 + wheelTurn * ease
  float rel0, relTurn;       // ball angle relative to the wheel
  float bounceAmp;           // pockets of wobble during the settle
  void plan(float wheelNow, float ballNow, int targetPocketIndex, uint32_t seed);
  float wheelAt(uint32_t ms) const;
  float ballRelAt(uint32_t ms) const;            // ball angle in wheel coordinates
  float ballAt(uint32_t ms) const { return wheelAt(ms) + ballRelAt(ms); }
  float radiusAt(uint32_t ms) const;             // 1 rim .. 0 pocket
  float hopAt(uint32_t ms) const;                // >= 0 height of bounce
};
// Pocket i (wheel order) is centred at angle i * tau / 37 in wheel coordinates.
inline float pocketAngle(int i) { return i * kTau / 37.f; }
int pocketUnderBall(float relAngle);             // wheel-order index

// ------------------------------------------------------------------ coin
// The coin turns end over end about its x axis. Angle 0 (mod tau) = heads up.
constexpr uint32_t kCoinMs = 2200;
struct CoinPath {
  float angle0, turn;
  void plan(float angleNow, int result, int halfTurns);
  float angleAt(uint32_t ms) const;
  float heightAt(uint32_t ms) const;             // 0 on the table, toss arc
};
int coinFaceUp(float angle);                     // 0 heads, 1 tails

// ------------------------------------------------------------------ dice
// A die's local face normals: +y = 1, -y = 6, +x = 3, -x = 4, +z = 2, -z = 5
// (opposite faces sum to 7). World +y is up (the table is y = 0).
constexpr uint32_t kDiceMs = 2100;
V3 dieFaceNormal(int face);
M3 dieRestOrientation(int face, float yaw);      // face `face` points up
int dieFaceUp(const M3 &r);
struct DiePath {
  M3 rest;                   // final orientation (decided face up)
  V3 axis; float spin;       // tumble: rotate by spin*(1-ease) about axis
  float x0, z0, x1, z1;      // table position start -> end
  void plan(int face, uint32_t seed, int which);
  M3 orientAt(uint32_t ms) const;
  V3 posAt(uint32_t ms) const;                   // centre (y includes bounces)
};

// ------------------------------------------------------------------ cards
// Card turn: angle pi (face down) -> 0 (face up) and a slide from the shoe.
constexpr uint32_t kDealMs = 420;
inline float cardFlipAt(uint32_t ms, uint32_t dur) {
  return kPi * (1.f - easeInOutCubic((float)ms / (float)dur));
}

}  // namespace cz

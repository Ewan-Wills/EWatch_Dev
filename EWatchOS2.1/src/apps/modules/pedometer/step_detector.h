// Step detector for the EWatch pedometer (MMA8451, 50 Hz, raw 4096 = 1 g).
//
// Pure C, integer-only, no Arduino or FreeRTOS: the firmware and the host
// test (test/pedometer/host) compile this exact file, so the host numbers are
// the firmware's numbers.
//
// Pipeline per sample:
//   |a| = isqrt(ax^2 + ay^2 + az^2)          (orientation-free)
//   hp  = |a| - baseline                     (baseline: 1-pole low-pass, tau 1.28 s)
//   y   = 6-tap moving average of hp         (band-pass ~0.15 .. 3.7 Hz overall)
//   envelope of y > 0 (instant attack, ~2.6 s decay); threshold = max(floor, 3/8 envelope)
//   peak/valley picker with hysteresis delta = max(floor/2, envelope/4); a
//          peak counts if it is above the threshold
//   step interval 250..2000 ms; "regulation": 7 peaks in a steady rhythm
//   (each interval within +-40 % of the previous) before any are counted,
//   then all 7 are counted at once and every later peak in range counts;
//   while walking, an interval of 1.6..2.4x the rhythm counts as 2 (a missed
//   weak step), and 3 too-fast peaks or a 2 s pause end the walk.
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Tunables. Compile-time so the host test can build a deliberately broken
// detector (-DSD_REG_STEPS=1 ...) and prove the controls can fail.
#ifndef SD_MIN_INTERVAL_MS
#define SD_MIN_INTERVAL_MS 250     // faster than 4 steps/s is not walking
#endif
#ifndef SD_MAX_INTERVAL_MS
#define SD_MAX_INTERVAL_MS 2000    // slower than 0.5 steps/s: the walk stopped
#endif
#ifndef SD_REG_STEPS
#define SD_REG_STEPS 7             // consistent peaks needed before counting starts
#endif
#ifndef SD_RHYTHM_PCT
#define SD_RHYTHM_PCT 40           // regulation: interval within +-40 % of the previous
#endif
#ifndef SD_MIN_THR
#define SD_MIN_THR 280             // threshold floor, raw counts (~0.07 g)
#endif
#define SD_MA_TAPS 6

typedef struct {
  // filters
  int32_t  base;          // baseline of |a|, counts << 8
  int32_t  ma[SD_MA_TAPS];
  int32_t  maSum;
  uint8_t  maIdx, maFill;
  int32_t  env;           // envelope of the positive part of y, counts << 4
  // peak picker
  uint8_t  state;         // 0 start, 1 climbing to a peak, 2 falling to a valley
  int32_t  pkVal, vlVal;
  uint32_t pkT;
  // rhythm
  uint8_t  regN;          // peaks in the current regulation run
  uint32_t regLastT, regPrevT;
  uint8_t  walking;       // 1 = counting every peak in range
  uint8_t  fastStrikes;   // too-fast peaks while walking (leaves walking at 3)
  uint32_t lastStepT;
  uint32_t avgDt;         // walking rhythm: mean single-step interval, ms
  uint32_t lastT;         // previous sample time (gap detection)
  uint32_t holeMs;        // stream time missing since the last peak (sensor gaps)
  uint8_t  started;
  // output + diagnostics
  uint32_t steps;         // total steps counted since sd_init
  uint32_t peaks;         // candidate peaks seen
  uint32_t rejFast;       // peaks closer than SD_MIN_INTERVAL_MS
  uint32_t rejRhythm;     // regulation runs broken by an uneven interval
  uint32_t walks;         // times regulation passed (walking bouts)
  uint32_t filled;        // double intervals counted as two steps
} sd_state_t;

void     sd_init(sd_state_t *s);
// Feed one sample. t_ms is the sample time (any epoch, wraps fine). Returns
// the number of steps counted by this sample (0, 1, 2 for a filled-in missed
// step, or SD_REG_STEPS when a walk is confirmed).
int      sd_feed(sd_state_t *s, int16_t ax, int16_t ay, int16_t az, uint32_t t_ms);
// The input stream had a hole (sensor gap, FIFO overflow): drop the filter
// history so the step across the hole isn't seen as motion.
void     sd_gap(sd_state_t *s);
uint32_t sd_isqrt(uint32_t v);

// The last 32 raw samples the pedometer drained from the MMA8451 FIFO in
// screen-off. The raise-to-wake check reads the FIFO for ~640 ms of history
// before a motion trigger; a pedometer drain moments earlier would leave it
// short, so the check gets this history put back in front (sd_hist_merge).
#define SD_HIST_N 32
typedef struct {
  int16_t s[SD_HIST_N][3];
  uint8_t n, head;        // count held, next write slot
} sd_hist_t;
void sd_hist_clear(sd_hist_t *h);
void sd_hist_push(sd_hist_t *h, const int16_t v[3]);
// io holds n fresh samples (oldest first, room for max). Rewrites io with the
// newest min(max, held + n) samples of history + fresh, oldest first, and
// returns that count. Does not change h.
int  sd_hist_merge(const sd_hist_t *h, int16_t (*io)[3], int n, int max);

// Screen-off: n samples just drained from the FIFO at CPU time `now` (ms).
// Writes their timestamps to out[], spread over the real time since the
// last sample fed (*clock, updated), so intervals follow the CPU clock even
// if the MMA's 50 Hz is a few % off. Never goes backwards. A span too long
// for n samples (the FIFO overflowed) puts them at the end, 20 ms apart, and
// the detector sees the hole.
void sd_fifo_times(uint32_t *clock, uint32_t now, int n, uint32_t *out);

#ifdef __cplusplus
}
#endif

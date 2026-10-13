// Step detector: see step_detector.h for the pipeline. Integer-only so the
// host test and the ESP32-S3 give identical counts for identical samples.
#include "step_detector.h"
#include <string.h>

uint32_t sd_isqrt(uint32_t v) {
  uint32_t r = 0, bit = 1u << 30;
  while (bit > v) bit >>= 2;
  while (bit) {
    if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; }
    else r >>= 1;
    bit >>= 2;
  }
  return r;
}

void sd_init(sd_state_t *s) {
  memset(s, 0, sizeof *s);
}

void sd_gap(sd_state_t *s) {
  // Keep the counts and the walking state (a short hole mid-walk shouldn't
  // cost the bout); restart the filters from the next sample.
  s->started = 0;
  s->state = 0;
}

static void regRestart(sd_state_t *s, uint32_t t) {
  s->regN = 1;
  s->regPrevT = t;
  s->regLastT = t;
}

// A confirmed peak at time t: decide whether it is a step.
static int onPeak(sd_state_t *s, uint32_t t) {
  s->peaks++;
  uint32_t hole = s->holeMs;                // stream time lost since the last peak
  s->holeMs = 0;
  if (s->walking) {
    uint32_t dt = t - s->lastStepT;
    if (dt < SD_MIN_INTERVAL_MS) {
      // A double peak inside one step, or the arm shaking. Tolerate a few.
      s->rejFast++;
      if (++s->fastStrikes >= 3) { s->walking = 0; s->regN = 0; s->fastStrikes = 0; }
      return 0;
    }
    if (dt - (hole < dt ? hole : dt) > SD_MAX_INTERVAL_MS) {   // walk ended; this peak may start the next
      s->walking = 0;
      regRestart(s, t);
      return 0;
    }
    if (s->fastStrikes) s->fastStrikes--;
    s->lastStepT = t;
    // One peak missed inside the rhythm (a weak alternate step, or clipping
    // at the +-2 g range): an interval of ~2x the walk's own counts as two.
    int n = 1;
    uint32_t avg = s->avgDt;
    if (avg && dt * 10u >= avg * 16u && dt * 10u <= avg * 24u) {
      n = 2;
      s->filled++;
    } else {
      s->avgDt = avg ? (avg * 3u + dt) / 4u : dt;      // rhythm tracks single steps only
    }
    s->steps += (uint32_t)n;
    return n;
  }

  // Regulation: a run of evenly spaced peaks has to build up first.
  if (s->regN == 0) { regRestart(s, t); return 0; }
  uint32_t dt = t - s->regLastT;
  if (hole) {
    // Can't judge the rhythm across a hole: keep the run, take this peak as
    // its new end, and compare the next interval with the last good one.
    if (dt - (hole < dt ? hole : dt) > SD_MAX_INTERVAL_MS) { regRestart(s, t); return 0; }
    uint32_t prev = s->regN >= 2 ? s->regLastT - s->regPrevT : 0;
    s->regN++;
    s->regLastT = t;
    s->regPrevT = prev ? t - prev : t;
    if (s->regN < SD_REG_STEPS) return 0;
    dt = prev ? prev : SD_MIN_INTERVAL_MS;      // rhythm seed for the walk
    goto confirmed;
  }
  if (dt < SD_MIN_INTERVAL_MS) {
    // Too fast for walking: the run is not a walk. Start over from here.
    s->rejFast++;
    regRestart(s, t);
    return 0;
  }
  if (dt > SD_MAX_INTERVAL_MS) { regRestart(s, t); return 0; }
  if (s->regN >= 2) {
    uint32_t prev = s->regLastT - s->regPrevT;
    uint32_t diff = dt > prev ? dt - prev : prev - dt;
    if (diff * 100u > prev * (uint32_t)SD_RHYTHM_PCT) {
      // Uneven: keep the last two peaks as the start of a new run.
      s->rejRhythm++;
      s->regN = 2;
      s->regPrevT = s->regLastT;
      s->regLastT = t;
      return 0;
    }
  }
  s->regN++;
  s->regPrevT = s->regLastT;
  s->regLastT = t;
confirmed:
  if (s->regN >= SD_REG_STEPS) {
    int n = s->regN;
    s->walking = 1;
    s->walks++;
    s->fastStrikes = 0;
    s->lastStepT = t;
    s->regN = 0;
    s->avgDt = dt;
    s->steps += (uint32_t)n;
    return n;
  }
  return 0;
}

int sd_feed(sd_state_t *s, int16_t ax, int16_t ay, int16_t az, uint32_t t) {
  int32_t x = ax, y = ay, z = az;
  int32_t m = (int32_t)sd_isqrt((uint32_t)(x * x + y * y + z * z));

  if (s->started && (uint32_t)(t - s->lastT) > 200u) {           // hole in the stream
    // Missing time is not the walker's: don't let it end the walk. A short
    // hole (a late FIFO drain) keeps the filters as they are; restarting the
    // baseline there cost the next peak too. A long one restarts them.
    uint32_t gap = t - s->lastT;
    if (gap <= 1000u) {
      s->holeMs += gap - 20u;
    } else {
      // Long hole: unknown what happened in it. Separate bursts must not
      // chain into a walk across it (the real soak bursts did).
      sd_gap(s);
      s->walking = 0;
      s->regN = 0;
      s->holeMs = 0;
    }
  }
  s->lastT = t;
  if (!s->started) {
    s->started = 1;
    s->base = m << 8;
    memset(s->ma, 0, sizeof s->ma);
    s->maSum = 0; s->maIdx = 0; s->maFill = 0;
  }

  // walk timed out with no new peak: back to regulation
  if (s->walking && (uint32_t)(t - s->lastStepT) - s->holeMs > SD_MAX_INTERVAL_MS) {
    s->walking = 0;
    s->regN = 0;
  }

  s->base += ((m << 8) - s->base) >> 6;
  int32_t hp = m - (s->base >> 8);

  s->maSum += hp - s->ma[s->maIdx];
  s->ma[s->maIdx] = hp;
  s->maIdx = (uint8_t)((s->maIdx + 1) % SD_MA_TAPS);
  if (s->maFill < SD_MA_TAPS) { s->maFill++; return 0; }
  int32_t v = s->maSum / SD_MA_TAPS;

  // Envelope of the positive excursions only: peaks are what we pick, and at
  // the +-2 g range a hard arm swing clips the peaks but not the troughs
  // (running: deep troughs set the threshold above real steps).
  int32_t a = v > 0 ? v : 0;
  if ((a << 4) > s->env) s->env = a << 4;
  else s->env -= s->env >> 7;
  int32_t thr = (s->env >> 4) * 3 / 8;
  if (thr < SD_MIN_THR) thr = SD_MIN_THR;

  // Peak/valley picker with hysteresis: a peak is confirmed once y has
  // fallen `delta` below its maximum, and the next one may start once y has
  // risen `delta` above the valley in between. Relative to the signal, not
  // the baseline, because at the start of a walk the baseline lags behind
  // and y can stay above it for a second (the first steps were lost).
  int32_t delta = (s->env >> 4) / 4;
  if (delta < SD_MIN_THR / 2) delta = SD_MIN_THR / 2;
  int counted = 0;
  if (s->state == 1) {                        // climbing / at a peak
    if (v > s->pkVal) { s->pkVal = v; s->pkT = t; }
    else if (v < s->pkVal - delta) {
      if (s->pkVal > thr) counted = onPeak(s, s->pkT);
      s->state = 2; s->vlVal = v;
    }
  } else {                                    // falling / in a valley
    if (s->state != 2 || v < s->vlVal) { s->state = 2; s->vlVal = v; }
    else if (v > s->vlVal + delta) { s->state = 1; s->pkVal = v; s->pkT = t; }
  }
  return counted;
}

// ---------------------------------------------------------------- history
void sd_hist_clear(sd_hist_t *h) { h->n = 0; h->head = 0; }

void sd_hist_push(sd_hist_t *h, const int16_t v[3]) {
  h->s[h->head][0] = v[0]; h->s[h->head][1] = v[1]; h->s[h->head][2] = v[2];
  h->head = (uint8_t)((h->head + 1) % SD_HIST_N);
  if (h->n < SD_HIST_N) h->n++;
}

int sd_hist_merge(const sd_hist_t *h, int16_t (*io)[3], int n, int max) {
  int16_t tmp[2 * SD_HIST_N][3];
  if (n < 0) n = 0;
  if (n > SD_HIST_N) n = SD_HIST_N;
  if (max > SD_HIST_N) max = SD_HIST_N;
  int k = 0;
  for (int i = 0; i < h->n; i++) {                // history, oldest first
    int slot = (h->head - h->n + i + SD_HIST_N) % SD_HIST_N;
    tmp[k][0] = h->s[slot][0]; tmp[k][1] = h->s[slot][1]; tmp[k][2] = h->s[slot][2]; k++;
  }
  for (int i = 0; i < n; i++) {                   // then the fresh samples
    tmp[k][0] = io[i][0]; tmp[k][1] = io[i][1]; tmp[k][2] = io[i][2]; k++;
  }
  int from = k > max ? k - max : 0;
  for (int i = from; i < k; i++) {
    io[i - from][0] = tmp[i][0]; io[i - from][1] = tmp[i][1]; io[i - from][2] = tmp[i][2];
  }
  return k - from;
}

// ---------------------------------------------------------------- FIFO clock
void sd_fifo_times(uint32_t *clock, uint32_t now, int n, uint32_t *out) {
  if (n <= 0) return;
  uint32_t span = now - *clock;
  uint32_t step = span / (uint32_t)n;
  uint32_t base = *clock;
  if (step < 16 || step > 24) {
    step = 20;
    uint32_t b = now - (uint32_t)n * 20u;
    if ((int32_t)(b - *clock) > 0) base = b;
  }
  for (int i = 0; i < n; i++) out[i] = base + (uint32_t)(i + 1) * step;
  *clock = out[n - 1];
}

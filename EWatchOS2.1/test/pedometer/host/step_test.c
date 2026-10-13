// Host test for the pedometer step detector. Compiles the firmware's own
// src/apps/modules/pedometer/step_detector.c and feeds it:
//   * synthetic traces from gen_traces.py (manifest.csv: walk = known steps,
//     must land within +-TOL %; neg = must count 0; info = reported only)
//   * Ewan's real wrist recordings from the wake soak (companions/wakesoak/
//     soak_logs/wakegest-*.csv): 1-3 s bursts around 69 screen-off motion
//     triggers (walking, typing, reaching, glances; 72 traces in the 3 files).
//     None is a 7-step walk on its own, so the detector must count 0 on all.
//   * every walk and negative again through the screen-off FIFO path
//     (sd_fifo_times, sensor clock -6/0/+6 %, overflowing late drains)
//   * a unit check of the FIFO history merge (sd_hist_merge).
// Exit 0 only if everything passes.
//
//   step_test OUTDIR [--dead] [--tol PCT] [soak.csv ...]
//   --dead   pretend the detector is dead (never call sd_feed): every walk
//            trace must then FAIL, which proves the checker can fail.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "step_detector.h"

static int gDead = 0;
static double gTol = 5.0;

typedef struct { uint32_t t; int16_t x, y, z; } Row;

static int loadTrace(const char *path, Row **out) {
  FILE *f = fopen(path, "r");
  if (!f) { fprintf(stderr, "cannot open %s\n", path); return -1; }
  char line[256];
  int cap = 4096, n = 0;
  Row *r = malloc(sizeof(Row) * cap);
  if (!fgets(line, sizeof line, f)) { fclose(f); free(r); return -1; }   // header
  while (fgets(line, sizeof line, f)) {
    unsigned t; int x, y, z;
    if (sscanf(line, "%u,%d,%d,%d", &t, &x, &y, &z) != 4) continue;
    if (n == cap) { cap *= 2; r = realloc(r, sizeof(Row) * cap); }
    r[n].t = t; r[n].x = (int16_t)x; r[n].y = (int16_t)y; r[n].z = (int16_t)z; n++;
  }
  fclose(f);
  *out = r;
  return n;
}

static uint32_t run(const Row *r, int n, sd_state_t *s) {
  sd_init(s);
  if (gDead) return 0;
  for (int i = 0; i < n; i++) sd_feed(s, r[i].x, r[i].y, r[i].z, r[i].t);
  return s->steps;
}

// Screen-off path: the same samples as the MMA8451 would buffer them. The
// sensor runs at 50 Hz * (1 + odrErr) on its own oscillator; its 32-sample
// circular FIFO is drained every ~480 ms (+0..30 ms jitter, and every 25th
// drain 400 ms late, so the FIFO overflows and loses samples); timestamps
// come from sd_fifo_times(), exactly as pedometer.cpp does it.
static uint32_t gDrainsLate = 0, gLost = 0;
static uint32_t runFifo(const Row *r, int n, double odrErr, sd_state_t *s) {
  sd_init(s);
  if (gDead) return 0;
  double period = 20.0 / (1.0 + odrErr);          // ms between sensor samples
  uint32_t lcg = 12345;
  double drainAt = 480.0;
  int next = 0;                                   // next sensor sample to fall due
  uint32_t clock = 0; int fresh = 1; int k = 0;
  while (next < n) {
    int avail = 0;
    while (next + avail < n && (next + avail) * period <= drainAt) avail++;
    int take = avail > 32 ? 32 : avail;           // circular FIFO keeps the newest 32
    gLost += (uint32_t)(avail - take);
    int first = next + (avail - take);
    uint32_t now = (uint32_t)drainAt;
    if (take > 0) {
      uint32_t ts[32];
      if (fresh) { clock = now - (uint32_t)take * 20u; fresh = 0; }
      sd_fifo_times(&clock, now, take, ts);
      for (int i = 0; i < take; i++) sd_feed(s, r[first + i].x, r[first + i].y, r[first + i].z, ts[i]);
    }
    next += avail;
    lcg = lcg * 1103515245u + 12345u;
    drainAt += 480 + (lcg >> 16) % 31;
    if (++k % 25 == 0 && !getenv("NOLATE")) { drainAt += 400; gDrainsLate++; }
  }
  return s->steps;
}

// ---- wake soak CSV: trace_id,src,answer,verdict,check_ms,phase,t_ms,ax,ay,az
typedef struct { int id; int t; int16_t x, y, z; } SoakRow;
static int cmpSoak(const void *a, const void *b) {
  const SoakRow *p = a, *q = b;
  if (p->id != q->id) return p->id - q->id;
  return p->t - q->t;
}

static int soakFile(const char *path, int *traces, uint32_t *steps, uint32_t *peaks, int *worstId, uint32_t *worstSteps) {
  FILE *f = fopen(path, "r");
  if (!f) { fprintf(stderr, "cannot open %s\n", path); return -1; }
  char line[512];
  int cap = 16384, n = 0;
  SoakRow *r = malloc(sizeof(SoakRow) * cap);
  if (!fgets(line, sizeof line, f)) { fclose(f); free(r); return -1; }
  while (fgets(line, sizeof line, f)) {
    // fields: id,src,answer,verdict,check_ms,phase,t,ax,ay,az
    char *tok[12]; int k = 0;
    for (char *p = strtok(line, ",\r\n"); p && k < 12; p = strtok(NULL, ",\r\n")) tok[k++] = p;
    if (k < 10) continue;
    if (!strcmp(tok[5], "base")) continue;       // a single baseline sample, not in time order
    if (n == cap) { cap *= 2; r = realloc(r, sizeof(SoakRow) * cap); }
    r[n].id = atoi(tok[0]); r[n].t = atoi(tok[6]);
    r[n].x = (int16_t)atoi(tok[7]); r[n].y = (int16_t)atoi(tok[8]); r[n].z = (int16_t)atoi(tok[9]);
    n++;
  }
  fclose(f);
  qsort(r, n, sizeof(SoakRow), cmpSoak);
  // One detector over the whole file, like the watch would see it: each
  // trace resampled to the 50 Hz grid (the raise check's 200 Hz part is
  // decimated), traces 5 s apart (the gap resets the filters, as on the watch).
  sd_state_t s; sd_init(&s);
  uint32_t clock = 0;
  int i = 0;
  while (i < n) {
    int id = r[i].id, j = i;
    int lastT = -1000000;
    uint32_t before = s.steps;
    uint32_t base = clock;
    int first = r[i].t;
    for (; j < n && r[j].id == id; j++) {
      if (r[j].t - lastT < 20) continue;
      lastT = r[j].t;
      if (!gDead) sd_feed(&s, r[j].x, r[j].y, r[j].z, base + (uint32_t)(r[j].t - first));
      clock = base + (uint32_t)(r[j].t - first);
    }
    uint32_t got = s.steps - before;
    if (got > *worstSteps) { *worstSteps = got; *worstId = id; }
    (*traces)++;
    clock += 5000;
    i = j;
  }
  *steps += s.steps;
  *peaks += s.peaks;
  free(r);
  return 0;
}

static int histTest(void) {
  sd_hist_t h; sd_hist_clear(&h);
  int16_t v[3];
  for (int i = 0; i < 40; i++) { v[0] = (int16_t)i; v[1] = (int16_t)-i; v[2] = 7; sd_hist_push(&h, v); }
  // history now holds 8..39; merge 5 fresh samples 100..104
  int16_t io[32][3];
  for (int i = 0; i < 5; i++) { io[i][0] = (int16_t)(100 + i); io[i][1] = 0; io[i][2] = 0; }
  int n = sd_hist_merge(&h, io, 5, 32);
  int ok = n == 32 && io[0][0] == 13 && io[26][0] == 39 && io[27][0] == 100 && io[31][0] == 104 && io[0][1] == -13;
  // empty history: fresh samples come back unchanged
  sd_hist_t e; sd_hist_clear(&e);
  int16_t io2[32][3] = {{1, 2, 3}, {4, 5, 6}};
  int n2 = sd_hist_merge(&e, io2, 2, 32);
  ok = ok && n2 == 2 && io2[0][0] == 1 && io2[1][2] == 6;
  // short history + fresh, fewer than max
  sd_hist_t s3; sd_hist_clear(&s3);
  for (int i = 0; i < 3; i++) { v[0] = (int16_t)i; sd_hist_push(&s3, v); }
  int16_t io3[32][3]; io3[0][0] = 50;
  int n3 = sd_hist_merge(&s3, io3, 1, 32);
  ok = ok && n3 == 4 && io3[0][0] == 0 && io3[2][0] == 2 && io3[3][0] == 50;
  printf("%-24s %-5s %s\n", "fifo_history_merge", "unit", ok ? "PASS" : "FAIL");
  return ok;
}

int main(int argc, char **argv) {
  if (argc < 2) { fprintf(stderr, "usage: step_test OUTDIR [--dead] [--tol PCT] [soak.csv ...]\n"); return 2; }
  const char *dir = argv[1];
  const char *soak[16]; int nsoak = 0;
  for (int i = 2; i < argc; i++) {
    if (!strcmp(argv[i], "--dead")) gDead = 1;
    else if (!strcmp(argv[i], "--tol") && i + 1 < argc) gTol = atof(argv[++i]);
    else if (nsoak < 16) soak[nsoak++] = argv[i];
  }
  printf("step detector host test: REG=%d MIN=%dms MAX=%dms RHYTHM=%d%% FLOOR=%d tol=%.1f%%%s\n",
         SD_REG_STEPS, SD_MIN_INTERVAL_MS, SD_MAX_INTERVAL_MS, SD_RHYTHM_PCT, SD_MIN_THR, gTol,
         gDead ? "  [--dead: detector disconnected]" : "");

  char path[1024];
  snprintf(path, sizeof path, "%s/manifest.csv", dir);
  FILE *mf = fopen(path, "r");
  if (!mf) { fprintf(stderr, "no manifest at %s (run gen_traces.py)\n", path); return 2; }
  char line[512];
  fgets(line, sizeof line, mf);
  int fails = 0, walks = 0, negs = 0, fifoRuns = 0;
  uint32_t walkTruth = 0, walkGot = 0, fifoWalkTruth = 0, fifoWalkGot = 0;
  double fifoWorst = 0, fifoWorstHi = 0;
  printf("%-24s %-5s %6s %6s %7s %6s %5s  %s\n", "trace", "kind", "truth", "count", "err", "peaks", "walks", "verdict");
  while (fgets(line, sizeof line, mf)) {
    char name[128], kind[16]; int truth;
    if (sscanf(line, "%127[^,],%15[^,],%d", name, kind, &truth) != 3) continue;
    snprintf(path, sizeof path, "%s/%s.csv", dir, name);
    Row *r = NULL;
    int n = loadTrace(path, &r);
    if (n <= 0) { printf("%-24s missing\n", name); fails++; continue; }
    sd_state_t s;
    uint32_t got = run(r, n, &s);
    const char *verdict;
    char err[16] = "";
    if (!strcmp(kind, "walk")) {
      double e = truth ? 100.0 * ((double)got - truth) / truth : 0;
      snprintf(err, sizeof err, "%+.1f%%", e);
      int ok = e <= gTol && e >= -gTol;
      verdict = ok ? "PASS" : "FAIL";
      if (!ok) fails++;
      walks++; walkTruth += truth; walkGot += got;
    } else if (!strcmp(kind, "neg")) {
      int ok = got == 0;
      verdict = ok ? "PASS" : "FAIL";
      if (!ok) fails++;
      negs++;
    } else {
      verdict = "info";
    }
    printf("%-24s %-5s %6d %6u %7s %6u %5u  %s\n", name, kind, truth, got, err, s.peaks, s.walks, verdict);

    // the same trace through the screen-off FIFO path, sensor clock -6 %, 0, +6 %
    if (strcmp(kind, "info")) {
      static const double kOdr[3] = { -0.06, 0.0, 0.06 };
      for (int o = 0; o < 3; o++) {
        sd_state_t f;
        uint32_t g2 = runFifo(r, n, kOdr[o], &f);
        int ok2;
        if (!strcmp(kind, "walk")) {
          double e2 = truth ? 100.0 * ((double)g2 - truth) / truth : 0;
          ok2 = e2 <= gTol && e2 >= -gTol;
          fifoWalkTruth += truth; fifoWalkGot += g2;
          if (e2 < fifoWorst) fifoWorst = e2;
          if (e2 > fifoWorstHi) fifoWorstHi = e2;
        } else {
          ok2 = g2 == 0;
        }
        fifoRuns++;
        if (!ok2) {
          fails++;
          printf("  %-22s fifo odr %+3.0f%%: %u steps (truth %d)  FAIL\n", name, kOdr[o] * 100, g2, truth);
        }
      }
    }
    free(r);
  }
  fclose(mf);
  printf("%-24s %-5s %d runs (every walk + negative at sensor clock -6/0/+6 %%, 480 ms drains, %u late drains, %u samples lost to overflow): walks %u/%u (%+.2f%%, worst %+.1f%% .. %+.1f%%)\n",
         "fifo_screen_off_replay", "path", fifoRuns, gDrainsLate, gLost, fifoWalkGot, fifoWalkTruth,
         fifoWalkTruth ? 100.0 * ((double)fifoWalkGot - fifoWalkTruth) / fifoWalkTruth : 0.0, fifoWorst, fifoWorstHi);

  // real wrist bursts
  int traces = 0, worstId = -1; uint32_t sSteps = 0, sPeaks = 0, worst = 0;
  for (int i = 0; i < nsoak; i++)
    if (soakFile(soak[i], &traces, &sSteps, &sPeaks, &worstId, &worst) != 0) fails++;
  if (nsoak) {
    int ok = sSteps == 0 && traces > 0;
    printf("%-24s %-5s %6d %6u %7s %6u %5s  %s  (%d real traces, worst id %d: %u)\n", "real_soak_bursts", "neg", 0,
           sSteps, "", sPeaks, "", ok ? "PASS" : "FAIL", traces, worstId, worst);
    if (!ok) fails++;
  }

  if (!histTest()) fails++;

  double tot = walkTruth ? 100.0 * ((double)walkGot - walkTruth) / walkTruth : 0;
  printf("walking total: %u counted / %u true (%+.2f%%) over %d traces; %d negative controls + real soak\n",
         walkGot, walkTruth, tot, walks, negs);
  printf("RESULT: %s (%d failing)\n", fails ? "FAIL" : "PASS", fails);
  return fails ? 1 : 0;
}

// Host driver for the watch's stocks_store.cpp (compiled unchanged from the
// firmware tree). Reads protocol lines on stdin and answers directives with
// one JSON object per line, so test_stocks.py can check the Python encoder
// against the C++ parser the watch runs.
//
//   #ms N                     set the local millis() the store sees
//   #dump                     whole store as JSON
//   #window SYM RES [END]     computeWindow (+ axis labels); END default windowEnd()
//   #price V DEC SEP          formatPrice (SEP: ',' or 0)
//   #time EPOCH FMT           formatTime
//   #replay 0|1               allowReplay for following lines (watch builds: always 0)
//   >>...                     a protocol line (applied; prints {"ok":bool})
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <string>
#include "stocks_store.h"

using namespace stk;

static Ticker g_mem[kMaxTick];
static Store g_st;

static void jstr(const char *s) {
  putchar('"');
  for (; *s; s++) {
    if (*s == '"' || *s == '\\') putchar('\\');
    putchar(*s);
  }
  putchar('"');
}

static void dump() {
  printf("{\"count\":%d,\"haveClock\":%d,\"epoch\":%u,\"tz\":%d,\"nav\":{\"pending\":%d,\"tick\":%d,\"res\":%d,\"auto\":%d},\"tickers\":[",
         g_st.count, g_st.haveClock, g_st.epochAtSync, g_st.tzOff, g_st.nav.pending, g_st.nav.tick,
         g_st.nav.res, g_st.nav.autoSecs);
  for (int i = 0; i < g_st.count; i++) {
    const Ticker &t = g_st.tick[i];
    if (i) putchar(',');
    printf("{\"sym\":"); jstr(t.sym);
    printf(",\"name\":"); jstr(t.name);
    printf(",\"accent\":%u,\"dec\":%u,\"status\":%u,\"price\":%.9g,\"priceT\":%u,\"lastPtT\":%u,\"legacyPct\":%.9g,\"hasLegacyPct\":%u,\"series\":[",
           t.accent, t.dec, t.status, (double)t.price, t.priceT, t.lastPtT, (double)t.legacyPct, t.hasLegacyPct);
    for (int r = 0; r < kNumRes; r++) {
      const Series &s = t.s[r];
      if (r) putchar(',');
      printf("{\"n\":%u,\"untimed\":%u,\"t\":[", s.n, s.untimed);
      for (int k = 0; k < s.n; k++) printf("%s%u", k ? "," : "", s.t[k]);
      printf("],\"v\":[");
      for (int k = 0; k < s.n; k++) printf("%s%.9g", k ? "," : "", (double)s.v[k]);
      printf("]}");
    }
    printf("]}");
  }
  printf("]}\n");
}

int main() {
  storeInit(g_st, g_mem);
  uint32_t ms = 0;
  bool allowReplay = false;
  static char line[4096];
  while (fgets(line, sizeof line, stdin)) {
    size_t n = strlen(line);
    while (n && (line[n - 1] == '\n' || line[n - 1] == '\r')) line[--n] = 0;
    if (!strncmp(line, "#ms ", 4)) { ms = (uint32_t)strtoul(line + 4, nullptr, 10); continue; }
    if (!strncmp(line, "#replay ", 8)) { allowReplay = atoi(line + 8) != 0; continue; }
    if (!strcmp(line, "#dump")) { dump(); fflush(stdout); continue; }
    if (!strncmp(line, "#price ", 7)) {
      double v; int dec; char sep[8] = "";
      sscanf(line + 7, "%lf %d %7s", &v, &dec, sep);
      char out[40];
      formatPrice((float)v, dec, sep[0] == '0' ? 0 : sep[0], out, sizeof out);
      printf("{\"price\":"); jstr(out); printf("}\n");
      continue;
    }
    if (!strncmp(line, "#time ", 6)) {
      unsigned long e; int f;
      sscanf(line + 6, "%lu %d", &e, &f);
      char out[16];
      formatTime((uint32_t)e, (uint8_t)f, out, sizeof out);
      printf("{\"time\":"); jstr(out); printf("}\n");
      continue;
    }
    if (!strncmp(line, "#window ", 8)) {
      char sym[16]; int res; double end = -1;
      int got = sscanf(line + 8, "%15s %d %lf", sym, &res, &end);
      int i = storeFind(g_st, sym);
      if (i < 0 || got < 2) { printf("{\"error\":\"no ticker\"}\n"); continue; }
      bool live = false;
      double we = windowEnd(g_st.tick[i], res, g_st, ms, &live);
      if (got < 3) end = we;
      Window w;
      bool ok = computeWindow(g_st.tick[i].s[res], res, end, w);
      printf("{\"ok\":%d,\"live\":%d,\"end\":%.3f,\"windowEnd\":%.3f,\"i0\":%d,\"i1\":%d,\"n\":%d,\"lo\":%.9g,\"hi\":%.9g,\"first\":%.9g,\"last\":%.9g,\"compressed\":%d,\"x\":[",
             ok, live, end, we, w.i0, w.i1, w.n, (double)w.lo, (double)w.hi, (double)w.first, (double)w.last, w.compressed);
      for (int k = w.i0; ok && k <= w.i1; k++)
        printf("%s%.3f", k > w.i0 ? "," : "", (double)pointX(g_st.tick[i].s[res], w, k, 228.f));
      printf("],\"labels\":[");
      AxisLabel labs[10];
      int nl = ok ? axisLabels(g_st.tick[i].s[res], w, res, g_st.tzOff, 228.f, labs, 10, axisMinGap(res)) : 0;
      for (int k = 0; k < nl; k++) { printf("%s{\"x\":%.2f,\"t\":", k ? "," : "", (double)labs[k].x); jstr(labs[k].text); printf("}"); }
      printf("]}\n");
      continue;
    }
    if (line[0] == '>' && line[1] == '>') {
      bool ok = storeApplyLine(g_st, line, ms, allowReplay);
      printf("{\"ok\":%d}\n", ok ? 1 : 0);
      continue;
    }
  }
  return 0;
}

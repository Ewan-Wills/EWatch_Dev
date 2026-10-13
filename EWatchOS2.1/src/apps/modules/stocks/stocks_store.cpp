// stocks_store — see stocks_store.h. Pure C++; compiled into the firmware and
// into the host protocol test (companions/stocks/test).
#include "stocks_store.h"
#include <string.h>
#include <stdlib.h>
#include <stdio.h>
#include <math.h>

namespace stk {

//                       label  span      step   tick     fmt
const ResInfo kRes[kNumRes] = {
  { "1M",  60,       1,     15,      LF_HMS  },
  { "5M",  300,      5,     60,      LF_HM   },
  { "1H",  3600,     60,    900,     LF_HM   },
  { "1D",  86400,    900,   21600,   LF_HM   },
  { "1W",  604800,   3600,  86400,   LF_DOW  },
  { "1MO", 2592000,  14400, 604800,  LF_DMON },
};

// ---------------------------------------------------------------------------
// small helpers
// ---------------------------------------------------------------------------
static char *nextTok(char *&p) {
  while (*p == ' ' || *p == '\t') p++;
  if (!*p || *p == '\r' || *p == '\n') return nullptr;
  char *s = p;
  while (*p && *p != ' ' && *p != '\t' && *p != '\r' && *p != '\n') p++;
  if (*p) { *p = '\0'; p++; }
  return s;
}

static bool parseU32(const char *s, uint32_t &out) {
  if (!s) return false;
  char *e = nullptr;
  double d = strtod(s, &e);           // accepts "1791906413" and "1791906413.25"
  if (e == s || d < 0 || d > 4294967295.0) return false;
  out = (uint32_t)d;
  return true;
}

static bool parseF(const char *s, float &out) {
  if (!s) return false;
  char *e = nullptr;
  float f = strtof(s, &e);
  if (e == s || !isfinite(f)) return false;
  out = f;
  return true;
}

uint16_t parseHexColor(const char *s) {
  if (!s) return 0xFFFF;
  if (*s == '#') s++;
  char *e = nullptr;
  unsigned long v = strtoul(s, &e, 16);
  if (e == s || (e - s) != 6) return 0xFFFF;
  uint8_t r = (v >> 16) & 0xFF, g = (v >> 8) & 0xFF, b = v & 0xFF;
  return (uint16_t)(((r & 0xF8) << 8) | ((g & 0xFC) << 3) | (b >> 3));
}

uint16_t defaultAccent(const char *sym) {
  static const uint16_t pal[] = { 0x04BF, 0x3E9C, 0xBA7F, 0xFB58, 0xFEA6, 0xFCC2 };
  uint32_t h = 2166136261u;
  for (const char *p = sym; p && *p; p++) h = (h ^ (uint8_t)*p) * 16777619u;
  return pal[h % (sizeof(pal) / sizeof(pal[0]))];
}

static uint8_t parseStatus(const char *s) {
  if (!s) return ST_NONE;
  if (!strcmp(s, "LIVE"))    return ST_LIVE;
  if (!strcmp(s, "DELAYED")) return ST_DELAYED;
  if (!strcmp(s, "CLOSED"))  return ST_CLOSED;
  if (!strcmp(s, "PROXY"))   return ST_PROXY;
  if (!strcmp(s, "TEST"))    return ST_TEST;
  if (!strcmp(s, "REPLAY"))  return ST_REPLAY;
  return ST_NONE;
}

void storeInit(Store &st, Ticker *mem) {
  memset(&st, 0, sizeof(st));
  st.tick = mem;
}

int storeFind(const Store &st, const char *sym) {
  for (int i = 0; i < st.count; i++)
    if (strncmp(st.tick[i].sym, sym, sizeof(st.tick[i].sym)) == 0) return i;
  return -1;
}

static int findOrAdd(Store &st, const char *sym) {
  if (!sym || !*sym) return -1;
  int i = storeFind(st, sym);
  if (i >= 0) return i;
  if (st.count >= kMaxTick) return -1;
  Ticker &t = st.tick[st.count];
  memset(&t, 0, sizeof(t));
  strncpy(t.sym, sym, sizeof(t.sym) - 1);
  strncpy(t.name, sym, sizeof(t.name) - 1);
  t.accent = defaultAccent(sym);
  t.dec = 2;
  t.status = ST_NONE;
  return st.count++;
}

static void seriesAppend(Series &s, uint32_t t, float v) {
  if (s.n >= kMaxPts) {
    memmove(&s.t[0], &s.t[1], (kMaxPts - 1) * sizeof(s.t[0]));
    memmove(&s.v[0], &s.v[1], (kMaxPts - 1) * sizeof(s.v[0]));
    s.n = kMaxPts - 1;
  }
  s.t[s.n] = t;
  s.v[s.n] = v;
  s.n++;
}

// History point: append in time order; same time replaces; older is dropped.
static void seriesAddHist(Series &s, uint32_t t, float v) {
  if (s.n > 0) {
    uint32_t last = s.t[s.n - 1];
    if (t == last) { s.v[s.n - 1] = v; return; }
    if (t < last) return;
  }
  seriesAppend(s, t, v);
}

void seriesAddLive(Series &s, uint32_t t, float v, uint32_t step) {
  if (s.untimed) return;
  if (step == 0) step = 1;
  if (s.n > 0) {
    uint32_t last = s.t[s.n - 1];
    if (t < last) return;                       // out of order
    if (t < last + step) { s.v[s.n - 1] = v; return; }   // still in the last bucket
  }
  uint32_t b = t - (t % step);
  if (s.n > 0 && b <= s.t[s.n - 1]) b = s.t[s.n - 1] + step;   // unaligned history bucket
  seriesAppend(s, b, v);
}

// ---------------------------------------------------------------------------
// line parser
// ---------------------------------------------------------------------------
bool storeApplyLine(Store &st, char *line, uint32_t nowMs, bool allowReplay) {
  if (!line || line[0] != '>' || line[1] != '>') return false;
  char *p = line + 2;
  char *cmd = nextTok(p);
  if (!cmd) return false;

  if (!strcmp(cmd, "CLEAR")) {
    st.count = 0;
    st.rev++;
    return true;
  }
  if (!strcmp(cmd, "NOW")) {
    uint32_t e; char *tz = nullptr;
    if (!parseU32(nextTok(p), e)) return false;
    tz = nextTok(p);
    st.epochAtSync = e;
    st.msAtSync = nowMs;
    st.tzOff = tz ? (int32_t)strtol(tz, nullptr, 10) : 0;
    st.haveClock = 1;
    st.rev++;
    return true;
  }
  if (!strcmp(cmd, "META")) {
    char *sym = nextTok(p), *col = nextTok(p), *dec = nextTok(p), *sts = nextTok(p);
    if (!sym || !col || !dec || !sts) return false;
    uint8_t status = parseStatus(sts);
    if (status == ST_REPLAY && !allowReplay) return false;   // never on a live watch
    int i = findOrAdd(st, sym);
    if (i < 0) return false;
    Ticker &t = st.tick[i];
    t.accent = parseHexColor(col);
    int d = atoi(dec);
    t.dec = (uint8_t)(d < 0 ? 0 : d > 6 ? 6 : d);
    t.status = status;
    while (*p == ' ' || *p == '\t') p++;
    size_t n = strcspn(p, "\r\n");
    if (n > 0) {
      if (n > sizeof(t.name) - 1) n = sizeof(t.name) - 1;
      memcpy(t.name, p, n);
      t.name[n] = '\0';
    }
    st.rev++;
    return true;
  }
  if (!strcmp(cmd, "HIST")) {
    char *sym = nextTok(p), *rs = nextTok(p), *mode = nextTok(p);
    uint32_t t0, step, n;
    if (!sym || !rs || !mode) return false;
    if (!parseU32(nextTok(p), t0) || !parseU32(nextTok(p), step) || !parseU32(nextTok(p), n))
      return false;
    int res = atoi(rs);
    if (res < 0 || res >= kNumRes) return false;
    int i = findOrAdd(st, sym);
    if (i < 0) return false;
    Ticker &t = st.tick[i];
    Series &s = t.s[res];
    if (mode[0] == 'R') { s.n = 0; s.untimed = 0; }
    else if (s.untimed) { s.n = 0; s.untimed = 0; }
    uint32_t lastT = 0; float lastV = 0; bool any = false;
    for (uint32_t k = 0; k < n; k++) {
      float v;
      if (!parseF(nextTok(p), v)) break;
      uint32_t tt = t0 + k * step;
      seriesAddHist(s, tt, v);
      lastT = tt; lastV = v; any = true;
    }
    if (any && (lastT >= t.priceT || t.priceT == 0)) { t.price = lastV; t.priceT = lastT; }
    st.rev++;
    return true;
  }
  if (!strcmp(cmd, "PT")) {
    char *sym = nextTok(p);
    uint32_t e; float v;
    if (!sym || !parseU32(nextTok(p), e) || !parseF(nextTok(p), v)) return false;
    int i = findOrAdd(st, sym);
    if (i < 0) return false;
    Ticker &t = st.tick[i];
    if (e < t.lastPtT) return true;             // stale duplicate
    if (e >= t.priceT) { t.price = v; t.priceT = e; }
    t.lastPtT = e;
    t.lastPtMs = nowMs;
    for (int r = 0; r < kNumRes; r++) seriesAddLive(t.s[r], e, v, kRes[r].step);
    st.rev++;
    return true;
  }
  if (!strcmp(cmd, "VIEW")) {
    char *sym = nextTok(p), *rs = nextTok(p);
    if (!sym) return false;
    int16_t idx;
    if (!strcmp(sym, "+")) idx = -1;
    else if (!strcmp(sym, "-")) idx = -2;
    else { idx = (int16_t)storeFind(st, sym); if (idx < 0) return false; }
    st.nav.tick = idx;
    st.nav.res = -1;
    if (rs) { int r = atoi(rs); if (r >= 0 && r < kNumRes) st.nav.res = (int8_t)r; }
    st.nav.pending |= 1;
    st.rev++;
    return true;
  }
  if (!strcmp(cmd, "AUTO")) {
    uint32_t s;
    if (!parseU32(nextTok(p), s)) return false;
    st.nav.autoSecs = (uint16_t)(s > 3600 ? 3600 : s);
    st.nav.pending |= 2;
    st.rev++;
    return true;
  }
  if (!strcmp(cmd, "TICK")) {                    // legacy v1 frame
    char *sym = nextTok(p);
    float price, pct; uint32_t np;
    if (!sym || !parseF(nextTok(p), price) || !parseF(nextTok(p), pct) || !parseU32(nextTok(p), np))
      return false;
    int i = findOrAdd(st, sym);
    if (i < 0) return false;
    Ticker &t = st.tick[i];
    t.price = price;
    t.legacyPct = pct;
    t.hasLegacyPct = 1;
    Series &s = t.s[kNumRes - 1];
    s.n = 0;
    s.untimed = 1;
    for (uint32_t k = 0; k < np && k < (uint32_t)kMaxPts; k++) {
      float v;
      if (!parseF(nextTok(p), v)) break;
      s.t[s.n] = 0;
      s.v[s.n] = v;
      s.n++;
    }
    st.rev++;
    return true;
  }
  return false;
}

double storeNow(const Store &st, uint32_t nowMs) {
  if (!st.haveClock) return 0;
  return (double)st.epochAtSync + (double)(uint32_t)(nowMs - st.msAtSync) / 1000.0;
}

// ---------------------------------------------------------------------------
// window maths
// ---------------------------------------------------------------------------
double windowEnd(const Ticker &t, int res, const Store &st, uint32_t nowMs, bool *live) {
  const Series &s = t.s[res];
  double now = storeNow(st, nowMs);
  bool feeding = (t.status == ST_LIVE || t.status == ST_PROXY || t.status == ST_TEST ||
                  t.status == ST_REPLAY) &&
                 t.lastPtT != 0 && st.haveClock && now - (double)t.lastPtT < 30.0;
  if (live) *live = feeding;
  if (feeding) return now;
  if (s.n > 0 && !s.untimed) return (double)s.t[s.n - 1];
  return now;
}

bool computeWindow(const Series &s, int res, double endT, Window &w) {
  memset(&w, 0, sizeof(w));
  if (res < 0 || res >= kNumRes || s.n == 0) return false;
  if (s.untimed) {
    w.i0 = 0; w.i1 = s.n - 1; w.n = s.n; w.compressed = 1;
    w.lo = w.hi = s.v[0];
    for (int i = 0; i < s.n; i++) { if (s.v[i] < w.lo) w.lo = s.v[i]; if (s.v[i] > w.hi) w.hi = s.v[i]; }
    w.first = s.v[0]; w.last = s.v[s.n - 1];
    return true;
  }
  w.tEnd = endT;
  w.tStart = endT - (double)kRes[res].span;
  int k = 0;
  while (k < s.n && (double)s.t[k] < w.tStart) k++;
  int i1 = s.n - 1;
  while (i1 >= 0 && (double)s.t[i1] > endT + 0.5) i1--;
  if (k >= s.n || i1 < k) return false;          // nothing inside the window
  int m = i1 - k + 1;
  w.lo = w.hi = s.v[k];
  uint32_t dmin = 0xFFFFFFFFu;
  for (int i = k; i <= i1; i++) {
    if (s.v[i] < w.lo) w.lo = s.v[i];
    if (s.v[i] > w.hi) w.hi = s.v[i];
    if (i > k) { uint32_t d = s.t[i] - s.t[i - 1]; if (d > 0 && d < dmin) dmin = d; }
  }
  w.first = s.v[k];
  w.last = s.v[i1];
  bool gaps = false;
  if (m >= 2) {
    for (int i = k + 1; i <= i1; i++) if (s.t[i] - s.t[i - 1] > 3 * dmin) { gaps = true; break; }
  }
  double coverage = m >= 2 ? (double)(s.t[i1] - s.t[k]) / (double)kRes[res].span : 0.0;
  w.compressed = (res >= 2 && m >= 2 && (gaps || coverage < 0.8)) ? 1 : 0;
  w.i0 = (w.compressed || k == 0) ? k : k - 1;   // one point left of the edge for continuity
  w.i1 = i1;
  w.n = w.i1 - w.i0 + 1;
  return true;
}

float pointX(const Series &s, const Window &w, int i, float plotW) {
  if (w.compressed) {
    if (w.n <= 1) return plotW - 1;
    return (float)(i - w.i0) * (plotW - 1) / (float)(w.n - 1);
  }
  double span = w.tEnd - w.tStart;
  return (float)(((double)s.t[i] - w.tStart) / span * (double)(plotW - 1));
}

// days since 1970-01-01 -> y/m/d (H. Hinnant's civil_from_days)
static void civil(int32_t z, int &y, unsigned &m, unsigned &d) {
  z += 719468;
  int32_t era = (z >= 0 ? z : z - 146096) / 146097;
  unsigned doe = (unsigned)(z - era * 146097);
  unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
  y = (int)yoe + era * 400;
  unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
  unsigned mp = (5 * doy + 2) / 153;
  d = doy - (153 * mp + 2) / 5 + 1;
  m = mp < 10 ? mp + 3 : mp - 9;
  y += (m <= 2);
}

float axisMinGap(int res) {
  if (res < 0 || res >= kNumRes) return 46.f;
  switch (kRes[res].fmt) {           // label width (6 px/char) + 6 px air
    case LF_HMS: return 54.f;
    case LF_HM:  return 36.f;
    case LF_DOW: return 24.f;
    default:     return 42.f;
  }
}

void formatTime(uint32_t e, uint8_t fmt, char *out, size_t cap) {
  static const char *dow[] = { "Thu", "Fri", "Sat", "Sun", "Mon", "Tue", "Wed" };
  static const char *mon[] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun",
                               "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
  uint32_t days = e / 86400, sod = e % 86400;
  unsigned hh = sod / 3600, mm = (sod / 60) % 60, ss = sod % 60;
  switch (fmt) {
    case LF_HMS: snprintf(out, cap, "%02u:%02u:%02u", hh, mm, ss); break;
    case LF_HM:  snprintf(out, cap, "%02u:%02u", hh, mm); break;
    case LF_DOW: snprintf(out, cap, "%s", dow[days % 7]); break;
    default: {
      int y; unsigned m, d;
      civil((int32_t)days, y, m, d);
      snprintf(out, cap, "%u %s", d, mon[(m - 1) % 12]);
    }
  }
}

// Label bucket of a local time: weekly ticks are Monday-aligned.
static int64_t labelBucket(int64_t tLocal, uint32_t tick) {
  if (tick == 604800) return (tLocal + 3 * 86400) / 604800;   // 1970-01-05 was a Monday
  return tLocal / (int64_t)tick;
}

int axisLabels(const Series &s, const Window &w, int res, int32_t tzOff, float plotW,
               AxisLabel *out, int maxOut, float minGapPx) {
  if (w.n <= 0 || s.untimed || res < 0 || res >= kNumRes) return 0;
  const ResInfo &R = kRes[res];
  int cnt = 0;
  float lastX = -1e9f;
  if (!w.compressed) {
    int64_t startL = (int64_t)ceil(w.tStart) + tzOff;
    int64_t b = labelBucket(startL, R.tick);
    for (int guard = 0; guard < 64 && cnt < maxOut; guard++, b++) {
      int64_t tl = (R.tick == 604800) ? b * 604800 - 3 * 86400 : b * (int64_t)R.tick;
      if (tl < startL) continue;
      double tUtc = (double)(tl - tzOff);
      if (tUtc > w.tEnd) break;
      float x = (float)((tUtc - w.tStart) / (w.tEnd - w.tStart) * (double)(plotW - 1));
      if (x - lastX < minGapPx) continue;
      out[cnt].x = x;
      formatTime((uint32_t)tl, R.fmt, out[cnt].text, sizeof(out[cnt].text));
      lastX = x;
      cnt++;
    }
    return cnt;
  }
  int64_t prev = labelBucket((int64_t)s.t[w.i0] + tzOff, R.tick);
  for (int i = w.i0 + 1; i <= w.i1 && cnt < maxOut; i++) {
    int64_t tl = (int64_t)s.t[i] + tzOff;
    int64_t b = labelBucket(tl, R.tick);
    if (b == prev) continue;
    prev = b;
    float x = pointX(s, w, i, plotW);
    if (x - lastX < minGapPx) continue;
    out[cnt].x = x;
    formatTime((uint32_t)tl, R.fmt, out[cnt].text, sizeof(out[cnt].text));
    lastX = x;
    cnt++;
  }
  return cnt;
}

void formatPrice(float v, int dec, char sep, char *out, size_t cap) {
  char tmp[32];
  if (dec < 0) dec = 0;
  if (dec > 6) dec = 6;
  snprintf(tmp, sizeof(tmp), "%.*f", dec, (double)v);
  if (!sep) { snprintf(out, cap, "%s", tmp); return; }
  const char *s = tmp;
  char buf[40];
  size_t o = 0;
  if (*s == '-') buf[o++] = *s++;
  const char *dot = strchr(s, '.');
  size_t intLen = dot ? (size_t)(dot - s) : strlen(s);
  for (size_t i = 0; i < intLen && o < sizeof(buf) - 2; i++) {
    buf[o++] = s[i];
    size_t left = intLen - 1 - i;
    if (left > 0 && left % 3 == 0) buf[o++] = sep;
  }
  if (dot) for (const char *q = dot; *q && o < sizeof(buf) - 1; q++) buf[o++] = *q;
  buf[o] = '\0';
  snprintf(out, cap, "%s", buf);
}

}  // namespace stk

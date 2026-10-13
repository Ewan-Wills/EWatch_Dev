// stocks_store — the Stocks app's data model and serial protocol parser.
//
// Pure C++ (no Arduino / FreeRTOS): the watch view locks it with its own
// mutex, and companions/stocks/test compiles this same file on the Mac to
// check the protocol against the Python companion's encoder.
//
// Protocol (PC -> watch), newline-terminated ASCII, one frame per line, every
// line starts with ">>" (anything else is ignored). Keep lines < 320 chars so
// they also fit the OS console's line buffer (the guarded test/fixture path).
//
//   >>NOW <epoch_s> <tz_offset_s>
//       Clock sync. The watch keeps epoch + elapsed millis; tz offset is only
//       used to print local times on the time axis.
//   >>META <SYM> <RRGGBB> <decimals> <status> <name ...>
//       Ticker identity. status = LIVE | DELAYED | CLOSED | PROXY | TEST | REPLAY.
//       REPLAY (a recorded capture of real prices played back) is only accepted
//       when the caller passes allowReplay (simulator builds, console path);
//       otherwise the whole META line is rejected, so a live watch never shows it.
//       name is the rest of the line (spaces allowed, max 19 chars kept).
//   >>HIST <SYM> <res> <R|A> <t0> <step_s> <n> <v0> ... <v(n-1)>
//       History for one zoom level: point i is at t0 + i*step. R replaces the
//       series, A appends (several chunks per series; a new chunk may start
//       after a gap, e.g. overnight). Out-of-order points are dropped.
//   >>PT <SYM> <epoch_s> <price>
//       One live price. Updates the headline price and is bucketed into every
//       zoom level (same bucket: close updated; new bucket: point appended).
//   >>VIEW <SYM|+|-> [res]
//       Show that ticker (or next / previous) and optionally zoom level res
//       (companion-driven demo; touch keeps working).
//   >>AUTO <secs>
//       Auto-cycle tickers every secs seconds (0 = off).
//   >>TICK <SYM> <price> <changePct> <n> <p0> ... (legacy v1, still accepted)
//   >>CLEAR
//
// Zoom levels (res): 0=1M 1=5M 2=1H 3=1D 4=1W 5=1MO, see kRes.
#pragma once
#include <stdint.h>
#include <stddef.h>

namespace stk {

constexpr int kMaxTick = 12;     // distinct symbols held
constexpr int kMaxPts  = 180;    // points per zoom level per symbol
constexpr int kNumRes  = 6;

enum Status : uint8_t { ST_NONE = 0, ST_LIVE, ST_DELAYED, ST_CLOSED, ST_PROXY, ST_TEST, ST_REPLAY };

struct ResInfo {
  const char *label;   // chip text
  uint32_t span;       // window length, seconds
  uint32_t step;       // nominal bucket, seconds (live points are bucketed by this)
  uint32_t tick;       // time-axis label interval, seconds
  uint8_t  fmt;        // label format, see LabelFmt
};
enum LabelFmt : uint8_t { LF_HMS = 0, LF_HM, LF_DOW, LF_DMON };
extern const ResInfo kRes[kNumRes];

struct Series {
  uint16_t n;
  uint8_t  untimed;          // legacy >>TICK sparkline: no timestamps
  uint32_t t[kMaxPts];       // epoch seconds (bucket start), ascending
  float    v[kMaxPts];
};

struct Ticker {
  char     sym[12];
  char     name[20];
  uint16_t accent;           // RGB565
  uint8_t  dec;              // decimals to print
  uint8_t  status;           // Status
  float    price;            // latest price (newest of PT / HIST points / TICK)
  uint32_t priceT;           // epoch of `price` (a daily bar never overrides a newer close)
  float    legacyPct;        // TICK changePct (v1 senders only)
  uint8_t  hasLegacyPct;
  uint32_t lastPtT;          // epoch of the latest >>PT (0 = none yet)
  uint32_t lastPtMs;         // local millis when it arrived
  Series   s[kNumRes];
};

struct NavReq {               // companion-driven navigation (>>VIEW / >>AUTO)
  uint8_t  pending;           // bit0 = view, bit1 = auto
  int16_t  tick;              // index, or -1 = next, -2 = previous
  int8_t   res;               // -1 = keep
  uint16_t autoSecs;
};

struct Store {
  Ticker  *tick;              // array of kMaxTick (caller allocates; PSRAM on the watch)
  int      count;
  // clock
  uint8_t  haveClock;
  uint32_t epochAtSync;
  uint32_t msAtSync;
  int32_t  tzOff;
  // bookkeeping
  uint32_t rev;               // bumped on every change
  NavReq   nav;
};

void  storeInit(Store &st, Ticker *mem);
// Apply one line (modified in place). nowMs = local millis. Returns true if the
// line was a recognised frame.
bool  storeApplyLine(Store &st, char *line, uint32_t nowMs, bool allowReplay = false);
int   storeFind(const Store &st, const char *sym);
// Epoch seconds now (fractional), from the last >>NOW. 0 if no clock yet.
double storeNow(const Store &st, uint32_t nowMs);
// Bucket a live point into a series with step `step` (exposed for tests).
void  seriesAddLive(Series &s, uint32_t t, float v, uint32_t step);
uint16_t parseHexColor(const char *s);   // "RRGGBB" -> RGB565
uint16_t defaultAccent(const char *sym); // palette pick for v1 tickers

// ---- window maths (renderer + tests) ----
struct Window {
  double   tStart, tEnd;     // epoch seconds
  int      i0, i1;           // visible point range [i0, i1] (i0 may be one before tStart)
  int      n;                // i1 - i0 + 1 (0 = nothing to draw)
  float    lo, hi;           // min/max of visible points (inside the window)
  float    first, last;      // first point inside the window, last point
  uint8_t  compressed;       // x by index (gaps / sparse coverage) instead of time
};
// endT: right edge of the window (epoch seconds).
bool  computeWindow(const Series &s, int res, double endT, Window &w);
// Right edge for a ticker: now for a ticker that is being fed live, else the
// time just after its last point.
double windowEnd(const Ticker &t, int res, const Store &st, uint32_t nowMs, bool *live);
// x of point i (0..plotW-1 range as float).
float pointX(const Series &s, const Window &w, int i, float plotW);

// Time-axis labels.
struct AxisLabel { float x; char text[10]; };
// Fills up to maxOut labels; returns the count. minGapPx thins overlapping ones.
int   axisLabels(const Series &s, const Window &w, int res, int32_t tzOff, float plotW,
                 AxisLabel *out, int maxOut, float minGapPx);
void  formatTime(uint32_t epochLocal, uint8_t fmt, char *out, size_t cap);
float axisMinGap(int res);   // px between labels so they never touch

// Price text with thousands separators ("83,356.88"); sep = 0 for none.
void  formatPrice(float v, int dec, char sep, char *out, size_t cap);

}  // namespace stk

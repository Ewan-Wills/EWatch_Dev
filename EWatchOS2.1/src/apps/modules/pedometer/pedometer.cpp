// Pedometer service: background step counting, daily totals in NVS, midnight
// rollover, goal haptic. See pedometer.h for who calls what, and NOTES.md for
// the sleep behaviour and its battery cost.
#include "pedometer.h"
#include <Preferences.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include "model.h"
#include "controller.h"
#include "haptic.h"
#include "ewlog.h"
#include "step_detector.h"

static const uint32_t kDrainMs     = 480;      // FIFO holds 640 ms at 50 Hz
static const uint32_t kSaveEveryMs = 300000;   // persist a changed count every 5 min
static const uint32_t kHoldDeepMs  = 120000;   // steps this recent keep deep sleep away
static const uint32_t kRtcEveryMs  = 30000;    // screen-off: check the date this often
static const uint16_t kGoalBuzzMs  = 350;

// Everything below is shared between the I/O task (awake feed + service) and
// the render task (UI snapshot; in screen-off also the FIFO drains, while the
// I/O task is parked). Short critical sections only: no I2C or NVS inside.
static portMUX_TYPE sMux = portMUX_INITIALIZER_UNLOCKED;
static sd_state_t sDet;
static sd_hist_t  sHist;                       // last 32 drained FIFO samples
static uint32_t   sToday = 0, sGoal = 8000;
static uint32_t   sHistDays[PEDO_DAYS + 1];    // [1] = yesterday .. [7]
static uint32_t   sDay = 0;                    // YYYYMMDD of sToday
static uint8_t    sWeekday = 0;
static bool       sGoalBuzzed = false;         // today's goal buzz already done
static bool       sGoalBuzzPending = false;
static bool       sBg = true;                  // count with the screen off
static uint32_t   sVersion = 1;
static uint32_t   sLastStepMs = 0;
static bool       sDirty = false;
static uint32_t   sLastSaveMs = 0;
static bool       sLastWalking = false;
// FIFO path
static bool       sFreshOff = true;            // next drain starts a new screen-off session
static uint32_t   sFifoT = 0;                  // sample clock for FIFO samples (20 ms each)
static uint32_t   sLastDrainMs = 0;
static uint32_t   sLastRtcMs = 0;
static uint32_t   sDrains = 0, sDrainSamples = 0;

// ---------------------------------------------------------------- helpers
static int32_t daysFromCivil(int y, unsigned m, unsigned d) {
  y -= m <= 2;
  const int32_t era = (y >= 0 ? y : y - 399) / 400;
  const unsigned yoe = (unsigned)(y - era * 400);
  const unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
  const unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
  return era * 146097 + (int32_t)doe - 719468;
}
static int32_t keyDays(uint32_t key) {
  return daysFromCivil((int)(key / 10000), (key / 100) % 100, key % 100);
}

// Caller holds sMux.
static void addStepsLocked(uint32_t n) {
  sToday += n;
  sLastStepMs = millis();
  sDirty = true;
  sVersion++;
  if (!sGoalBuzzed && sGoal && sToday >= sGoal) {
    sGoalBuzzed = true;
    sGoalBuzzPending = true;
  }
}

static void noteWalkingLocked() {
  bool w = sDet.walking != 0;
  if (w != sLastWalking) { sLastWalking = w; sVersion++; }
}

// ---------------------------------------------------------------- NVS
static void saveNow() {
  uint32_t today, goal, day, hist[PEDO_DAYS + 1];
  bool buzzed, bg;
  portENTER_CRITICAL(&sMux);
  today = sToday; goal = sGoal; day = sDay; buzzed = sGoalBuzzed; bg = sBg;
  memcpy(hist, sHistDays, sizeof hist);
  sDirty = false;
  portEXIT_CRITICAL(&sMux);
  Preferences p;
  if (!p.begin("pedo", false)) return;
  p.putUInt("day", day);
  p.putUInt("today", today);
  p.putUInt("goal", goal);
  p.putUInt("gday", buzzed ? day : 0);
  p.putUChar("bg", bg ? 1 : 0);
  char k[4] = "h1";
  for (int i = 1; i <= PEDO_DAYS; i++) { k[1] = (char)('0' + i); p.putUInt(k, hist[i]); }
  p.end();
  sLastSaveMs = millis();
}

static void loadNow() {
  Preferences p;
  uint32_t day = 0, today = 0, goal = 8000, gday = 0, hist[PEDO_DAYS + 1] = {0};
  bool bg = true;
  if (p.begin("pedo", true)) {
    day   = p.getUInt("day", 0);
    today = p.getUInt("today", 0);
    goal  = p.getUInt("goal", 8000);
    gday  = p.getUInt("gday", 0);
    bg    = p.getUChar("bg", 1) != 0;
    char k[4] = "h1";
    for (int i = 1; i <= PEDO_DAYS; i++) { k[1] = (char)('0' + i); hist[i] = p.getUInt(k, 0); }
    p.end();
  }
  if (goal < 500 || goal > 100000) goal = 8000;
  portENTER_CRITICAL(&sMux);
  sDay = day; sToday = today; sGoal = goal; sBg = bg;
  sGoalBuzzed = day != 0 && gday == day;
  sGoalBuzzPending = false;
  memcpy(sHistDays, hist, sizeof hist);
  sVersion++;
  portEXIT_CRITICAL(&sMux);
}

void pedoBegin() {
  sd_init(&sDet);
  sd_hist_clear(&sHist);
  loadNow();
  EWLOGI("PEDO", "boot today=%lu day=%lu goal=%lu bg=%d", (unsigned long)sToday,
         (unsigned long)sDay, (unsigned long)sGoal, sBg ? 1 : 0);
}

void pedoSave() { saveNow(); }

// ---------------------------------------------------------------- the day
// key = YYYYMMDD from the RTC (local time). Returns true if the day changed.
static bool checkDay(uint32_t key, uint8_t wd) {
  if (key < 20000101u) return false;              // RTC not set / garbage
  bool rolled = false;
  uint32_t prevDay = 0, prevSteps = 0;
  portENTER_CRITICAL(&sMux);
  sWeekday = wd;
  if (sDay == 0) {
    sDay = key; sVersion++; sDirty = true;
  } else if (key != sDay) {
    int32_t diff = keyDays(key) - keyDays(sDay);
    prevDay = sDay; prevSteps = sToday;
    if (diff > 0) {
      // Shift the week: yesterday = the finished day, empty days in between.
      uint32_t old[PEDO_DAYS + 1];
      memcpy(old, sHistDays, sizeof old);
      old[0] = sToday;
      for (int i = 1; i <= PEDO_DAYS; i++) {
        int src = i - diff;                       // index in old[] (0 = old today)
        sHistDays[i] = (src >= 0 && src <= PEDO_DAYS) ? old[src] : 0;
      }
      sToday = 0;
      sGoalBuzzed = false;
      sGoalBuzzPending = false;
    }
    // diff < 0: the clock was set back. Keep the counts, just follow the date.
    sDay = key;
    sVersion++;
    rolled = true;
  }
  portEXIT_CRITICAL(&sMux);
  if (rolled) {
    saveNow();
    EWLOGI("PEDO", "day=%lu prev_day=%lu prev_steps=%lu", (unsigned long)key,
           (unsigned long)prevDay, (unsigned long)prevSteps);
  }
  return rolled;
}

static void goalBuzzIfDue(bool waitForIt) {
  bool due;
  portENTER_CRITICAL(&sMux);
  due = sGoalBuzzPending; sGoalBuzzPending = false;
  portEXIT_CRITICAL(&sMux);
  if (!due) return;
  hapticBuzz(230, kGoalBuzzMs);
  saveNow();                                       // remember it fired (no repeat after reboot)
  EWLOGI("PEDO", "goal=%lu reached", (unsigned long)sGoal);
  // Screen-off: let the haptic task finish before the loop light-sleeps again.
  if (waitForIt) vTaskDelay(pdMS_TO_TICKS(kGoalBuzzMs + 40));
}

// ---------------------------------------------------------------- awake path
void pedoFeed(bool ok, int16_t ax, int16_t ay, int16_t az) {
  if (!ok) return;
  uint32_t t = millis();
  portENTER_CRITICAL(&sMux);
  sFreshOff = true;                               // the next screen-off starts clean
  int n = sd_feed(&sDet, ax, ay, az, t);
  if (n > 0) addStepsLocked((uint32_t)n);
  noteWalkingLocked();
  portEXIT_CRITICAL(&sMux);
}

void pedoService() {
  bool rtcOk; uint16_t y; uint8_t mo, d, wd;
  { ModelLock lk; rtcOk = model.rtcOk; y = model.year; mo = model.month; d = model.day; wd = model.weekday; }
  if (rtcOk) checkDay((uint32_t)y * 10000u + mo * 100u + d, wd);
  goalBuzzIfDue(false);
  if (sDirty && millis() - sLastSaveMs > kSaveEveryMs) saveNow();
}

// ---------------------------------------------------------------- screen-off path
bool pedoSleepCounting() { return sBg; }

uint32_t pedoMsUntilDrain() {
  uint32_t since = millis() - sLastDrainMs;
  return since >= kDrainMs ? 1 : kDrainMs - since;
}

// Feed FIFO samples (oldest first) on a 20 ms sample clock. Caller holds sMux.
static void feedFifoLocked(int16_t (*buf)[3], int n, uint32_t now) {
  if (n <= 0) return;
  if (sFreshOff) {                                // first drain of this screen-off
    sFreshOff = false;
    sd_hist_clear(&sHist);
    sFifoT = now - (uint32_t)n * 20u;
  }
  uint32_t ts[32];
  if (n > 32) n = 32;
  sd_fifo_times(&sFifoT, now, n, ts);             // real-time stamps, never backwards
  for (int i = 0; i < n; i++) {
    int k = sd_feed(&sDet, buf[i][0], buf[i][1], buf[i][2], ts[i]);
    if (k > 0) addStepsLocked((uint32_t)k);
    sd_hist_push(&sHist, buf[i]);
  }
  noteWalkingLocked();
}

void pedoDrainFifo() {
  int16_t buf[32][3];
  int n = mmaFifoRead(buf, 32);
  uint32_t now = millis();
  portENTER_CRITICAL(&sMux);
  feedFifoLocked(buf, n, now);
  portEXIT_CRITICAL(&sMux);
  sDrains++; sDrainSamples += (uint32_t)n;
  sLastDrainMs = now;

  // The model's clock isn't updated while the I/O task is parked: read the
  // RTC ourselves now and then, so midnight still rolls over in the dark.
  if (now - sLastRtcMs > kRtcEveryMs) {
    sLastRtcMs = now;
    uint8_t h, m, s, wd, dy, mo; uint16_t yr;
    if (readRTC(h, m, s, wd, dy, mo, yr)) checkDay((uint32_t)yr * 10000u + mo * 100u + dy, wd);
  }
  goalBuzzIfDue(true);
  if (sDirty && now - sLastSaveMs > kSaveEveryMs) saveNow();
}

int pedoFifoMerge(int16_t (*pre)[3], int n) {
  uint32_t now = millis();
  portENTER_CRITICAL(&sMux);
  feedFifoLocked(pre, n, now);                    // count them, and keep them as history
  int m = sd_hist_merge(&sHist, pre, 0, 32);      // pre = the last <= 32 samples, oldest first
  portEXIT_CRITICAL(&sMux);
  sLastDrainMs = now;
  return m;
}

bool pedoHoldsOffDeepSleep() {
  return sBg && sLastStepMs != 0 && millis() - sLastStepMs < kHoldDeepMs;
}

// ---------------------------------------------------------------- UI
void pedoGetSnap(PedoSnap *o) {
  portENTER_CRITICAL(&sMux);
  o->today = sToday; o->goal = sGoal; o->dayKey = sDay; o->weekday = sWeekday;
  memcpy(o->hist, sHistDays, sizeof o->hist);
  o->hist[0] = sToday;
  o->walking = sDet.walking != 0;
  o->sleepCounting = sBg;
  o->goalHit = sGoalBuzzed;
  portEXIT_CRITICAL(&sMux);
}

uint32_t pedoVersion() {
  portENTER_CRITICAL(&sMux);
  uint32_t v = sVersion;
  portEXIT_CRITICAL(&sMux);
  return v;
}

void pedoSetGoal(uint32_t goal) {
  if (goal < 500) goal = 500;
  if (goal > 50000) goal = 50000;
  portENTER_CRITICAL(&sMux);
  sGoal = goal;
  // Raising the goal above today's count arms the buzz again; reaching a
  // lowered goal buzzes on the next step.
  if (sToday < sGoal) sGoalBuzzed = false;
  sVersion++;
  portEXIT_CRITICAL(&sMux);
  saveNow();
}

void pedoSetSleepCounting(bool on) {
  portENTER_CRITICAL(&sMux);
  sBg = on; sVersion++;
  portEXIT_CRITICAL(&sMux);
  saveNow();
}

// ---------------------------------------------------------------- console
static void printStatus() {
  PedoSnap s; pedoGetSnap(&s);
  sd_state_t d;
  portENTER_CRITICAL(&sMux);
  d = sDet;
  portEXIT_CRITICAL(&sMux);
  Serial.printf("PEDO today=%lu goal=%lu day=%lu walking=%d det_steps=%lu peaks=%lu walks=%lu "
                "fast=%lu rhythm=%lu filled=%lu drains=%lu fifo=%lu bg=%d goal_hit=%d\n",
                (unsigned long)s.today, (unsigned long)s.goal, (unsigned long)s.dayKey, s.walking ? 1 : 0,
                (unsigned long)d.steps, (unsigned long)d.peaks, (unsigned long)d.walks,
                (unsigned long)d.rejFast, (unsigned long)d.rejRhythm, (unsigned long)d.filled,
                (unsigned long)sDrains, (unsigned long)sDrainSamples, s.sleepCounting ? 1 : 0, s.goalHit ? 1 : 0);
  Serial.printf("PEDO hist");
  for (int i = 0; i <= PEDO_DAYS; i++) Serial.printf(" %lu", (unsigned long)s.hist[i]);
  Serial.printf("\n");
}

bool pedoConsole(const char *line) {
  if (strncmp(line, "pedo", 4) != 0 || (line[4] != 0 && line[4] != ' ')) return false;
  const char *a = line[4] ? line + 5 : "";
  if (!strcmp(a, "reset")) {                       // zero today (the 200-step walk test)
    portENTER_CRITICAL(&sMux);
    sToday = 0; sGoalBuzzed = false; sGoalBuzzPending = false; sVersion++;
    sd_init(&sDet);                                // and start the detector from scratch
    portEXIT_CRITICAL(&sMux);
    saveNow();
  } else if (!strncmp(a, "add ", 4)) {             // test hook: credit N steps
    long n = atol(a + 4);
    if (n > 0) {
      portENTER_CRITICAL(&sMux);
      addStepsLocked((uint32_t)n);
      portEXIT_CRITICAL(&sMux);
    }
  } else if (!strncmp(a, "goal ", 5)) {
    pedoSetGoal((uint32_t)atol(a + 5));
  } else if (!strncmp(a, "bg ", 3)) {
    pedoSetSleepCounting(atoi(a + 3) != 0);
  } else if (!strcmp(a, "save")) {
    saveNow();
  } else if (!strcmp(a, "reload")) {               // test hook: NVS round trip
    loadNow();
  } else if (a[0]) {
    Serial.println("usage: pedo [reset|add N|goal N|bg 0|1|save|reload]");
    return true;
  }
  printStatus();
  return true;
}

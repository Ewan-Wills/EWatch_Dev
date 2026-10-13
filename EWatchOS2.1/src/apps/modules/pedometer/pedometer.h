// Pedometer service: runs the step detector on the accelerometer stream in
// the background (not only while the Steps app is open), keeps today's count
// and the previous 7 days in NVS, resets at local midnight (RTC), and buzzes
// once when the daily goal is reached.
//
// Where the samples come from (see NOTES.md, "Sleep behaviour"):
//   awake       the I/O task's 50 Hz accel read  -> pedoFeed()
//   screen-off  the I/O task is suspended; the MMA8451 FIFO (32 samples,
//               640 ms at 50 Hz) buffers the motion and power_mgr wakes every
//               ~480 ms to drain it -> pedoDrainFifo()
//   deep sleep  nothing runs: steps are NOT counted. While steps were seen in
//               the last 2 minutes, deep sleep is held off (pedoHoldsOffDeepSleep).
#pragma once
#include <Arduino.h>

#define PEDO_DAYS 7                 // previous days kept (h1 = yesterday .. h7)

struct PedoSnap {
  uint32_t today;                   // steps since local midnight
  uint32_t goal;
  uint32_t hist[PEDO_DAYS + 1];     // [0] = today, [1] = yesterday .. [7]
  uint32_t dayKey;                  // YYYYMMDD of "today" (0 = RTC never seen)
  uint8_t  weekday;                 // 0 = Sun .. 6 of today (RTC convention)
  bool     walking;                 // detector is in a confirmed walk
  bool     sleepCounting;           // count with the screen off (FIFO drains)
  bool     goalHit;                 // goal reached today (buzzed)
};

// Stride and energy estimates (no height/weight input on the watch).
#define PEDO_STRIDE_CM    74        // average adult walking step length
#define PEDO_KCAL_X1000   40        // 0.04 kcal per step (~70 kg adult)

void     pedoBegin();               // boot: load NVS (after Storage::load)

// ---- I/O task (owns the I2C bus while awake) ----
void     pedoFeed(bool ok, int16_t ax, int16_t ay, int16_t az);   // every cycle (~50 Hz)
void     pedoService();             // ~1 Hz: midnight, goal buzz, periodic save

// ---- power_mgr screen-off loop (render task owns the bus; I/O suspended) ----
bool     pedoSleepCounting();       // keep the FIFO armed + drain it while dark
uint32_t pedoMsUntilDrain();        // timer horizon so the FIFO never wraps
void     pedoDrainFifo();           // read the FIFO, feed the detector
// Raise check: it just read n FIFO samples into pre[] for its turn reference.
// Feed them to the detector too, and put the history earlier drains took
// back in front. Returns the new count (<= 32).
int      pedoFifoMerge(int16_t (*pre)[3], int n);
bool     pedoHoldsOffDeepSleep();   // steps in the last 2 min: stay in light sleep
void     pedoSave();                // persist now (deep sleep / power off)

// ---- UI ----
void     pedoGetSnap(PedoSnap *out);
uint32_t pedoVersion();             // changes whenever something shown changes
void     pedoSetGoal(uint32_t goal);
void     pedoSetSleepCounting(bool on);

// ---- console: `pedo [reset|add N|goal N|bg 0|1|save|reload]` ----
bool     pedoConsole(const char *line);

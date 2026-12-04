// Bench: haptic soak that runs unattended (works unplugged from USB too).
//   hap soak MIN       buzz every 1.5 s for MIN minutes (survives crash resets)
//   hap soaksleep MIN  side-button cycle: Sleep haptic, sleep, self-wake 1.5 s
//                      later (build with -DEW_FORCE_REAL_SLEEP=1 to get real
//                      light sleep on USB, i.e. battery behaviour)
//   hap soakstat       print counters      hap soakstop   stop
// Pass = crash_boots=0, jumps60s=0, uptime unbroken; `pwr stats` time_jumps=0.
// Haptics must be on (swipe-down menu) or the soak exercises nothing.
// State lives in RTC_NOINIT memory: kept across WDT/panic resets, lost on a
// full power-off (which is itself a result: plays stop counting).
#include <Arduino.h>
#include <esp_attr.h>
#include <esp_timer.h>
#include <esp_system.h>
#include "haptic.h"
#include "ewlog.h"
#include "haptic_roles.h"
#include "power_mgr.h"
void powerBenchWake(uint32_t ms);

struct Soak {
  uint32_t magic;
  uint32_t active;
  int64_t  endUs;          // esp_timer deadline (re-based on every boot)
  uint32_t remainMs;       // remaining soak time, decremented by the task
  uint32_t plays;
  uint32_t boots;          // boots while active
  uint32_t crashBoots;     // of which crash resets (WDT/panic/brownout)
  uint32_t lastReason;
  uint32_t gaps3s;         // task loop gaps > 3 s (freeze or timer jump)
  uint32_t jumps60s;       // gaps > 60 s (esp_timer leapt forward)
  uint32_t maxGapMs;
  uint32_t usbSeen;        // loops where USB SOF was present
  uint32_t loops;
  uint32_t sleepMode;      // 1: Sleep haptic + sleep request + bench self-wake each cycle
};
static RTC_NOINIT_ATTR Soak gS;
static const uint32_t kMagic = 0x534F414B;

static void soakTask(void *) {
  static const Haptic seq[] = { Haptic::Bump, Haptic::Thud, Haptic::Success, Haptic::Click };
  int64_t prev = esp_timer_get_time();
  uint32_t i = 0;
  if (gS.sleepMode) powerBenchWake(1500);
  while (gS.active && gS.remainMs > 0) {
    if (gS.sleepMode) {
      // Mimic the side button on the watch face: Sleep haptic, then sleep.
      // Bench self-wake brings it back after 1.5 s asleep.
      uint32_t w = 0;
      while (powerState() != PowerState::Active && w < 20000) { vTaskDelay(pdMS_TO_TICKS(50)); w += 50; }
      vTaskDelay(pdMS_TO_TICKS(700));
      haptic(HapticRole::Sleep);
      powerRequestSleep();
      gS.plays++;
      vTaskDelay(pdMS_TO_TICKS(1000));
      int64_t now = esp_timer_get_time();
      int64_t gapMs = (now - prev) / 1000; prev = now;
      if (gapMs > 25000) gS.gaps3s++;
      if (gapMs > 60000) gS.jumps60s++;
      if (gapMs > (int64_t)gS.maxGapMs && gapMs < 0x7FFFFFFF) gS.maxGapMs = (uint32_t)gapMs;
      gS.remainMs = gS.remainMs > (uint32_t)gapMs ? gS.remainMs - (uint32_t)gapMs : 0;
      gS.loops++;
      if (HWCDC::isPlugged()) gS.usbSeen++;
      continue;
    }
    vTaskDelay(pdMS_TO_TICKS(1500));
    int64_t now = esp_timer_get_time();
    int64_t gapMs = (now - prev) / 1000;
    prev = now;
    if (gapMs > 3000) gS.gaps3s++;
    if (gapMs > 60000) gS.jumps60s++;
    if (gapMs > (int64_t)gS.maxGapMs && gapMs < 0x7FFFFFFF) gS.maxGapMs = (uint32_t)gapMs;
    gS.remainMs = gS.remainMs > 1500 ? gS.remainMs - 1500 : 0;
    gS.loops++;
    if (HWCDC::isPlugged()) gS.usbSeen++;
    hapticPlay(seq[i++ & 3]);
    gS.plays++;
  }
  gS.active = 0;
  powerBenchWake(0);
  if (gS.sleepMode) powerSetSafeMode(true);   // stay awake so USB can read results
  EWLOGI("SOAK", "done");
  vTaskDelete(nullptr);
}

static void start() {
  xTaskCreatePinnedToCore(soakTask, "soak", 8192, nullptr, 1, nullptr, 0);
}

void soakPrint() {
  if (gS.magic != kMagic) { Serial.println("soak: none"); return; }
  Serial.printf("soak mode=%s active=%lu remain_s=%lu plays=%lu loops=%lu usb_loops=%lu boots=%lu crash_boots=%lu "
                "last_reason=%lu gaps3s=%lu jumps60s=%lu max_gap_ms=%lu\n",
                gS.sleepMode ? "sleep" : "awake", (unsigned long)gS.active, (unsigned long)(gS.remainMs / 1000), (unsigned long)gS.plays,
                (unsigned long)gS.loops, (unsigned long)gS.usbSeen, (unsigned long)gS.boots,
                (unsigned long)gS.crashBoots, (unsigned long)gS.lastReason, (unsigned long)gS.gaps3s,
                (unsigned long)gS.jumps60s, (unsigned long)gS.maxGapMs);
}

void soakStart(uint32_t minutes, bool sleepMode) {
  memset(&gS, 0, sizeof(gS));
  gS.sleepMode = sleepMode ? 1 : 0;
  gS.magic = kMagic;
  gS.remainMs = minutes * 60000u;
  gS.active = 1;
  start();
}

void soakStop() { if (gS.magic == kMagic) gS.active = 0; }

// Call once at boot (after tasks can be created).
void soakBoot() {
  if (gS.magic != kMagic) return;
  esp_reset_reason_t r = esp_reset_reason();
  if (r == ESP_RST_POWERON) { gS.magic = 0; return; }   // RTC_NOINIT not trustworthy
  if (!gS.active) return;
  gS.boots++;
  gS.lastReason = (uint32_t)r;
  if (r == ESP_RST_TASK_WDT || r == ESP_RST_INT_WDT || r == ESP_RST_WDT ||
      r == ESP_RST_PANIC || r == ESP_RST_BROWNOUT)
    gS.crashBoots++;
  start();
}

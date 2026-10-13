# pedometer: the Steps app

Software step counter for the MMA8451 (no hardware step counter on that chip).
Counts in the background on every screen, and with the screen off, not only
while the app is open. Today's count and the previous 7 days live in NVS and
roll over at local midnight (RTC).

Built 2026-10-13 on branch `feat/pedometer` (Claude Opus 5.5). Simulator- and
host-verified. **Real-wrist accuracy, screen-off counting on hardware and the
battery cost are UNVERIFIED** (list at the end).

Build: `EW_APPS=pedometer pio run -e ewatch_v20`. Launcher name **Steps**,
screen id `Pedometer` (just before `PowerOff`).

## Controls
| Where | Input | Does |
|---|---|---|
| any page | swipe up / swipe down | next / previous page (3 pages, dots on the right) |
| Today, Week | tap | next page |
| Goal | `- 500` / `+ 500` | daily goal (500 .. 50,000, default 8,000) |
| Goal | tap the "Count with screen off" card | screen-off counting on/off (default on) |
| any | side button, swipe right | back to the launcher |

Pages: **Today** (ring to the goal, turns green with "done"; big count; distance
and kcal cards; "walking" in the header while a walk is confirmed), **Last 7 days**
(bars, today rightmost, green = goal met, dashed goal line, total, average, best),
**Daily goal**. One haptic buzz (350 ms) when today's count reaches the goal; it
does not repeat after a reboot that day (NVS `gday`).

Estimates: stride 74 cm, 0.04 kcal per step (`PEDO_STRIDE_CM`, `PEDO_KCAL_X1000`
in pedometer.h). No height/weight input, so they're rough.

## Files
- `step_detector.c/.h`: the detector, pure C, integer only. The host test compiles this exact file.
- `pedometer.cpp/.h`: service (feed, 1 Hz service, NVS, midnight, goal buzz, screen-off drains, console).
- `pedometer_view.cpp/.h`: the app (full frames into the PSRAM canvas, redrawn only on change).
- OS hooks, all under `#if EW_APP_PEDOMETER`: `controller.cpp` (feed after the ewsim
  override; `pedoService()` every 50th I/O cycle; `pedoSave()` before deep sleep and
  power off), `power_mgr.cpp` (screen-off, below), `ewlog.cpp` (console), `main.cpp`
  (`pedoBegin()` after `controllerInit()`), `registry.cpp`, `ui_icons.cpp` (footprints glyph).
  Unguarded: the `Screen::Pedometer` id (model.h, as the module checklist says) and the
  `Icon::Steps` enum entry. Measured: in a build without the module the only code change
  is `PowerOff` moving from id 54 to 55 (with that one line removed, the standard image
  matched the baseline byte for byte outside the two SHA fields).

## Algorithm (step_detector.c)
Per 50 Hz sample, raw counts (4096 = 1 g):
1. `|a| = isqrt(ax²+ay²+az²)`: works in any wrist orientation.
2. Baseline: 1-pole low-pass (tau 64 samples = 1.28 s); `hp = |a| - baseline`.
3. 6-tap moving average (gain 0.91 at 2 Hz, null at 8.3 Hz): kills heel-strike ringing.
4. Envelope of the **positive** part (instant attack, ~2.6 s decay). Threshold =
   max(280 counts ≈ 0.07 g, 3/8 of the envelope). Positive only, because at the
   ±2 g range a hard arm swing clips the peaks but not the troughs; tracking |y|
   put the threshold above real steps (running test was -35 %).
5. Peak/valley picker with hysteresis delta = max(140, envelope/4): a peak is
   confirmed once the signal falls delta below it, the next may start once it rises
   delta above the valley. An earlier "re-arm below the baseline" rule lost the first
   steps of a walk (the baseline lags at walk onset, the signal stays above it).
6. Step interval 250..2000 ms.
7. **Regulation**: 7 peaks in a steady rhythm (each interval within ±40 % of the
   previous) before anything counts; then all 7 count at once (the number jumps by
   7 when you start walking) and every later peak in range counts.
8. While walking: an interval of 1.6..2.4x the walk's own rhythm counts as 2 (one weak
   step missed); 3 too-fast peaks or 2 s without a peak end the walk.
9. Sensor holes (late FIFO drain, I/O stall): up to 1 s the filters, the walk and the
   regulation run carry on and the missing time doesn't count toward the 2 s timeout;
   longer holes restart everything, so separate bursts can't chain into a walk.

## Sleep behaviour (read this before changing power_mgr)
| State | CPU | Counting | How |
|---|---|---|---|
| Awake (Active / Idle / screensaver) | on | yes | I/O task reads the accel every ~20 ms (~47 Hz) -> `pedoFeed()` |
| Screen-off, **simulated** sleep (USB attached) | on, polling | yes | same as light sleep below (the I/O task is parked in both) |
| Screen-off, **light** sleep | asleep between wakes | yes, if "Count with screen off" is on | the MMA8451 FIFO buffers 32 samples (640 ms at 50 Hz); the screen-off loop sets its timer horizon so it wakes every ~480 ms and drains it (`pedoDrainFifo()`) |
| **Deep** sleep | off | **no** | nothing runs; the wake is a reboot. Steps taken here are lost |
| Powered off (3 s button) | off | no | count saved first |

Details:
- Before this module the I/O task (the only accel reader) was suspended for the whole
  screen-off phase, so nothing was sampled with the screen off at all.
- The FIFO was already used (circular mode) for the raise-to-wake check's history. The
  pedometer arms it whenever counting in the dark is on, even with raise-to-wake off.
  Arming goes through the existing `fifoArmQuiet()` (150 ms settle + clear the latched
  TRANSIENT, per mma8451-wake-gotchas), so it adds no self-wake.
- Raise check interplay: a motion trigger reads the FIFO for its ~640 ms turn reference.
  A drain moments earlier would leave it short, so `pedoFifoMerge()` counts the fresh
  samples and hands the check the last 32 samples (drained history + fresh). The
  raise-check logic itself is untouched. During the check (up to 1.5 s at 200 Hz,
  FIFO off) steps are not counted.
- Deep sleep is **held off** while steps were counted in the last 2 minutes
  (`pedoHoldsOffDeepSleep()`): walking with the screen off keeps the watch in light
  sleep, counting. After 2 minutes without steps the normal deep-sleep deadline applies.
  The next walk after that is not counted until the watch is woken (deep sleep is entered
  after "Sleep -> power off" seconds of screen-off, at least 60 s, when not on USB).
- Midnight in the dark: the model's clock isn't updated while the I/O task is parked,
  so the drain reads the RTC itself every 30 s.
- WiFi sync windows (radio on, up to 90 s of polled waiting) leave the FIFO undrained:
  steps in that window are lost. WiFi is off by default.
- Goal buzz in the dark: the drain waits for the 350 ms buzz to finish before the loop
  light-sleeps again.
- Wake soak module (debug) + pedometer together: the soak's touch/button pre-trigger
  history gets whatever the last drain left (up to 480 ms instead of 640 ms).

## Battery cost (estimates, UNVERIFIED: measure on the watch)
- **Awake**: an isqrt and a few adds per 20 ms on an I/O task that already runs. ~0.
- **Screen-off with counting on**: ~2.1 extra light-sleep wakes per second. Each is
  about 4-5 ms awake (I2C at 400 kHz: ~150 bytes of FIFO ≈ 3.5 ms, plus wake/sleep
  overhead) at 80 MHz (~20-25 mA) ≈ 1 % duty ≈ **+0.25 to 0.3 mA average** while
  the screen is off. The MMA8451 already runs at 50 Hz in every state, so the sensor
  costs nothing extra.
- **Deep sleep held off while walking**: light sleep instead of deep sleep for the time
  walked plus 2 minutes per walk. Cost ≈ (I_light - I_deep) × that time. With ~1.5 h of
  walking and ~20 walks a day that's ~2.2 h. Neither floor current has been measured
  on this board.
- Switch it off on the Goal page ("Count with screen off", `pedo bg 0`): the FIFO and the
  drains go away and deep sleep isn't held. Steps then count only while the screen is on.
- How to measure: on battery (USB attached forces simulated sleep and no deep sleep),
  bench supply on the battery pads, screen-off current with `pedo bg 1` vs `pedo bg 0`;
  `pwr stats` for time in each state.

## Persistence (NVS namespace `pedo`)
`day` (YYYYMMDD of today), `today`, `goal`, `gday` (day the goal buzz fired), `bg`,
`h1`..`h7` (yesterday .. 7 days ago). Saved on midnight rollover, goal change, toggle,
goal buzz, every 5 minutes if the count changed, before deep sleep and before power
off. A crash or brown-out loses at most 5 minutes of steps. If the watch was off over
midnight, the next RTC read shifts the week by the days missed; a clock set backwards
keeps the counts and just follows the date.

## Console (`ewt raw`, the serial console)
`pedo` status: `PEDO today= goal= day= walking= det_steps= peaks= walks= fast= rhythm=
filled= drains= fifo= bg= goal_hit=` and a `PEDO hist` line (today, then h1..h7).
`pedo reset` (today = 0, detector restarted: use before the walk test), `pedo add N`
(test hook), `pedo goal N`, `pedo bg 0|1`, `pedo save`, `pedo reload` (NVS round trip).
`drains` and `fifo` (samples drained) are the screen-off evidence: on the watch, about
24 samples per drain are expected.

## Verification done (2026-10-13, all on the Mac; nothing flashed)
- **Host test** `test/pedometer/host` (`make check`): compiles step_detector.c and runs
  - 24 synthetic walks (physics model: shoulder-pivot arm pendulum at half the step rate,
    trunk bounce, heel-strike rings, alternate-step asymmetry, cadence jitter, 4 mg noise,
    ±2 g clipping, 47 Hz sample-and-hold read path), 16 of them randomised over cadence
    1.3-2.3 Hz, arm swing, bounce, asymmetry: **3751 / 3754 steps (-0.08 %)**, every
    trace within ±5 % (worst -1.3 %);
  - the same walks through the **screen-off FIFO path** (sensor clock -6/0/+6 %, 480 ms
    drains with jitter, every 25th drain 400 ms late so the FIFO overflows): **-0.18 %,
    worst -2.4 %** over 72 walk runs;
  - 21 negative controls (still, typing, fast waving, 2 s wave bursts, single shake,
    triple shake, 8 glances; 3 seeds each), direct and via FIFO: **0 steps**;
  - **72 real wrist recordings** of Ewan's from the wake soak (companions/wakesoak/
    soak_logs, 1-3 s around screen-off motion triggers: walking, typing, reaching,
    glances): **0 steps**;
  - unit check of the FIFO history merge.
  - **The checker can fail:** with the detector disconnected (`--dead`) all 24 walks fail
    (and their 72 FIFO runs); with regulation and the minimum interval removed
    (`-DSD_REG_STEPS=1 -DSD_MIN_INTERVAL_MS=40`) 15 of 21 negatives fail and the real
    soak bursts give **106 false steps**. `make check` runs both and requires the failures.
  - Reported, not pass/fail (known limits): a sustained 15 s slow wave counts 30;
    straight-arm sprinting that clips at ±2 g counts 60 of 200.
- **Simulator** (ewsimrec, the real firmware): `test/pedometer.ewt` passes: a 30-step
  `tilt` walk counts exactly 30 through the real I/O-task path; a shake and three glances
  add 0; the goal buzz fires (logged); NVS save/reload round trip; pages; back.
  Mutants fail as they should (expect 31 steps; 3 extra steps in the negative section).
  Midnight: start 23:59:50 with 5,230 steps, walk 30 across midnight -> yesterday 5,245,
  today 15, the week shifted, the 8th day dropped. Boot two days later -> shifted by two.
  Screen-off (`--sleep`): ~2 drains/s in simulated sleep, wakes back into Steps; with
  `pedo.bg=0` no drains. The sim has no MMA FIFO (drains read 0 samples), so the FIFO
  data path is covered by the host replay only.
- **Build** `EW_APPS=pedometer pio run -e ewatch_v20`: flash 2,107,473 B (67.0 %), +20,240 B
  over the standard build (2,087,233 B); static RAM +440 B. No warnings in the touched
  files. `EW_APPS=all` builds too (94.4 %).
- Demo clip (sim, scripted accelerometer): `~/Documents/Claude Knowledge Base/video-editing/
  projects/ewatch-app-clips/clips/new-pedometer.mp4` (960x1120, 19.4 s; script
  `new-pedometer.ewt` next to it has the command).

## UNVERIFIED on hardware: what Ewan should test
1. **200-step walk, screen on.** Open Steps, `pedo reset` (or note the count), walk
   200 counted steps at a normal pace, arm swinging, then read the count. Pass: 190-210.
   Expect the count to sit still for the first ~7 steps, then jump by 7.
2. **200-step walk, screen off.** Same, but let the screen go dark first (on battery, not
   USB: USB forces simulated sleep). Afterwards `pedo` should show `drains` and `fifo`
   grown by ~2/s and ~24 samples per drain. Pass: 190-210.
3. **Slow walk and carrying something** (hand on a bag strap / in a pocket): 100 steps each.
   These are the hard cases for a wrist (weak or no arm swing).
4. **Negatives on the wrist:** 5 min typing, 2 min of talking with hand gestures, washing
   hands, a few shakes, sitting still: each should add ~0. Sustained rhythmic waving
   will count (known limitation of magnitude-only detection).
5. **Raise-to-wake unchanged** with Wake on IMU enabled and counting on: glances still
   wake, `pwr stats` spurious count not worse than before.
6. **Deep sleep hold:** with the screen off on battery, walk > 2 min, stop; the watch
   should go to deep sleep about 2 min after the last step (log `PWR state=DEEP_SLEEP`).
7. **Midnight** on the real RTC (a day's count moves to the week page at 00:00) and the
   **goal buzz** felt with the screen off.
8. **Battery:** screen-off current with counting on vs off (see Battery cost).
9. Running: the MMA is at ±2 g; hard arm swing clips. Counted, but less accurately.

## Known limitations
- Deep sleep: no counting (see Sleep behaviour). Walks that start after the watch has
  gone to deep sleep are missed until it is woken.
- Walks shorter than 7 steps never count (regulation). Ten steps to the kitchen = 10 or 0.
- Sustained rhythmic arm movement at walking tempo (slow waving, some exercises) counts.
- Stride and kcal are fixed constants.
- Real walking traces with ground-truth counts were not used: the only real data on disk
  is the wake soak (1-3 s bursts). Public wrist datasets with annotated steps exist
  (e.g. Clemson's wrist pedometer dataset); downloading one was left for Ewan to approve.
  Better still: record his own 200-step walks and add them to the host test.

## Hardware check (V2.0, 2026-10-13, App demos session)
- Flashed `EW_APPS=pedometer` + cherry-picked "hold 240 MHz while USB is plugged in" (ad6ea3a).
- `test/pedometer.ewt` FAILS on hardware at step 130 (today=0): the detector reads the real MMA
  FIFO (`drains=42 fifo=1004`), so ewsim `tilt` never reaches it. The watch lay still on the desk
  and counted 0, which is right. The scripted walk is a simulator-only test; accuracy needs the
  real 200-step walk (below).

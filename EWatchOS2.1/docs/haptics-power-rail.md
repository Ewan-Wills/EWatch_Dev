# Haptics vs the V2.1 power rail (2026-12-03/04)

**Status:** worked around in firmware, not fixed. The real fix is in hardware.
Haptics ship **off by default** and are capped at a low, soft-started level when
turned on (swipe-down menu, Haptics tile).

## Symptom

The feat/haptics build crashed on a customer-bound V2.1 watch (MAC 28:84:85:6d:44:70):

- freezes with a blank screen, sometimes with the motor still buzzing;
- `TASK_WDT` / interrupt-watchdog resets, often right after a tap, the side
  button, or a sleep/wake;
- `millis()` jumping forward by hours or days;
- touch reads of `4095,4095` (`W/TOUCH: bad_read`);
- in the worst case the watch switched **fully off** (needed a long press),
  even while plugged into USB.

## What it is

The motor driver (DRV2603) and the whole system share the battery rail.
USB only feeds the TP4056 charger: there is no load sharing (see the V2/V3
board notes in the KB, `pcb-design/projects/ewatch-v2/NOTES.md`, "Power
path"). The motor's return current also runs through the cell protection
FETs. Every buzz pulls current from that rail, so being plugged in does not
help:

- **small dip:** the system timer jumps forward. FreeRTOS's tick interrupt
  then re-fires until it catches up (measured: 3.9 million tick-hook calls
  inside one ~20 s freeze, both cores showing IDLE, flash cache on). No task
  runs, the watchdog resets the chip, and the panic handler never gets to
  write a core dump (the coredump partition stayed blank);
- **big dip:** 3.3 V collapses, GPIO17 stops holding the LDO latch, and the
  watch is off.

The failure rate followed the battery's charge through the day (the same
build scored 0/10 and later 6/10 on the same test).

## How it was pinned down

| test (same watch) | result |
|---|---|
| A/B, 30 sleep+tap cycles: main vs feat/haptics | main 29/30, haptics 0/30 |
| feat/haptics parent (3cf6607) | 9/10: the bug is inside c94f84a |
| c94f84a without modules (doom/hopper/screenshare) | 0/10: not the modules |
| c94f84a, haptic requests dropped (`EW_HAPTIC_OFF`) | 9/10 |
| c94f84a, PWM running but driver EN never high | 9/10 |
| c94f84a, log writes to flash disabled | still froze: not flash |
| **main's old driver**, repeated buzzes | also froze and reset: not new code, it's the motor |

Ruled out along the way: motor brake current alone, the 49-day light-sleep
horizon, PWM frequency (10 vs 20 kHz), and LittleFS log writes.

Then an unattended soak (`hap soaksleep 8`, built with `-DEW_FORCE_REAL_SLEEP=1`
so the watch really light-sleeps on USB, as on battery): one side-button
cycle (Sleep haptic, sleep, self-wake after 1.5 s) about every 3.5 s for 8 min:

| drive | result |
|---|---|
| full (as in c94f84a), even with the sleep guard below | off within 4 min |
| capped at level 70, no kick, no brake | off within 8 min |
| capped at level 50, soft start (run 1) | 1 interrupt-WDT reset in 137 cycles, stayed on |
| capped at level 50, soft start, final code (run 2) | **switched off** before the 8 min were up |
| motor disabled | 0 problems in 134 cycles |

## What the firmware does now

- `src/drivers/haptic.cpp`: every effect is clamped to `HAPTIC_MAX_LEVEL` (50),
  never reverses (no brake; the driver goes Hi-Z instead, which also coasts),
  goes Hi-Z between pulses rather than holding EN high at 50 % duty, and
  soft-starts (at most 8 levels per ms).
- `model.hapticStrength` defaults to 0 (off). The Haptics tile in quick settings
  turns it on (saved to NVS).
- `src/core/power_mgr.cpp`: `hapticQuiesce()` before every real light sleep (the
  driver is never left energised while the CPU and PWM clock are frozen), and
  a timer-jump guard: if a light sleep "lasted" far longer than its wake timer,
  log `E/PWR: time_jump` and don't let that jump fire the deep-sleep deadline.
  `pwr stats` prints `ls_motor_on` and `time_jumps`.

With haptics **on**, the watch can still reset or switch itself off (both seen
at level 50 in the soak above; worse on a low battery). Lowering current made it
rarer, not safe. With haptics **off** (the default) the motor is never energised.

## The real fix (hardware)

- Give the motor its own supply path, or at least local bulk capacitance at the
  DRV2603 VDD.
- Return the motor current to the cell side, not through the DW01/FS8205
  protection FETs (already flagged in the V2 notes: "Motor current must not go
  through DW01/FS8205").
- Add load sharing so USB powers the system directly.

## Re-running the test

```
# bench build: real light sleep on USB
PLATFORMIO_BUILD_FLAGS="-DEW_FORCE_REAL_SLEEP=1" ewt flash EWatchOS2.1 -e ewatch
# turn Haptics on in the swipe-down menu first, or the soak tests nothing
ewt raw "hap soaksleep 8"
# ~9 min later (the watch drops off USB while it sleeps):
ewt raw "hap soakstat"     # pass: crash_boots=0 jumps60s=0
ewt raw "pwr stats"        # time_jumps=0, unbroken uptime
```

A watch that switches off during the soak loses the counters (they live in
RTC memory). That counts as a fail.

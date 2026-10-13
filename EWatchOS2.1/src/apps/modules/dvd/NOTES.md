# dvd: the "DVD loading" bouncing logo

Module `dvd`, launcher name **DVD** (TOYS section, after Flock), `Screen::DVD`.
Build: `EW_APPS=dvd pio run -e ewatch_v20`. Test: `test/dvd.ewt`.

## What it does
An original logo in the style of the old DVD-player screensaver bounces round a
black screen at 45 degrees. Every wall hit gives it a new colour (9 bright colours,
never the same twice in a row). Two walls at once is a **corner**: a one-frame
flash in the logo colour, a confetti burst out of that corner, a haptic double
buzz, a "CORNER!" toast and +1 on the all-time corner count in NVS.

The logo is NOT the DVD Video trademark (public repo): it is the word EWATCH set in
FreeSansBold12pt7b, stretched 1.35x vertically, emboldened by 1 px and slanted
(shear 0.24) to read as a bold italic wordmark, over a flat disc with a centre hole.
Both parts are rasterised once with 4x4 supersampling into an 84x37 alpha mask,
so the edges are anti-aliased in every colour.

## Controls
| input | action |
|---|---|
| tap | HUD on/off (top: bounces + corners this session, all-time corners; bottom: chips) |
| tap a chip (HUD on) | `1x` speed cycle, `TILT` nudge on/off, `SAVER` use as screensaver on/off |
| double tap / long press (650 ms) | speed 1x -> 2x -> 4x (46 / 92 / 184 px/s per axis) |
| side button / swipe right | back to the app list |

Taps are timed by the app from Touch/TouchUp (single tap fires 300 ms after release
if no second tap came), not from the CST816S gesture codes, so the same logic runs
in the simulator and on the glass. A touch that moves > 18 px is not a tap.

NVS namespace `dvd`: `corners` (all-time corner hits, written on each corner),
`hud`, `tilt`, `speed`, `saver`. HUD defaults on, tilt off, 1x.

## Design notes
- **Partial redraw, no canvas.** Each frame only dirty rectangles are pushed: the
  logo's old+new box (~90x40), each confetti piece (3x3, old+new), the HUD or toast
  when they change. A rectangle is composited in a 7.5 KB internal-RAM buffer
  (background, HUD via a clipping `ChunkGfx` so normal GFX text/pills work, logo
  alpha, confetti, toast on top) and sent with `startWrite + writeAddrWindow +
  bus->writePixels` (the CPU path from `ewatch-fast-display-push.md`; GDMA isn't
  worth it for ~4 K pixels). Full-screen pushes only on entry and for the 90 ms
  corner flash (on and off).
- **Pacing.** `desiredFrameMs()` = 33 ms minus the last frame's cost, so the render
  task's wait + render lands near 30 fps. Motion uses real dt (clamped to 100 ms),
  sub-pixel float position, drawn at the rounded position.
- **Corner rule.** Both walls in the same frame, or the second wall within 2.5 px
  of travel of the first (at 4x that is less than a frame, so only same-frame
  counts). A corner counts as one bounce. The field is 136x223 px inside a 10 px
  margin (keeps the box inside the rounded glass corners). A Python model of the
  same rules over 300 random starts: every start hits a corner within an hour,
  median 74 s at 1x (p25 38 s, p75 108 s).
- **Tilt** (off by default) adds a drift of up to 30 px/s downhill
  (`-model.ax/4096`, `-model.ay/4096`, the Particles convention). Walls stay classic.
- **Screensaver** (bonus, small and guarded): with `SAVER` on, `screensaver.cpp`
  (`#if EW_APP_DVD`) runs the same engine in saver mode (no HUD, no haptics, no NVS
  writes, 1x, 40 ms frames = 25 fps) instead of the painting. Dismissal is the
  screensaver's own (button, or a held touch per Settings -> Wake). Note it asks the
  render task for frames, so the CPU sits at 240 MHz while the saver is up.
- OS hooks, all `#if EW_APP_DVD`: registry include / launcher row / `viewFor` case,
  power_mgr `screenBlocksSleep` (stays lit while open), screensaver hooks.
  `Screen::DVD` is in model.h unguarded, just before PowerOff.

## Verified (2026-10-13, ewsim_host on the Mac, first-person)
- Builds: `EW_APPS=dvd` ewatch_v20 OK, Flash 2,099,585 B (66.7%) vs 2,087,233 B with
  no modules: **+12,352 B**; static RAM +1,768 B (plus 7.5 KB heap while open and the
  3.1 KB logo mask after first open). `EW_APPS="dvd doom"` OK (68.0%), `EW_APPS=all`
  OK (94.2%). Hopper is not on this branch, so the "dvd doom hopper" build was skipped.
- `test/dvd.ewt` PASS: enter, fps log >= 25, bounces counted, tap -> hud=0, double tap
  -> 2x (and no hud toggle), long press -> 4x, tap -> hud=1, TILT chip on/off, speed chip,
  side button -> AppList, swipe right -> AppList, no error lines.
- Checks fail when they should: `expect screen Timer` in DVD -> FAIL; fps regex
  requiring 40-59 -> FAIL; `hud=1` after one tap -> FAIL; `nolog speed=2x` after a
  double tap -> FAIL; `goto DVD` in a build without the module -> FAIL ("no view");
  a dead-app mutant (`frame()` returns at once) fails `dvd.ewt` at the fps step.
- Frame rate in the sim: 29.5-32 fps (app's own `fps=` log, 2 s windows); the recorder
  saw 533 distinct frames of 564 at 30 fps. Average push 2,700-4,600 px per frame,
  busy 0.8-1.8 ms of simulated time (SPI cost only; CPU time is free in the sim).
- `xcheck`: bus-tap shadow vs panel model 0 of 67,200 px differ (so ewt snapshots
  see what the panel gets).
- Corner celebration seen in frames (seed 39: corner 4.3 s in): flash frame, toast,
  confetti, counters 2 bounces / 1 corner / all-time 1.
- Screensaver: with SAVER on and `ewatch.saverSec=4`, the watch face goes to
  ScreenSaver running the logo at 24.4 fps; a short tap does not dismiss it, the
  side button does (-> Watch). With SAVER off the painting saver is unchanged (no DVD
  log lines).
- Demo clip: KB `video-editing/projects/ewatch-app-clips/clips/new-dvd.mp4`
  (+ `new-dvd.ewt`, record with `--seed 39`), 960x1120, 18.8 s, byte-identical on re-record.

## UNVERIFIED on the real watch
- Real fps and frame cost on the ESP32-S3 (CPU-fed `writePixels`; expect ~4 K px =
  a few ms, plus ~40 ms for each full-screen flash push). Read `ewt tail -g DVD:`.
- Colours and anti-aliasing on the glass, and whether the 10 px margin keeps the
  logo fully inside the real rounded corners.
- Tap / double tap / long-press timing on the CST816S (double tap needs two releases
  < 300 ms apart; the chip may drop a quick second contact).
- Haptic pattern strength (255/90 ms, pause 70, 255/160 ms).
- Tilt nudge direction (sign borrowed from Particles).
- Battery cost of the DVD screensaver (240 MHz while it runs).

## Hardware check (V2.0, AC276ECFC9BC, 2026-10-13, App demos session)
- Flashed `EW_APPS=dvd` (66.8 % flash). Real fps from the app log: 30.0-31.6, busy 2.3-4.5 ms
  per frame, 3.2-5.7 k px pushed per frame. Snap shows the logo clear of the rounded corners.
- `test/dvd.ewt` ran steps 1-27 green in one run (enter, fps, bounces, tap HUD, double tap 2x,
  long press 4x, chips, speed chip, snap, side button -> AppList), then lost the reply to the
  second `goto DVD` (known USB console drop, see ewatch-test-harness.md). Another run missed
  the first fps line right after enter (console silence after the 80 -> 240 MHz switch,
  same doc). A failing control (`expect screen Doom` on DVD) failed as it should.
- **Test gotcha:** hud/speed/tilt persist in NVS, so the test assumes the defaults it leaves
  behind (hud on, 1x, tilt off). A run that fails midway, or manual taps, leave other values
  and the next run fails at step 8/10. The simulator always boots with empty NVS. Reset by
  hand (tap the speed chip to 1x, tap to show HUD) before re-running on hardware.
- UNVERIFIED still: double-tap and long-press feel with a real finger, buzz strength,
  screensaver battery cost.

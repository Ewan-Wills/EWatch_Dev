<p align="center">
  <img src="docs/images/ewatch-on-wrist.jpg" alt="EWatch on a wrist, showing the clock face" width="420">
</p>

# EWatch firmware

EWatch is a smartwatch I built around an ESP32-S3, and it is made to be programmed. It has a 1.69" colour
touchscreen, WiFi, Bluetooth LE and USB-C, and it runs an OS you can add your own apps to. This repo holds
that OS and the open-source drivers.

**Status, December 2026: EWatch is in certification and not on sale yet. Estimated April 2027.**
A handful of pre-production watches are out on loan with testers.

- Product page, and a sign-up to hear when you can order: <https://www.ewanwills.co.uk/r/github/ewatch>
- Write, build and flash apps from a browser (in beta): <https://ewatch.cloud>
- How it got here, in 36 minutes of video: <https://youtu.be/X4DW4XNUbkc>

![Four EWatch screens: an analog watch face, the music remote, a virtual pet and a macro pad](docs/images/screens.png)

## Try it without a watch

The same firmware builds for a Mac, so you can run the OS and its apps with no hardware. You need Xcode's
command line tools, Python 3, make, ffmpeg and PlatformIO.

```bash
cd EWatchOS2.1
pio run                      # once, to download the libraries the simulator shares
cd ../tools/ewsim_host
./ewsimrec EWatchOS2.1 --screens                              # list every screen
./ewsimrec EWatchOS2.1 out/tour.mp4 examples/tour.ewt         # record a tour of the OS
./ewsimrec EWatchOS2.1 --snap out/snaps "goto Stopwatch; wait 1000; snap stopwatch"
```

It compiles the real firmware against a model of the display, the touch panel and the clock, then plays a
script of taps and swipes. Apps that need WiFi or Bluetooth don't run in it. More in
[tools/ewsim_host/README.md](tools/ewsim_host/README.md).

## What is in here

```
EWatchOS2.1/                 the OS
  src/core/                  power management, logging, UI motion, WiFi service
  src/drivers/               display, touch, haptics, I2C, power, pins
  src/apps/                  built-in apps, games, watch faces
  src/apps/modules/<name>/   optional apps, compiled only when you ask for them
  companions/<name>/         Mac-side tools that some modules talk to
  test/                      scripted tests
tools/
  ewsim_host/                the Mac simulator
  flash.py                   finds the watch on USB and flashes it, with retries
  hwtests/                   hardware bring-up tests
docs/                        hardware reference, how the branches are organised
```

The standard build has the clock faces, stopwatch, timer, a Bluetooth media remote, photos, a 3D viewer and
a few games. Everything bigger is a module:

| Module | What it is |
|---|---|
| `blecontrols` | control panel for ewatch.cloud over Bluetooth |
| `books` | a .txt library and reader |
| `claudeface` | a watch face showing what a coding agent on your Mac is doing |
| `doom` | a raycaster shooter |
| `flypet` | a pet fly, with its brain running on a Mac |
| `hidctl` | notes editor and cursor fed over serial |
| `homeassistant` | toggle Home Assistant lights over WiFi |
| `livestream` | live frames from a Mac over WiFi |
| `llmterm` | a terminal for a language model hosted on your Mac |
| `macropad` | a grid of touch macros for a Mac |
| `motion` | gesture actions from a small on-device model |
| `mouse` | Bluetooth mouse: cursor, click, drag, scroll |
| `pet` | a virtual pet |
| `printstream` | 3D-printer camera and stats |
| `racer` | a pseudo-3D racing game |
| `screenshare` | mirror a Mac window to the watch |
| `spotify` | music remote with web sign-in |
| `stocks` | live stock tracker, fed from a Mac |
| `usbhost` | USB host scanner and USB keyboard |
| `wakesoak` | wake soak test and gesture traces |
| `write` | type by drawing letters |

## Build and flash

Install [PlatformIO](https://platformio.org/install), plug the watch in over USB-C, then:

```bash
cd EWatchOS2.1
pio run -e ewatch -t upload                       # V2.1 board
pio run -e ewatch_v20 -t upload                   # V2.0 board
EW_APPS="books pet" pio run -e ewatch -t upload   # with modules
EW_APPS=all pio run                               # build everything, as a size check
pio device monitor                                # logs and the serial console
```

The watch has no hard power switch, so the upload sometimes needs the side button held at the right moment.
`python3 tools/flash.py` waits for the port and retries until it works.

## Add your own app

An app is a module: one folder in `EWatchOS2.1/src/apps/modules/`, switched on with `EW_APPS`. `macropad`
is the shortest one to read first, at about 200 lines. [CONTRIBUTING.md](CONTRIBUTING.md) has the steps.

If you would sooner not install anything, [ewatch.cloud](https://ewatch.cloud) has an editor that compiles in
the cloud and flashes from Chrome, an assistant that writes an app from a description, and a library of
other people's projects. It is free to start.

## Hardware

| | |
|---|---|
| Chip | ESP32-S3FH4R2: dual core, WiFi, Bluetooth LE, 4 MB flash, 2 MB PSRAM |
| Display | 1.69" colour touchscreen, 240 x 280, ST7789 driver, CST816S touch |
| Motion | MMA8451 accelerometer |
| Clock | RV-3028 real-time clock |
| Feedback | vibration motor |
| Power | 400 mAh battery, USB-C for charging and flashing |
| Controls | touch, plus one side button |
| Strap | 20 mm |

There is no pin header for your own wiring: every pin goes to a part inside the watch, apart from a few
bring-up test pads on the back of the board.
[docs/hardware.md](docs/hardware.md) lists which pin drives what, for anyone writing a driver.

## What is not here

The schematic, the board layout and the case files are not published. The `ewt` test tool that some notes
mention is not in this repo yet either, so use `pio` or `tools/flash.py`.

## Licence

The code is open source; see [LICENSE](LICENSE). The default background painting, "Neist Point" by
Claire Wills, is not covered by it: see [EWatchOS2.1/tools/default_bg/NOTICE.md](EWatchOS2.1/tools/default_bg/NOTICE.md).

How the branches are organised: [docs/branches.md](docs/branches.md).

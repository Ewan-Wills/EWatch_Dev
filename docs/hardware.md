# EWatch hardware reference

What is inside an EWatch and which pin of the ESP32-S3 drives it. This is for people (and coding
assistants) writing drivers and apps. EWatch has no pin header for your own wiring: every pin below
goes to a part inside the watch, and USB-C is the only connector.

The back of the V2.1 board does have a handful of bare test pads, used for bring-up: GPIO1, GPIO35,
GPIO36, the I2C data line, serial TX and RX, and the power rails (3V3, GND, USB and the regulator
input). They are small bare pads inside the case, meant for debugging, and there is no pad for the I2C
clock, so they are not a breakout for your own parts.

The source of truth is [`EWatchOS2.1/src/drivers/pins.h`](../EWatchOS2.1/src/drivers/pins.h).
[`EWatchOS2.1/PINOUT.md`](../EWatchOS2.1/PINOUT.md) is the same list with notes. If this page and
`pins.h` disagree, `pins.h` is right.

## The parts

| Part | What it does | How the chip talks to it |
|---|---|---|
| ESP32-S3FH4R2 | the processor: WiFi, Bluetooth LE, 4 MB flash, 2 MB PSRAM | |
| ST7789 display, 1.69", 240 x 280 | the screen | SPI |
| CST816S | capacitive touch | I2C, address `0x15`, with an interrupt line |
| MMA8451 | accelerometer: tilt, shake and wake gestures | I2C, address `0x1C` or `0x1D`, two interrupt lines |
| RV-3028 | real-time clock | I2C, address `0x52`, with an interrupt line |
| Vibration motor | haptics | one enable pin, one PWM pin |
| Side button | back, wake, power off on a long press | one input pin |
| Power latch | keeps the watch on after the button is released | one output pin |
| Battery monitor | reads the battery voltage through a divider | one enable pin, one ADC pin |

## Which pin drives what

| Function | Name in `pins.h` | GPIO |
|---|---|---|
| Power latch | `PIN_LDO_LATCH` | 17 |
| Side button | `PIN_BTN` | 18 |
| I2C data | `PIN_I2C_SDA` | 8 |
| I2C clock (400 kHz) | `PIN_I2C_SCL` | 9 |
| Display clock | `PIN_DISP_SCK` | 10 |
| Display data | `PIN_DISP_MOSI` | 11 |
| Display data/command | `PIN_DISP_DC` | 6 |
| Display chip select | `PIN_DISP_CS` | 7 |
| Display reset | `PIN_DISP_RST` | 12 |
| Backlight | `PIN_DISP_BL` | 21 |
| Touch reset | `PIN_TOUCH_RST` | 13 |
| Touch interrupt | `PIN_TOUCH_INT` | 14 |
| Motor enable | `PIN_MOTOR_EN` | 38 |
| Motor PWM | `PIN_MOTOR_PWM` | 37 |
| Battery monitor enable | `PIN_BAT_MON_EN` | 33 |
| Battery voltage (ADC1 channel 4) | `PIN_BAT_MON_ADC` | 5 |
| Clock interrupt | `PIN_RTC_INT` | 2 |
| Accelerometer interrupt 1 | `PIN_MMA_INT1` | 3 |
| Accelerometer interrupt 2 | `PIN_MMA_INT2` | 4 |

## Things that catch people out

- **Call `latchPower()` first in `setup()`.** The latch pin is what keeps the watch powered once the side
  button is released. Skip it and the watch turns off as soon as you let go.
- **The watch has no hard power switch.** A long press of the side button powers it off in software.
- **GPIO3 is also a boot strap pin.** The accelerometer's interrupt is inactive at boot for that reason.
- **The battery reading is on GPIO5,** not GPIO34 as an early schematic had it, because the S3 has no ADC there.
- **The touch panel, accelerometer and clock share one I2C bus.** An app that takes over the bus has to
  hand it back; `doom` does this with `controllerSuspendIo()`.
- **The display is 240 x 280** inside a 240 x 320 driver. The drivers handle the offset.

## Boards

`pio run -e ewatch` builds for the V2.1 board and `-e ewatch_v20` for V2.0. The firmware uses the same pin
numbers on both.

# ESP32-S3 NMEA 2000 Display and Sensor

Firmware for ESP32-S3 boards on an NMEA 2000 network. One source tree builds
for several boards:

* a touch display that shows bus data and controls a Yacht Devices YDAP-04
  autopilot;
* a headless unit that measures a sensor and transmits its readings on the bus.

A display build can measure a sensor too.

| Board (`BOARD`) | Hardware | Role |
| --- | --- | --- |
| `esp32-s3-touch-lcd-4_3b` (default) | Waveshare ESP32-S3-Touch-LCD-4.3B | Display: rudder, heading and engine gauges; YDAP-04 autopilot control |
| `esp32-s3-rs485-can` | Waveshare ESP32-S3-RS485-CAN | Headless rudder sensor: RF300 in, PGN 127245 out |

---

## Development environment

1. Install **ESP-IDF v6.1.1** for the ESP32-S3 target. That is the version the
   project is built with; other versions are untested.
   * Windows: the [ESP-IDF Installation Manager](https://docs.espressif.com/projects/idf-im-ui/en/latest/).
   * Linux and macOS: Espressif's
     [Get Started guide](https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/get-started/).
2. Open a terminal with the ESP-IDF environment active.
   * Windows: use the *ESP-IDF PowerShell* shortcut, or run the activation
     script the installer created (by default
     `C:\Espressif\tools\Microsoft.v6.1.1.PowerShell_profile.ps1`).
   * Linux and macOS: run `. $IDF_PATH/export.sh`.
3. Build from the project root. The first build needs network access and
   `git`. It downloads LVGL and the touch drivers from the ESP Component
   Registry, and the NMEA2000 library from GitHub, into `managed_components/`.

The VS Code ESP-IDF extension works too: point it at the same installation.

## Building and flashing

Give each board a build directory of its own, and choose the board with
`-DBOARD`:

```sh
idf.py -B build/lcd-4_3b  -DBOARD=esp32-s3-touch-lcd-4_3b build flash monitor
idf.py -B build/rs485-can -DBOARD=esp32-s3-rs485-can      build flash monitor
```

* The build directory remembers its board, so later commands need only `-B`.
* Add `-p <port>` (e.g. `-p COM4`) when more than one board is plugged in.
* Plain `idf.py build` builds the 4.3B into `build/`.

## Configuration

Each board has a profile in `boards/<board>.defaults`, applied on top of the
shared `sdkconfig.defaults`. The first build of a board generates its own
`sdkconfig.<board>` from the profile, and later builds keep using that file.

To change a setting for one build, run `idf.py -B <dir> menuconfig`. To change
a board's defaults, edit its profile and delete its `sdkconfig.<board>` so the
file is regenerated.

The project's options are under **NMEA 2000 Device** in menuconfig:

| Option | Effect |
| --- | --- |
| `APP_DISPLAY` | Build the 4.3B touch UI. Off: headless, and nothing is received from the bus |
| `N2K_DEVICE_DISPLAY` / `N2K_DEVICE_RUDDER_SENSOR` | What the device claims to be: class/function 120/130 or 40/155 |
| `N2K_MODEL_ID` | Product name shown in a plotter's device list |
| `N2K_CAN_TX_GPIO` / `N2K_CAN_RX_GPIO` | CAN transceiver pins |
| `N2K_RUDDER_LOCAL` | Measure the rudder with an RF300 and transmit PGN 127245, instead of receiving it |
| `N2K_RUDDER_CAPTURE_GPIO` | RS485 receiver output (RO) carrying the sensor signal |
| `N2K_RUDDER_RS485_TX_GPIO` | RS485 driver input (DI), pulled high; -1 for none |
| `N2K_RUDDER_RS485_DE_GPIO` | RS485 direction pin, driven low to receive; -1 when the transceiver switches by itself |
| `N2K_RUDDER_LOCAL_DEMO` | Sweep a simulated rudder angle instead of reading the sensor |
| `N2K_RUDDER_INSTANCE` | Rudder instance sent, or listened for |
| `APP_AUTOPILOT` | Autopilot page (needs `APP_DISPLAY`) |
| `AUTOPILOT_DS_BANK` | The autopilot's switch bank, its `YD:BANK` setting (default 5) |
| `AUTOPILOT_SWAP_ADJUST` | Swap the port/starboard course-change buttons, if they turn the wrong way |
| `AUTOPILOT_CALIBRATION` | Include the autopilot's Calibration tab |
| `SCREEN_CAPTURE` | Let `tools/fb_capture.py` read the screen over USB (display builds; on by default) |

A headless build needs at least one local sensor, or it will not compile.

---

## Using the display

### Header

The header's status line shows the bus connection:

| Reading | Meaning |
| --- | --- |
| `offline` | The CAN port did not start |
| `bus off` | The controller hit too many errors and is recovering |
| `no response` | Nothing acknowledges what is sent: drop cable unplugged, or no terminator |
| `claiming address` | Joining the bus |
| `online (addr N)` | Connected, at address N |

### Gauges

Two gauges fit on screen. To choose them, open the menu at the top left. It
lists every gauge, with its PGN and a dot that is green while data is
arriving. The choice is remembered across restarts.

| Gauge | PGN | Notes |
| --- | --- | --- |
| Rudder | 127245 | Negative is port |
| Heading | 127250 | Labelled true or magnetic, as the sender reports it |
| Engine speed | 127488 | 0-6000 rpm, no redline |
| Coolant temperature | 127489 | °F; engine instance 0 only |
| Oil pressure | 127489 | psi; engine instance 0 only |

A gauge blanks and shows NO DATA when its sender goes quiet.

### Autopilot

With `APP_AUTOPILOT` (on in the 4.3B profile), the header has two buttons:
**Instruments** for the gauges and **Autopilot** for the autopilot page. The
Autopilot button always shows the mode and target, e.g. `AUTO 245°`. It turns
red when the autopilot has an alarm.

The page has three tabs. A red **STANDBY** button is on every one of them.

* **Control:** shows the mode, target course or wind angle, heading, the
  rudder angle against the angle the autopilot is ordering, and any alarm.
  * AUTO, WIND and TRACK engage the autopilot.
  * Port/Stbd 1 and 10 change the course.
  * TACK, and DISMISS ALARM.
* **Settings:** the most useful `YD:` settings, read from the autopilot when the
  tab is first opened. Change one with its drop-down, or with − / + and SET.
  The new value is read back from the autopilot once it is accepted.
* **Calibration:** the drive test, HOME, and CAL 1 to CAL 4. Each card says
  what has to be ready first and what will happen, and has a button that reads
  back the results. Calibration starts only from STANDBY.

How the buttons respond:

* **Hold buttons:** anything that makes the autopilot steer by itself. That is
  AUTO, WIND, TRACK, TACK, HOME, the drive test and each calibration start.
  * A bar fills as soon as you touch the button.
  * When the bar is full (300 ms), the button turns green, and the command is
    sent when you let go.
  * Let go early and the button says HOLD LONGER.
* **Tap buttons:** STANDBY, the course changes and DISMISS ALARM act on a
  single tap.
* Nothing repeats, and sliding your finger off a button cancels it.
* Under the mode, the page shows what became of the last command: sent,
  accepted, done, refused, or no reply.
* The controls stay greyed out until the autopilot has been found, and
  whenever it has been silent for 15 s. Once the autopilot has been found,
  STANDBY always stays available.

**This has not yet been tested against a real YDAP-04.** Go through the checks
in [notes/autopilot-ydap04.md](notes/autopilot-ydap04.md) at the dock before
relying on it.

---

## Rudder sensor wiring (Simrad RF300)

Only for builds with `N2K_RUDDER_LOCAL`. Connect the RF300 through a sense
resistor to the board's RS485 terminal:

| Board | Capture (RO) | DI | Direction |
| --- | --- | --- | --- |
| ESP32-S3-Touch-LCD-4.3B | GPIO43 | GPIO44 | automatic |
| ESP32-S3-RS485-CAN | GPIO18 | GPIO17 | GPIO21, held low |

* If the sense resistor is on A, bias B to the middle of A's swing with a
  resistor divider.
* On the RS485-CAN board the RS485 port is isolated. Use the port's own
  ground, not the board's, for the sensor and the divider.

Details are in [notes/rudder-sensor.md](notes/rudder-sensor.md).

## Decoding a CAN capture

`tools/n2k_decode.py` turns a SavvyCAN CSV capture into PGNs and named fields.
It needs Python 3 and nothing else.

```sh
python tools/n2k_decode.py can_log.csv --pgn 127245 --src 25
```

See [notes/can-decoder.md](notes/can-decoder.md) for the options and output
format.

## Capturing the screen

`tools/fb_capture.py` saves what a running display board is showing as a PNG,
over the USB cable. Close `idf.py monitor` first, and run it with the ESP-IDF
Python, which has the pyserial it needs:

```sh
python tools/fb_capture.py -o screen.png
```

It finds the board by itself; add `-p COM4` if more than one is plugged in. See
[notes/screen-capture.md](notes/screen-capture.md) for the options and how it
works.

---

## Developer notes

Design notes, internals and open items, one file per subsystem:

| Note | Covers |
| --- | --- |
| [boards-and-config.md](notes/boards-and-config.md) | How board profiles and per-board sdkconfigs work, adding a board, headless builds |
| [n2k-channels.md](notes/n2k-channels.md) | The channel model, how each PGN is decoded, adding a PGN or a local sensor, bus modules |
| [bus-status.md](notes/bus-status.md) | How the bus status line is worked out |
| [rudder-sensor.md](notes/rudder-sensor.md) | RF300 signal, why RS485, biasing and isolation |
| [autopilot-ydap04.md](notes/autopilot-ydap04.md) | YDAP-04 protocol, code layout, design decisions, checks still to do on the boat |
| [performance-tuning.md](notes/performance-tuning.md) | Optional display performance settings, startup time |
| [can-decoder.md](notes/can-decoder.md) | `tools/n2k_decode.py` in full |
| [screen-capture.md](notes/screen-capture.md) | `tools/fb_capture.py`, the firmware side, and the wire format |

## References

* [Waveshare ESP32-S3-Touch-LCD-4.3 wiki](https://www.waveshare.com/wiki/ESP32-S3-Touch-LCD-4.3)
* [ttlappalainen/NMEA2000](https://github.com/ttlappalainen/NMEA2000), the NMEA 2000 library
* [Waveshare ESP32-S3-RS485-CAN wiki](https://www.waveshare.com/wiki/ESP32-S3-RS485-CAN)

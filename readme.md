# ESP32-S3 NMEA 2000 Display and Sensor

Firmware for ESP32-S3 boards on an NMEA 2000 network. One source tree builds
for several boards: a touch display that shows bus data with LVGL, or a
headless unit that measures a sensor and transmits it on the bus. A display
build can measure a sensor too.

---

## Boards

Each supported board has a profile in `boards/`, applied on top of the shared
`sdkconfig.defaults`:

| `BOARD` | Hardware | Role |
| --- | --- | --- |
| `esp32-s3-touch-lcd-4_3b` (default) | Waveshare ESP32-S3-Touch-LCD-4.3B | Display: rudder, heading and engine data from the bus |
| `esp32-s3-rs485-can` | Waveshare ESP32-S3-RS485-CAN | Headless rudder sensor: RF300 in, PGN 127245 out |

Pick one with `-DBOARD`, in a build directory of its own:

```sh
idf.py -B build/lcd-4_3b -DBOARD=esp32-s3-touch-lcd-4_3b build flash monitor
idf.py -B build/rs485-can -DBOARD=esp32-s3-rs485-can build flash monitor
```

The build directory remembers its board, so later commands need only `-B`.
Plain `idf.py build` builds the 4.3B into `build/`.

Each board keeps its own `sdkconfig.<board>` in the project root, generated
from its profile the first time it is built; switching boards never carries
settings over from another one. A profile only seeds that file, so after
editing a profile delete the board's `sdkconfig.<board>`, or make the same
change with `idf.py -B <dir> menuconfig`.

### Options

All under **NMEA 2000 Device** in menuconfig (defined in
`main/Kconfig.projbuild`):

| Option | Effect |
| --- | --- |
| `APP_DISPLAY` | Build the 4.3B touch UI. Off: headless, and nothing is received from the bus |
| `N2K_DEVICE_DISPLAY` / `N2K_DEVICE_RUDDER_SENSOR` | What the device claims to be: class/function 120/130 or 40/155 |
| `N2K_MODEL_ID` | Product name shown in a plotter's device list; follows the identity |
| `N2K_CAN_TX_GPIO` / `N2K_CAN_RX_GPIO` | CAN transceiver pins |
| `N2K_RUDDER_LOCAL` | Build the RF300 driver and transmit PGN 127245, instead of receiving it |
| `N2K_RUDDER_CAPTURE_GPIO` | RS485 receiver output (RO) carrying the sensor signal |
| `N2K_RUDDER_RS485_TX_GPIO` | RS485 driver input (DI), pulled high; -1 for none |
| `N2K_RUDDER_RS485_DE_GPIO` | RS485 direction pin, driven low to receive; -1 when the transceiver switches by itself |
| `N2K_RUDDER_LOCAL_DEMO` | With a local rudder, sweep a simulated angle instead of reading the sensor |
| `N2K_RUDDER_INSTANCE` | Rudder instance sent, or listened for |

A headless build with no local sensor has nothing to do and fails to compile.

### Adding a board

Copy the closest profile in `boards/` to `boards/<name>.defaults` and set its
pins, PSRAM and role. Nothing else needs to change for a board that only
differs in those. The display is tied to the 4.3B, whose panel pins live in
`components/waveshare_esp32_s3_touch_lcd_4_3`; any other board builds headless.

On a headless build the display component is still compiled, because ESP-IDF
resolves component dependencies before it reads `sdkconfig`. Nothing calls it,
so it does not end up in the image.

---

## Rudder Sensor Wiring (Simrad RF300)

Only for builds with `CONFIG_N2K_RUDDER_LOCAL=y`.

**Chain:** RF300 → sense resistor → RS485 screw terminal → RS485 receiver →
capture GPIO.

| Board | Capture (RO) | DI | Direction |
| --- | --- | --- | --- |
| ESP32-S3-Touch-LCD-4.3B | GPIO43 | GPIO44 | automatic |
| ESP32-S3-RS485-CAN | GPIO18 | GPIO17 | GPIO21, held low |

**Sensor:** 3400 Hz = amidships. 20 Hz = 1°. So ±45° = 2500–4300 Hz.

**Why RS485:** on the 4.3B the LCD eats every free pin. The RS485 receiver is
*already* a comparator with hysteresis (±200 mV, differential), on an
accessible terminal. No comparator chip needed.

If the sensor Rsense is connected to A, bias B to half of the voltage swing range of A using a resistor divider. This will provide it with the best noise immunity and the clearest signal.

On the ESP32-S3-RS485-CAN the RS485 port is isolated from the rest of the
board. A and B are measured against the port's own isolated ground, not the
board's, so that is the ground to tie to the sensor circuit and to return the
bias divider to. This wiring has not been tried on that board yet.

---

## NMEA 2000 Data

Everything on the panel is a *channel*: a value, its units, how long it stays
good, and where it came from. Whether a channel is measured here or received is
a build option, not a special case in the display code. The table lives in
`main/n2k/n2k_channels.c`.

**Rudder, PGN 127245.** With `CONFIG_N2K_RUDDER_LOCAL`, measured by the RF300
above and sent at 10 Hz. Otherwise received, from the instance set by
`CONFIG_N2K_RUDDER_INSTANCE`; a message carrying only an autopilot's commanded
angle, with the position marked not available, is ignored. Negative is port. A
sensor that uses the opposite sign shows as a gauge that moves the wrong way.

**In:** PGN 127488 (Engine Parameters, Rapid Update) for engine speed, shown on
a tachometer. The dial is 0-6000 rpm with no redline: the range suits a variety
of marine engines but a redline belongs to one particular engine, and a wrong
one is worse than none. Set `RPM_WARN_ABOVE` in `ui_engine_gauges.c` to get one.

**In:** PGN 127489 (Engine Parameters, Dynamic) feeds two channels, coolant
temperature and oil pressure. One message can feed any number of channels --
each reading the panel can draw is its own -- so a field that goes missing
blanks its own gauge while the others keep updating. Only engine instance 0 (a
single or port engine) is decoded: a twin-screw boat sends this PGN once per
engine, often from the same ECU, so the source address does not separate them.
See `N2K_ENGINE_INSTANCE` in `n2k_bridge.cpp`.

Engine temperature and pressure are in °F and psi. Set `N2K_ENGINE_UNITS_US` to
0 in `n2k_channels.h` for °C and kPa; the unit labels and conversions follow
from that switch, and so do the dial ranges and alarm points in
`ui_engine_gauges.c`. Only instance 0 is decoded for these too.

**In:** PGN 127250 (Vessel Heading), shown on the heading gauge. The PGN carries
a flag saying whether the heading is referenced to true or to magnetic north --
the two differ by the local variation, so the gauge always labels which one it
is showing rather than leaving it to be assumed. A heading is blanked after 3 s
of silence from its sender. If two devices send the same PGN, the first one
heard from keeps the channel until it goes quiet -- otherwise the readout
alternates between senders that disagree by a degree or two.

### Choosing gauges

The hamburger at the top left opens a drawer listing every channel that has a
gauge to draw it, with its PGN and a dot that lights green while data is
arriving -- so a gauge can be selected before its sender is powered up, and a
silent sender can be told apart from a missing one. Two gauges fit on screen;
with both slots full the remaining rows are disabled rather than letting a new
choice silently evict a gauge that is being watched. The selection is saved to
NVS a couple of seconds after the last change and restored on boot.

### Adding a PGN

Four small edits, none of them to layout or timer code:

1. An id in `n2k_channel_id_t` and a row in `s_channels[]`
   (`main/n2k/n2k_channels.c`) giving the key, PGN, display name, units and
   timeout.
2. A `case` in the receive handler in `main/n2k/n2k_bridge.cpp` that parses the
   message and calls `n2k_channels_publish()`. Add the PGN to
   `kReceiveMessages[]` too, so the device declares what it listens for.
3. A gauge. Anything that is a number between two bounds needs no new widget:
   write a `ui_dial_spec_t` and one `UI_DIAL_GAUGE_CLASS_DEFINE` line, as
   `main/ui/ui_engine_gauges.c` does. A reading that needs its own shape gets a
   widget exporting a `ui_gauge_class_t` -- see the adapter at the bottom of
   `main/ui/ui_heading_gauge.c`, two functions, create and update.
4. That class in `s_gauge_classes[]` in `main/ui/ui_main.c`.

The **key** is what the saved selection is stored under, so it has to be unique
per channel and must never be renamed once shipped. It cannot be the PGN:
several channels share 127489, and a PGN would not say which of them the user
chose.

Leave step 4 out and the channel is decoded and transmitted but stays out of the
menu, which is a reasonable place to stop until the widget exists.

Locally measured channels differ only in having a `pull` function in the table
instead of being published into: the value is fetched from its driver on demand
rather than cached, which is what keeps a local sensor's 100 Hz display path
intact. To make a channel local on some hardware, as the rudder is:

1. A `config N2K_<NAME>_LOCAL` in `main/Kconfig.projbuild`.
2. Its driver added to the sources under that option in `main/CMakeLists.txt`,
   and started in `app_main()`.
3. A `pull` function in `n2k_channels.c`, used for the channel's row when the
   option is set and `NULL` otherwise.
4. In `n2k_bridge.cpp`, the PGN moved from `kReceiveMessages[]` to
   `kTransmitMessages[]` and its receive `case` left out, and a send function
   added to `kTransmitters[]` -- all under the same option.

### Bus status indicator

The header line reports what the device can actually tell about its connection:

| Reading | Meaning |
| --- | --- |
| `offline` | The bridge did not start, or the CAN port failed to open |
| `bus off` | Controller in bus-off; recovery requested |
| `no response` | Frames go out, nothing acknowledges them -- unplugged drop cable, or no terminator |
| `claiming address` | Bus is healthy, ISO address claim still in progress |
| `online (addr N)` | Address claimed, controller error-active |

The error state of the CAN controller is what drives this, rather than waiting
for received traffic to dry up: a node alone on the wire climbs out of
error-active within a few transmit attempts, whereas a quiet-but-healthy bus
may send nothing for a minute between heartbeats. A *fault* is held for three
seconds before a better reading is believed, because a disconnected bus cycles
through bus-off and recovery continuously and would otherwise flicker. Claiming
an address is not held: it happens once at startup, finishes in about a quarter
of a second, and never oscillates.

---

## References

* **Official Wiki:** [Waveshare ESP32-S3-Touch-LCD-4.3 Wiki](https://www.waveshare.com/wiki/ESP32-S3-Touch-LCD-4.3)



## Performance Tuning

To optimize display performance and eliminate rendering stutter or system-load glitches, the following settings can be set in the 4.3B profile, `boards/esp32-s3-touch-lcd-4_3b.defaults`:

* **Isolate UI Task to Core 1:**
  ```config
  CONFIG_LVGL_PORT_TASK_CORE=1
  ```
  Moves the main UI thread off Core 0 (where Wi-Fi/Bluetooth stacks run).
* **Enable High Frequency Tick Timer:**
  ```config
  CONFIG_FREERTOS_HZ=1000
  ```
  Improves scheduling resolution for more responsive animations.
* **Bypass Assertion Verification:**
  ```config
  CONFIG_COMPILER_OPTIMIZATION_ASSERTIONS_DISABLE=y
  ```
  Disables runtime assertion checks within hot graphics routines.
* **Load Graphics Routines from IRAM:**
  ```config
  CONFIG_LV_ATTRIBUTE_FAST_MEM=y
  ```
  Keeps critical code path functions in fast internal SRAM instead of external flash.
* **Increase LCD DMA Bounce Buffer Height:**
  ```config
  CONFIG_LCD_RGB_BOUNCE_BUFFER_HEIGHT=120
  ```
  Prevents display flicker/corruptions due to PSRAM bus congestion.

---

## Decoding a CAN Capture

`tools/n2k_decode.py` turns a raw CAN capture into NMEA 2000 terms: it splits the
29-bit identifiers into PGN, priority and source address, and expands the PGNs
this project produces into named fields. Standard library only, no install step.

### Capturing

In SavvyCAN, **File > Save Captured Data**, saved as *Generic CSV* or *GVRET*.
The expected layout is `Time Stamp,ID,Extended,Bus,LEN,D1..D8`; the `Dir` column
that some SavvyCAN configurations add is handled too, since columns are located
by header name rather than fixed position. Timestamps are microseconds.

### Running

```sh
python tools/n2k_decode.py can_log.csv       # whole capture
python tools/n2k_decode.py can_log.csv --pgn 127245   # rudder frames only
python tools/n2k_decode.py can_log.csv --src 25       # one device only
```

`--pgn` and `--src` are repeatable, and combine as an AND. With no file
argument the capture is read from stdin, so it can sit in a pipe.

Each line is one frame:

```
  4312776925  src=25     bcast  pri=2  PGN 127245 Rudder   00 F8 FF 7F 48 D0 FF FF  instance=0 position=-70.0 deg order=n/a direction=no order
```

Standard-ID frames are skipped -- NMEA 2000 is extended-ID only, so anything
with an 11-bit identifier is something else sharing the wire.

PGNs 127245 (Rudder), 60928 (ISO Address Claim) and 59904 (ISO Request) are
expanded field by field; a handful more are named but print as raw bytes, and
anything unrecognised shows as a bare PGN number with its payload. Fields carrying
the NMEA 2000 "not available" value print as `n/a` rather than as `3276.7 deg`.

The per-PGN summary at the end goes to **stderr**, and the frames to stdout, so
redirecting the frames to a file still shows the totals on the terminal:

```sh
python tools/n2k_decode.py can_log.csv > frames.txt
```
# Screen capture

A display build can send what is on its screen to a computer over the USB
cable it is flashed through. `tools/fb_capture.py` asks for a frame and saves
it as a PNG.

```sh
python tools/fb_capture.py                     # auto-detects the board
python tools/fb_capture.py -p COM4 -o shots/home.png
python tools/fb_capture.py --count 10 --interval 2
python tools/fb_capture.py -c "show rudder heading" -c "set rudder -12" -o rudder.png
```

Run it with the ESP-IDF Python (it needs pyserial, which that environment
has), and with `idf.py monitor` closed: only one program can have the port.

| Option | Effect |
| --- | --- |
| `-p`, `--port` | Serial port. Default: the Espressif USB Serial/JTAG device plugged in; with several, the one that answers `fbcap?` (each is sent that line) |
| `-o`, `--output` | PNG path; `strftime` codes allowed. Default `fbcap-%Y%m%d-%H%M%S.png` |
| `-l`, `--level` | Deflate level used on the board, 1-9. Default 1 |
| `-n`, `--count`, `-i`, `--interval` | Take several captures, so many seconds apart (start to start); files get `-001`, `-002`, ... |
| `-t`, `--timeout` | Give up after this many seconds without data. Default 10 |
| `-v`, `--verbose` | Show the board's console output while capturing |
| `-c`, `--command` | Console command to send first (repeatable), e.g. `"show rudder heading"`, `"set rudder -12"`; see [Setting up a screen](#setting-up-a-screen). A command that restarts the board is waited out |
| `--settle` | Seconds to let the screen redraw after the commands. Default 0.5 |
| `--no-capture` | Only send the commands |
| `-w`, `--wait` | Wait up to this many seconds for the board to appear and answer first, e.g. just after flashing |

Each capture prints the file written, the compressed size and how long the
board spent. The exit code is 0 on success, 1 if a capture failed and 2 if the
port could not be used.

## Firmware

`CONFIG_SCREEN_CAPTURE` (on by default on display builds with the USB
Serial/JTAG console) builds `main/diag/screen_capture.c`. At start-up it
installs IDF's USB Serial/JTAG driver, so that the console can be read, and
starts a low-priority task that waits for a command line.

A capture:

1. **Snapshot.** `lvgl_port_snapshot()` (BSP) copies the panel's frame buffer,
   768 KB of RGB565 in PSRAM, into a second PSRAM buffer. It holds the LVGL
   mutex for the copy, so the copy is one whole frame, and only for the copy,
   so the UI pauses for that long (the board reports it as `snap_ms`).
2. **Compress.** The copy is deflated, row by row, with the miniz encoder in
   the ESP32-S3 ROM (`tdefl_*`, declared in `esp_rom/include/miniz.h`). It
   costs no flash. Its state, about 312 KB, is borrowed from PSRAM for the
   capture.
3. **Send.** Compressed output goes out as it is produced, 768 bytes to a line,
   so the compressed image is never held whole.

Logging is muted during steps 2 and 3, and the number of log writes dropped is
logged afterwards. Both buffers are freed when the capture ends.

### Setting up a screen

So that a capture can show any gauge in any state without anyone touching the
screen, the console also takes these commands (`main/ui/ui_dev.c`, built with
the same option):

| Command | Effect |
| --- | --- |
| `show <key> [<key>]` | Show these channels' gauges, as if picked from the menu. Keys: `rudder`, `heading`, `engine_speed`, `engine_temp`, `engine_oil_press` |
| `set <key> <value> [mag]` | Hold a channel at a value; `mag` makes a heading magnetic |
| `set <key> none` | Hold a channel at no data |
| `clear [<key>]` | Back to live data, for one channel or all |
| `page instruments\|autopilot` | Switch page, as the header buttons do |

A held value is seen only by the display: nothing is sent on the bus, and held
values are gone after a restart. `show` is saved like a choice from the menu.

### What is captured

The frame buffer the panel is scanning out: exactly what LVGL drew, before the
panel's own colour response. With tearing avoidance off (the 4.3B profile)
there is a single frame buffer. With it on, the snapshot takes the buffer most
recently handed to the panel. That path builds but has not been tried on the
board.

## Wire format

Text lines over the console, so a terminal stays usable and the host can pick
capture lines out of ordinary log output. Each line starts with `@FBCAP `; the
host looks for that prefix anywhere in a line, in case a log fragment lands in
front of it.

Host to board:

```
fbcap            capture at the default level (1)
fbcap <1-9>      capture at the given deflate level
fbcap?           ask whether this board can capture
<command>        one of the set-up commands above
```

A set-up command is answered `@FBCAP OK [text]` or `@FBCAP ERR <message>`, and
any other line with `@FBCAP ERR unknown command: ...`.

Board to host:

```
@FBCAP BEGIN v=1 w=800 h=480 fmt=rgb565le enc=zlib level=1
@FBCAP D <seq> <crc> <base64>
...
@FBCAP END raw=<bytes> comp=<bytes> chunks=<n> crc=<crc> snap_ms=<ms> send_ms=<ms>
```

or, at any point, `@FBCAP ERR <message>` and nothing further. `fbcap?` is
answered with a single line, `@FBCAP READY v=1 w=800 h=480`.

* `D` lines carry the zlib stream (RFC 1950, with its Adler-32) in order,
  numbered from 0. `<crc>` is the CRC-32 (zlib's) of that line's decoded bytes,
  in hex.
* `END` gives the totals and the CRC-32 of the whole stream. The host checks
  each line's CRC, that no line is missing, the totals, and the decompressed
  length (`w * h * 2`).
* Pixels are RGB565, row by row from the top left, each a little-endian 16-bit
  value with red in the top five bits.
* `v` is bumped on any change a version-1 reader would get wrong.

Each line is written to the driver's 4 KB TX ring in one call, so it cannot be
split by other console output. A line waits up to 1 s for room; if the host
stops reading, the board gives up and logs `Capture abandoned`.

## Cost when idle

One task blocked on the console (8 KB stack), and the console running through
the interrupt-driven driver with a 4 KB TX ring instead of writing straight to
the hardware FIFO. Nothing else runs until a command arrives.

## Not covered

* Touch input. A capture only reads the screen.
* Headless boards: no display, nothing to capture.
* Consoles other than USB Serial/JTAG. The option depends on
  `ESP_CONSOLE_USB_SERIAL_JTAG`.

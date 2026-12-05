#!/usr/bin/env python3
"""Capture the screen of a running display board as a PNG.

The firmware (CONFIG_SCREEN_CAPTURE, main/diag/screen_capture.c) answers the
console command "fbcap" with the frame on the panel, deflate-compressed and
sent as checksummed text lines. This sends the command, checks every line,
and writes the PNG. The wire format is in notes/screen-capture.md.

    python tools/fb_capture.py                     # find the board by itself
    python tools/fb_capture.py -p COM4 -o screen.png
    python tools/fb_capture.py --count 10 --interval 2
    python tools/fb_capture.py -c "show rudder" -c "set rudder -12" -o rudder.png

idf.py monitor must not be running: only one program can hold the port.

Needs pyserial, which the ESP-IDF Python environment already has; otherwise
standard library only.
"""

import argparse
import array
import base64
import datetime
import os
import struct
import sys
import time
import zlib

try:
    import serial
    import serial.tools.list_ports
except ImportError:
    sys.exit("pyserial is missing: run this with the ESP-IDF Python, or pip install pyserial")

PREFIX = b"@FBCAP "
PROTOCOL_VERSION = 1
ESPRESSIF_VID = 0x303A
USB_SERIAL_JTAG_PID = 0x1001

# How long a board restarted by a command gets to come back, and how long its
# screen then gets to finish drawing: the console answers before the UI has
# drawn its first frame, and commands sent then are lost on it.
RESTART_WAIT_S = 20
RESTART_SETTLE_S = 3

EXIT_CAPTURE_FAILED = 1
EXIT_PORT_PROBLEM = 2


class CaptureError(Exception):
    pass


# ---- Port --------------------------------------------------------------------

def probe(name, timeout=1.0):
    """True if the board on this port answers "fbcap?". Never raises."""
    try:
        with open_port(name) as port:
            port.reset_input_buffer()
            port.write(b"fbcap?\n")
            port.flush()
            for line in read_lines(port, timeout):
                if PREFIX + b"READY" in line:
                    return True
    except (CaptureError, TimeoutError, serial.SerialException):
        pass
    return False


def find_port():
    """The Espressif USB Serial/JTAG port to use, or an explanation.

    With one candidate, that one. With several -- say a display board and a
    headless one -- the one whose firmware answers the capture probe."""
    ports = [p for p in serial.tools.list_ports.comports() if p.vid == ESPRESSIF_VID]
    jtag = [p for p in ports if p.pid == USB_SERIAL_JTAG_PID]
    candidates = [p.device for p in (jtag or ports)]
    if not candidates:
        raise CaptureError("no Espressif USB device found; plug the board in, or give --port")
    if len(candidates) == 1:
        return candidates[0]
    ready = [name for name in candidates if probe(name)]
    if len(ready) == 1:
        return ready[0]
    if not ready:
        raise CaptureError(f"none of {', '.join(candidates)} answered the capture probe; is a display board "
                           "running firmware with CONFIG_SCREEN_CAPTURE, and is idf.py monitor closed? "
                           "Or choose a port with --port")
    raise CaptureError(f"several boards can capture ({', '.join(ready)}); choose one with --port")


def open_port(name):
    port = serial.Serial()
    port.port = name
    port.baudrate = 115200      # ignored by USB Serial/JTAG, required by pyserial
    port.timeout = 0.1
    # Opening with DTR/RTS asserted can reset the chip, or put it in the
    # bootloader. idf.py monitor clears both for the same reason.
    port.dtr = False
    port.rts = False
    try:
        port.open()
    except serial.SerialException as e:
        raise CaptureError(f"cannot open {name}: {e}\n"
                           "  If idf.py monitor (or another terminal) has the port, close it first.")
    return port


# ---- Protocol ----------------------------------------------------------------

def parse_fields(tokens):
    fields = {}
    for tok in tokens:
        key, sep, value = tok.partition(b"=")
        if sep:
            fields[key.decode()] = value.decode()
    return fields


def read_lines(port, idle_timeout):
    """Yields complete lines from the port; CaptureError after idle_timeout of silence."""
    pending = b""
    last_data = time.monotonic()
    while True:
        data = port.read(port.in_waiting or 1)
        if data:
            last_data = time.monotonic()
            pending += data
            *lines, pending = pending.split(b"\n")
            for line in lines:
                yield line.rstrip(b"\r")
        elif time.monotonic() - last_data > idle_timeout:
            raise TimeoutError


def capture(port, level, idle_timeout, verbose):
    """Asks for one frame. Returns (width, height, rgb565 bytes, END fields, seconds)."""
    port.reset_input_buffer()
    command = "fbcap" if level is None else f"fbcap {level}"
    started = time.monotonic()
    port.write(command.encode() + b"\n")
    port.flush()

    header = None
    chunks = []
    other_lines = []

    try:
        for line in read_lines(port, idle_timeout):
            at = line.find(PREFIX)
            if at < 0:
                # Console output from the firmware: shown with --verbose, and
                # kept for the error message if no capture arrives.
                text = line.decode(errors="replace")
                other_lines = (other_lines + [text])[-8:]
                if verbose:
                    print(f"  device: {text}", file=sys.stderr)
                continue

            tokens = line[at + len(PREFIX):].split(b" ")
            kind = tokens[0]

            if kind == b"ERR":
                raise CaptureError("board reported: " + b" ".join(tokens[1:]).decode(errors="replace"))

            if kind == b"BEGIN":
                header = parse_fields(tokens[1:])
                if int(header.get("v", 0)) != PROTOCOL_VERSION:
                    raise CaptureError(f"board speaks protocol v{header.get('v')}, this tool v{PROTOCOL_VERSION}")
                if header.get("fmt") != "rgb565le" or header.get("enc") != "zlib":
                    raise CaptureError(f"unsupported format: {header}")
                chunks = []
                continue

            if header is None:
                continue    # the tail of an earlier capture

            if kind == b"D":
                if len(tokens) != 4:
                    raise CaptureError(f"malformed data line {len(chunks)}")
                seq, crc, payload = int(tokens[1]), int(tokens[2], 16), tokens[3]
                if seq != len(chunks):
                    raise CaptureError(f"data line {len(chunks)} missing (got {seq} next)")
                try:
                    chunk = base64.b64decode(payload, validate=True)
                except ValueError:
                    raise CaptureError(f"data line {seq} is not valid base64")
                if zlib.crc32(chunk) != crc:
                    raise CaptureError(f"data line {seq} failed its CRC")
                chunks.append(chunk)
                continue

            if kind == b"END":
                end = parse_fields(tokens[1:])
                elapsed = time.monotonic() - started
                break
    except TimeoutError:
        hint = ""
        if header is None:
            hint = ("\n  Is the firmware built with CONFIG_SCREEN_CAPTURE, and running (not in the bootloader)?")
            if other_lines:
                hint += "\n  Last console output:\n    " + "\n    ".join(other_lines)
        raise CaptureError(f"no {'reply' if header is None else 'end of capture'} within {idle_timeout:g} s{hint}")

    stream = b"".join(chunks)
    if int(end["chunks"]) != len(chunks) or int(end["comp"]) != len(stream):
        raise CaptureError(f"incomplete: got {len(chunks)} lines / {len(stream)} bytes, "
                           f"board sent {end['chunks']} / {end['comp']}")
    if zlib.crc32(stream) != int(end["crc"], 16):
        raise CaptureError("compressed stream failed its overall CRC")

    width, height = int(header["w"]), int(header["h"])
    raw = zlib.decompress(stream)
    if len(raw) != width * height * 2 or len(raw) != int(end["raw"]):
        raise CaptureError(f"decompressed to {len(raw)} bytes, expected {width * height * 2}")
    end["level"] = header.get("level", "?")
    return width, height, raw, end, elapsed


def send_command(port, command, timeout):
    """Sends one console command and returns the board's OK text."""
    port.reset_input_buffer()
    port.write(command.encode() + b"\n")
    port.flush()
    try:
        for line in read_lines(port, timeout):
            at = line.find(PREFIX)
            if at < 0:
                continue
            kind, _, rest = line[at + len(PREFIX):].decode(errors="replace").partition(" ")
            if kind == "OK":
                return rest
            if kind == "ERR":
                raise CaptureError(f"'{command}': {rest}")
    except TimeoutError:
        raise CaptureError(f"'{command}': no reply within {timeout:g} s; is the firmware recent enough?")


def wait_for_board(port_name, seconds):
    """Waits until the board (on port_name, or found by itself) answers the probe."""
    deadline = time.monotonic() + seconds
    while True:
        try:
            name = port_name or find_port()
            if probe(name):
                return name
        except CaptureError:
            pass
        if time.monotonic() > deadline:
            raise CaptureError(f"board did not answer within {seconds:g} s")
        time.sleep(0.5)


# ---- PNG ---------------------------------------------------------------------

def _rgb565_table():
    """Every RGB565 value as its 3-byte RGB888 expansion."""
    r5 = [(v * 255 + 15) // 31 for v in range(32)]
    g6 = [(v * 255 + 31) // 63 for v in range(64)]
    return [bytes((r5[v >> 11], g6[(v >> 5) & 0x3F], r5[v & 0x1F])) for v in range(65536)]


def write_png(path, width, height, rgb565):
    pixels = array.array("H")
    pixels.frombytes(rgb565)
    if sys.byteorder == "big":
        pixels.byteswap()           # the board's pixels are little-endian
    table = _rgb565_table()
    rows = []
    for y in range(height):
        row = pixels[y * width:(y + 1) * width]
        rows.append(b"\x00" + b"".join(map(table.__getitem__, row)))   # filter 0: none

    def chunk(kind, data):
        body = kind + data
        return struct.pack(">I", len(data)) + body + struct.pack(">I", zlib.crc32(body))

    png = (b"\x89PNG\r\n\x1a\n"
           + chunk(b"IHDR", struct.pack(">IIBBBBB", width, height, 8, 2, 0, 0, 0))
           + chunk(b"IDAT", zlib.compress(b"".join(rows), 9))
           + chunk(b"IEND", b""))
    directory = os.path.dirname(path)
    if directory:
        os.makedirs(directory, exist_ok=True)
    with open(path, "wb") as f:
        f.write(png)


# ---- Main --------------------------------------------------------------------

def output_path(pattern, index, count, now):
    path = now.strftime(pattern)
    if count > 1:
        stem, ext = os.path.splitext(path)
        path = f"{stem}-{index + 1:03d}{ext}"
    return path


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("-p", "--port",
                    help="serial port (default: the Espressif USB Serial/JTAG device; "
                         "if there are several, the one that answers)")
    ap.add_argument("-o", "--output", default="fbcap-%Y%m%d-%H%M%S.png",
                    help="PNG to write; strftime codes allowed (default: %(default)s)")
    ap.add_argument("-l", "--level", type=int, choices=range(1, 10), metavar="1-9",
                    help="deflate level on the board (default: the firmware's, 1)")
    ap.add_argument("-n", "--count", type=int, default=1, help="number of captures (default: 1)")
    ap.add_argument("-i", "--interval", type=float, default=1.0,
                    help="seconds between captures, start to start (default: 1)")
    ap.add_argument("-t", "--timeout", type=float, default=10.0,
                    help="give up after this many seconds without data (default: 10)")
    ap.add_argument("-v", "--verbose", action="store_true", help="show the board's console output")
    ap.add_argument("-c", "--command", action="append", default=[], metavar="CMD",
                    help="console command to send first, e.g. \"show rudder heading\" or "
                         "\"set rudder -12\" (repeatable; see main/ui/ui_dev.h). A command that "
                         "restarts the board is waited out")
    ap.add_argument("--settle", type=float, default=0.5,
                    help="seconds to let the screen redraw after the commands (default: 0.5)")
    ap.add_argument("--no-capture", action="store_true", help="only send the commands")
    ap.add_argument("-w", "--wait", type=float, default=0.0,
                    help="wait up to this many seconds for the board to appear and answer, "
                         "e.g. just after flashing (default: don't wait)")
    args = ap.parse_args()

    try:
        port_name = wait_for_board(args.port, args.wait) if args.wait > 0 else (args.port or find_port())
        port = open_port(port_name)
        for command in args.command:
            reply = send_command(port, command, args.timeout)
            print(f"{command}: OK {reply}".rstrip())
            if "restarting" in reply:
                port.close()
                port_name = wait_for_board(args.port, max(args.wait, RESTART_WAIT_S))
                time.sleep(RESTART_SETTLE_S)
                port = open_port(port_name)
    except CaptureError as e:
        print(f"error: {e}", file=sys.stderr)
        return EXIT_PORT_PROBLEM
    except serial.SerialException as e:
        print(f"error: port failed: {e}", file=sys.stderr)
        return EXIT_PORT_PROBLEM

    if args.no_capture:
        port.close()
        return 0
    if args.command:
        time.sleep(args.settle)

    failures = 0
    with port:
        for i in range(args.count):
            started = time.monotonic()
            path = output_path(args.output, i, args.count, datetime.datetime.now())
            try:
                width, height, raw, end, elapsed = capture(port, args.level, args.timeout, args.verbose)
                write_png(path, width, height, raw)
            except CaptureError as e:
                failures += 1
                print(f"error: {e}", file=sys.stderr)
            except serial.SerialException as e:
                print(f"error: port {port_name} failed: {e}", file=sys.stderr)
                return EXIT_PORT_PROBLEM
            else:
                print(f"{os.path.abspath(path)}  {width}x{height}, {int(end['raw']) // 1024} KB -> "
                      f"{int(end['comp']) / 1024:.1f} KB (level {end['level']}); "
                      f"board: snapshot {end['snap_ms']} ms, compress+send {end['send_ms']} ms; "
                      f"total {elapsed:.2f} s")
            if i + 1 < args.count:
                time.sleep(max(0.0, args.interval - (time.monotonic() - started)))

    return EXIT_CAPTURE_FAILED if failures else 0


if __name__ == "__main__":
    sys.exit(main())

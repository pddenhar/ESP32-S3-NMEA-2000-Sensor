# Decoding a CAN capture

`tools/n2k_decode.py` turns a raw CAN capture into NMEA 2000 terms. It splits
the 29-bit identifiers into PGN, priority and source address, and expands the
PGNs this project produces into named fields. It uses only the standard
library, so there is no install step.

## Capturing

In SavvyCAN, use **File > Save Captured Data**, and save as *Generic CSV* or
*GVRET*.

The expected layout is `Time Stamp,ID,Extended,Bus,LEN,D1..D8`. Some SavvyCAN
configurations add a `Dir` column. That is handled too, because columns are
found by header name rather than by fixed position. Timestamps are in
microseconds.

## Running

```sh
python tools/n2k_decode.py can_log.csv                # whole capture
python tools/n2k_decode.py can_log.csv --pgn 127245   # rudder frames only
python tools/n2k_decode.py can_log.csv --src 25       # one device only
```

* `--pgn` and `--src` are repeatable. When both are given, a frame must match
  both.
* With no file argument the capture is read from stdin, so the decoder can sit
  in a pipe.

Each line is one frame:

```
  4312776925  src=25     bcast  pri=2  PGN 127245 Rudder   00 F8 FF 7F 48 D0 FF FF  instance=0 position=-70.0 deg order=n/a direction=no order
```

## What is decoded

* Standard-ID frames are skipped. NMEA 2000 uses only extended IDs, so a frame
  with an 11-bit identifier is something else sharing the wire.
* These PGNs are expanded field by field:
  * 127245 (Rudder)
  * 60928 (ISO Address Claim)
  * 59904 (ISO Request)
* A handful more PGNs are named but print as raw bytes. Anything unrecognised
  shows as a bare PGN number with its payload.
* Fields that hold the NMEA 2000 "not available" value print as `n/a` rather
  than as, say, `3276.7 deg`.

## Output

The per-PGN summary at the end goes to **stderr**, and the frames go to
stdout. Redirecting the frames to a file therefore still shows the totals on
the terminal:

```sh
python tools/n2k_decode.py can_log.csv > frames.txt
```

**TODO:** the autopilot's PGNs (127501, 127502, 127237, 65288, 126208 and
126998) are not expanded yet; 126998 is only named. Expanding them would help
with the dock checks in [autopilot-ydap04.md](autopilot-ydap04.md).

# Autopilot (Yacht Devices YDAP-04)

Built with `APP_AUTOPILOT`. How to use the page is in the main readme. This
note covers the protocol, the code layout, the design decisions, and what is
still to be checked on the boat.

**Status:** written from the YDAP-04 installation and user manuals (firmware
1.06). None of it has been tested against a real YDAP-04 yet.

## Code layout

None of this code is built without the option.

| File | Contents |
| --- | --- |
| `main/autopilot/autopilot.h` | C interface between the screens and the protocol: state, commands and their acknowledgements, the settings queue, the settings and calibration tables |
| `main/autopilot/ap_ydap04.cpp` | YDAP-04 backend. Runs as a bus module in the NMEA 2000 task |
| `main/autopilot/ap_ydap04_tables.c` | The curated settings list and the calibration steps |
| `main/autopilot/ap_bus.h` | Exports the bus module to `n2k_bridge.cpp` |
| `main/ui/ui_autopilot.c` | The page, the tab bar, STANDBY, the Control tab and the header chip |
| `main/ui/ui_ap_button.c` | Tap and hold buttons |
| `main/ui/ui_ap_settings.c` | Settings tab |
| `main/ui/ui_ap_calibration.c` | Calibration tab (`AUTOPILOT_CALIBRATION`) |
| `main/ui/ui_ap_internal.h` | Helpers shared by the `ui_ap*` files |

The bus side plugs into the bridge as a bus module (`main/n2k/n2k_module.h`;
see [n2k-channels.md](n2k-channels.md#bus-modules)). Calls from the UI take a
spinlock and queue their work, and the module sends it from `on_tick`.

## Protocol

| What | How |
| --- | --- |
| Finding it | Address claim with manufacturer 717 (Yacht Devices), class/function 40/150. While none is known, the display broadcasts a request for address claims every 10 s. An unknown sender of 127501 or 127237 is asked directly, at most every 2 s |
| Losing it | Forgotten after 120 s of silence, or on an address conflict. Controls are disabled when it has not been heard from in 15 s |
| Commands | PGN 127502 to switch bank `AUTOPILOT_DS_BANK` (default 5): one switch set to 1, the rest to 3 ("no action") |
| Mode and acknowledgement | PGN 127501 from the same bank, sent every 10 s and on change. A command's switch goes ON (accepted) and then OFF (done), or OFF straight away (refused) |
| Course, heading, rudder order | PGN 127237. The wind target is Track minus Vessel Heading. Steering mode 1 (factory test) shows as the drive test |
| Alarm name | Raymarine PGN 65288: byte 3 is the status, byte 4 the alarm ID. If no ID has arrived 1.5 s after the alarm switch goes on, the display asks `YD:ERR` |
| Settings and calibration | `YD:` commands are written to installation description 2 with a PGN 126208 Command for PGN 126998. The answer is read back with an ISO request (59904) for 126998: first after 250 ms, then every 500 ms, giving up after 4 s. One command at a time |

Switches in the bank:

| Switch | Function |
| --- | --- |
| 1 | STANDBY |
| 2 | AUTO |
| 3 | WIND |
| 4 | TRACK |
| 5 / 6 | +1° / -1° (`AUTOPILOT_SWAP_ADJUST` swaps them) |
| 7 / 8 | +10° / -10° (likewise) |
| 9 | Tack: command and status |
| 10 | Alarm: dismiss and status |
| 13 | HEADING HOLD |
| 14 | MANUAL (not used) |
| 15 | HOME |

## Design decisions

* **The AUTO button follows the unit's own AUTO button.** On discovery the
  display asks `YD:AUTO` to learn whether AUTO selects AUTO (no drift,
  switch 2) or HEADING HOLD (switch 13), and sends that switch.
* **MANUAL is left out.** A touch screen is a poor way to steer.
* **One TACK button**, using the autopilot's opposite-tack command (switch 9),
  instead of separate port and starboard buttons.
* **The screen shows only what the autopilot reports**, never what was pressed.
  A mode command counts as done when 127501 reports the new mode.
* **Commands are never sent late.**
  * When the bus goes offline, queued commands and settings are dropped.
  * A command that fails to send is dropped and reported as `no reply`.
  * A settings command that fails to send is reported as not sent.
  * Neither is retried.
  * `YD:AP` and `YD:LEARN_*` commands go to the front of the settings queue,
    ahead of any reads still waiting.
* **Settings left out on purpose** (still reachable through CAN Log Viewer):
  the RESET commands, POLARITY, BANG, RUDDER_CHECK, TURN_SWAP, DRIVE_* writes,
  source selection (SRC*), BANK (changing it would cut the panel off from the
  autopilot), CZone, SIM and REMOTE.
* **A setting cannot be changed until its value has been read**, and it is read
  back after every write.
* **Calibration** can only be started from STANDBY, with nothing else running.
  The page infers the outcome from the protocol:
  * PASSED: the mode changes to the step's end mode (STANDBY for CAL 1 and 2,
    AUTO for CAL 3 and 4) at least 3 s after the start.
  * FAILED: the step's failure alarm (62-65) is raised.
  * ABORTED: the mode goes to STANDBY.
* **Settings and Calibration tabs are built on first open.** See
  [performance-tuning.md](performance-tuning.md#startup-time).

## TODO: check on the boat

Check these at the dock before relying on the page:

1. **Course-change direction.** The two manuals disagree on which of switches
   5/6 and 7/8 is +1 and which is -1. The default follows the installation
   manual. If Stbd 1 turns the target to port, enable `AUTOPILOT_SWAP_ADJUST`.
2. **Settings replies.** The manual describes the DONE/FAIL reply only as it
   appears in CAN Log Viewer, not how it looks on the bus. Check that:
   * reading a setting shows a value, not `no reply`;
   * SET reports `saved`;
   * the YDAP accepts the 126208 write at all.
3. **Off-heading alarm name.** The command table calls it `ALARM_ANGLE`, the
   alarm list `ALARM_HDG`. If that row says `can't read`, change
   `YD_OFF_HEADING_ALARM` in `ap_ydap04_tables.c`.
4. **Telemetry.** Check that target and heading appear in AUTO. They come from
   PGN 127237, and the manual does not say how often it is sent.
5. **Calibration progress.** Check the outcome rules above against what the
   unit actually does. Listen for the beeps the manual describes, and use
   *Read results* to confirm.
6. **PGN 65288 layout.** Check that the alarm ID is in byte 4.

A YDAP that ignores the commands is safe: nothing changes on screen, and each
press reports `no reply` or `refused`.

## Later

* Bench-test against a YDAP-04 on a desk bus before the dock checks.
* Decode the autopilot PGNs in `tools/n2k_decode.py` (see
  [can-decoder.md](can-decoder.md)).

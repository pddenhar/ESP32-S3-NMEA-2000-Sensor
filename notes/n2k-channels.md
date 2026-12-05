# NMEA 2000 channels and gauges

Everything on the panel is a *channel*: a value, its units, how long it stays
good, and where it came from. Whether a channel is measured here or received
from the bus is a build option, not a special case in the display code. The
table lives in `main/n2k/n2k_channels.c`.

## PGNs handled

**Rudder, PGN 127245.**
* With `CONFIG_N2K_RUDDER_LOCAL`, it is measured by the RF300 driver (see
  [rudder-sensor.md](rudder-sensor.md)) and sent at 10 Hz.
* Otherwise it is received from the instance set by
  `CONFIG_N2K_RUDDER_INSTANCE`.
* A message that carries only an autopilot's commanded angle, with the
  position marked not available, is ignored.
* Negative is port. A sensor that uses the opposite sign shows as a gauge that
  moves the wrong way.
* With the autopilot module built, 127245 from the autopilot's own address is
  dropped before it reaches the rudder channel, so its echo is never shown as
  the rudder position.

**Engine speed, PGN 127488 (Engine Parameters, Rapid Update).**
* Shown on a tachometer with a 0-6000 rpm dial and no redline. That range suits
  a variety of marine engines, but a redline belongs to one particular engine,
  and a wrong one is worse than none.
* Set `RPM_WARN_ABOVE` in `ui_engine_gauges.c` to add one.

**Coolant temperature and oil pressure, PGN 127489 (Engine Parameters, Dynamic).**
* One message can feed any number of channels, so each reading the panel can
  draw is its own channel. A field that goes missing blanks its own gauge while
  the others keep updating.
* Only engine instance 0 (a single or port engine) is decoded. A twin-screw
  boat sends this PGN once per engine, often from the same ECU, so the source
  address does not tell the engines apart. See `N2K_ENGINE_INSTANCE` in
  `n2k_bridge.cpp`.
* Units are °F and psi. Set `N2K_ENGINE_UNITS_US` to 0 in `n2k_channels.h` for
  °C and kPa. The unit labels, conversions, dial ranges and alarm points in
  `ui_engine_gauges.c` all follow from that switch.

**Heading, PGN 127250 (Vessel Heading).**
* The PGN carries a flag saying whether the heading is relative to true or to
  magnetic north. The two differ by the local variation, so the gauge always
  labels which one it is showing.
* A heading is blanked after 3 s of silence from its sender.
* If two devices send this PGN, the first one heard keeps the channel until it
  goes quiet. Otherwise the readout would alternate between senders that
  disagree by a degree or two.

## Gauge selection

The drawer lists every channel that has a gauge to draw it.

* Each row shows the channel's PGN and a dot that lights green while data is
  arriving. A gauge can therefore be selected before its sender is powered up,
  and a silent sender can be told apart from a missing one.
* Two gauges fit on screen. With both slots full, the remaining rows are
  disabled, so a new choice never silently replaces a gauge that is being
  watched.
* The selection is saved to NVS a couple of seconds after the last change and
  restored on boot (`ui_prefs.c`).

## Adding a PGN

Four small edits, none of them to layout or timer code:

1. An id in `n2k_channel_id_t` and a row in `s_channels[]`
   (`main/n2k/n2k_channels.c`), giving the key, PGN, display name, units and
   timeout.
2. A `case` in the receive handler in `main/n2k/n2k_bridge.cpp` that parses the
   message and calls `n2k_channels_publish()`. Add the PGN to
   `kReceiveMessages[]` too, so the device declares what it listens for.
3. A gauge.
   * Anything that is a number between two bounds needs no new widget. Write a
     `ui_dial_spec_t` and one `UI_DIAL_GAUGE_CLASS_DEFINE` line, as
     `main/ui/ui_engine_gauges.c` does.
   * A reading that needs its own shape gets a widget that exports a
     `ui_gauge_class_t`, with two functions: create and update. See the adapter
     at the bottom of `main/ui/ui_heading_gauge.c`.
4. That class in `s_gauge_classes[]` in `main/ui/ui_main.c`.

The **key** is what the saved selection is stored under. It has to be unique
per channel, and it must never be renamed once shipped. It cannot be the PGN:
several channels share 127489, and a PGN would not say which of them the user
chose.

Leave step 4 out and the channel is decoded and transmitted but stays out of
the menu. That is a reasonable place to stop until the widget exists.

## Making a channel local

A locally measured channel differs only in having a `pull` function in the
table instead of being published into. The value is fetched from its driver on
demand rather than cached, which keeps a local sensor's 100 Hz display path
intact. To make a channel local on some hardware, as the rudder is:

1. A `config N2K_<NAME>_LOCAL` in `main/Kconfig.projbuild`.
2. Its driver added to the sources under that option in `main/CMakeLists.txt`,
   and started in `app_main()`.
3. A `pull` function in `n2k_channels.c`, used for the channel's row when the
   option is set and `NULL` otherwise.
4. In `n2k_bridge.cpp`, under the same option:
   * move the PGN from `kReceiveMessages[]` to `kTransmitMessages[]`;
   * leave its receive `case` out;
   * add a send function to `kTransmitters[]`.

## Bus modules

A feature that needs its own traffic (sending as well as receiving, or
requests and replies) plugs into the bridge as a *bus module*
(`main/n2k/n2k_module.h`). A module gives:

* the PGNs it sends and receives, which are merged into the device's declared
  lists;
* an `on_msg` hook, which sees each message before the channel decoder and can
  consume it;
* an `on_tick` hook, called every loop of the NMEA 2000 task.

`tNMEA2000` is not thread-safe, so every send has to happen in that task. UI
code queues requests, and the module sends them from `on_tick`. Modules are
listed in `kModules[]` in `n2k_bridge.cpp`, each under its own Kconfig option.
The autopilot is the first; see [autopilot-ydap04.md](autopilot-ydap04.md).

# Boards and build configuration

## How board profiles work

The root `CMakeLists.txt` reads a `BOARD` cache variable (default
`esp32-s3-touch-lcd-4_3b`) and checks it against the files in `boards/`. It
then sets:

* `SDKCONFIG_DEFAULTS` to `sdkconfig.defaults` followed by
  `boards/<board>.defaults`, so the profile overrides the shared defaults.
* `SDKCONFIG` to `sdkconfig.<board>` in the project root.

Because each board has its own `sdkconfig.<board>`, switching boards never
carries settings over from another board. The build directory caches `BOARD`,
so later commands need only `-B`.

A profile only seeds `sdkconfig.<board>` the first time that board is built.
After editing a profile, delete the board's `sdkconfig.<board>` so it is
regenerated, or make the same change with `idf.py -B <dir> menuconfig`.

The per-board `sdkconfig.*` files are git-ignored. The profiles in `boards/`
are the source of truth.

The NMEA2000 library still declares `cmake_minimum_required(VERSION 3.0)`,
which CMake 4 rejects. The root `CMakeLists.txt` raises
`CMAKE_POLICY_VERSION_MINIMUM` on its behalf. It does this both as a cache
entry and as an environment variable, because IDF's component-scan
`cmake -P` process does not inherit the cache.

## Minimal build

The root `CMakeLists.txt` sets `MINIMAL_BUILD`, so only `main` and the
components it requires (directly or indirectly) are built, not all of ESP-IDF.
That keeps the Wi-Fi, Bluetooth, networking and filesystem stacks out of the
build, and with them a set of CMake warnings they raise about each other.

The flip side: a new ESP-IDF component used from `main` has to be added to
`REQUIRES` in `main/CMakeLists.txt`, or its headers will not be found.

## Adding a board

Copy the closest profile in `boards/` to `boards/<name>.defaults` and set its
pins, PSRAM and role. A board that differs only in those needs no other
changes.

The display is tied to the 4.3B, whose panel pins live in
`components/waveshare_esp32_s3_touch_lcd_4_3`. Any other board builds headless.

## Headless builds

On a headless build the display component is still compiled, because ESP-IDF
resolves component dependencies before it reads `sdkconfig`. Nothing calls it,
so it does not end up in the image.

A headless build with no local sensor has nothing to do, so it is made to fail
at compile time.

## Compile-time features

Each optional feature is a Kconfig option in `main/Kconfig.projbuild`. Its
sources are added in `main/CMakeLists.txt` only when the option is set, so a
build without the feature does not compile its code at all. Examples:
`N2K_RUDDER_LOCAL` adds `sensors/rudder_sensor.c`, and `APP_AUTOPILOT` adds
`autopilot/` and `ui/ui_a*`.

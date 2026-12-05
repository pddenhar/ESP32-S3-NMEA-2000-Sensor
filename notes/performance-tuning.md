# Display performance tuning

These settings can remove rendering stutter and glitches under system load.
They are not set by default. Add them to the 4.3B profile,
`boards/esp32-s3-touch-lcd-4_3b.defaults`, and then regenerate the board's
`sdkconfig` (see [boards-and-config.md](boards-and-config.md)).

* **Run the UI task on core 1:**
  ```config
  CONFIG_LVGL_PORT_TASK_CORE=1
  ```
  Moves the main UI thread off core 0, where the Wi-Fi and Bluetooth stacks
  run.
* **Raise the FreeRTOS tick rate:**
  ```config
  CONFIG_FREERTOS_HZ=1000
  ```
  Finer scheduling resolution for more responsive animations.
* **Disable assertions:**
  ```config
  CONFIG_COMPILER_OPTIMIZATION_ASSERTIONS_DISABLE=y
  ```
  Removes runtime assertion checks from hot graphics routines.
* **Run LVGL's hot functions from IRAM:**
  ```config
  CONFIG_LV_ATTRIBUTE_FAST_MEM=y
  ```
  Keeps critical-path functions in fast internal SRAM instead of external
  flash.
* **Increase the LCD DMA bounce buffer height:**
  ```config
  CONFIG_LCD_RGB_BOUNCE_BUFFER_HEIGHT=120
  ```
  Prevents flicker and corruption caused by PSRAM bus congestion.

## Startup time

The autopilot's Settings and Calibration tabs are built the first time each is
opened, not at boot. Building them at boot added about 1.5 s before the first
screen appeared, because LVGL object creation slows as the object tree grows.
With them deferred, the UI builds in about 0.13 s.

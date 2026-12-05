# Display performance tuning

Settings that affect rendering stutter and glitches under system load. Unless
noted, they live in the 4.3B profile, `boards/esp32-s3-touch-lcd-4_3b.defaults`.
After changing one, regenerate the board's `sdkconfig` (see
[boards-and-config.md](boards-and-config.md)).

| Setting | State | Effect |
| --- | --- | --- |
| `CONFIG_LVGL_PORT_TASK_CORE=1` | On | Runs the UI task on core 1, away from core 0, where the system tasks run |
| `CONFIG_FREERTOS_HZ=1000` | On (`sdkconfig.defaults`) | Finer scheduling resolution for smoother animation |
| `CONFIG_COMPILER_OPTIMIZATION_ASSERTIONS_DISABLE=y` | On | Removes runtime assertion checks from hot graphics routines |
| `CONFIG_LCD_RGB_BOUNCE_BUFFER_HEIGHT` | 20 | Rows of the DMA bounce buffer between PSRAM and the LCD. Raising it (e.g. to 120) guards against flicker from PSRAM bus congestion, at the cost of internal RAM |
| `CONFIG_LV_ATTRIBUTE_FAST_MEM_USE_IRAM` | Off; cannot be turned on | Would run LVGL's hot functions from IRAM. With LVGL 9.6 and GCC 15 it fails to compile: `lv_draw_sw_blend_to_a8.c` ends up putting a function in two IRAM sections |

## Startup time

The autopilot's Settings and Calibration tabs are built the first time each is
opened, not at boot. Building them at boot added about 1.5 s before the first
screen appeared, because LVGL object creation slows as the object tree grows.
With them deferred, the UI builds in about 0.13 s.

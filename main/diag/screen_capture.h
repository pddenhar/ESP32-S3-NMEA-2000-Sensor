#pragma once

#include "esp_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Screen capture over the USB console.
 *
 * Listens on the USB Serial/JTAG console for the line "fbcap" (optionally
 * "fbcap <level>", level 1-9) and answers with the frame on the panel,
 * deflate-compressed, as text lines that tools/fb_capture.py turns into a
 * PNG. "fbcap?" gets a one-line READY reply, so the host can tell which of
 * several boards can capture. The wire format is described in
 * notes/screen-capture.md.
 *
 * Switches the console to IDF's interrupt-driven USB Serial/JTAG driver, which
 * is what makes it readable; log output carries on as before.
 *
 * Call once, after lvgl_port_init() has succeeded.
 */
esp_err_t screen_capture_start(void);

#ifdef __cplusplus
}
#endif

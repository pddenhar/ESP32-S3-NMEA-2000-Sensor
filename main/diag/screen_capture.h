#pragma once

#include <stddef.h>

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

/**
 * Handler for console lines other than the capture commands, so a host can
 * set the panel up before it captures (see ui_dev.h).
 *
 * Returns 1 when the line was a command and succeeded, -1 when it was one and
 * failed, 0 when it is not a command at all. @p reply, @p reply_len bytes, may
 * be filled with a short message either way. The board answers
 * "@FBCAP OK [reply]" or "@FBCAP ERR <reply>"; lines that are not commands
 * get "@FBCAP ERR unknown command" only when they look meant for it (a
 * handler is installed), and are otherwise ignored.
 *
 * Runs in the capture task: take the LVGL lock before touching the UI.
 */
typedef int (*screen_capture_command_cb_t)(const char *line, char *reply, size_t reply_len);

/** Install the handler; NULL removes it. */
void screen_capture_set_command_handler(screen_capture_command_cb_t handler);

#ifdef __cplusplus
}
#endif

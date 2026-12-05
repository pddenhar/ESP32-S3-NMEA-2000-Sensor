#pragma once

#include "lvgl.h"
#include "n2k_channels.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Build the application screen on the active display.
 *
 * The panel is a header, a row of gauge tiles, and a drawer for choosing which
 * channels those tiles show. Nothing here knows what any particular gauge looks
 * like or where its data comes from: tiles are built from the channel table in
 * n2k_channels.h through the gauge classes in ui_gauge.h, and the selection is
 * restored from NVS (see ui_prefs.h).
 *
 * Must be called with the LVGL lock held.
 */
void ui_main_create(void);

/** Most gauge tiles shown at once. */
#define UI_MAIN_MAX_TILES 2

/**
 * Show these channels' gauges, as if picked from the menu (and saved the same
 * way). Channels without a gauge are skipped. LVGL lock held.
 */
void ui_main_show_channels(const n2k_channel_id_t *ids, int count);

/**
 * Switch to the autopilot page or back to the instruments, as the header's
 * buttons do. Does nothing without CONFIG_APP_AUTOPILOT. LVGL lock held.
 */
void ui_main_show_autopilot(bool autopilot);

#ifdef __cplusplus
}
#endif

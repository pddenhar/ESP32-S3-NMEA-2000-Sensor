#pragma once

#include <stdbool.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * The Autopilot page (CONFIG_APP_AUTOPILOT): Control, Settings and, with
 * CONFIG_AUTOPILOT_CALIBRATION, Calibration tabs, with STANDBY on screen on
 * every one of them.
 *
 * @param parent       the screen
 * @param y, height    the area below the header the page fills
 * @param header_label label in the header's Autopilot button; kept showing
 *                     the mode, so it is visible from the gauges too
 *
 * Created hidden. LVGL lock held, as for all of the UI.
 */
void ui_autopilot_create(lv_obj_t *parent, int32_t y, int32_t height, lv_obj_t *header_label);

void ui_autopilot_set_visible(bool visible);

#ifdef __cplusplus
}
#endif

#pragma once

#include <stdbool.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Buttons for the autopilot pages.
 *
 * Two kinds. A tap button fires once when released over it. A hold button
 * fires once on release, and only if it was held for UI_AP_HOLD_MS: anything
 * that makes the autopilot steer by itself is a hold button, so a brush of
 * the screen cannot engage it.
 *
 * A hold button has to show that it has noticed the touch straight away,
 * or a tap that did nothing looks like a broken button. From the moment it is
 * pressed a bar fills across it; when full it turns green and the caption
 * says RELEASE. Let go early and the caption says HOLD LONGER for a moment.
 *
 * Neither kind repeats, and a finger that slides off cancels the press.
 */

#define UI_AP_HOLD_MS 300

typedef void (*ui_ap_button_cb_t)(void *user_data);

/**
 * @param caption small text under the label; NULL for none. A hold button
 *                with no caption gets "HOLD".
 * @param accent  colour of the fill and of the "active" outline.
 */
lv_obj_t *ui_ap_button_create(lv_obj_t *parent, const char *text, const char *caption,
                              bool hold, lv_color_t accent, ui_ap_button_cb_t cb,
                              void *user_data);

/** Greys the button out and stops it responding. Cancels a press in progress. */
void ui_ap_button_set_enabled(lv_obj_t *button, bool enabled);

/** Outlines the button, e.g. the button for the mode the autopilot is in. */
void ui_ap_button_set_active(lv_obj_t *button, bool active);

void ui_ap_button_set_text(lv_obj_t *button, const char *text);

/** Label font; the default is Montserrat 16. */
void ui_ap_button_set_font(lv_obj_t *button, const lv_font_t *font);

/** Sets @p label's text only if it differs: LVGL redraws on every set. */
void ui_ap_label_set(lv_obj_t *label, const char *text);

#ifdef __cplusplus
}
#endif

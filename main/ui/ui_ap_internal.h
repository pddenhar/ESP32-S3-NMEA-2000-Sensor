#pragma once

/* Shared between the autopilot page's files; not used outside them. */

#include "lvgl.h"
#include "sdkconfig.h"

#include "autopilot.h"

#ifdef __cplusplus
extern "C" {
#endif

#define UI_AP_PAD 12

/* Colour for a mode: green steering, white standby, amber anything the
 * autopilot is doing by itself that is not steering a course. */
lv_color_t ui_ap_mode_color(ap_mode_t mode);

/* A panel with the page's look: rounded, slightly lighter than the screen. */
lv_obj_t *ui_ap_panel_create(lv_obj_t *parent);

/* Small dim caption label. */
lv_obj_t *ui_ap_caption_create(lv_obj_t *parent, const char *text);

/* Sends a command and reports a refusal to send in the Control tab's
 * feedback line. */
void ui_ap_send(ap_cmd_t cmd);

/* Settings tab (ui_ap_settings.c). */
lv_obj_t *ui_ap_settings_create(lv_obj_t *parent);
void ui_ap_settings_shown(void);
void ui_ap_settings_poll(const ap_state_t *state);

#if CONFIG_AUTOPILOT_CALIBRATION
/* Calibration tab (ui_ap_calibration.c). */
lv_obj_t *ui_ap_calibration_create(lv_obj_t *parent);
void ui_ap_calibration_poll(const ap_state_t *state);
void ui_ap_calibration_standby_pressed(void);
#endif

#ifdef __cplusplus
}
#endif

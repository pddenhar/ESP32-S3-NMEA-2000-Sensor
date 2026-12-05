#pragma once

#include "lvgl.h"
#include "ui_gauge.h"
#include "ui_gauge_frame.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Rudder angle indicator: a half-circle scale from port (left, negative angles)
 * to starboard (right, positive angles), a pointer, and a numeric readout.
 * 0 is amidships. Drawn by ui_gauge_frame.h.
 *
 * All functions must be called with the LVGL lock held (see lvgl_port_lock()).
 */
typedef struct {
    ui_gauge_frame_t frame;
    int32_t range_deg;      /* Full-scale deflection, e.g. 45 for +/-45 deg */
    float value_deg;        /* Last value set; meaningless when !valid */
    int32_t shown_deg;      /* Whole degrees in the readout */
    bool valid;             /* False when the sensor has no usable reading */
    char tick_labels[7][8]; /* Backing store for the scale's label strings */
    const char *tick_label_ptrs[8];
} ui_rudder_gauge_t;

/**
 * Create the gauge inside @p parent.
 *
 * @param gauge      caller-owned struct; must stay alive as long as the widget
 * @param parent     parent object, e.g. lv_screen_active()
 * @param size       width and height of the (square) gauge in pixels
 * @param range_deg  full-scale deflection in degrees, e.g. 45 for +/-45 deg
 */
void ui_rudder_gauge_create(ui_rudder_gauge_t *gauge, lv_obj_t *parent, int32_t size, int32_t range_deg);

/** Set the caption shown under the readout (copied into the label). */
void ui_rudder_gauge_set_title(ui_rudder_gauge_t *gauge, const char *title);

/**
 * Show a new rudder angle. Negative is port, positive is starboard. The
 * pointer follows fractions of a degree; the readout shows whole degrees.
 * Values outside +/-range_deg are clamped so the pointer stays on the arc.
 */
void ui_rudder_gauge_set_value(ui_rudder_gauge_t *gauge, float angle_deg);

/** Show the "no reading" state: pointer parked amidships, readout dashed out. */
void ui_rudder_gauge_set_no_data(ui_rudder_gauge_t *gauge);

/** Gauge class for the panel's tile machinery; see ui_gauge.h. */
extern const ui_gauge_class_t ui_gauge_rudder;

#ifdef __cplusplus
}
#endif

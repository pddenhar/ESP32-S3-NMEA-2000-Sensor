#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "ui_rudder_gauge.h"
#include "ui_theme.h"

/* The scale sweeps the top half of a circle: 180 deg of arc, starting on the
 * left. Six intervals between the seven labelled ticks keeps the numbers round
 * for the usual +/-30 and +/-45 deg rudder stops. */
#define GAUGE_ANGLE_RANGE   180
#define GAUGE_ROTATION      180
#define GAUGE_MAJOR_TICKS   7
#define GAUGE_TICKS_PER_MAJOR 5
#define GAUGE_TOTAL_TICKS   ((GAUGE_MAJOR_TICKS - 1) * GAUGE_TICKS_PER_MAJOR + 1)

/* Tick labels count outwards from zero on both sides, the way a rudder
 * indicator is read: 45 30 15 0 15 30 45. */
static void tick_labels_init(ui_rudder_gauge_t *gauge)
{
    const int32_t step = gauge->range_deg / ((GAUGE_MAJOR_TICKS - 1) / 2);

    for (int i = 0; i < GAUGE_MAJOR_TICKS; i++) {
        int magnitude = abs(i - (GAUGE_MAJOR_TICKS - 1) / 2) * (int)step;
        /* Bounded so the label always fits its buffer (and to keep the
         * compiler's format-truncation analysis happy). */
        if (magnitude < 0) {
            magnitude = 0;
        } else if (magnitude > 999) {
            magnitude = 999;
        }
        snprintf(gauge->tick_labels[i], sizeof(gauge->tick_labels[i]), "%d", magnitude);
        gauge->tick_label_ptrs[i] = gauge->tick_labels[i];
    }
    gauge->tick_label_ptrs[GAUGE_MAJOR_TICKS] = NULL;
}

static void update_readout(ui_rudder_gauge_t *gauge)
{
    ui_gauge_frame_t *f = &gauge->frame;

    if (!gauge->valid) {
        lv_label_set_text(f->value, "--");
        lv_obj_set_style_text_color(f->value, UI_COLOR_DIM, 0);
        lv_label_set_text(f->status, "NO DATA");
        ui_gauge_frame_set_pointer_off(f, 0.0f);
        return;
    }

    lv_label_set_text(f->status, "");

    const int32_t v = gauge->shown_deg;
    lv_color_t color;
    if (v < 0) {
        lv_label_set_text_fmt(f->value, "P %d\xC2\xB0", (int)-v);
        color = UI_COLOR_PORT;
    } else if (v > 0) {
        lv_label_set_text_fmt(f->value, "S %d\xC2\xB0", (int)v);
        color = UI_COLOR_STBD;
    } else {
        lv_label_set_text(f->value, "0\xC2\xB0");
        color = UI_COLOR_FG;
    }
    lv_obj_set_style_text_color(f->value, color, 0);
    ui_gauge_frame_set_pointer(f, gauge->value_deg, color);
}

void ui_rudder_gauge_create(ui_rudder_gauge_t *gauge, lv_obj_t *parent, int32_t size, int32_t range_deg)
{
    lv_memzero(gauge, sizeof(*gauge));
    gauge->range_deg = (range_deg > 0 && range_deg <= 180) ? range_deg : 45;
    gauge->valid = false;
    tick_labels_init(gauge);

    const ui_gauge_frame_spec_t spec = {
        .min = -gauge->range_deg,
        .max = gauge->range_deg,
        .rotation = GAUGE_ROTATION,
        .angle_range = GAUGE_ANGLE_RANGE,
        .total_ticks = GAUGE_TOTAL_TICKS,
        .major_every = GAUGE_TICKS_PER_MAJOR,
        .labels = gauge->tick_label_ptrs,
        .half = true,
    };
    ui_gauge_frame_create(&gauge->frame, parent, size, &spec);
    ui_gauge_frame_add_band(&gauge->frame, -gauge->range_deg, 0, UI_COLOR_PORT);
    ui_gauge_frame_add_band(&gauge->frame, 0, gauge->range_deg, UI_COLOR_STBD);
    lv_label_set_text(gauge->frame.caption, "RUDDER");

    update_readout(gauge);
}

void ui_rudder_gauge_set_title(ui_rudder_gauge_t *gauge, const char *title)
{
    lv_label_set_text(gauge->frame.caption, title);
}

void ui_rudder_gauge_set_value(ui_rudder_gauge_t *gauge, float angle_deg)
{
    if (angle_deg > gauge->range_deg) {
        angle_deg = (float)gauge->range_deg;
    } else if (angle_deg < -gauge->range_deg) {
        angle_deg = (float)-gauge->range_deg;
    }

    /* The pointer moves for a tenth of a degree; the readout, and its colour,
     * only when the whole number changes. */
    const float quantised = roundf(angle_deg * 10.0f) / 10.0f;
    if (gauge->valid && gauge->value_deg == quantised) {
        return;
    }

    gauge->value_deg = quantised;
    gauge->shown_deg = (int32_t)lroundf(quantised);
    gauge->valid = true;
    update_readout(gauge);
}

void ui_rudder_gauge_set_no_data(ui_rudder_gauge_t *gauge)
{
    if (!gauge->valid) {
        return;
    }

    gauge->valid = false;
    update_readout(gauge);
}

/* ---------------------------------------------------------------------------
 * Gauge class adapter
 *
 * The struct is owned by the tile: allocated here, reachable through the tile's
 * user data, and freed when LVGL deletes the tile. That is what lets the panel
 * create and destroy tiles as the selection changes without tracking storage
 * for each one.
 * ------------------------------------------------------------------------- */

/* LVGL sends LV_EVENT_DELETE to an object before it deletes that object's
 * children, so the scale is still alive when this runs -- and it holds a
 * pointer to tick_label_ptrs, which lives inside the block about to be freed.
 * Drop the reference before freeing rather than leaving it dangling for the
 * rest of the teardown. */
static void gauge_free_cb(lv_event_t *e)
{
    ui_rudder_gauge_t *gauge = lv_event_get_user_data(e);

    if (gauge->frame.scale != NULL) {
        lv_scale_set_text_src(gauge->frame.scale, NULL);
    }
    lv_free(gauge);
}

static lv_obj_t *gauge_create(lv_obj_t *parent, int32_t size, const char *title)
{
    ui_rudder_gauge_t *gauge = lv_malloc(sizeof(ui_rudder_gauge_t));
    if (gauge == NULL) {
        return NULL;
    }

    /* +/-45 deg covers the stops of a typical rudder. A sensor can report a
     * little beyond its stops (the local driver's plausible band is wider, see
     * rudder_sensor.h), and the gauge clamps. */
    ui_rudder_gauge_create(gauge, parent, size, 45);
    ui_rudder_gauge_set_title(gauge, title);
    lv_obj_set_user_data(gauge->frame.tile, gauge);
    lv_obj_add_event_cb(gauge->frame.tile, gauge_free_cb, LV_EVENT_DELETE, gauge);
    return gauge->frame.tile;
}

static void gauge_update(lv_obj_t *tile, const n2k_reading_t *reading)
{
    ui_rudder_gauge_t *gauge = lv_obj_get_user_data(tile);

    if (reading->valid) {
        ui_rudder_gauge_set_value(gauge, reading->value);
    } else {
        ui_rudder_gauge_set_no_data(gauge);
    }
}

const ui_gauge_class_t ui_gauge_rudder = {
    .create = gauge_create,
    .update = gauge_update,
};

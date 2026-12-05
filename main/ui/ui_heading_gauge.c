#include <math.h>
#include <stdio.h>

#include "ui_heading_gauge.h"
#include "ui_theme.h"

/* A full circle with the eight cardinal and intercardinal points labelled.
 * LVGL spreads the ticks across both ends of the range, so the 360 deg tick
 * lands on top of the 0 deg one -- hence nine labels, with north repeated. */
#define GAUGE_ANGLE_RANGE   360
/* LVGL measures from 3 o'clock, clockwise; 270 puts 0 deg (north) at the top. */
#define GAUGE_ROTATION      270
#define GAUGE_MAJOR_TICKS   9
#define GAUGE_TICKS_PER_MAJOR 5
#define GAUGE_TOTAL_TICKS   ((GAUGE_MAJOR_TICKS - 1) * GAUGE_TICKS_PER_MAJOR + 1)

/* Referenced by the scale for its lifetime, so it outlives any one gauge. */
static const char *s_tick_labels[GAUGE_MAJOR_TICKS + 1] = {
    "N", "NE", "E", "SE", "S", "SW", "W", "NW", "N", NULL,
};

static void update_readout(ui_heading_gauge_t *gauge)
{
    ui_gauge_frame_t *f = &gauge->frame;

    if (!gauge->valid) {
        lv_label_set_text(f->value, "---\xC2\xB0");
        lv_obj_set_style_text_color(f->value, UI_COLOR_DIM, 0);
        lv_label_set_text(f->status, "NO DATA");
        lv_obj_set_style_text_color(f->status, UI_COLOR_DIM, 0);
        ui_gauge_frame_set_pointer_off(f, 0.0f);
        return;
    }

    /* Three digits with leading zeros: the way a heading is written and read
     * aloud, and it keeps the readout from changing width as it swings. */
    lv_label_set_text_fmt(f->value, "%03d\xC2\xB0", (int)gauge->shown_deg);
    lv_obj_set_style_text_color(f->value, UI_COLOR_FG, 0);

    /* Magnetic and true get different colours as well as different words, so
     * the reference can be told apart at a glance from across the cockpit. */
    const lv_color_t ref_color = gauge->magnetic ? UI_COLOR_MAGNETIC : UI_COLOR_TRUE;
    lv_label_set_text(f->status, gauge->magnetic ? "MAGNETIC" : "TRUE");
    lv_obj_set_style_text_color(f->status, ref_color, 0);
    ui_gauge_frame_set_pointer(f, gauge->value_deg, ref_color);
}

void ui_heading_gauge_create(ui_heading_gauge_t *gauge, lv_obj_t *parent, int32_t size)
{
    lv_memzero(gauge, sizeof(*gauge));
    gauge->valid = false;

    const ui_gauge_frame_spec_t spec = {
        .min = 0,
        .max = 360,
        .rotation = GAUGE_ROTATION,
        .angle_range = GAUGE_ANGLE_RANGE,
        .total_ticks = GAUGE_TOTAL_TICKS,
        .major_every = GAUGE_TICKS_PER_MAJOR,
        .labels = s_tick_labels,
        .half = false,
    };
    ui_gauge_frame_create(&gauge->frame, parent, size, &spec);

    /* One 45 deg sector either side of north, so the marked arc is centred on
     * the top of the dial. */
    ui_gauge_frame_add_band(&gauge->frame, 0, 45, UI_COLOR_NORTH);
    ui_gauge_frame_add_band(&gauge->frame, 315, 360, UI_COLOR_NORTH);
    lv_label_set_text(gauge->frame.caption, "HEADING");

    update_readout(gauge);
}

void ui_heading_gauge_set_title(ui_heading_gauge_t *gauge, const char *title)
{
    lv_label_set_text(gauge->frame.caption, title);
}

void ui_heading_gauge_set_value(ui_heading_gauge_t *gauge, float heading_deg, bool magnetic)
{
    heading_deg = fmodf(heading_deg, 360.0f);
    if (heading_deg < 0.0f) {
        heading_deg += 360.0f;
    }
    heading_deg = roundf(heading_deg * 10.0f) / 10.0f;

    if (gauge->valid && gauge->value_deg == heading_deg && gauge->magnetic == magnetic) {
        return;
    }

    gauge->value_deg = heading_deg;
    gauge->shown_deg = (int32_t)lroundf(heading_deg) % 360;
    gauge->magnetic = magnetic;
    gauge->valid = true;
    update_readout(gauge);
}

void ui_heading_gauge_set_no_data(ui_heading_gauge_t *gauge)
{
    if (!gauge->valid) {
        return;
    }

    gauge->valid = false;
    update_readout(gauge);
}

/* ---------------------------------------------------------------------------
 * Gauge class adapter; see the note in ui_rudder_gauge.c on tile ownership.
 * ------------------------------------------------------------------------- */

static void gauge_free_cb(lv_event_t *e)
{
    lv_free(lv_event_get_user_data(e));
}

static lv_obj_t *gauge_create(lv_obj_t *parent, int32_t size, const char *title)
{
    ui_heading_gauge_t *gauge = lv_malloc(sizeof(ui_heading_gauge_t));
    if (gauge == NULL) {
        return NULL;
    }

    ui_heading_gauge_create(gauge, parent, size);
    ui_heading_gauge_set_title(gauge, title);
    lv_obj_set_user_data(gauge->frame.tile, gauge);
    lv_obj_add_event_cb(gauge->frame.tile, gauge_free_cb, LV_EVENT_DELETE, gauge);
    return gauge->frame.tile;
}

static void gauge_update(lv_obj_t *tile, const n2k_reading_t *reading)
{
    ui_heading_gauge_t *gauge = lv_obj_get_user_data(tile);

    if (reading->valid) {
        ui_heading_gauge_set_value(gauge, reading->value,
                                   reading->qualifier == N2K_HEADING_REF_MAGNETIC);
    } else {
        ui_heading_gauge_set_no_data(gauge);
    }
}

const ui_gauge_class_t ui_gauge_compass = {
    .create = gauge_create,
    .update = gauge_update,
};

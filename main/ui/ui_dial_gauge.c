#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "ui_dial_gauge.h"
#include "ui_theme.h"

/* Three quarters of a circle, opening at the bottom: the shape of nearly every
 * engine instrument. */
#define GAUGE_ANGLE_RANGE 270
#define GAUGE_ROTATION    135
#define GAUGE_TICKS_PER_MAJOR 5

static bool value_is_alarming(const ui_dial_gauge_t *gauge, int32_t value)
{
    const ui_dial_spec_t *spec = gauge->spec;
    if (spec->warn_below != UI_DIAL_NO_WARN && value <= spec->warn_below) {
        return true;
    }
    if (spec->warn_above != UI_DIAL_NO_WARN && value >= spec->warn_above) {
        return true;
    }
    return false;
}

/* @p major_ticks is the clamped count, not spec->major_ticks: the label arrays
 * are fixed at UI_DIAL_MAX_MAJOR_TICKS and a spec asking for more would write
 * off the end of both of them. */
static void tick_labels_init(ui_dial_gauge_t *gauge, int major_ticks)
{
    const ui_dial_spec_t *spec = gauge->spec;
    const int intervals = major_ticks - 1;

    for (int i = 0; i < major_ticks; i++) {
        const int32_t value = spec->min + (int32_t)((int64_t)(spec->max - spec->min) * i / intervals);
        if (spec->label_thousands && value != 0) {
            /* Bounded so "-99.9k" is the longest it can be, which fits the
             * buffer (and keeps the format-truncation check satisfied). */
            const int whole = LV_CLAMP(-99, (int)(value / 1000), 999);
            const int tenths = (int)(value % 1000) / 100;
            if (tenths == 0) {
                snprintf(gauge->tick_labels[i], sizeof(gauge->tick_labels[i]), "%dk", whole);
            } else {
                snprintf(gauge->tick_labels[i], sizeof(gauge->tick_labels[i]), "%d.%dk", whole, abs(tenths));
            }
        } else {
            snprintf(gauge->tick_labels[i], sizeof(gauge->tick_labels[i]), "%d", (int)value);
        }
        gauge->tick_label_ptrs[i] = gauge->tick_labels[i];
    }
    gauge->tick_label_ptrs[major_ticks] = NULL;
}

static void update_readout(ui_dial_gauge_t *gauge)
{
    ui_gauge_frame_t *f = &gauge->frame;

    if (!gauge->valid) {
        lv_label_set_text(f->value, "--");
        lv_obj_set_style_text_color(f->value, UI_COLOR_DIM, 0);
        lv_label_set_text(f->status, "NO DATA");
        lv_obj_set_style_text_color(f->status, UI_COLOR_DIM, 0);
        ui_gauge_frame_set_pointer_off(f, (float)gauge->spec->min);
        return;
    }

    const bool alarming = value_is_alarming(gauge, gauge->shown);

    lv_label_set_text_fmt(f->value, "%d", (int)gauge->shown);
    lv_obj_set_style_text_color(f->value, alarming ? UI_COLOR_BAD : UI_COLOR_FG, 0);
    lv_label_set_text(f->status, gauge->spec->units);
    lv_obj_set_style_text_color(f->status, alarming ? UI_COLOR_BAD : UI_COLOR_DIM, 0);
    ui_gauge_frame_set_pointer(f, gauge->value, alarming ? UI_COLOR_BAD : UI_COLOR_FG);
}

void ui_dial_gauge_create(ui_dial_gauge_t *gauge, lv_obj_t *parent, int32_t size,
                          const ui_dial_spec_t *spec)
{
    lv_memzero(gauge, sizeof(*gauge));
    gauge->spec = spec;
    gauge->valid = false;

    const int major_ticks = (spec->major_ticks < 2)                    ? 2
                            : (spec->major_ticks > UI_DIAL_MAX_MAJOR_TICKS)
                                ? UI_DIAL_MAX_MAJOR_TICKS
                                : spec->major_ticks;
    tick_labels_init(gauge, major_ticks);

    const ui_gauge_frame_spec_t frame_spec = {
        .min = spec->min,
        .max = spec->max,
        .rotation = GAUGE_ROTATION,
        .angle_range = GAUGE_ANGLE_RANGE,
        .total_ticks = (major_ticks - 1) * GAUGE_TICKS_PER_MAJOR + 1,
        .major_every = GAUGE_TICKS_PER_MAJOR,
        .labels = gauge->tick_label_ptrs,
        .half = false,
    };
    ui_gauge_frame_create(&gauge->frame, parent, size, &frame_spec);

    /* The alarm bands are on the dial as well as in the readout's colour, so
     * the pointer's distance from trouble can be seen without reading it. */
    if (spec->warn_below != UI_DIAL_NO_WARN && spec->warn_below > spec->min) {
        ui_gauge_frame_add_band(&gauge->frame, spec->min, spec->warn_below, UI_COLOR_BAD);
    }
    if (spec->warn_above != UI_DIAL_NO_WARN && spec->warn_above < spec->max) {
        ui_gauge_frame_add_band(&gauge->frame, spec->warn_above, spec->max, UI_COLOR_BAD);
    }

    update_readout(gauge);
}

void ui_dial_gauge_set_title(ui_dial_gauge_t *gauge, const char *title)
{
    lv_label_set_text(gauge->frame.caption, title);
}

void ui_dial_gauge_set_value(ui_dial_gauge_t *gauge, float value)
{
    if (value > gauge->spec->max) {
        value = (float)gauge->spec->max;
    } else if (value < gauge->spec->min) {
        value = (float)gauge->spec->min;
    }

    if (gauge->valid && gauge->value == value) {
        return;
    }

    gauge->value = value;
    gauge->shown = (int32_t)lroundf(value);
    gauge->valid = true;
    update_readout(gauge);
}

void ui_dial_gauge_set_no_data(ui_dial_gauge_t *gauge)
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

/* LVGL sends LV_EVENT_DELETE to an object before it deletes that object's
 * children, so the scale is still alive when this runs -- and it holds a
 * pointer to tick_label_ptrs, which lives inside the block about to be freed.
 * Drop the reference before freeing rather than leaving it dangling for the
 * rest of the teardown. */
static void gauge_free_cb(lv_event_t *e)
{
    ui_dial_gauge_t *gauge = lv_event_get_user_data(e);

    if (gauge->frame.scale != NULL) {
        lv_scale_set_text_src(gauge->frame.scale, NULL);
    }
    lv_free(gauge);
}

lv_obj_t *ui_dial_gauge_class_create(lv_obj_t *parent, int32_t size, const char *title,
                                     const ui_dial_spec_t *spec)
{
    ui_dial_gauge_t *gauge = lv_malloc(sizeof(ui_dial_gauge_t));
    if (gauge == NULL) {
        return NULL;
    }

    ui_dial_gauge_create(gauge, parent, size, spec);
    ui_dial_gauge_set_title(gauge, title);
    lv_obj_set_user_data(gauge->frame.tile, gauge);
    lv_obj_add_event_cb(gauge->frame.tile, gauge_free_cb, LV_EVENT_DELETE, gauge);
    return gauge->frame.tile;
}

void ui_dial_gauge_class_update(lv_obj_t *tile, const n2k_reading_t *reading)
{
    ui_dial_gauge_t *gauge = lv_obj_get_user_data(tile);

    if (reading->valid) {
        ui_dial_gauge_set_value(gauge, reading->value);
    } else {
        ui_dial_gauge_set_no_data(gauge);
    }
}

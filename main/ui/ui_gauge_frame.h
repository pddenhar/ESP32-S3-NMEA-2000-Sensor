#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "lvgl.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * What every round gauge is made of: a tile, a ring with its ticks and
 * numerals outside it, a short pointer that sweeps just inside the ring, and
 * three lines of text centred in the dial -- the readout, a status line, and a
 * caption.
 *
 * The pointer stays at the rim so the middle of the dial is free for the
 * readout, which in turn lets half dials (the rudder) and full dials share one
 * diameter. The gauge widgets (rudder, compass, scalar dial) differ only in
 * their scale and what they write, so they describe those here and leave the
 * drawing to this module.
 *
 * All functions must be called with the LVGL lock held.
 */

/* Side of the pointer's image, in pixels: room for the longest pointer at any
 * angle, plus a pixel of anti-aliasing all round. */
#define UI_GAUGE_POINTER_BOX 40

typedef struct {
    int32_t min, max;        /* Scale range */
    int32_t rotation;        /* Angle of `min`, degrees clockwise from 3 o'clock */
    int32_t angle_range;     /* Sweep from min to max, degrees */
    uint32_t total_ticks;
    uint32_t major_every;
    const char **labels;     /* Major tick labels, NULL-terminated; must outlive the gauge */
    bool half;               /* Half-circle dial: the readout sits in its bowl */
} ui_gauge_frame_spec_t;

typedef struct ui_gauge_frame {
    lv_obj_t *tile;     /* Root: what the panel places, and deletes */
    lv_obj_t *scale;
    lv_obj_t *overlay;  /* Draws the pointer */
    lv_obj_t *value;    /* Large readout */
    lv_obj_t *status;   /* Units, reference, or NO DATA */
    lv_obj_t *caption;  /* Channel name */

    /* Pointer state, read by the overlay's draw callback. */
    ui_gauge_frame_spec_t spec;
    float ptr_value;
    lv_color_t ptr_color;
    bool ptr_on;

    /* The pointer, rasterised by this module rather than with LVGL's triangle
     * (see ui_gauge_frame.c), as an alpha mask the colour is applied to. */
    lv_image_dsc_t ptr_img;
    int32_t ptr_x, ptr_y;  /* Where the image goes, in screen coordinates */
    float ptr_key[3];      /* Value and dial centre it was drawn for */
    bool ptr_drawn;
    uint8_t ptr_alpha[UI_GAUGE_POINTER_BOX * UI_GAUGE_POINTER_BOX];
} ui_gauge_frame_t;

/** Build the gauge in @p parent, @p size pixels square. */
void ui_gauge_frame_create(ui_gauge_frame_t *frame, lv_obj_t *parent, int32_t size,
                           const ui_gauge_frame_spec_t *spec);

/** Mark [from, to] on the ring in @p color: a warning zone, port/starboard, north. */
void ui_gauge_frame_add_band(ui_gauge_frame_t *frame, int32_t from, int32_t to, lv_color_t color);

/** Point at @p value (clamped to the range), in @p color. */
void ui_gauge_frame_set_pointer(ui_gauge_frame_t *frame, float value, lv_color_t color);

/** Show the pointer as off: parked at @p park in the no-data colour. */
void ui_gauge_frame_set_pointer_off(ui_gauge_frame_t *frame, float park);

#ifdef __cplusplus
}
#endif

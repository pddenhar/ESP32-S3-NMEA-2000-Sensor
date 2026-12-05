#include "ui_gauge_frame.h"

#include <math.h>
#include <string.h>

#include "ui_theme.h"

#define DEG_TO_RAD (3.14159265f / 180.0f)

/* ---- Look ------------------------------------------------------------------ */

/* Tile. */
#define TILE_RADIUS   20
#define TILE_BORDER_W 1
#define TILE_PAD      8

/* Dial diameter is the tile less this, for half and full dials alike. */
#define DIAL_INSET    16

/* Ring and scale. Ticks and numerals stand outside the ring. */
#define SCALE_PAD     4   /* margin round the numerals, inside the scale's box */
#define ARC_W         2
#define BAND_W        3   /* coloured bands: warning zones, port/stbd, north */
#define MAJOR_LEN     10
#define MAJOR_W       3
#define MINOR_LEN     5
#define MINOR_W       2
#define LABEL_FONT    (&lv_font_montserrat_16)
/* Clear space between the end of a major tick and its numeral, at the
 * numeral's closest point. */
#define LABEL_CLEARANCE 3
/* lv_scale's own gap between a tick and its numeral, added to pad_radial. */
#define SCALE_LABEL_GAP 15

/* Pointer: a tapered wedge just inside the ring, point outwards, with a
 * rounded inner end. Lengths in pixels. */
#define POINTER_LEN   24
#define POINTER_W     9.0f
#define POINTER_INSET 3   /* gap between the point and the ring */

/* Readout. */
#define READOUT_FONT  (&lv_font_montserrat_48)
#define STATUS_FONT   (&lv_font_montserrat_14)
#define CAPTION_FONT  (&lv_font_montserrat_14)

/* ---------------------------------------------------------------------------
 * Numeral spacing
 *
 * lv_scale centres each numeral on a circle round the ring, so the space a
 * numeral needs depends on how wide it is: at 3 and 9 o'clock its whole half
 * width points at the tick. The gap and the box are sized for the widest
 * numeral any gauge uses, so that every dial -- rudder, compass, engine --
 * comes out the same diameter.
 * ------------------------------------------------------------------------- */

static int32_t label_half_width(void)
{
    static int32_t half_w;
    if (half_w == 0) {
        static const char *const widest[] = {"888", "NW", "NE", "SW", "SE", "6k"};
        for (size_t i = 0; i < sizeof(widest) / sizeof(widest[0]); i++) {
            lv_point_t size;
            lv_text_get_size(&size, widest[i], LABEL_FONT, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            half_w = LV_MAX(half_w, (size.x + 1) / 2);
        }
    }
    return half_w;
}

/* From the ring to a numeral's centre, beyond the tick. */
static int32_t label_gap(void)
{
    return label_half_width() + LABEL_CLEARANCE;
}

/* Room round the ring inside the scale's box: tick, gap, half a numeral. */
static int32_t scale_pad(void)
{
    return MAJOR_LEN + label_gap() + label_half_width() + SCALE_PAD;
}

/* ---------------------------------------------------------------------------
 * Band styles
 *
 * lv_scale keeps a pointer to a section's style for the section's lifetime,
 * so styles are pooled statics rather than per-gauge copies: one per colour,
 * created on first use.
 * ------------------------------------------------------------------------- */

#define BAND_STYLE_MAX 8

typedef struct {
    bool used;
    lv_color_t color;
    lv_style_t style;
} band_style_t;

static band_style_t s_bands[BAND_STYLE_MAX];

static lv_style_t *band_style(lv_color_t color)
{
    for (int i = 0; i < BAND_STYLE_MAX; i++) {
        if (s_bands[i].used && lv_color_eq(s_bands[i].color, color)) {
            return &s_bands[i].style;
        }
    }
    for (int i = 0; i < BAND_STYLE_MAX; i++) {
        band_style_t *b = &s_bands[i];
        if (!b->used) {
            b->used = true;
            b->color = color;
            lv_style_init(&b->style);
            lv_style_set_arc_color(&b->style, color);
            lv_style_set_arc_width(&b->style, BAND_W);
            return &b->style;
        }
    }
    return NULL; /* more colours than anyone should need: the band is just not drawn */
}

/* ---------------------------------------------------------------------------
 * Pointer
 *
 * Drawn here rather than with lv_draw_triangle() because LVGL's software
 * triangle works in whole pixels: it truncates every vertex towards zero, so a
 * corner at 404.5 lands on 404 and one at 395.5 on 395. On a pointer 9 px wide
 * that shifts the base half a pixel off the axis while the point stays put --
 * visibly crooked -- and the error changes with the angle. A disc drawn as a
 * rounded rectangle for the inner end snapped to whole pixels the other way,
 * so base and point could end up the better part of a pixel apart.
 *
 * Instead the whole shape -- wedge and rounded end together -- is rasterised
 * into a small alpha mask from its exact geometry. Each pixel's coverage comes
 * from its distance to the shape's edge at the pixel centre, which anti-aliases
 * every edge the same way, keeps the pointer symmetric at any angle, and lets
 * it move in fractions of a pixel. The mask is drawn 1:1 with the pointer's
 * colour; nothing is transformed.
 * ------------------------------------------------------------------------- */

typedef struct {
    float nx, ny, c; /* n.p + c: signed distance from the edge, positive outside */
} edge_t;

/* Edge through a and b, oriented so that (ix, iy) is on the negative side. */
static edge_t edge_through(float ax, float ay, float bx, float by, float ix, float iy)
{
    float nx = by - ay, ny = ax - bx;
    const float len = sqrtf(nx * nx + ny * ny);
    nx /= len;
    ny /= len;
    edge_t e = {nx, ny, -(nx * ax + ny * ay)};
    if (e.nx * ix + e.ny * iy + e.c > 0.0f) {
        e.nx = -e.nx;
        e.ny = -e.ny;
        e.c = -e.c;
    }
    return e;
}

static float value_to_angle(const ui_gauge_frame_spec_t *spec, float value)
{
    const float span = (float)(spec->max - spec->min);
    if (value < spec->min) {
        value = (float)spec->min;
    } else if (value > spec->max) {
        value = (float)spec->max;
    }
    return (float)spec->rotation + (value - (float)spec->min) * (float)spec->angle_range / span;
}

/* Rasterise the pointer for a dial centred on (cx, cy) with ring radius r. */
static void pointer_rasterise(ui_gauge_frame_t *f, float cx, float cy, float r)
{
    const float a = value_to_angle(&f->spec, f->ptr_value) * DEG_TO_RAD;
    const float ux = cosf(a), uy = sinf(a);  /* outwards along the pointer */
    const float px = -uy, py = ux;           /* across it */
    const float hw = POINTER_W / 2.0f;

    const float tip_r = r - POINTER_INSET;
    const float base_r = tip_r - POINTER_LEN;
    const float tx = cx + ux * tip_r, ty = cy + uy * tip_r;
    const float bx = cx + ux * base_r, by = cy + uy * base_r;

    /* The wedge: two sides, the base, and a cap across the point. Without the
     * cap, the two sides alone would let coverage run on past a narrow point. */
    const float b1x = bx + px * hw, b1y = by + py * hw;
    const float b2x = bx - px * hw, b2y = by - py * hw;
    const float mx = (bx + tx) / 2.0f, my = (by + ty) / 2.0f; /* a point inside */
    const edge_t edges[4] = {
        edge_through(b1x, b1y, tx, ty, mx, my),
        edge_through(b2x, b2y, tx, ty, mx, my),
        edge_through(b1x, b1y, b2x, b2y, tx, ty),
        edge_through(tx - px, ty - py, tx + px, ty + py, bx, by),
    };

    /* Place the box so the shape's middle is at its centre, on whole pixels. */
    f->ptr_x = (int32_t)floorf(mx) - UI_GAUGE_POINTER_BOX / 2;
    f->ptr_y = (int32_t)floorf(my) - UI_GAUGE_POINTER_BOX / 2;

    for (int j = 0; j < UI_GAUGE_POINTER_BOX; j++) {
        const float y = (float)(f->ptr_y + j) + 0.5f; /* pixel centre */
        uint8_t *row = &f->ptr_alpha[j * UI_GAUGE_POINTER_BOX];
        for (int i = 0; i < UI_GAUGE_POINTER_BOX; i++) {
            const float x = (float)(f->ptr_x + i) + 0.5f;

            float d_wedge = -INFINITY;
            for (int k = 0; k < 4; k++) {
                d_wedge = fmaxf(d_wedge, edges[k].nx * x + edges[k].ny * y + edges[k].c);
            }
            const float d_end = sqrtf((x - bx) * (x - bx) + (y - by) * (y - by)) - hw;
            const float d = fminf(d_wedge, d_end);

            /* Coverage of a pixel by an edge at distance d from its centre. */
            const float cover = 0.5f - d;
            row[i] = cover <= 0.0f ? 0 : cover >= 1.0f ? 255 : (uint8_t)(cover * 255.0f + 0.5f);
        }
    }
}

static void overlay_draw_cb(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target_obj(e);
    ui_gauge_frame_t *f = lv_event_get_user_data(e);
    lv_layer_t *layer = lv_event_get_layer(e);

    /* The overlay is the ring's square: its centre is the dial's, measured
     * from pixel edges, as LVGL areas are. */
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    const float r = (float)LV_MIN(lv_area_get_width(&a), lv_area_get_height(&a)) / 2.0f;
    const float cx = (float)a.x1 + r;
    const float cy = (float)a.y1 + r;

    /* A refresh can draw the overlay several times, a band of the screen at a
     * time; rasterise once per change, never while a band still uses it. */
    if (!f->ptr_drawn || f->ptr_key[0] != f->ptr_value || f->ptr_key[1] != cx || f->ptr_key[2] != cy) {
        pointer_rasterise(f, cx, cy, r);
        f->ptr_key[0] = f->ptr_value;
        f->ptr_key[1] = cx;
        f->ptr_key[2] = cy;
        f->ptr_drawn = true;
    }

    lv_draw_image_dsc_t dsc;
    lv_draw_image_dsc_init(&dsc);
    dsc.src = &f->ptr_img;
    dsc.recolor = f->ptr_on ? f->ptr_color : UI_COLOR_NEEDLE_NO_DATA;
    dsc.recolor_opa = LV_OPA_COVER;
    const lv_area_t area = {
        .x1 = f->ptr_x, .y1 = f->ptr_y,
        .x2 = f->ptr_x + UI_GAUGE_POINTER_BOX - 1, .y2 = f->ptr_y + UI_GAUGE_POINTER_BOX - 1,
    };
    lv_draw_image(layer, &dsc, &area);
}

/* ---------------------------------------------------------------------------
 * Construction
 * ------------------------------------------------------------------------- */

static lv_obj_t *tile_create(lv_obj_t *parent, int32_t size)
{
    lv_obj_t *tile = lv_obj_create(parent);
    lv_obj_set_size(tile, size, size);
    lv_obj_set_scrollable(tile, false);
    lv_obj_set_style_bg_color(tile, UI_COLOR_PANEL_BG, 0);
    lv_obj_set_style_border_color(tile, UI_COLOR_BORDER, 0);
    lv_obj_set_style_border_width(tile, TILE_BORDER_W, 0);
    lv_obj_set_style_radius(tile, TILE_RADIUS, 0);
    lv_obj_set_style_shadow_width(tile, 0, 0);
    lv_obj_set_style_pad_all(tile, TILE_PAD, 0);
    return tile;
}

static void scale_style(lv_obj_t *scale)
{
    lv_obj_set_style_bg_opa(scale, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(scale, 0, 0);
    lv_obj_set_style_pad_all(scale, scale_pad(), 0);

    lv_obj_set_style_arc_color(scale, UI_COLOR_SCALE_ARC, LV_PART_MAIN);
    lv_obj_set_style_arc_width(scale, ARC_W, LV_PART_MAIN);
    lv_obj_set_style_arc_rounded(scale, false, LV_PART_MAIN);

    lv_obj_set_style_line_color(scale, UI_COLOR_FG, LV_PART_INDICATOR);
    lv_obj_set_style_line_width(scale, MAJOR_W, LV_PART_INDICATOR);
    lv_obj_set_style_length(scale, MAJOR_LEN, LV_PART_INDICATOR);
    lv_obj_set_style_line_rounded(scale, true, LV_PART_INDICATOR);
    lv_obj_set_style_text_color(scale, UI_COLOR_TICK_LABEL, LV_PART_INDICATOR);
    lv_obj_set_style_text_font(scale, LABEL_FONT, LV_PART_INDICATOR);
    lv_obj_set_style_pad_radial(scale, label_gap() - SCALE_LABEL_GAP, LV_PART_INDICATOR);

    lv_obj_set_style_line_color(scale, UI_COLOR_TICK_MINOR, LV_PART_ITEMS);
    lv_obj_set_style_line_width(scale, MINOR_W, LV_PART_ITEMS);
    lv_obj_set_style_length(scale, MINOR_LEN, LV_PART_ITEMS);
    lv_obj_set_style_line_rounded(scale, true, LV_PART_ITEMS);
}

static lv_obj_t *label_create(lv_obj_t *tile, const lv_font_t *font, lv_color_t color)
{
    lv_obj_t *label = lv_label_create(tile);
    lv_obj_set_style_text_font(label, font, 0);
    lv_obj_set_style_text_color(label, color, 0);
    lv_label_set_text(label, "");
    return label;
}

void ui_gauge_frame_create(ui_gauge_frame_t *f, lv_obj_t *parent, int32_t size,
                           const ui_gauge_frame_spec_t *spec)
{
    lv_memzero(f, sizeof(*f));
    f->spec = *spec;
    f->ptr_img.header.magic = LV_IMAGE_HEADER_MAGIC;
    f->ptr_img.header.cf = LV_COLOR_FORMAT_A8;
    f->ptr_img.header.w = UI_GAUGE_POINTER_BOX;
    f->ptr_img.header.h = UI_GAUGE_POINTER_BOX;
    f->ptr_img.header.stride = UI_GAUGE_POINTER_BOX;
    f->ptr_img.data_size = sizeof(f->ptr_alpha);
    f->ptr_img.data = f->ptr_alpha;

    f->tile = tile_create(parent, size);

    /* ---- Layout ---------------------------------------------------------- *
     * Positions are label and dial centres measured from the tile's centre.
     * A label is aligned to the tile rather than to the scale because LVGL
     * keeps an alignment to the parent up to date as the label's text -- and
     * so its width -- changes. */
    const int32_t dial = size - DIAL_INSET;
    const int32_t radius = dial / 2 - scale_pad();
    const int32_t vh = lv_font_get_line_height(READOUT_FONT);
    const int32_t sh = lv_font_get_line_height(STATUS_FONT);
    const int32_t ch = lv_font_get_line_height(CAPTION_FONT);
    /* The readout never uses the descender room in its line height. */
    const int32_t descender = vh / 8;
    int32_t centre_dy, value_y, status_y, caption_y;

    if (spec->half) {
        /* The number sits in the bowl of the arc, the status and caption under
         * the centre line; the whole block, arc to caption, is centred in the
         * tile. */
        const int32_t below = 10 + sh + 2 + ch;
        centre_dy = (radius - below) / 2;
        value_y = centre_dy - vh / 2 + descender;
        status_y = centre_dy + 10 + sh / 2;
        caption_y = status_y + sh / 2 + ch / 2 + 2;
    } else {
        centre_dy = 0;
        value_y = centre_dy - sh / 2;
        status_y = value_y + vh / 2 + sh / 2 - descender;
        /* A full circle has no gap for the caption, so it goes above the
         * number. A 270 deg dial's gap at the bottom is flanked by its end
         * numerals, so there the caption goes under the ring, below them. */
        caption_y = (spec->angle_range >= 360) ? value_y - vh / 2 - ch / 2 + descender
                                               : centre_dy + radius + ch / 2 + 6;
    }

    /* ---- Dial ------------------------------------------------------------ */
    f->scale = lv_scale_create(f->tile);
    lv_obj_set_size(f->scale, dial, dial);
    lv_obj_align(f->scale, LV_ALIGN_CENTER, 0, centre_dy);
    lv_scale_set_mode(f->scale, LV_SCALE_MODE_ROUND_OUTER);
    lv_scale_set_angle_range(f->scale, spec->angle_range);
    lv_scale_set_rotation(f->scale, spec->rotation);
    lv_scale_set_total_tick_count(f->scale, spec->total_ticks);
    lv_scale_set_major_tick_every(f->scale, spec->major_every);
    lv_scale_set_range(f->scale, spec->min, spec->max);
    lv_scale_set_label_show(f->scale, spec->labels != NULL);
    if (spec->labels != NULL) {
        lv_scale_set_text_src(f->scale, spec->labels);
    }
    scale_style(f->scale);

    f->overlay = lv_obj_create(f->scale);
    lv_obj_remove_style_all(f->overlay);
    lv_obj_set_size(f->overlay, LV_PCT(100), LV_PCT(100));
    lv_obj_set_clickable(f->overlay, false);
    lv_obj_set_scrollable(f->overlay, false);
    lv_obj_add_event_cb(f->overlay, overlay_draw_cb, LV_EVENT_DRAW_MAIN, f);

    /* ---- Text ------------------------------------------------------------ */
    f->value = label_create(f->tile, READOUT_FONT, UI_COLOR_FG);
    f->status = label_create(f->tile, STATUS_FONT, UI_COLOR_DIM);
    f->caption = label_create(f->tile, CAPTION_FONT, UI_COLOR_DIM);
    lv_obj_align(f->value, LV_ALIGN_CENTER, 0, value_y);
    lv_obj_align(f->status, LV_ALIGN_CENTER, 0, status_y);
    lv_obj_align(f->caption, LV_ALIGN_CENTER, 0, caption_y);
}

void ui_gauge_frame_add_band(ui_gauge_frame_t *f, int32_t from, int32_t to, lv_color_t color)
{
    lv_style_t *style = band_style(color);
    if (style == NULL || from >= to) {
        return;
    }
    lv_scale_section_t *section = lv_scale_add_section(f->scale);
    lv_scale_set_section_range(f->scale, section, from, to);
    lv_scale_set_section_style_main(f->scale, section, style);
}

void ui_gauge_frame_set_pointer(ui_gauge_frame_t *f, float value, lv_color_t color)
{
    if (f->ptr_on && f->ptr_value == value && lv_color_eq(f->ptr_color, color)) {
        return;
    }
    f->ptr_on = true;
    f->ptr_value = value;
    f->ptr_color = color;
    lv_obj_invalidate(f->overlay);
}

void ui_gauge_frame_set_pointer_off(ui_gauge_frame_t *f, float park)
{
    if (!f->ptr_on && f->ptr_value == park) {
        return;
    }
    f->ptr_on = false;
    f->ptr_value = park;
    lv_obj_invalidate(f->overlay);
}

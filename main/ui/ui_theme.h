#pragma once

#include "lvgl.h"

/**
 * The panel's shared palette.
 *
 * Dark by necessity rather than fashion: this screen sits in a cockpit at
 * night, where a light background destroys night vision. The status colours
 * double as the gauge accent colours so that green, amber and red mean the
 * same thing everywhere on the screen.
 *
 * The panel shows 16-bit colour (RGB565), so every colour here sits on that
 * grid -- red and blue multiples of 8, green of 4. Off the grid, a dark grey
 * rounds to a tinted one. For the same reason nothing uses a gradient: LVGL
 * does not dither, and a gentle gradient in 16 bits comes out as visible bands.
 *
 * How the gauges are drawn -- stroke widths, fonts, the pointer -- is in
 * ui_gauge_frame.c, the one place that draws them.
 */
/**
 * Text: the built-in Montserrat fonts carry ASCII (0x20-0x7F), the degree sign
 * "\xC2\xB0", the bullet "\xE2\x80\xA2", and the FontAwesome LV_SYMBOL_* glyphs
 * -- and nothing else. A character outside that set draws as an empty box, at
 * runtime, with no build warning. En and em dashes, curly quotes and the middle
 * dot are the easy ones to reach for by mistake; use a hyphen or the bullet.
 */

#define UI_COLOR_SCREEN_BG   lv_color_hex(0x101418)
#define UI_COLOR_PANEL_BG    lv_color_hex(0x181C20) /* Header, drawers, cards, gauge tiles */
#define UI_COLOR_BORDER      lv_color_hex(0x283038)
#define UI_COLOR_FG          lv_color_hex(0xE8ECF0)
#define UI_COLOR_DIM         lv_color_hex(0x788490)
#define UI_COLOR_OK          lv_color_hex(0x30C468)
#define UI_COLOR_WARN        lv_color_hex(0xF0A438)
#define UI_COLOR_BAD         lv_color_hex(0xF04848)
#define UI_COLOR_NAV_CHECKED lv_color_hex(0x283440) /* Selected header button */
/* Text on a control that can't be used now: legible, but well behind UI_COLOR_DIM. */
#define UI_COLOR_DISABLED_FG lv_color_hex(0x485058)

/* LVGL's dark theme greys a disabled control with a 50% recolor, which on a
 * dark control lightens it -- disabled ends up brighter than enabled. Call
 * this on a control that sets its own disabled colours. */
#define UI_THEME_NO_DISABLED_TINT(obj) \
    lv_obj_set_style_recolor_opa((obj), LV_OPA_TRANSP, LV_STATE_DISABLED)

/* What a gauge is saying, rather than chrome. */
#define UI_COLOR_PORT        UI_COLOR_BAD
#define UI_COLOR_STBD        UI_COLOR_OK
#define UI_COLOR_NORTH       UI_COLOR_BAD
/* Magnetic and true get different colours as well as different words, so the
 * reference can be told apart at a glance from across the cockpit. */
#define UI_COLOR_MAGNETIC    UI_COLOR_WARN
#define UI_COLOR_TRUE        lv_color_hex(0x58B0F8)

/* Gauge scale. */
#define UI_COLOR_SCALE_ARC   lv_color_hex(0x384048)
#define UI_COLOR_TICK_MINOR  lv_color_hex(0x586470)
#define UI_COLOR_TICK_LABEL  lv_color_hex(0xB0BCC8)

/* Pointer of a gauge with no data: barely above the tile, so a parked pointer
 * reads as "off" rather than as a reading -- a dim but visible pointer at a
 * rudder's centre looks too much like a centred rudder. */
#define UI_COLOR_NEEDLE_NO_DATA UI_COLOR_BORDER

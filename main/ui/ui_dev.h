#pragma once

#include "n2k_channels.h"
#include "sdkconfig.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * Console commands for setting the panel up from a computer: choosing the
 * gauges, and holding a channel at a chosen value. They exist so
 * that screenshots (tools/fb_capture.py -c ...) can show every gauge in every
 * state without anyone touching the screen or anything sending data.
 *
 *   show <key> [<key>]       show these channels' gauges (keys as in n2k_channels.c)
 *   set <key> <value> [mag]  hold a channel at a value; "mag" makes a heading magnetic
 *   set <key> none           hold a channel at no data
 *   clear [<key>]            back to live data, for one channel or all
 *   page instruments|autopilot  switch page, as the header buttons do
 *
 * A held value is seen only by the display: nothing is transmitted, and the
 * bus and the channel store are untouched. Held values do not survive a
 * restart.
 *
 * Built with CONFIG_SCREEN_CAPTURE, whose console reader carries them.
 */
#if CONFIG_SCREEN_CAPTURE

/** Install the commands on the capture console. */
void ui_dev_init(void);

/** Replace @p reading with the held value for @p id, if there is one. LVGL lock held. */
void ui_dev_apply_override(n2k_channel_id_t id, n2k_reading_t *reading);

#else

static inline void ui_dev_init(void) {}
static inline void ui_dev_apply_override(n2k_channel_id_t id, n2k_reading_t *reading)
{
    (void)id;
    (void)reading;
}

#endif

#ifdef __cplusplus
}
#endif

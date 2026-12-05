#include "ui_dev.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "esp_timer.h"

#include "bsp/lvgl_port.h"
#include "diag/screen_capture.h"
#include "ui_main.h"

#define LVGL_LOCK_TIMEOUT_MS 1000

typedef struct {
    bool active;
    n2k_reading_t reading;
} override_t;

/* Written by the console task and read by the LVGL task, both holding the
 * LVGL lock. */
static override_t s_overrides[N2K_CH_COUNT];

void ui_dev_apply_override(n2k_channel_id_t id, n2k_reading_t *reading)
{
    if (id < 0 || id >= N2K_CH_COUNT || !s_overrides[id].active) {
        return;
    }
    *reading = s_overrides[id].reading;
    reading->timestamp_us = esp_timer_get_time();
}

/* ---- Commands ------------------------------------------------------------- */

static int find_channel(const char *key, char *reply, size_t len)
{
    const int id = n2k_channels_find_by_key(key);
    if (id < 0) {
        snprintf(reply, len, "no channel '%s'", key);
    }
    return id;
}

/* Splits @p s at blanks into at most @p max words, in place. */
static int split(char *s, char **words, int max)
{
    int n = 0;
    char *save;
    for (char *w = strtok_r(s, " \t", &save); w != NULL && n < max; w = strtok_r(NULL, " \t", &save)) {
        words[n++] = w;
    }
    return n;
}

static int cmd_show(char *arg, char *reply, size_t len)
{
    char *words[4];
    const int n = split(arg, words, 4);
    if (n < 1 || n > UI_MAIN_MAX_TILES) {
        snprintf(reply, len, "usage: show <key> [<key>]");
        return -1;
    }
    n2k_channel_id_t ids[UI_MAIN_MAX_TILES];
    for (int i = 0; i < n; i++) {
        const int id = find_channel(words[i], reply, len);
        if (id < 0) {
            return -1;
        }
        ids[i] = (n2k_channel_id_t)id;
    }

    if (!lvgl_port_lock(LVGL_LOCK_TIMEOUT_MS)) {
        snprintf(reply, len, "UI busy");
        return -1;
    }
    ui_main_show_channels(ids, n);
    lvgl_port_unlock();
    return 1;
}

static int cmd_set(char *arg, char *reply, size_t len)
{
    char *words[4];
    const int n = split(arg, words, 4);
    if (n < 2) {
        snprintf(reply, len, "usage: set <key> <value> [mag] | set <key> none");
        return -1;
    }
    const int id = find_channel(words[0], reply, len);
    if (id < 0) {
        return -1;
    }

    n2k_reading_t reading = {.source_address = 0xFE};
    if (strcmp(words[1], "none") != 0) {
        char *end;
        reading.value = strtof(words[1], &end);
        if (*end != '\0') {
            snprintf(reply, len, "bad value '%s'", words[1]);
            return -1;
        }
        reading.valid = true;
        if (n > 2 && strcmp(words[2], "mag") == 0) {
            reading.qualifier = N2K_HEADING_REF_MAGNETIC;
        }
    }

    if (!lvgl_port_lock(LVGL_LOCK_TIMEOUT_MS)) {
        snprintf(reply, len, "UI busy");
        return -1;
    }
    s_overrides[id].reading = reading;
    s_overrides[id].active = true;
    lvgl_port_unlock();
    return 1;
}

static int cmd_clear(char *arg, char *reply, size_t len)
{
    int id = -1;
    if (*arg != '\0') {
        id = find_channel(arg, reply, len);
        if (id < 0) {
            return -1;
        }
    }
    if (!lvgl_port_lock(LVGL_LOCK_TIMEOUT_MS)) {
        snprintf(reply, len, "UI busy");
        return -1;
    }
    for (int i = 0; i < N2K_CH_COUNT; i++) {
        if (id < 0 || i == id) {
            s_overrides[i].active = false;
        }
    }
    lvgl_port_unlock();
    return 1;
}

static int cmd_page(char *arg, char *reply, size_t len)
{
    bool autopilot;
    if (strcmp(arg, "instruments") == 0) {
        autopilot = false;
    } else if (strcmp(arg, "autopilot") == 0) {
#if CONFIG_APP_AUTOPILOT
        autopilot = true;
#else
        snprintf(reply, len, "no autopilot page in this build");
        return -1;
#endif
    } else {
        snprintf(reply, len, "usage: page instruments|autopilot");
        return -1;
    }
    if (!lvgl_port_lock(LVGL_LOCK_TIMEOUT_MS)) {
        snprintf(reply, len, "UI busy");
        return -1;
    }
    ui_main_show_autopilot(autopilot);
    lvgl_port_unlock();
    return 1;
}

static int handle_command(const char *line, char *reply, size_t len)
{
    char buf[96];
    snprintf(buf, sizeof(buf), "%s", line);

    char *arg = buf;
    while (*arg != '\0' && *arg != ' ') {
        arg++;
    }
    if (*arg == ' ') {
        *arg++ = '\0';
        while (*arg == ' ') {
            arg++;
        }
    }

    if (strcmp(buf, "show") == 0) {
        return cmd_show(arg, reply, len);
    }
    if (strcmp(buf, "set") == 0) {
        return cmd_set(arg, reply, len);
    }
    if (strcmp(buf, "clear") == 0) {
        return cmd_clear(arg, reply, len);
    }
    if (strcmp(buf, "page") == 0) {
        return cmd_page(arg, reply, len);
    }
    return 0;
}

void ui_dev_init(void)
{
    screen_capture_set_command_handler(handle_command);
}

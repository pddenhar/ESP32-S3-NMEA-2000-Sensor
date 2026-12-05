/*
 * Autopilot Calibration tab: the drive test and HOME, then CAL 1-4 in order.
 *
 * Every start is a hold button, and only offered in STANDBY. Whether a
 * calibration has finished is worked out from what the autopilot reports:
 * its "failed" alarm, or a change of mode ending in the mode it finishes in.
 * That is an inference -- the manual describes the beeps, not the bus traffic
 * during a calibration -- so the card says when it is guessing, and the
 * results can be read back at any time.
 */

#include "ui_ap_button.h"
#include "ui_ap_internal.h"
#include "ui_theme.h"

#include <stdio.h>
#include <string.h>

#if CONFIG_AUTOPILOT_CALIBRATION

#define MAX_CARDS 4
#define MAX_READBACK 8
#define BUTTON_H 56

/* A mode reported less than this long after the start is not taken as the
 * end: the autopilot can report its old mode once more before switching. */
#define CAL_SETTLE_MS 3000

typedef enum {
    CAL_IDLE = 0,
    CAL_STARTING,     /* Command sent, waiting for DONE */
    CAL_RUNNING,
    CAL_PASSED,
    CAL_FAILED,
    CAL_ABORTED,
    CAL_NOT_STARTED,
} cal_phase_t;

typedef struct {
    const ap_cal_desc_t *desc;
    lv_obj_t *start_button;
    lv_obj_t *read_button;
    lv_obj_t *status;
    lv_obj_t *results;

    cal_phase_t phase;
    uint32_t start_ticket;
    ap_mode_t mode_at_start;
    bool mode_changed;
    uint32_t started_tick;

    uint32_t read_ticket[MAX_READBACK];
    char read_value[MAX_READBACK][24];
    int read_count;
} cal_card_t;

static cal_card_t s_cards[MAX_CARDS];
static int s_card_count;

/* Drive test card. */
static lv_obj_t *s_test_start;
static lv_obj_t *s_test_home;
static lv_obj_t *s_test_port;
static lv_obj_t *s_test_stbd;
static lv_obj_t *s_test_status;
static uint32_t s_test_ticket;

static lv_obj_t *s_banner;

/* ------------------------------------------------------------------------ */

static void set_status(lv_obj_t *label, const char *text, lv_color_t color)
{
    ui_ap_label_set(label, text);
    lv_obj_set_style_text_color(label, color, 0);
}

static bool any_running(void)
{
    for (int i = 0; i < s_card_count; i++) {
        if (s_cards[i].phase == CAL_STARTING || s_cards[i].phase == CAL_RUNNING) {
            return true;
        }
    }
    return s_test_ticket != 0;
}

static void readback_start(cal_card_t *card)
{
    card->read_count = 0;
    for (int i = 0; card->desc->readback[i] != NULL && i < MAX_READBACK; i++) {
        char cmd[AP_CFG_TEXT_LEN];
        snprintf(cmd, sizeof(cmd), "YD:%s", card->desc->readback[i]);
        card->read_ticket[i] = ap_config_submit(cmd);
        snprintf(card->read_value[i], sizeof(card->read_value[i]), "%s",
                 card->read_ticket[i] != 0 ? "..." : "busy");
        card->read_count++;
    }
}

static void readback_poll(cal_card_t *card)
{
    bool changed = false;
    for (int i = 0; i < card->read_count; i++) {
        if (card->read_ticket[i] == 0) {
            continue;
        }
        ap_cfg_result_t result;
        ap_config_result(card->read_ticket[i], &result);
        if (result.status == AP_CFG_PENDING) {
            continue;
        }
        card->read_ticket[i] = 0;
        changed = true;
        if (result.status == AP_CFG_VALUE || result.status == AP_CFG_DONE) {
            snprintf(card->read_value[i], sizeof(card->read_value[i]), "%.*s",
                     (int)sizeof(card->read_value[i]) - 1, result.value[0] != '\0' ? result.value : "(empty)");
        } else if (result.status == AP_CFG_FAIL) {
            snprintf(card->read_value[i], sizeof(card->read_value[i]), "FAIL");
        } else {
            snprintf(card->read_value[i], sizeof(card->read_value[i]), "no reply");
        }
    }
    if (!changed && card->read_count > 0 && lv_label_get_text(card->results)[0] != '\0') {
        return;
    }
    char text[320] = "";
    size_t n = 0;
    for (int i = 0; i < card->read_count && n < sizeof(text); i++) {
        n += (size_t)snprintf(text + n, sizeof(text) - n, "%s%s %s", (i > 0) ? "    " : "",
                              card->desc->readback[i], card->read_value[i]);
    }
    ui_ap_label_set(card->results, text);
}

/* ------------------------------------------------------------------------
 * Callbacks
 * ---------------------------------------------------------------------- */

static void start_cb(void *user_data)
{
    cal_card_t *card = user_data;
    card->start_ticket = ap_config_submit(card->desc->command);
    if (card->start_ticket == 0) {
        card->phase = CAL_NOT_STARTED;
        set_status(card->status, "Not sent: autopilot busy or not found", UI_COLOR_WARN);
        return;
    }
    card->phase = CAL_STARTING;
    card->mode_changed = false;
    set_status(card->status, "Starting...", UI_COLOR_FG);
}

static void read_cb(void *user_data)
{
    readback_start((cal_card_t *)user_data);
}

static void test_start_cb(void *user_data)
{
    LV_UNUSED(user_data);
    s_test_ticket = ap_config_submit(ap_drive_test_command);
    set_status(s_test_status, s_test_ticket != 0 ? "Starting..." : "Not sent: autopilot busy",
               s_test_ticket != 0 ? UI_COLOR_FG : UI_COLOR_WARN);
}

static void cmd_cb(void *user_data)
{
    ui_ap_send((ap_cmd_t)(intptr_t)user_data);
}

void ui_ap_calibration_standby_pressed(void)
{
    for (int i = 0; i < s_card_count; i++) {
        cal_card_t *card = &s_cards[i];
        if (card->phase == CAL_STARTING || card->phase == CAL_RUNNING) {
            card->phase = CAL_ABORTED;
            set_status(card->status, "Stopped with STANDBY", UI_COLOR_WARN);
        }
    }
}

/* ------------------------------------------------------------------------
 * Construction
 * ---------------------------------------------------------------------- */

static lv_obj_t *card_create(lv_obj_t *list, const char *title)
{
    lv_obj_t *card = ui_ap_panel_create(list);
    lv_obj_set_size(card, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(card, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(card, 6, 0);

    lv_obj_t *label = lv_label_create(card);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(label, UI_COLOR_FG, 0);
    lv_label_set_text(label, title);
    return card;
}

static lv_obj_t *text_create(lv_obj_t *parent, const char *prefix, const char *text)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_width(label, LV_PCT(100));
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(label, UI_COLOR_DIM, 0);
    lv_label_set_text_fmt(label, "%s%s", prefix, text);
    return label;
}

static lv_obj_t *button_row_create(lv_obj_t *card)
{
    lv_obj_t *row = lv_obj_create(card);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(row, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(row, 0, 0);
    lv_obj_set_style_pad_all(row, 0, 0);
    lv_obj_set_style_pad_column(row, 10, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    return row;
}

static lv_obj_t *status_create(lv_obj_t *row)
{
    lv_obj_t *label = lv_label_create(row);
    lv_obj_set_flex_grow(label, 1);
    lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(label, UI_COLOR_DIM, 0);
    lv_label_set_text(label, "");
    return label;
}

static void drive_test_card_create(lv_obj_t *list)
{
    lv_obj_t *card = card_create(list, "Drive and clutch test");
    text_create(card, "Before: ",
                "STANDBY, clutch disengaged, rudder centred by hand. The drive runs at full "
                "power: do not drive it into the stops.");
    text_create(card, "Then: ",
                "Clutch should engage. Stbd 1 must move the rudder to starboard, Port 1 to "
                "port. STANDBY ends the test. HOME centres the rudder and returns to STANDBY.");

    lv_obj_t *row = button_row_create(card);
    s_test_start = ui_ap_button_create(row, "Start test", NULL, true, UI_COLOR_WARN, test_start_cb,
                                       NULL);
    lv_obj_set_size(s_test_start, 170, BUTTON_H);
    s_test_port = ui_ap_button_create(row, LV_SYMBOL_LEFT " 1", "PORT", false, UI_COLOR_FG, cmd_cb,
                                      (void *)(intptr_t)AP_CMD_PORT_1);
    lv_obj_set_size(s_test_port, 90, BUTTON_H);
    s_test_stbd = ui_ap_button_create(row, "1 " LV_SYMBOL_RIGHT, "STBD", false, UI_COLOR_FG, cmd_cb,
                                      (void *)(intptr_t)AP_CMD_STBD_1);
    lv_obj_set_size(s_test_stbd, 90, BUTTON_H);
    s_test_home = ui_ap_button_create(row, "HOME", NULL, true, UI_COLOR_WARN, cmd_cb,
                                      (void *)(intptr_t)AP_CMD_HOME);
    lv_obj_set_size(s_test_home, 130, BUTTON_H);
    s_test_status = status_create(row);
}

static void cal_card_create(lv_obj_t *list, cal_card_t *c)
{
    lv_obj_t *card = card_create(list, c->desc->title);
    text_create(card, "Before: ", c->desc->before);
    text_create(card, "Then: ", c->desc->steps);

    lv_obj_t *row = button_row_create(card);
    c->start_button = ui_ap_button_create(row, "Start", NULL, true, UI_COLOR_WARN, start_cb, c);
    lv_obj_set_size(c->start_button, 170, BUTTON_H);
    c->read_button = ui_ap_button_create(row, "Read results", NULL, false, UI_COLOR_FG, read_cb, c);
    lv_obj_set_size(c->read_button, 170, BUTTON_H);
    c->status = status_create(row);

    c->results = lv_label_create(card);
    lv_obj_set_width(c->results, LV_PCT(100));
    lv_label_set_long_mode(c->results, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(c->results, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(c->results, UI_COLOR_FG, 0);
    lv_label_set_text(c->results, "");
}

lv_obj_t *ui_ap_calibration_create(lv_obj_t *parent)
{
    lv_obj_t *list = lv_obj_create(parent);
    lv_obj_set_size(list, LV_PCT(100), LV_PCT(100));
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(list, 0, 0);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_pad_row(list, 10, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);

    s_banner = lv_label_create(list);
    lv_obj_set_width(s_banner, LV_PCT(100));
    lv_label_set_long_mode(s_banner, LV_LABEL_LONG_WRAP);
    lv_obj_set_style_text_font(s_banner, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_banner, UI_COLOR_WARN, 0);
    lv_label_set_text(s_banner, "");

    drive_test_card_create(list);

    int count = 0;
    const ap_cal_desc_t *cals = ap_calibrations(&count);
    for (int i = 0; i < count && s_card_count < MAX_CARDS; i++) {
        cal_card_t *card = &s_cards[s_card_count++];
        card->desc = &cals[i];
        cal_card_create(list, card);
    }
    return list;
}

/* ------------------------------------------------------------------------
 * Polling
 * ---------------------------------------------------------------------- */

static void card_poll(cal_card_t *card, const ap_state_t *s)
{
    if (card->phase == CAL_STARTING) {
        ap_cfg_result_t result;
        ap_config_result(card->start_ticket, &result);
        if (result.status == AP_CFG_PENDING) {
            return;
        }
        card->start_ticket = 0;
        card->mode_at_start = s->mode;
        card->started_tick = lv_tick_get();
        switch (result.status) {
        case AP_CFG_DONE:
        case AP_CFG_VALUE:
            card->phase = CAL_RUNNING;
            set_status(card->status, "Running: follow the steps above", UI_COLOR_FG);
            break;
        case AP_CFG_NO_REPLY:
            /* It may have started anyway: the reply is the part that is lost
             * most easily. */
            card->phase = CAL_RUNNING;
            set_status(card->status, "No confirmation: listen for two beeps", UI_COLOR_WARN);
            break;
        case AP_CFG_FAIL:
            card->phase = CAL_NOT_STARTED;
            set_status(card->status, "Refused by autopilot", UI_COLOR_BAD);
            break;
        default:
            card->phase = CAL_NOT_STARTED;
            set_status(card->status, "Not sent", UI_COLOR_WARN);
            break;
        }
        return;
    }

    if (card->phase != CAL_RUNNING) {
        return;
    }
    if (s->alarm_active && s->alarm_id == card->desc->fail_alarm_id) {
        card->phase = CAL_FAILED;
        const char *name = ap_alarm_str(s->alarm_id);
        char buf[64];
        snprintf(buf, sizeof(buf), "Failed: %s", name != NULL ? name : "see alarm");
        set_status(card->status, buf, UI_COLOR_BAD);
        return;
    }
    if (s->mode != card->mode_at_start) {
        card->mode_changed = true;
    }
    if (card->mode_changed && s->mode == card->desc->done_mode &&
        lv_tick_elaps(card->started_tick) > CAL_SETTLE_MS) {
        card->phase = CAL_PASSED;
        set_status(card->status, "Finished: check the results below", UI_COLOR_OK);
        readback_start(card);
    }
}

void ui_ap_calibration_poll(const ap_state_t *s)
{
    if (s_banner == NULL) {
        return; /* Not built yet: nothing has been started from it. */
    }
    const bool standby = s->fresh && s->mode == AP_MODE_STANDBY;
    const bool running = any_running();

    if (!s->present) {
        ui_ap_label_set(s_banner, "Autopilot not found.");
    } else if (!s->fresh) {
        ui_ap_label_set(s_banner, "Autopilot not heard from: calibration locked.");
    } else if (!standby && !running && s->mode != AP_MODE_DRIVE_TEST) {
        ui_ap_label_set(s_banner, "Calibration starts only from STANDBY.");
    } else {
        ui_ap_label_set(s_banner, "");
    }

    /* Drive test. */
    if (s_test_ticket != 0) {
        ap_cfg_result_t result;
        ap_config_result(s_test_ticket, &result);
        if (result.status != AP_CFG_PENDING) {
            s_test_ticket = 0;
            if (result.status == AP_CFG_FAIL) {
                set_status(s_test_status, "Refused by autopilot", UI_COLOR_BAD);
            } else if (result.status == AP_CFG_NO_REPLY) {
                set_status(s_test_status, "No confirmation: listen for two beeps", UI_COLOR_WARN);
            } else if (result.status != AP_CFG_DONE && result.status != AP_CFG_VALUE) {
                set_status(s_test_status, "Not sent", UI_COLOR_WARN);
            }
        }
    }
    if (s->fresh && s->mode == AP_MODE_DRIVE_TEST) {
        set_status(s_test_status, "Test running: STANDBY ends it", UI_COLOR_OK);
    } else if (s->fresh && s->mode == AP_MODE_HOME) {
        set_status(s_test_status, "Centring the rudder", UI_COLOR_OK);
    } else if (s_test_ticket == 0 && (strcmp(lv_label_get_text(s_test_status),
                                             "Test running: STANDBY ends it") == 0 ||
                                      strcmp(lv_label_get_text(s_test_status),
                                             "Centring the rudder") == 0)) {
        set_status(s_test_status, "", UI_COLOR_DIM);
    }

    ui_ap_button_set_enabled(s_test_start, standby && !running);
    ui_ap_button_set_enabled(s_test_home, standby && !running);
    ui_ap_button_set_enabled(s_test_port, s->fresh && s->mode == AP_MODE_DRIVE_TEST);
    ui_ap_button_set_enabled(s_test_stbd, s->fresh && s->mode == AP_MODE_DRIVE_TEST);

    for (int i = 0; i < s_card_count; i++) {
        cal_card_t *card = &s_cards[i];
        card_poll(card, s);
        readback_poll(card);
        ui_ap_button_set_enabled(card->start_button, standby && !running);
        ui_ap_button_set_enabled(card->read_button, s->present);
    }
}

#endif /* CONFIG_AUTOPILOT_CALIBRATION */

#include "ui_autopilot.h"
#include "ui_ap_button.h"
#include "ui_ap_internal.h"
#include "ui_theme.h"
#include "n2k_channels.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

/* The page follows the autopilot at this rate. 127501 reports a mode change
 * the moment it happens and 127237 comes several times a second, so a fifth
 * of a second is as quick as the eye would notice. */
#define AP_POLL_MS 200

/* How long a command's outcome stays in the feedback line. */
#define AP_FEEDBACK_MS 6000

#define TOP_BAR_HEIGHT 60
#define TAB_WIDTH 140
#define STANDBY_WIDTH 220

#define LEFT_WIDTH 330
#define RUDDER_BAR_WIDTH 290
#define RUDDER_RANGE_DEG 35

/* Engage buttons fill amber: they are about to hand the helm over. */
#define ENGAGE_ACCENT UI_COLOR_WARN
#define STANDBY_BG lv_color_hex(0x8A1E1E)
#define STANDBY_BG_PRESSED lv_color_hex(0xB02828)

#define ALARM_BG lv_color_hex(0x4A1414)

enum {
    TAB_CONTROL = 0,
    TAB_SETTINGS,
#if CONFIG_AUTOPILOT_CALIBRATION
    TAB_CALIBRATION,
#endif
    TAB_COUNT
};

static lv_obj_t *s_view;
static lv_obj_t *s_header_label;
static lv_obj_t *s_tab_button[TAB_COUNT];
static lv_obj_t *s_tab_page[TAB_COUNT];
static int s_tab = TAB_CONTROL;
static lv_obj_t *s_standby_button;

/* Settings and Calibration are built the first time they are opened: they
 * are long lists, a second or so of work for LVGL, which would otherwise be
 * added to every boot for pages that are seldom visited. */
static bool s_tab_built[TAB_COUNT];
static lv_obj_t *s_tab_loading[TAB_COUNT];

/* Control tab */
static lv_obj_t *s_mode_label;
static lv_obj_t *s_mode_detail;
static lv_obj_t *s_target_caption;
static lv_obj_t *s_target_value;
static lv_obj_t *s_heading_value;
static lv_obj_t *s_rudder_bar;
static lv_obj_t *s_rudder_order;
static lv_obj_t *s_rudder_value;
static lv_obj_t *s_feedback;
static lv_obj_t *s_alarm_box;
static lv_obj_t *s_alarm_label;
static lv_obj_t *s_device_label;

static lv_obj_t *s_btn_auto;
static lv_obj_t *s_btn_wind;
static lv_obj_t *s_btn_track;
static lv_obj_t *s_btn_adjust[4];
static lv_obj_t *s_btn_tack;
static lv_obj_t *s_btn_dismiss;

static uint32_t s_feedback_seq;
static uint32_t s_feedback_since;
static ap_ack_t s_feedback_ack;
static char s_feedback_override[48];

/* ------------------------------------------------------------------------
 * Shared helpers (ui_ap_internal.h)
 * ---------------------------------------------------------------------- */

lv_color_t ui_ap_mode_color(ap_mode_t mode)
{
    switch (mode) {
    case AP_MODE_AUTO:
    case AP_MODE_HEADING_HOLD:
    case AP_MODE_WIND:
    case AP_MODE_TRACK:
        return UI_COLOR_OK;
    case AP_MODE_STANDBY:
        return UI_COLOR_FG;
    case AP_MODE_UNKNOWN:
        return UI_COLOR_DIM;
    default:
        return UI_COLOR_WARN;
    }
}

lv_obj_t *ui_ap_panel_create(lv_obj_t *parent)
{
    lv_obj_t *panel = lv_obj_create(parent);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(panel, UI_COLOR_PANEL_BG, 0);
    lv_obj_set_style_border_color(panel, UI_COLOR_BORDER, 0);
    lv_obj_set_style_border_width(panel, 1, 0);
    lv_obj_set_style_radius(panel, 8, 0);
    lv_obj_set_style_pad_all(panel, UI_AP_PAD, 0);
    return panel;
}

lv_obj_t *ui_ap_caption_create(lv_obj_t *parent, const char *text)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_12, 0);
    lv_obj_set_style_text_color(label, UI_COLOR_DIM, 0);
    lv_label_set_text(label, text);
    return label;
}

static const char *cmd_name(ap_cmd_t cmd)
{
    switch (cmd) {
    case AP_CMD_STANDBY:       return "STANDBY";
    case AP_CMD_AUTO:          return "AUTO";
    case AP_CMD_WIND:          return "WIND";
    case AP_CMD_TRACK:         return "TRACK";
    case AP_CMD_PORT_1:        return "Port 1";
    case AP_CMD_STBD_1:        return "Stbd 1";
    case AP_CMD_PORT_10:       return "Port 10";
    case AP_CMD_STBD_10:       return "Stbd 10";
    case AP_CMD_TACK:          return "TACK";
    case AP_CMD_DISMISS_ALARM: return "Dismiss";
    case AP_CMD_HOME:          return "HOME";
    default:                   return "Command";
    }
}

void ui_ap_send(ap_cmd_t cmd)
{
    const esp_err_t err = ap_command(cmd);
    if (err == ESP_OK) {
        s_feedback_override[0] = '\0';
        return;
    }
    snprintf(s_feedback_override, sizeof(s_feedback_override), "%s not sent: %s", cmd_name(cmd),
             (err == ESP_ERR_NO_MEM) ? "busy" : "autopilot not responding");
    s_feedback_since = lv_tick_get();
    if (s_feedback != NULL) {
        ui_ap_label_set(s_feedback, s_feedback_override);
        lv_obj_set_style_text_color(s_feedback, UI_COLOR_WARN, 0);
    }
}

/* ------------------------------------------------------------------------
 * Callbacks
 * ---------------------------------------------------------------------- */

static void cmd_button_cb(void *user_data)
{
    ui_ap_send((ap_cmd_t)(intptr_t)user_data);
}

static void standby_cb(void *user_data)
{
    LV_UNUSED(user_data);
    ui_ap_send(AP_CMD_STANDBY);
#if CONFIG_AUTOPILOT_CALIBRATION
    ui_ap_calibration_standby_pressed();
#endif
}

static void tab_build(int tab)
{
    if (s_tab_built[tab]) {
        return;
    }
    s_tab_built[tab] = true;
    if (s_tab_loading[tab] != NULL) {
        lv_obj_delete(s_tab_loading[tab]);
        s_tab_loading[tab] = NULL;
    }
    switch (tab) {
    case TAB_SETTINGS:
        ui_ap_settings_create(s_tab_page[tab]);
        break;
#if CONFIG_AUTOPILOT_CALIBRATION
    case TAB_CALIBRATION:
        ui_ap_calibration_create(s_tab_page[tab]);
        break;
#endif
    default:
        break;
    }
}

static void tab_build_timer_cb(lv_timer_t *timer)
{
    const int tab = (int)(intptr_t)lv_timer_get_user_data(timer);
    tab_build(tab);
    if (tab == TAB_SETTINGS && s_tab == TAB_SETTINGS) {
        ui_ap_settings_shown();
    }
}

static void tab_select(int tab)
{
    s_tab = tab;
    for (int i = 0; i < TAB_COUNT; i++) {
        if (i == tab) {
            lv_obj_add_state(s_tab_button[i], LV_STATE_CHECKED);
            lv_obj_remove_flag(s_tab_page[i], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_remove_state(s_tab_button[i], LV_STATE_CHECKED);
            lv_obj_add_flag(s_tab_page[i], LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (!s_tab_built[tab]) {
        /* Shown first so the tap is answered at once; the build runs after
         * the next frame has been drawn. */
        if (s_tab_loading[tab] == NULL) {
            s_tab_loading[tab] = lv_label_create(s_tab_page[tab]);
            lv_obj_set_style_text_font(s_tab_loading[tab], &lv_font_montserrat_16, 0);
            lv_obj_set_style_text_color(s_tab_loading[tab], UI_COLOR_DIM, 0);
            lv_label_set_text(s_tab_loading[tab], "Loading...");
            lv_obj_center(s_tab_loading[tab]);
            lv_timer_t *timer = lv_timer_create(tab_build_timer_cb, 50, (void *)(intptr_t)tab);
            lv_timer_set_repeat_count(timer, 1);
        }
    } else if (tab == TAB_SETTINGS) {
        ui_ap_settings_shown();
    }
}

static void tab_event_cb(lv_event_t *e)
{
    tab_select((int)(intptr_t)lv_event_get_user_data(e));
}

/* ------------------------------------------------------------------------
 * Control tab
 * ---------------------------------------------------------------------- */

static void format_heading(char *buf, size_t len, float deg, bool magnetic)
{
    if (isnan(deg)) {
        snprintf(buf, len, "--");
    } else {
        snprintf(buf, len, "%03d\xC2\xB0%s", ((int)lroundf(deg)) % 360, magnetic ? "M" : "T");
    }
}

static void control_update(const ap_state_t *s)
{
    char buf[64];

    /* Mode and what it means. */
    if (!s->present) {
        ui_ap_label_set(s_mode_label, "NOT FOUND");
        lv_obj_set_style_text_color(s_mode_label, UI_COLOR_DIM, 0);
        ui_ap_label_set(s_mode_detail, "Looking for the autopilot on the bus");
        lv_obj_set_style_text_color(s_mode_detail, UI_COLOR_DIM, 0);
    } else {
        ui_ap_label_set(s_mode_label, ap_mode_str(s->mode));
        lv_obj_set_style_text_color(s_mode_label, ui_ap_mode_color(s->mode), 0);
        const char *detail;
        if (!s->fresh) {
            detail = "Not heard from - controls locked";
        } else {
            switch (s->mode) {
            case AP_MODE_STANDBY:      detail = "Steering by hand"; break;
            case AP_MODE_AUTO:         detail = "Holding a course over ground"; break;
            case AP_MODE_HEADING_HOLD: detail = "Holding a compass heading"; break;
            case AP_MODE_WIND:         detail = "Holding a wind angle"; break;
            case AP_MODE_TRACK:        detail = "Following the route"; break;
            case AP_MODE_MANUAL:       detail = "Manual (follow-up) steering"; break;
            case AP_MODE_HOME:         detail = "Centring the rudder"; break;
            case AP_MODE_DRIVE_TEST:   detail = "Drive test: Port/Stbd 1 move the rudder"; break;
            case AP_MODE_OTHER:        detail = "Calibrating or busy"; break;
            default:                   detail = "Waiting for status"; break;
            }
        }
        ui_ap_label_set(s_mode_detail, detail);
        lv_obj_set_style_text_color(s_mode_detail, s->fresh ? UI_COLOR_DIM : UI_COLOR_WARN, 0);
    }

    /* Target: course or heading, or wind angle in WIND. */
    const char *caption = "TARGET";
    float target = NAN;
    switch (s->mode) {
    case AP_MODE_AUTO:
    case AP_MODE_TRACK:
        target = !isnan(s->track_deg) ? s->track_deg : s->heading_to_steer_deg;
        caption = (s->mode == AP_MODE_AUTO) ? "TARGET COURSE" : "TARGET TRACK";
        break;
    case AP_MODE_HEADING_HOLD:
        target = !isnan(s->heading_to_steer_deg) ? s->heading_to_steer_deg : s->track_deg;
        caption = "TARGET HEADING";
        break;
    default:
        break;
    }
    if (s->mode == AP_MODE_WIND && s->fresh) {
        caption = "TARGET WIND ANGLE";
        if (isnan(s->target_wind_deg)) {
            snprintf(buf, sizeof(buf), "--");
        } else {
            const int w = (int)lroundf(s->target_wind_deg);
            snprintf(buf, sizeof(buf), "%d\xC2\xB0 %s", abs(w), (w >= 0) ? "STBD" : "PORT");
        }
    } else if (s->fresh) {
        format_heading(buf, sizeof(buf), target, s->heading_magnetic);
    } else {
        snprintf(buf, sizeof(buf), "--");
    }
    ui_ap_label_set(s_target_caption, caption);
    ui_ap_label_set(s_target_value, buf);

    /* Heading: the autopilot's own, else whatever compass the panel has. */
    float heading = s->fresh ? s->heading_deg : NAN;
    bool magnetic = s->heading_magnetic;
    if (isnan(heading)) {
        n2k_reading_t reading;
        if (n2k_channels_read(N2K_CH_HEADING, &reading) == ESP_OK && reading.valid) {
            heading = reading.value;
            magnetic = (reading.qualifier == N2K_HEADING_REF_MAGNETIC);
        }
    }
    format_heading(buf, sizeof(buf), heading, magnetic);
    ui_ap_label_set(s_heading_value, buf);

    /* Rudder: measured angle as the bar, the autopilot's order as a tick. */
    n2k_reading_t rudder;
    if (n2k_channels_read(N2K_CH_RUDDER, &rudder) == ESP_OK && rudder.valid) {
        int angle = (int)lroundf(rudder.value);
        if (angle > RUDDER_RANGE_DEG) angle = RUDDER_RANGE_DEG;
        if (angle < -RUDDER_RANGE_DEG) angle = -RUDDER_RANGE_DEG;
        if (lv_bar_get_value(s_rudder_bar) != angle) {
            lv_bar_set_value(s_rudder_bar, angle, LV_ANIM_OFF);
        }
        const int shown = (int)lroundf(rudder.value);
        if (shown == 0) {
            snprintf(buf, sizeof(buf), "0\xC2\xB0");
        } else {
            snprintf(buf, sizeof(buf), "%d\xC2\xB0 %s", abs(shown), shown > 0 ? "S" : "P");
        }
    } else {
        if (lv_bar_get_value(s_rudder_bar) != 0) {
            lv_bar_set_value(s_rudder_bar, 0, LV_ANIM_OFF);
        }
        snprintf(buf, sizeof(buf), "--");
    }
    ui_ap_label_set(s_rudder_value, buf);

    if (s->fresh && !isnan(s->commanded_rudder_deg)) {
        float order = s->commanded_rudder_deg;
        if (order > RUDDER_RANGE_DEG) order = RUDDER_RANGE_DEG;
        if (order < -RUDDER_RANGE_DEG) order = -RUDDER_RANGE_DEG;
        const int32_t x = (int32_t)lroundf((order + RUDDER_RANGE_DEG) / (2.0f * RUDDER_RANGE_DEG) *
                                           RUDDER_BAR_WIDTH) - 2;
        if (lv_obj_get_x(s_rudder_order) != x) {
            lv_obj_set_x(s_rudder_order, x);
        }
        lv_obj_remove_flag(s_rudder_order, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_rudder_order, LV_OBJ_FLAG_HIDDEN);
    }

    /* Alarm. */
    if (s->present && s->alarm_active) {
        const char *name = ap_alarm_str(s->alarm_id);
        if (name != NULL) {
            snprintf(buf, sizeof(buf), LV_SYMBOL_WARNING " %s", name);
        } else if (s->alarm_text[0] != '\0') {
            snprintf(buf, sizeof(buf), LV_SYMBOL_WARNING " %s", s->alarm_text);
        } else if (s->alarm_id != 0) {
            snprintf(buf, sizeof(buf), LV_SYMBOL_WARNING " Alarm %u", (unsigned)s->alarm_id);
        } else {
            snprintf(buf, sizeof(buf), LV_SYMBOL_WARNING " Alarm");
        }
        ui_ap_label_set(s_alarm_label, buf);
        lv_obj_remove_flag(s_alarm_box, LV_OBJ_FLAG_HIDDEN);
    } else {
        lv_obj_add_flag(s_alarm_box, LV_OBJ_FLAG_HIDDEN);
    }

    /* Feedback on the last command, from the autopilot's reply. */
    if (s->cmd_seq != s_feedback_seq || s->last_ack != s_feedback_ack) {
        s_feedback_seq = s->cmd_seq;
        s_feedback_ack = s->last_ack;
        s_feedback_since = lv_tick_get();
        s_feedback_override[0] = '\0';
        const char *what;
        lv_color_t color = UI_COLOR_DIM;
        switch (s->last_ack) {
        case AP_ACK_QUEUED:
        case AP_ACK_SENT:     what = "sent"; break;
        case AP_ACK_ACCEPTED: what = "accepted"; break;
        case AP_ACK_DONE:     what = "done"; color = UI_COLOR_OK; break;
        case AP_ACK_REJECTED: what = "refused by autopilot"; color = UI_COLOR_BAD; break;
        case AP_ACK_NO_REPLY: what = "no reply"; color = UI_COLOR_WARN; break;
        default:              what = NULL; break;
        }
        if (what != NULL) {
            snprintf(buf, sizeof(buf), "%s: %s", cmd_name(s->last_cmd), what);
            ui_ap_label_set(s_feedback, buf);
            lv_obj_set_style_text_color(s_feedback, color, 0);
        }
    } else if (lv_tick_elaps(s_feedback_since) > AP_FEEDBACK_MS) {
        ui_ap_label_set(s_feedback, "");
    }

    if (s->present) {
        snprintf(buf, sizeof(buf), "YDAP-04 at address %u", (unsigned)s->address);
    } else {
        buf[0] = '\0';
    }
    ui_ap_label_set(s_device_label, buf);

    /* What can be pressed. */
    const bool engaged = s->mode == AP_MODE_AUTO || s->mode == AP_MODE_HEADING_HOLD ||
                         s->mode == AP_MODE_WIND || s->mode == AP_MODE_TRACK;
    const bool can_adjust = s->fresh && (engaged || s->mode == AP_MODE_DRIVE_TEST);

    ui_ap_button_set_enabled(s_btn_auto, s->fresh);
    ui_ap_button_set_enabled(s_btn_wind, s->fresh);
    ui_ap_button_set_enabled(s_btn_track, s->fresh);
    ui_ap_button_set_active(s_btn_auto, s->fresh && (s->mode == AP_MODE_AUTO ||
                                                     s->mode == AP_MODE_HEADING_HOLD));
    ui_ap_button_set_active(s_btn_wind, s->fresh && s->mode == AP_MODE_WIND);
    ui_ap_button_set_active(s_btn_track, s->fresh && s->mode == AP_MODE_TRACK);
    ui_ap_button_set_text(s_btn_auto, s->auto_is_heading_hold ? "AUTO (HDG)" : "AUTO");
    for (int i = 0; i < 4; i++) {
        ui_ap_button_set_enabled(s_btn_adjust[i], can_adjust);
    }
    ui_ap_button_set_enabled(s_btn_tack, s->fresh && s->mode == AP_MODE_WIND);
    ui_ap_button_set_enabled(s_btn_dismiss, s->fresh && s->alarm_active);
}

static lv_obj_t *big_value_create(lv_obj_t *parent)
{
    lv_obj_t *label = lv_label_create(parent);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_28, 0);
    lv_obj_set_style_text_color(label, UI_COLOR_FG, 0);
    lv_label_set_text(label, "--");
    return label;
}

/* @p content_w, @p content_h: the page's size inside its padding. Passed in
 * rather than read back, since a hidden page has not been laid out. */
static void control_create(lv_obj_t *page, int32_t content_w, int32_t content_h)
{
    /* ---- Left: what the autopilot is doing ---- */
    lv_obj_t *left = ui_ap_panel_create(page);
    lv_obj_set_size(left, LEFT_WIDTH, LV_PCT(100));
    lv_obj_align(left, LV_ALIGN_TOP_LEFT, 0, 0);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_style_pad_row(left, 2, 0);

    s_mode_label = big_value_create(left);
    s_mode_detail = ui_ap_caption_create(left, "");
    lv_obj_set_style_text_font(s_mode_detail, &lv_font_montserrat_14, 0);
    lv_obj_set_style_pad_bottom(s_mode_detail, 10, 0);

    s_target_caption = ui_ap_caption_create(left, "TARGET");
    s_target_value = big_value_create(left);
    lv_obj_set_style_pad_bottom(s_target_value, 6, 0);

    ui_ap_caption_create(left, "HEADING");
    s_heading_value = big_value_create(left);
    lv_obj_set_style_pad_bottom(s_heading_value, 6, 0);

    lv_obj_t *rudder_row = lv_obj_create(left);
    lv_obj_remove_flag(rudder_row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(rudder_row, LV_PCT(100), 16);
    lv_obj_set_style_bg_opa(rudder_row, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(rudder_row, 0, 0);
    lv_obj_set_style_pad_all(rudder_row, 0, 0);
    lv_obj_t *rudder_caption = ui_ap_caption_create(rudder_row, "RUDDER");
    lv_obj_align(rudder_caption, LV_ALIGN_LEFT_MID, 0, 0);
    s_rudder_value = ui_ap_caption_create(rudder_row, "--");
    lv_obj_set_style_text_color(s_rudder_value, UI_COLOR_FG, 0);
    lv_obj_align(s_rudder_value, LV_ALIGN_RIGHT_MID, 0, 0);

    /* The bar and the order tick share a container so the tick can sit over
     * the bar at an x worked out from the angle. */
    lv_obj_t *bar_box = lv_obj_create(left);
    lv_obj_remove_flag(bar_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(bar_box, RUDDER_BAR_WIDTH, 26);
    lv_obj_set_style_bg_opa(bar_box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(bar_box, 0, 0);
    lv_obj_set_style_pad_all(bar_box, 0, 0);

    s_rudder_bar = lv_bar_create(bar_box);
    lv_obj_set_size(s_rudder_bar, RUDDER_BAR_WIDTH, 14);
    lv_obj_align(s_rudder_bar, LV_ALIGN_CENTER, 0, 0);
    lv_bar_set_range(s_rudder_bar, -RUDDER_RANGE_DEG, RUDDER_RANGE_DEG);
    lv_bar_set_mode(s_rudder_bar, LV_BAR_MODE_SYMMETRICAL);
    lv_bar_set_value(s_rudder_bar, 0, LV_ANIM_OFF);
    lv_obj_set_style_bg_color(s_rudder_bar, UI_COLOR_BORDER, LV_PART_MAIN);
    lv_obj_set_style_bg_color(s_rudder_bar, UI_COLOR_FG, LV_PART_INDICATOR);
    lv_obj_set_style_radius(s_rudder_bar, 3, LV_PART_MAIN);
    lv_obj_set_style_radius(s_rudder_bar, 3, LV_PART_INDICATOR);

    lv_obj_t *centre = lv_obj_create(bar_box);
    lv_obj_remove_flag(centre, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(centre, 2, 26);
    lv_obj_set_style_border_width(centre, 0, 0);
    lv_obj_set_style_bg_color(centre, UI_COLOR_DIM, 0);
    lv_obj_align(centre, LV_ALIGN_CENTER, 0, 0);

    s_rudder_order = lv_obj_create(bar_box);
    lv_obj_remove_flag(s_rudder_order, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_rudder_order, 4, 26);
    lv_obj_set_style_border_width(s_rudder_order, 0, 0);
    lv_obj_set_style_radius(s_rudder_order, 1, 0);
    lv_obj_set_style_bg_color(s_rudder_order, UI_COLOR_WARN, 0);
    lv_obj_set_pos(s_rudder_order, RUDDER_BAR_WIDTH / 2 - 2, 0);
    lv_obj_add_flag(s_rudder_order, LV_OBJ_FLAG_HIDDEN);

    lv_obj_t *legend = ui_ap_caption_create(left, "bar: rudder    amber: autopilot order");
    lv_obj_set_style_pad_bottom(legend, 6, 0);

    s_alarm_box = lv_obj_create(left);
    lv_obj_remove_flag(s_alarm_box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_size(s_alarm_box, LV_PCT(100), LV_SIZE_CONTENT);
    lv_obj_set_style_bg_color(s_alarm_box, ALARM_BG, 0);
    lv_obj_set_style_border_color(s_alarm_box, UI_COLOR_BAD, 0);
    lv_obj_set_style_border_width(s_alarm_box, 1, 0);
    lv_obj_set_style_radius(s_alarm_box, 6, 0);
    lv_obj_set_style_pad_all(s_alarm_box, 6, 0);
    s_alarm_label = lv_label_create(s_alarm_box);
    lv_obj_set_width(s_alarm_label, LV_PCT(100));
    lv_label_set_long_mode(s_alarm_label, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(s_alarm_label, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(s_alarm_label, UI_COLOR_FG, 0);
    lv_label_set_text(s_alarm_label, "");
    lv_obj_add_flag(s_alarm_box, LV_OBJ_FLAG_HIDDEN);

    s_feedback = lv_label_create(left);
    lv_obj_set_width(s_feedback, LV_PCT(100));
    lv_label_set_long_mode(s_feedback, LV_LABEL_LONG_DOT);
    lv_obj_set_style_text_font(s_feedback, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_feedback, UI_COLOR_DIM, 0);
    lv_label_set_text(s_feedback, "");

    s_device_label = ui_ap_caption_create(left, "");

    /* ---- Right: controls ---- */
    lv_obj_t *right = lv_obj_create(page);
    lv_obj_remove_flag(right, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(right, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(right, 0, 0);
    lv_obj_set_style_pad_all(right, 0, 0);
    const int32_t right_w = content_w - LEFT_WIDTH - UI_AP_PAD;
    lv_obj_set_size(right, right_w, LV_PCT(100));
    lv_obj_align(right, LV_ALIGN_TOP_RIGHT, 0, 0);

    const int32_t gap = 10;
    const int32_t w3 = (right_w - 2 * gap) / 3;
    const int32_t w4 = (right_w - 3 * gap) / 4;
    const int32_t w2 = (right_w - gap) / 2;
    const int32_t row_h = 92;

    lv_obj_t *cap = ui_ap_caption_create(right, "ENGAGE  (hold until the bar fills)");
    lv_obj_set_pos(cap, 0, 0);
    int32_t y = 18;

    s_btn_auto = ui_ap_button_create(right, "AUTO", NULL, true, ENGAGE_ACCENT, cmd_button_cb,
                                     (void *)(intptr_t)AP_CMD_AUTO);
    s_btn_wind = ui_ap_button_create(right, "WIND", NULL, true, ENGAGE_ACCENT, cmd_button_cb,
                                     (void *)(intptr_t)AP_CMD_WIND);
    s_btn_track = ui_ap_button_create(right, "TRACK", NULL, true, ENGAGE_ACCENT, cmd_button_cb,
                                      (void *)(intptr_t)AP_CMD_TRACK);
    lv_obj_t *engage[3] = {s_btn_auto, s_btn_wind, s_btn_track};
    for (int i = 0; i < 3; i++) {
        lv_obj_set_size(engage[i], w3, row_h);
        lv_obj_set_pos(engage[i], i * (w3 + gap), y);
        ui_ap_button_set_font(engage[i], &lv_font_montserrat_28);
    }
    y += row_h + 14;

    cap = ui_ap_caption_create(right, "COURSE  (tap)");
    lv_obj_set_pos(cap, 0, y);
    y += 18;

    static const struct {
        const char *text;
        const char *caption;
        ap_cmd_t cmd;
    } adjust[4] = {
        {LV_SYMBOL_LEFT " 10", "PORT", AP_CMD_PORT_10},
        {LV_SYMBOL_LEFT " 1", "PORT", AP_CMD_PORT_1},
        {"1 " LV_SYMBOL_RIGHT, "STBD", AP_CMD_STBD_1},
        {"10 " LV_SYMBOL_RIGHT, "STBD", AP_CMD_STBD_10},
    };
    for (int i = 0; i < 4; i++) {
        s_btn_adjust[i] = ui_ap_button_create(right, adjust[i].text, adjust[i].caption, false,
                                              UI_COLOR_FG, cmd_button_cb,
                                              (void *)(intptr_t)adjust[i].cmd);
        lv_obj_set_size(s_btn_adjust[i], w4, row_h);
        lv_obj_set_pos(s_btn_adjust[i], i * (w4 + gap), y);
        ui_ap_button_set_font(s_btn_adjust[i], &lv_font_montserrat_28);
    }
    y += row_h + gap + 6;

    const int32_t last_h = content_h - y;
    s_btn_tack = ui_ap_button_create(right, "TACK", NULL, true, ENGAGE_ACCENT, cmd_button_cb,
                                     (void *)(intptr_t)AP_CMD_TACK);
    lv_obj_set_size(s_btn_tack, w2, last_h);
    lv_obj_set_pos(s_btn_tack, 0, y);
    s_btn_dismiss = ui_ap_button_create(right, "DISMISS ALARM", NULL, false, UI_COLOR_BAD,
                                        cmd_button_cb, (void *)(intptr_t)AP_CMD_DISMISS_ALARM);
    lv_obj_set_size(s_btn_dismiss, w2, last_h);
    lv_obj_set_pos(s_btn_dismiss, w2 + gap, y);
}

/* ------------------------------------------------------------------------
 * Page
 * ---------------------------------------------------------------------- */

static void header_update(const ap_state_t *s)
{
    if (s_header_label == NULL) {
        return;
    }
    char buf[48];
    lv_color_t color = UI_COLOR_FG;

    if (!s->present || !s->fresh) {
        snprintf(buf, sizeof(buf), "Autopilot");
        color = s->present ? UI_COLOR_WARN : UI_COLOR_FG;
    } else if (s->alarm_active) {
        snprintf(buf, sizeof(buf), LV_SYMBOL_WARNING " %s", ap_mode_str(s->mode));
        color = UI_COLOR_BAD;
    } else {
        color = ui_ap_mode_color(s->mode);
        float target = NAN;
        if (s->mode == AP_MODE_AUTO || s->mode == AP_MODE_TRACK) {
            target = !isnan(s->track_deg) ? s->track_deg : s->heading_to_steer_deg;
        } else if (s->mode == AP_MODE_HEADING_HOLD) {
            target = !isnan(s->heading_to_steer_deg) ? s->heading_to_steer_deg : s->track_deg;
        }
        if (s->mode == AP_MODE_WIND && !isnan(s->target_wind_deg)) {
            const int w = (int)lroundf(s->target_wind_deg);
            snprintf(buf, sizeof(buf), "WIND %d\xC2\xB0%s", abs(w), w >= 0 ? "S" : "P");
        } else if (!isnan(target)) {
            snprintf(buf, sizeof(buf), "%s %03d\xC2\xB0", ap_mode_str(s->mode),
                     ((int)lroundf(target)) % 360);
        } else if (s->mode == AP_MODE_STANDBY) {
            snprintf(buf, sizeof(buf), "AP: STANDBY");
        } else {
            snprintf(buf, sizeof(buf), "AP: %s", ap_mode_str(s->mode));
        }
    }
    ui_ap_label_set(s_header_label, buf);
    lv_obj_set_style_text_color(s_header_label, color, 0);
}

static void poll_cb(lv_timer_t *timer)
{
    LV_UNUSED(timer);
    ap_state_t s;
    ap_get_state(&s);

    header_update(&s);
    ui_ap_button_set_enabled(s_standby_button, s.present);

    /* The other tabs track commands in flight, so they are polled hidden or
     * not; the control widgets only need to be right when seen. */
    ui_ap_settings_poll(&s);
#if CONFIG_AUTOPILOT_CALIBRATION
    ui_ap_calibration_poll(&s);
#endif
    if (!lv_obj_has_flag(s_view, LV_OBJ_FLAG_HIDDEN)) {
        control_update(&s);
    }
}

static lv_obj_t *tab_button_create(lv_obj_t *parent, const char *text, int tab)
{
    lv_obj_t *button = lv_button_create(parent);
    lv_obj_set_size(button, TAB_WIDTH, TOP_BAR_HEIGHT - 2 * 8);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_set_style_radius(button, 6, 0);
    lv_obj_set_style_bg_color(button, UI_COLOR_PANEL_BG, 0);
    lv_obj_set_style_bg_color(button, lv_color_hex(0x2E3A4A), LV_STATE_CHECKED);
    lv_obj_set_style_border_width(button, 1, 0);
    lv_obj_set_style_border_color(button, UI_COLOR_BORDER, 0);
    lv_obj_set_style_border_color(button, UI_COLOR_FG, LV_STATE_CHECKED);
    lv_obj_set_style_text_color(button, UI_COLOR_DIM, 0);
    lv_obj_set_style_text_color(button, UI_COLOR_FG, LV_STATE_CHECKED);
    lv_obj_add_event_cb(button, tab_event_cb, LV_EVENT_CLICKED, (void *)(intptr_t)tab);

    lv_obj_t *label = lv_label_create(button);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_16, 0);
    lv_label_set_text(label, text);
    lv_obj_center(label);
    return button;
}

static lv_obj_t *tab_page_create(lv_obj_t *parent, int32_t width, int32_t height)
{
    lv_obj_t *page = lv_obj_create(parent);
    lv_obj_set_size(page, width, height);
    lv_obj_set_pos(page, 0, TOP_BAR_HEIGHT);
    lv_obj_remove_flag(page, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(page, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(page, 0, 0);
    lv_obj_set_style_radius(page, 0, 0);
    lv_obj_set_style_pad_all(page, UI_AP_PAD, 0);
    lv_obj_set_style_pad_top(page, 0, 0);
    lv_obj_add_flag(page, LV_OBJ_FLAG_HIDDEN);
    return page;
}

void ui_autopilot_create(lv_obj_t *parent, int32_t y, int32_t height, lv_obj_t *header_label)
{
    const int32_t width = lv_display_get_horizontal_resolution(NULL);
    s_header_label = header_label;

    s_view = lv_obj_create(parent);
    lv_obj_set_size(s_view, width, height);
    lv_obj_set_pos(s_view, 0, y);
    lv_obj_remove_flag(s_view, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_opa(s_view, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s_view, 0, 0);
    lv_obj_set_style_radius(s_view, 0, 0);
    lv_obj_set_style_pad_all(s_view, 0, 0);

    /* Top bar: tabs on the left, STANDBY on the right of every tab. */
    static const char *const tab_names[TAB_COUNT] = {
        "Control",
        "Settings",
#if CONFIG_AUTOPILOT_CALIBRATION
        "Calibration",
#endif
    };
    for (int i = 0; i < TAB_COUNT; i++) {
        s_tab_button[i] = tab_button_create(s_view, tab_names[i], i);
        lv_obj_set_pos(s_tab_button[i], UI_AP_PAD + i * (TAB_WIDTH + 8), 8);
    }

    s_standby_button = ui_ap_button_create(s_view, "STANDBY", NULL, false, UI_COLOR_BAD,
                                           standby_cb, NULL);
    lv_obj_set_size(s_standby_button, STANDBY_WIDTH, TOP_BAR_HEIGHT - 2 * 6);
    lv_obj_set_pos(s_standby_button, width - UI_AP_PAD - STANDBY_WIDTH, 6);
    lv_obj_set_style_bg_color(s_standby_button, STANDBY_BG, 0);
    lv_obj_set_style_bg_color(s_standby_button, STANDBY_BG_PRESSED, LV_STATE_PRESSED);
    lv_obj_set_style_border_color(s_standby_button, UI_COLOR_BAD, 0);
    ui_ap_button_set_font(s_standby_button, &lv_font_montserrat_28);

    const int32_t page_h = height - TOP_BAR_HEIGHT;
    s_tab_page[TAB_CONTROL] = tab_page_create(s_view, width, page_h);
    s_tab_page[TAB_SETTINGS] = tab_page_create(s_view, width, page_h);
#if CONFIG_AUTOPILOT_CALIBRATION
    s_tab_page[TAB_CALIBRATION] = tab_page_create(s_view, width, page_h);
#endif
    control_create(s_tab_page[TAB_CONTROL], width - 2 * UI_AP_PAD, page_h - UI_AP_PAD);
    s_tab_built[TAB_CONTROL] = true;

    tab_select(TAB_CONTROL);
    lv_obj_add_flag(s_view, LV_OBJ_FLAG_HIDDEN);

    poll_cb(NULL);
    lv_timer_create(poll_cb, AP_POLL_MS, NULL);
}

void ui_autopilot_set_visible(bool visible)
{
    if (s_view == NULL) {
        return;
    }
    if (visible) {
        lv_obj_remove_flag(s_view, LV_OBJ_FLAG_HIDDEN);
        if (s_tab == TAB_SETTINGS) {
            ui_ap_settings_shown();
        }
        poll_cb(NULL);
    } else {
        lv_obj_add_flag(s_view, LV_OBJ_FLAG_HIDDEN);
    }
}

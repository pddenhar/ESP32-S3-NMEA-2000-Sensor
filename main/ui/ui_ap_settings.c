/*
 * Autopilot Settings tab: the curated list from the backend's table, read
 * from the autopilot when the tab is first opened and written one setting at
 * a time. A value shown is always one the autopilot reported: after a write
 * is accepted the setting is read back, since the autopilot may round it.
 */

#include "ui_ap_button.h"
#include "ui_ap_internal.h"
#include "ui_theme.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_ROWS 40
#define ROW_HEIGHT 62
#define STATUS_WIDTH 90
#define SMALL_BUTTON_W 52
#define SMALL_BUTTON_H 44
#define VALUE_BOX_W 110
#define DROPDOWN_W 180

typedef struct {
    const ap_setting_desc_t *desc;
    lv_obj_t *status;
    lv_obj_t *dropdown;   /* ENUM */
    lv_obj_t *value;      /* NUMBER: value being edited */
    lv_obj_t *btn_minus;
    lv_obj_t *btn_plus;
    lv_obj_t *btn_off;
    lv_obj_t *btn_set;

    bool known;           /* Read from the autopilot at least once */
    bool dev_off;
    float dev_value;
    int dev_index;        /* ENUM */
    bool edit_off;
    float edit_value;

    bool need_read;
    uint32_t read_ticket;
    uint32_t write_ticket;
} row_t;

static row_t s_rows[MAX_ROWS];
static int s_row_count;
static lv_obj_t *s_summary;
static lv_obj_t *s_refresh_button;
static bool s_ever_shown;
static bool s_present;

/* ------------------------------------------------------------------------ */

static void set_status(row_t *row, const char *text, lv_color_t color)
{
    ui_ap_label_set(row->status, text);
    lv_obj_set_style_text_color(row->status, color, 0);
}

static void format_number(const row_t *row, bool off, float value, char *buf, size_t len)
{
    if (off) {
        snprintf(buf, len, "OFF");
    } else {
        snprintf(buf, len, "%.*f", (int)row->desc->decimals, (double)value);
    }
}

static bool edit_differs(const row_t *row)
{
    if (!row->known) {
        return true;
    }
    if (row->edit_off != row->dev_off) {
        return true;
    }
    return !row->edit_off && fabsf(row->edit_value - row->dev_value) > row->desc->step * 0.25f;
}

static void number_refresh(row_t *row)
{
    char buf[24];
    if (!row->known && !row->edit_off && isnan(row->edit_value)) {
        snprintf(buf, sizeof(buf), "?");
    } else {
        format_number(row, row->edit_off, row->edit_value, buf, sizeof(buf));
        if (!row->edit_off && row->desc->unit[0] != '\0') {
            const size_t n = strlen(buf);
            snprintf(buf + n, sizeof(buf) - n, " %s", row->desc->unit);
        }
    }
    ui_ap_label_set(row->value, buf);
    lv_obj_set_style_text_color(row->value, edit_differs(row) && row->known ? UI_COLOR_WARN
                                                                           : UI_COLOR_FG, 0);
}

static void controls_refresh(row_t *row)
{
    const bool busy = row->read_ticket != 0 || row->write_ticket != 0;
    const bool usable = s_present && !busy;

    if (row->desc->kind == AP_SET_ENUM) {
        if (usable && row->known) {
            lv_obj_remove_state(row->dropdown, LV_STATE_DISABLED);
        } else {
            lv_obj_add_state(row->dropdown, LV_STATE_DISABLED);
        }
        return;
    }
    /* Nothing is offered until the current value is known, so a change is
     * always made from what the autopilot actually has. */
    const bool editable = usable && row->known;
    ui_ap_button_set_enabled(row->btn_minus, editable);
    ui_ap_button_set_enabled(row->btn_plus, editable);
    ui_ap_button_set_enabled(row->btn_off, editable && !row->edit_off);
    ui_ap_button_set_enabled(row->btn_set, editable && edit_differs(row));
    number_refresh(row);
}

/* Parses the autopilot's answer into the row. */
static void apply_value(row_t *row, const char *value)
{
    const ap_setting_desc_t *d = row->desc;

    if (d->kind == AP_SET_ENUM) {
        const char *opt = d->options;
        for (int i = 0; opt != NULL && *opt != '\0'; i++) {
            const char *end = strchr(opt, '\n');
            const size_t len = (end != NULL) ? (size_t)(end - opt) : strlen(opt);
            if (strncmp(value, opt, len) == 0 && (value[len] == '\0' || value[len] == ' ')) {
                row->known = true;
                row->dev_index = i;
                lv_dropdown_set_selected(row->dropdown, (uint32_t)i);
                return;
            }
            opt = (end != NULL) ? end + 1 : NULL;
        }
        set_status(row, "unexpected", UI_COLOR_WARN);
        return;
    }

    if (strncmp(value, "OFF", 3) == 0) {
        row->known = true;
        row->dev_off = true;
    } else {
        char *end = NULL;
        const float v = strtof(value, &end);
        if (end == value) {
            set_status(row, "unexpected", UI_COLOR_WARN);
            return;
        }
        row->known = true;
        row->dev_off = false;
        /* RUDDER_MAX answers with both sides, port first and negative. */
        row->dev_value = fabsf(v);
    }
    row->edit_off = row->dev_off;
    row->edit_value = row->dev_off ? (isnan(row->edit_value) ? d->min : row->edit_value)
                                   : row->dev_value;
}

static void submit_write(row_t *row, const char *value)
{
    char cmd[AP_CFG_TEXT_LEN];
    ap_setting_write_cmd(row->desc, value, cmd, sizeof(cmd));
    row->write_ticket = ap_config_submit(cmd);
    if (row->write_ticket == 0) {
        set_status(row, "busy", UI_COLOR_WARN);
    } else {
        set_status(row, "sending", UI_COLOR_DIM);
    }
    controls_refresh(row);
}

/* ------------------------------------------------------------------------
 * Callbacks
 * ---------------------------------------------------------------------- */

static void dropdown_cb(lv_event_t *e)
{
    row_t *row = lv_event_get_user_data(e);
    const uint32_t sel = lv_dropdown_get_selected(row->dropdown);
    if (row->known && (int)sel == row->dev_index) {
        return;
    }
    char value[32];
    lv_dropdown_get_selected_str(row->dropdown, value, sizeof(value));
    submit_write(row, value);
}

static void minus_cb(void *user_data)
{
    row_t *row = user_data;
    const ap_setting_desc_t *d = row->desc;
    if (row->edit_off || isnan(row->edit_value)) {
        row->edit_off = false;
        row->edit_value = d->min;
    } else {
        row->edit_value = fmaxf(d->min, row->edit_value - d->step);
    }
    controls_refresh(row);
}

static void plus_cb(void *user_data)
{
    row_t *row = user_data;
    const ap_setting_desc_t *d = row->desc;
    if (row->edit_off || isnan(row->edit_value)) {
        row->edit_off = false;
        row->edit_value = d->min;
    } else {
        row->edit_value = fminf(d->max, row->edit_value + d->step);
    }
    controls_refresh(row);
}

static void off_cb(void *user_data)
{
    row_t *row = user_data;
    row->edit_off = true;
    controls_refresh(row);
}

static void set_cb(void *user_data)
{
    row_t *row = user_data;
    char value[24];
    format_number(row, row->edit_off, row->edit_value, value, sizeof(value));
    submit_write(row, value);
}

static void read_all(void)
{
    for (int i = 0; i < s_row_count; i++) {
        s_rows[i].need_read = true;
    }
}

static void refresh_cb(void *user_data)
{
    LV_UNUSED(user_data);
    read_all();
}

/* ------------------------------------------------------------------------
 * Construction
 * ---------------------------------------------------------------------- */

static lv_obj_t *small_button(lv_obj_t *parent, const char *text, ui_ap_button_cb_t cb,
                              row_t *row, int32_t width)
{
    lv_obj_t *button = ui_ap_button_create(parent, text, NULL, false, UI_COLOR_FG, cb, row);
    lv_obj_set_size(button, width, SMALL_BUTTON_H);
    return button;
}

static void row_create(lv_obj_t *list, row_t *row)
{
    const ap_setting_desc_t *d = row->desc;

    lv_obj_t *cont = lv_obj_create(list);
    lv_obj_set_size(cont, LV_PCT(100), ROW_HEIGHT);
    lv_obj_set_scrollable(cont, false);
    lv_obj_set_style_bg_opa(cont, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_color(cont, UI_COLOR_BORDER, 0);
    lv_obj_set_style_border_side(cont, LV_BORDER_SIDE_BOTTOM, 0);
    lv_obj_set_style_border_width(cont, 1, 0);
    lv_obj_set_style_radius(cont, 0, 0);
    lv_obj_set_style_pad_all(cont, 0, 0);

    lv_obj_t *label = lv_label_create(cont);
    lv_obj_set_style_text_font(label, &lv_font_montserrat_16, 0);
    lv_obj_set_style_text_color(label, UI_COLOR_FG, 0);
    lv_label_set_text(label, d->label);
    lv_obj_align(label, LV_ALIGN_TOP_LEFT, 0, 8);

    lv_obj_t *help = ui_ap_caption_create(cont, d->help);
    lv_obj_set_width(help, 360);
    lv_label_set_long_mode(help, LV_LABEL_LONG_DOT);
    lv_obj_align(help, LV_ALIGN_TOP_LEFT, 0, 34);

    row->status = lv_label_create(cont);
    lv_obj_set_width(row->status, STATUS_WIDTH);
    lv_obj_set_style_text_font(row->status, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_align(row->status, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_text(row->status, "");
    lv_obj_align(row->status, LV_ALIGN_RIGHT_MID, 0, 0);

    lv_obj_t *editor = lv_obj_create(cont);
    lv_obj_set_scrollable(editor, false);
    lv_obj_set_size(editor, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_bg_opa(editor, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(editor, 0, 0);
    lv_obj_set_style_pad_all(editor, 0, 0);
    lv_obj_set_style_pad_column(editor, 6, 0);
    lv_obj_set_flex_flow(editor, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(editor, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_align(editor, LV_ALIGN_RIGHT_MID, -(STATUS_WIDTH + 8), 0);

    if (d->kind == AP_SET_ENUM) {
        row->dropdown = lv_dropdown_create(editor);
        lv_dropdown_set_options(row->dropdown, d->options);
        lv_obj_set_width(row->dropdown, DROPDOWN_W);
        lv_obj_set_style_text_font(row->dropdown, &lv_font_montserrat_16, 0);
        lv_obj_set_style_bg_color(row->dropdown, lv_color_hex(0x262C34), 0);
        lv_obj_set_style_text_color(row->dropdown, UI_COLOR_FG, 0);
        lv_obj_set_style_text_color(row->dropdown, UI_COLOR_DISABLED_FG, LV_STATE_DISABLED);
        lv_obj_set_style_bg_color(row->dropdown, UI_COLOR_PANEL_BG, LV_STATE_DISABLED);
        UI_THEME_NO_DISABLED_TINT(row->dropdown);
        lv_obj_set_style_border_color(row->dropdown, UI_COLOR_BORDER, 0);
        lv_obj_add_event_cb(row->dropdown, dropdown_cb, LV_EVENT_VALUE_CHANGED, row);
        /* The list that drops down is a separate object, styled when made. */
        lv_obj_t *list = lv_dropdown_get_list(row->dropdown);
        lv_obj_set_style_text_font(list, &lv_font_montserrat_16, 0);
        lv_obj_set_style_bg_color(list, UI_COLOR_PANEL_BG, 0);
        lv_obj_set_style_text_color(list, UI_COLOR_FG, 0);
        lv_obj_set_style_border_color(list, UI_COLOR_BORDER, 0);
        return;
    }

    row->btn_minus = small_button(editor, LV_SYMBOL_MINUS, minus_cb, row, SMALL_BUTTON_W);

    lv_obj_t *box = lv_obj_create(editor);
    lv_obj_set_scrollable(box, false);
    lv_obj_set_size(box, VALUE_BOX_W, SMALL_BUTTON_H);
    lv_obj_set_style_bg_opa(box, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(box, 0, 0);
    lv_obj_set_style_pad_all(box, 0, 0);
    row->value = lv_label_create(box);
    lv_obj_set_style_text_font(row->value, &lv_font_montserrat_16, 0);
    lv_label_set_text(row->value, "?");
    lv_obj_center(row->value);

    row->btn_plus = small_button(editor, LV_SYMBOL_PLUS, plus_cb, row, SMALL_BUTTON_W);
    if (d->allow_off) {
        row->btn_off = small_button(editor, "OFF", off_cb, row, SMALL_BUTTON_W + 8);
    }
    row->btn_set = small_button(editor, "SET", set_cb, row, SMALL_BUTTON_W + 16);
}

lv_obj_t *ui_ap_settings_create(lv_obj_t *parent)
{
    lv_obj_t *top = lv_obj_create(parent);
    lv_obj_set_scrollable(top, false);
    lv_obj_set_size(top, LV_PCT(100), 48);
    lv_obj_set_pos(top, 0, 0);
    lv_obj_set_style_bg_opa(top, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(top, 0, 0);
    lv_obj_set_style_pad_all(top, 0, 0);

    s_refresh_button = ui_ap_button_create(top, LV_SYMBOL_REFRESH " Read again", NULL, false,
                                           UI_COLOR_FG, refresh_cb, NULL);
    lv_obj_set_size(s_refresh_button, 170, 42);
    lv_obj_align(s_refresh_button, LV_ALIGN_LEFT_MID, 0, 0);

    s_summary = lv_label_create(top);
    lv_obj_set_style_text_font(s_summary, &lv_font_montserrat_14, 0);
    lv_obj_set_style_text_color(s_summary, UI_COLOR_DIM, 0);
    lv_label_set_text(s_summary, "");
    lv_obj_align(s_summary, LV_ALIGN_LEFT_MID, 186, 0);

    lv_obj_t *list = lv_obj_create(parent);
    lv_obj_set_width(list, LV_PCT(100));
    lv_obj_set_pos(list, 0, 52);
    lv_obj_set_height(list, lv_obj_get_style_height(parent, 0) - 52 - UI_AP_PAD);
    lv_obj_set_style_bg_color(list, UI_COLOR_PANEL_BG, 0);
    lv_obj_set_style_border_color(list, UI_COLOR_BORDER, 0);
    lv_obj_set_style_border_width(list, 1, 0);
    lv_obj_set_style_radius(list, 8, 0);
    lv_obj_set_style_pad_hor(list, 14, 0);
    lv_obj_set_style_pad_ver(list, 4, 0);
    lv_obj_set_style_pad_row(list, 0, 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);

    int count = 0;
    const ap_setting_desc_t *table = ap_settings_table(&count);
    if (count > MAX_ROWS) {
        count = MAX_ROWS;
    }
    for (int i = 0; i < count; i++) {
        if (table[i].group != NULL) {
            lv_obj_t *heading = lv_label_create(list);
            lv_obj_set_style_text_font(heading, &lv_font_montserrat_14, 0);
            lv_obj_set_style_text_color(heading, UI_COLOR_DIM, 0);
            lv_obj_set_style_pad_top(heading, (i == 0) ? 6 : 18, 0);
            lv_label_set_text(heading, table[i].group);
        }
        row_t *row = &s_rows[s_row_count++];
        row->desc = &table[i];
        row->edit_value = NAN;
        row->dev_value = NAN;
        row_create(list, row);
        controls_refresh(row);
    }
    return list;
}

/* ------------------------------------------------------------------------
 * Polling
 * ---------------------------------------------------------------------- */

void ui_ap_settings_shown(void)
{
    if (!s_ever_shown && s_row_count > 0) {
        s_ever_shown = true;
        read_all();
    }
}

static void row_poll(row_t *row)
{
    ap_cfg_result_t result;

    if (row->write_ticket != 0) {
        ap_config_result(row->write_ticket, &result);
        if (result.status == AP_CFG_PENDING) {
            return;
        }
        row->write_ticket = 0;
        switch (result.status) {
        case AP_CFG_DONE:
            set_status(row, "saved", UI_COLOR_OK);
            row->need_read = true;
            break;
        case AP_CFG_FAIL:
            set_status(row, "refused", UI_COLOR_BAD);
            row->need_read = true;
            break;
        case AP_CFG_VALUE:
            /* An answer with neither DONE nor FAIL: take it as the value. */
            apply_value(row, result.value);
            break;
        case AP_CFG_NO_REPLY:
            set_status(row, "no reply", UI_COLOR_WARN);
            row->need_read = true;
            break;
        default:
            set_status(row, "not sent", UI_COLOR_WARN);
            break;
        }
        if (row->desc->kind == AP_SET_ENUM && row->known && result.status != AP_CFG_DONE) {
            /* Back to what the autopilot has. */
            lv_dropdown_set_selected(row->dropdown, (uint32_t)row->dev_index);
        }
        controls_refresh(row);
        return;
    }

    if (row->read_ticket != 0) {
        ap_config_result(row->read_ticket, &result);
        if (result.status == AP_CFG_PENDING) {
            return;
        }
        row->read_ticket = 0;
        switch (result.status) {
        case AP_CFG_VALUE:
        case AP_CFG_DONE:
            /* "saved" from a write stays up; "reading" goes. */
            if (strcmp(lv_label_get_text(row->status), "reading") == 0) {
                set_status(row, "", UI_COLOR_DIM);
            }
            apply_value(row, result.value);
            break;
        case AP_CFG_FAIL:
            set_status(row, "can't read", UI_COLOR_WARN);
            break;
        case AP_CFG_NO_REPLY:
            set_status(row, "no reply", UI_COLOR_WARN);
            break;
        default:
            set_status(row, "not read", UI_COLOR_DIM);
            break;
        }
        controls_refresh(row);
    }
}

void ui_ap_settings_poll(const ap_state_t *state)
{
    if (s_row_count == 0) {
        return;
    }
    const bool was_present = s_present;
    s_present = state->present;

    int busy = 0;
    for (int i = 0; i < s_row_count; i++) {
        row_t *row = &s_rows[i];
        row_poll(row);

        /* Reads are queued as room allows; the queue is shared with the rest
         * of the page and is smaller than the list. */
        if (row->need_read && s_present && row->read_ticket == 0 && row->write_ticket == 0) {
            char cmd[AP_CFG_TEXT_LEN];
            ap_setting_read_cmd(row->desc, cmd, sizeof(cmd));
            const uint32_t ticket = ap_config_submit(cmd);
            if (ticket != 0) {
                row->read_ticket = ticket;
                row->need_read = false;
                if (row->status != NULL && lv_label_get_text(row->status)[0] == '\0') {
                    set_status(row, "reading", UI_COLOR_DIM);
                }
                controls_refresh(row);
            }
        }
        if (row->need_read || row->read_ticket != 0 || row->write_ticket != 0) {
            busy++;
        }
        if (was_present != s_present) {
            controls_refresh(row);
        }
    }

    char buf[64];
    if (!s_present) {
        snprintf(buf, sizeof(buf), "Autopilot not found");
    } else if (busy > 0) {
        snprintf(buf, sizeof(buf), "Talking to the autopilot: %d left", busy);
    } else {
        snprintf(buf, sizeof(buf), "Values as reported by the autopilot");
    }
    ui_ap_label_set(s_summary, buf);
    ui_ap_button_set_enabled(s_refresh_button, s_present && busy == 0);
}

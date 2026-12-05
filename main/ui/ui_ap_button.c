#include "ui_ap_button.h"
#include "ui_theme.h"

#include <stdlib.h>
#include <string.h>

#define BUTTON_BG lv_color_hex(0x262C34)
#define BUTTON_BG_PRESSED lv_color_hex(0x323A44)
#define BUTTON_RADIUS 8

/* How long HOLD LONGER stays up after an early release. */
#define HINT_MS 1500

typedef struct {
    bool hold;
    bool active;     /* Outlined */
    bool armed;      /* Held long enough; fires on release */
    bool cancelled;  /* Finger slid off; ignore the release */
    lv_color_t accent;
    const char *caption_text;
    lv_obj_t *fill;
    lv_obj_t *label;
    lv_obj_t *caption;
    lv_timer_t *hint_timer;
    ui_ap_button_cb_t cb;
    void *user_data;
} ap_button_t;

void ui_ap_label_set(lv_obj_t *label, const char *text)
{
    if (label == NULL) {
        return;
    }
    const char *now = lv_label_get_text(label);
    if (now != NULL && strcmp(now, text) == 0) {
        return;
    }
    lv_label_set_text(label, text);
}

static void fill_width_cb(void *obj, int32_t value)
{
    lv_obj_set_width(obj, value);
}

static void caption_normal(ap_button_t *b)
{
    if (b->caption == NULL) {
        return;
    }
    ui_ap_label_set(b->caption, b->caption_text);
    lv_obj_set_style_text_color(b->caption, UI_COLOR_DIM, 0);
}

static void hint_timer_cb(lv_timer_t *timer)
{
    ap_button_t *b = lv_timer_get_user_data(timer);
    b->hint_timer = NULL;
    caption_normal(b);
}

/* Back to rest: no fill, caption as it was. */
static void press_reset(ap_button_t *b)
{
    lv_anim_delete(b->fill, fill_width_cb);
    lv_obj_set_width(b->fill, 0);
    lv_obj_add_flag(b->fill, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_bg_color(b->fill, b->accent, 0);
    b->armed = false;
}

static void fill_done_cb(lv_anim_t *anim)
{
    ap_button_t *b = lv_anim_get_user_data(anim);
    b->armed = true;
    lv_obj_set_style_bg_color(b->fill, UI_COLOR_OK, 0);
    if (b->caption != NULL) {
        ui_ap_label_set(b->caption, "RELEASE");
        lv_obj_set_style_text_color(b->caption, UI_COLOR_FG, 0);
    }
}

static void button_event_cb(lv_event_t *e)
{
    lv_obj_t *button = lv_event_get_current_target(e);
    ap_button_t *b = lv_obj_get_user_data(button);
    const lv_event_code_t code = lv_event_get_code(e);

    /* Only the button's own events: a child's must never reach the free()
     * below. */
    if (lv_event_get_target(e) != button) {
        return;
    }

    if (code == LV_EVENT_DELETE) {
        if (b->hint_timer != NULL) {
            lv_timer_delete(b->hint_timer);
        }
        lv_anim_delete(b->fill, fill_width_cb);
        free(b);
        return;
    }

    if (!b->hold) {
        if (code == LV_EVENT_CLICKED && b->cb != NULL) {
            b->cb(b->user_data);
        }
        return;
    }

    switch (code) {
    case LV_EVENT_PRESSED: {
        b->cancelled = false;
        b->armed = false;
        if (b->hint_timer != NULL) {
            lv_timer_delete(b->hint_timer);
            b->hint_timer = NULL;
        }
        if (b->caption != NULL) {
            ui_ap_label_set(b->caption, "HOLD...");
            lv_obj_set_style_text_color(b->caption, UI_COLOR_FG, 0);
        }
        /* The bar starts filling on the touch itself: that is the feedback
         * that the press has been seen. */
        lv_obj_remove_flag(b->fill, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_bg_color(b->fill, b->accent, 0);
        lv_anim_t anim;
        lv_anim_init(&anim);
        lv_anim_set_var(&anim, b->fill);
        lv_anim_set_user_data(&anim, b);
        lv_anim_set_exec_cb(&anim, fill_width_cb);
        lv_anim_set_values(&anim, 0, lv_obj_get_width(button));
        lv_anim_set_duration(&anim, UI_AP_HOLD_MS);
        lv_anim_set_path_cb(&anim, lv_anim_path_linear);
        lv_anim_set_completed_cb(&anim, fill_done_cb);
        lv_anim_start(&anim);
        break;
    }
    case LV_EVENT_PRESS_LOST:
        b->cancelled = true;
        press_reset(b);
        caption_normal(b);
        break;
    case LV_EVENT_RELEASED: {
        if (b->cancelled) {
            break;
        }
        const bool fire = b->armed;
        press_reset(b);
        if (fire) {
            caption_normal(b);
            if (b->cb != NULL) {
                b->cb(b->user_data);
            }
        } else if (b->caption != NULL) {
            ui_ap_label_set(b->caption, "HOLD LONGER");
            lv_obj_set_style_text_color(b->caption, UI_COLOR_WARN, 0);
            b->hint_timer = lv_timer_create(hint_timer_cb, HINT_MS, b);
            lv_timer_set_repeat_count(b->hint_timer, 1);
        }
        break;
    }
    default:
        break;
    }
}

lv_obj_t *ui_ap_button_create(lv_obj_t *parent, const char *text, const char *caption,
                              bool hold, lv_color_t accent, ui_ap_button_cb_t cb,
                              void *user_data)
{
    ap_button_t *b = calloc(1, sizeof(*b));
    if (b == NULL) {
        return NULL;
    }
    b->hold = hold;
    b->accent = accent;
    b->cb = cb;
    b->user_data = user_data;
    b->caption_text = (caption != NULL) ? caption : (hold ? "HOLD" : NULL);

    lv_obj_t *button = lv_button_create(parent);
    lv_obj_set_user_data(button, b);
    lv_obj_remove_flag(button, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(button, LV_OBJ_FLAG_SCROLL_ON_FOCUS);
    lv_obj_set_style_pad_all(button, 0, 0);
    lv_obj_set_style_radius(button, BUTTON_RADIUS, 0);
    lv_obj_set_style_shadow_width(button, 0, 0);
    lv_obj_set_style_bg_color(button, BUTTON_BG, 0);
    lv_obj_set_style_bg_color(button, BUTTON_BG_PRESSED, LV_STATE_PRESSED);
    lv_obj_set_style_bg_color(button, UI_COLOR_PANEL_BG, LV_STATE_DISABLED);
    lv_obj_set_style_border_width(button, 1, 0);
    lv_obj_set_style_border_color(button, UI_COLOR_BORDER, 0);
    lv_obj_set_style_text_color(button, UI_COLOR_FG, 0);
    lv_obj_set_style_text_color(button, UI_COLOR_NEEDLE_NO_DATA, LV_STATE_DISABLED);
    /* No grow-on-press transform: the fill is sized to the button. */
    lv_obj_set_style_transform_width(button, 0, LV_STATE_PRESSED);
    lv_obj_set_style_transform_height(button, 0, LV_STATE_PRESSED);

    b->fill = lv_obj_create(button);
    lv_obj_add_flag(b->fill, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_remove_flag(b->fill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(b->fill, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(b->fill, 0, 0);
    lv_obj_set_size(b->fill, 0, LV_PCT(100));
    lv_obj_set_style_radius(b->fill, BUTTON_RADIUS, 0);
    lv_obj_set_style_border_width(b->fill, 0, 0);
    lv_obj_set_style_bg_color(b->fill, accent, 0);
    lv_obj_set_style_bg_opa(b->fill, LV_OPA_70, 0);
    lv_obj_add_flag(b->fill, LV_OBJ_FLAG_HIDDEN);

    b->label = lv_label_create(button);
    lv_obj_set_style_text_font(b->label, &lv_font_montserrat_16, 0);
    lv_label_set_text(b->label, text);
    lv_obj_align(b->label, LV_ALIGN_CENTER, 0, (b->caption_text != NULL) ? -8 : 0);

    if (b->caption_text != NULL) {
        b->caption = lv_label_create(button);
        lv_obj_set_style_text_font(b->caption, &lv_font_montserrat_12, 0);
        lv_obj_set_style_text_color(b->caption, UI_COLOR_DIM, 0);
        lv_label_set_text(b->caption, b->caption_text);
        lv_obj_align(b->caption, LV_ALIGN_CENTER, 0, 14);
    }

    lv_obj_add_event_cb(button, button_event_cb, LV_EVENT_ALL, NULL);
    return button;
}

void ui_ap_button_set_enabled(lv_obj_t *button, bool enabled)
{
    if (button == NULL) {
        return;
    }
    const bool is_enabled = !lv_obj_has_state(button, LV_STATE_DISABLED);
    if (enabled == is_enabled) {
        return;
    }
    ap_button_t *b = lv_obj_get_user_data(button);
    if (enabled) {
        lv_obj_remove_state(button, LV_STATE_DISABLED);
    } else {
        lv_obj_add_state(button, LV_STATE_DISABLED);
        b->cancelled = true;
        press_reset(b);
        caption_normal(b);
    }
    if (b->caption != NULL) {
        lv_obj_set_style_text_color(b->caption, enabled ? UI_COLOR_DIM : UI_COLOR_NEEDLE_NO_DATA, 0);
    }
}

void ui_ap_button_set_active(lv_obj_t *button, bool active)
{
    if (button == NULL) {
        return;
    }
    ap_button_t *b = lv_obj_get_user_data(button);
    if (b->active == active) {
        return;
    }
    b->active = active;
    lv_obj_set_style_border_width(button, active ? 3 : 1, 0);
    lv_obj_set_style_border_color(button, active ? b->accent : UI_COLOR_BORDER, 0);
}

void ui_ap_button_set_text(lv_obj_t *button, const char *text)
{
    if (button == NULL) {
        return;
    }
    ap_button_t *b = lv_obj_get_user_data(button);
    ui_ap_label_set(b->label, text);
}

void ui_ap_button_set_font(lv_obj_t *button, const lv_font_t *font)
{
    if (button == NULL) {
        return;
    }
    ap_button_t *b = lv_obj_get_user_data(button);
    lv_obj_set_style_text_font(b->label, font, 0);
}

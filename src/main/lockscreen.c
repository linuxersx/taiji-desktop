// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Standby lock screen (Switch-style anti-accidental lock, no PIN in v1).
 *
 * Only gamepad buttons unlock: D-pad, face buttons, Start/Select, shoulder
 * buttons/triggers and the two stick clicks.  Home/Guide and Capture/Share,
 * touch, keyboard, power and volume keys never count.  One accepted press is
 * a press+release pair with all allowed buttons released in between; three
 * accepted presses within LOCK_PRESS_TIMEOUT_MS unlock.
 */
#include "lockscreen.h"
#include "app.h"
#include "ui.h"
#include "ui_glass_art.h"
#include "ui_glass_backdrop.h"
#include "layout_home_util.h"
#include "theme.h"
#include "i18n.h"
#include "audio.h"
#include "external_osk.h"
#include "power_lock_client.h"
#include "screen_power.h"
#include "util.h"
#include "../present/present_glass.h"
#include "../present/present_page.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* Dark-theme lock palette.  Light themes mirror the current Palette instead
 * of forcing a dark scrim, so the lock screen follows the active theme. */
#define LK_TEXT   0xFFF4F8FFu
#define LK_MUTED  0xFFB7C5DBu
#define LK_ACCENT 0xFF8FE6FFu
#define LK_GOOD   0xFF7DF2B0u
#define LK_WARN   0xFFFF7A85u
#define LK_INK    0xFF12203Au

static bool lk_light(void) { return PAL.is_light; }
static uint32_t lk_text(void) { return lk_light() ? LK_INK : LK_TEXT; }
static uint32_t lk_muted(void) { return lk_light() ? 0xFF4C5F7A : LK_MUTED; }
static uint32_t lk_accent(void)
{
    if (!lk_light()) return LK_ACCENT;
    return (PAL.accent & 0xFFFFFFu) ? PAL.accent : 0xFF2F6BFFu;
}
static uint32_t lk_good(void) { return lk_light() ? 0xFF14935Au : LK_GOOD; }
static uint32_t lk_warn(void) { return lk_light() ? 0xFFD53D4C : LK_WARN; }
static uint32_t lk_border_ink(void) { return lk_light() ? 0xFF0F1B2Du : 0xFFFFFFFFu; }

static const int k_allowed_buttons[] = {
    SDL_CONTROLLER_BUTTON_DPAD_UP,
    SDL_CONTROLLER_BUTTON_DPAD_DOWN,
    SDL_CONTROLLER_BUTTON_DPAD_LEFT,
    SDL_CONTROLLER_BUTTON_DPAD_RIGHT,
    SDL_CONTROLLER_BUTTON_A,
    SDL_CONTROLLER_BUTTON_B,
    SDL_CONTROLLER_BUTTON_X,
    SDL_CONTROLLER_BUTTON_Y,
    SDL_CONTROLLER_BUTTON_START,
    SDL_CONTROLLER_BUTTON_BACK,
    SDL_CONTROLLER_BUTTON_LEFTSHOULDER,
    SDL_CONTROLLER_BUTTON_RIGHTSHOULDER,
    SDL_CONTROLLER_BUTTON_LEFTSTICK,
    SDL_CONTROLLER_BUTTON_RIGHTSTICK,
};

static bool lock_raw_allowed(int raw_button)
{
    if (raw_button == BACKEND_RAW_BTN_LT || raw_button == BACKEND_RAW_BTN_RT)
        return true;
    for (size_t i = 0; i < sizeof(k_allowed_buttons) / sizeof(k_allowed_buttons[0]); i++) {
        if (k_allowed_buttons[i] == raw_button) return true;
    }
    return false;
}

static bool lock_any_held(const LockScreen *lk)
{
    return lk->down_mask != 0 || lk->lt_down || lk->rt_down;
}

static bool lock_is_held(const LockScreen *lk, int raw_button)
{
    if (raw_button == BACKEND_RAW_BTN_LT) return lk->lt_down;
    if (raw_button == BACKEND_RAW_BTN_RT) return lk->rt_down;
    if (raw_button < 0 || raw_button >= 64) return false;
    return (lk->down_mask & (1ull << raw_button)) != 0;
}

static void lock_set_held(LockScreen *lk, int raw_button, bool down)
{
    if (raw_button == BACKEND_RAW_BTN_LT) { lk->lt_down = down; return; }
    if (raw_button == BACKEND_RAW_BTN_RT) { lk->rt_down = down; return; }
    if (raw_button < 0 || raw_button >= 64) return;
    if (down) lk->down_mask |= (1ull << raw_button);
    else lk->down_mask &= ~(1ull << raw_button);
}

static void lock_snapshot_held(App *app)
{
    LockScreen *lk = &app->lock;
    lk->down_mask = 0;
    lk->lt_down = false;
    lk->rt_down = false;
    if (!app->backend.controller) return;
    for (size_t i = 0; i < sizeof(k_allowed_buttons) / sizeof(k_allowed_buttons[0]); i++) {
        int b = k_allowed_buttons[i];
        if (backend_controller_button(&app->backend, b))
            lk->down_mask |= (1ull << b);
    }
    if (backend_controller_axis(&app->backend, SDL_CONTROLLER_AXIS_TRIGGERLEFT) > 18000)
        lk->lt_down = true;
    if (backend_controller_axis(&app->backend, SDL_CONTROLLER_AXIS_TRIGGERRIGHT) > 18000)
        lk->rt_down = true;
}

int lock_screen_raw_button_from_name(const char *name)
{
    if (!name || !*name) return -1;
    if (!strcmp(name, "a")) return SDL_CONTROLLER_BUTTON_A;
    if (!strcmp(name, "b")) return SDL_CONTROLLER_BUTTON_B;
    if (!strcmp(name, "x")) return SDL_CONTROLLER_BUTTON_X;
    if (!strcmp(name, "y")) return SDL_CONTROLLER_BUTTON_Y;
    if (!strcmp(name, "start")) return SDL_CONTROLLER_BUTTON_START;
    if (!strcmp(name, "select")) return SDL_CONTROLLER_BUTTON_BACK;
    if (!strcmp(name, "lb")) return SDL_CONTROLLER_BUTTON_LEFTSHOULDER;
    if (!strcmp(name, "rb")) return SDL_CONTROLLER_BUTTON_RIGHTSHOULDER;
    if (!strcmp(name, "l3")) return SDL_CONTROLLER_BUTTON_LEFTSTICK;
    if (!strcmp(name, "r3")) return SDL_CONTROLLER_BUTTON_RIGHTSTICK;
    if (!strcmp(name, "dpad_up")) return SDL_CONTROLLER_BUTTON_DPAD_UP;
    if (!strcmp(name, "dpad_down")) return SDL_CONTROLLER_BUTTON_DPAD_DOWN;
    if (!strcmp(name, "dpad_left")) return SDL_CONTROLLER_BUTTON_DPAD_LEFT;
    if (!strcmp(name, "dpad_right")) return SDL_CONTROLLER_BUTTON_DPAD_RIGHT;
    if (!strcmp(name, "lt")) return BACKEND_RAW_BTN_LT;
    if (!strcmp(name, "rt")) return BACKEND_RAW_BTN_RT;
    /* Excluded inputs, kept in the diagnostic hook to verify they never count. */
    if (!strcmp(name, "guide") || !strcmp(name, "home"))
        return SDL_CONTROLLER_BUTTON_GUIDE;
    if (!strcmp(name, "capture") || !strcmp(name, "screenshot"))
        return SDL_CONTROLLER_BUTTON_MISC1;
    if (!strcmp(name, "touchpad"))
        return SDL_CONTROLLER_BUTTON_TOUCHPAD;
    return -1;
}

/* ── UI helpers ─────────────────────────────────────────────────────────── */

static void lock_dot_apply(App *app, int index, bool filled)
{
    LockScreen *lk = &app->lock;
    if (index < 0 || index >= LOCK_PRESS_TARGET) return;
    lv_obj_t *d = lk->dots[index];
    if (!d || !lv_obj_is_valid(d)) return;
    int u = (int)(lk->u > 0.1f ? lk->u : 1.0f);
    if (u < 1) u = 1;
    bool light = lk_light();
    lv_obj_set_style_bg_color(d, lv_color_hex(lk_accent()), 0);
    lv_obj_set_style_bg_opa(d, filled ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(d, 3 * u, 0);
    lv_obj_set_style_border_color(d,
        lv_color_hex(filled ? 0xFFFFFFFFu : lk_border_ink()), 0);
    lv_obj_set_style_border_opa(d, filled ? 255 : (light ? 78 : 86), 0);
    lv_obj_set_style_shadow_width(d, filled ? (18 * u) : 0, 0);
    lv_obj_set_style_shadow_color(d, lv_color_hex(lk_accent()), 0);
    lv_obj_set_style_shadow_opa(d, filled ? (light ? 95 : 150) : 0, 0);
    lv_obj_set_style_shadow_spread(d, filled ? (2 * u) : 0, 0);
}

static void lock_sync_dots(App *app, int animate_index)
{
    LockScreen *lk = &app->lock;
    for (int i = 0; i < LOCK_PRESS_TARGET; i++) {
        bool filled = i < lk->presses;
        lock_dot_apply(app, i, filled);
        lv_obj_t *d = lk->dots[i];
        if (!d || !lv_obj_is_valid(d)) continue;
        if (animate_index == i && filled && !app->config.reduce_motion) {
            lk->dot_pop_active[i] = true;
            lk->dot_pop_at[i] = lv_tick_get();
        } else if (animate_index >= 0 || !filled) {
            lk->dot_pop_active[i] = false;
            lv_obj_set_style_transform_scale(d, 256, 0);
        }
    }
}

static void lock_format_date(const App *app, const struct tm *tm,
                             char *out, size_t out_size)
{
    static const char *const wd_zh[] = {
        "星期日", "星期一", "星期二", "星期三", "星期四", "星期五", "星期六"
    };
    static const char *const wd_en[] = {
        "Sunday", "Monday", "Tuesday", "Wednesday", "Thursday", "Friday", "Saturday"
    };
    static const char *const mon_en[] = {
        "January", "February", "March", "April", "May", "June", "July",
        "August", "September", "October", "November", "December"
    };
    int wday = tm->tm_wday;
    if (wday < 0 || wday > 6) wday = 0;
    int mon = tm->tm_mon;
    if (mon < 0 || mon > 11) mon = 0;
    if (app && app->config.language == 1) {
        snprintf(out, out_size, "%s, %s %d",
                 wd_en[wday], mon_en[mon], tm->tm_mday);
    } else {
        snprintf(out, out_size, "%d月%d日 %s",
                 mon + 1, tm->tm_mday, wd_zh[wday]);
    }
}

static void lock_update_status(App *app, bool force)
{
    LockScreen *lk = &app->lock;
    time_t t = time(NULL);
    struct tm tmv;
    bool have_tm = localtime_r(&t, &tmv) != NULL;

    if (have_tm) {
        int minute = tmv.tm_hour * 60 + tmv.tm_min;
        int day = tmv.tm_year * 400 + tmv.tm_yday;
        if (force || minute != lk->last_minute) {
            lk->last_minute = minute;
            if (lk->clock_label && lv_obj_is_valid(lk->clock_label)) {
                char clk[16];
                snprintf(clk, sizeof(clk), "%02d:%02d", tmv.tm_hour, tmv.tm_min);
                lv_label_set_text(lk->clock_label, clk);
            }
        }
        if (force || day != lk->last_day) {
            lk->last_day = day;
            if (lk->date_label && lv_obj_is_valid(lk->date_label)) {
                char date[128];
                lock_format_date(app, &tmv, date, sizeof(date));
                lv_label_set_text(lk->date_label, date);
            }
        }
    }

    int batt = app->sys.battery;
    if (batt < 0 || batt > 100) batt = -1;
    bool plugged = app->sys.plugged || app->sys.charging;
    bool full = app->sys.full || batt >= 100;
    bool charging = plugged && !full;
    if (force || batt != lk->last_batt || (int)charging != lk->last_charging ||
        (int)plugged != lk->last_plugged) {
        lk->last_batt = batt;
        lk->last_charging = (int)charging;
        lk->last_plugged = (int)plugged;
        uint32_t bc = charging ? lk_good()
                               : (full ? lk_good()
                                       : (batt >= 0 && batt <= 20 ? lk_warn()
                                                                 : lk_text()));
        if (lk->batt_label && lv_obj_is_valid(lk->batt_label)) {
            char bs[16] = "--";
            if (batt >= 0) snprintf(bs, sizeof(bs), "%d%%", batt);
            lv_label_set_text(lk->batt_label, bs);
            lv_obj_set_style_text_color(lk->batt_label, lv_color_hex(bc), 0);
        }
        if (lk->batt_fill && lv_obj_is_valid(lk->batt_fill)) {
            int pct = batt < 0 ? 0 : batt;
            int fw = (lk->batt_fill_max_w * pct + 50) / 100;
            if (pct > 0 && fw < 3) fw = 3;
            if (fw <= 0) {
                lv_obj_add_flag(lk->batt_fill, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_remove_flag(lk->batt_fill, LV_OBJ_FLAG_HIDDEN);
                lv_obj_set_width(lk->batt_fill, fw);
            }
            lv_obj_set_style_bg_color(lk->batt_fill, lv_color_hex(bc), 0);
        }
        if (lk->batt_bolt && lv_obj_is_valid(lk->batt_bolt)) {
            if (charging) lv_obj_remove_flag(lk->batt_bolt, LV_OBJ_FLAG_HIDDEN);
            else lv_obj_add_flag(lk->batt_bolt, LV_OBJ_FLAG_HIDDEN);
        }
        bool show_status = charging || (plugged && full);
        if (lk->batt_charge_label && lv_obj_is_valid(lk->batt_charge_label)) {
            if (charging) {
                lv_label_set_text(lk->batt_charge_label, tr("充电中"));
                lv_obj_set_style_text_color(lk->batt_charge_label,
                                            lv_color_hex(lk_good()), 0);
                lv_obj_remove_flag(lk->batt_charge_label, LV_OBJ_FLAG_HIDDEN);
            } else if (plugged && full) {
                lv_label_set_text(lk->batt_charge_label, tr("已充满"));
                lv_obj_set_style_text_color(lk->batt_charge_label,
                                            lv_color_hex(lk_good()), 0);
                lv_obj_remove_flag(lk->batt_charge_label, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_add_flag(lk->batt_charge_label, LV_OBJ_FLAG_HIDDEN);
            }
        }
        if (lk->batt_pill && lv_obj_is_valid(lk->batt_pill) &&
            lk->batt_base_w > 0) {
            int pill_w = lk->batt_base_w;
            if (show_status)
                pill_w = lk->batt_status_x + lk->batt_status_w +
                         (int)(26 * lk->u);
            int pad_x = (int)(64 * lk->u);
            lv_obj_set_x(lk->batt_pill, lk->width - pad_x - pill_w);
            lv_obj_set_width(lk->batt_pill, pill_w);
        }
    }
}

/* ── Avatar slide / bottom dots reveal ─────────────────────────────────── */

static void lock_avatar_apply(LockScreen *lk)
{
    if (lk->avatar_wrap && lv_obj_is_valid(lk->avatar_wrap))
        lv_obj_set_style_translate_y(lk->avatar_wrap,
                                     (int)lroundf(lk->avatar_cur), 0);
    if (lk->dots_box && lv_obj_is_valid(lk->dots_box)) {
        int opa = (int)lroundf(lk->dots_cur);
        if (opa < 0) opa = 0;
        if (opa > 255) opa = 255;
        lv_obj_set_style_opa(lk->dots_box, (lv_opa_t)opa, 0);
        if (opa <= 0) lv_obj_add_flag(lk->dots_box, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_remove_flag(lk->dots_box, LV_OBJ_FLAG_HIDDEN);
    }
}

static void lock_avatar_target(App *app, bool animate)
{
    LockScreen *lk = &app->lock;
    bool active = lk->presses > 0;
    float a_target = active ? 0.0f : lk->avatar_rest_offset;
    float d_target = active ? 255.0f : 0.0f;
    uint32_t now = lv_tick_get();
    bool motion = animate && !app->config.reduce_motion;
    if (!motion) {
        lk->avatar_cur = lk->avatar_from = lk->avatar_to = a_target;
        lk->avatar_anim_dur = 0;
        lk->dots_cur = lk->dots_from = lk->dots_to = d_target;
        lk->dots_anim_dur = 0;
    } else {
        lk->avatar_from = lk->avatar_cur;
        lk->avatar_to = a_target;
        lk->avatar_anim_at = now;
        lk->avatar_anim_dur = 300;
        lk->dots_from = lk->dots_cur;
        lk->dots_to = d_target;
        lk->dots_anim_at = now;
        lk->dots_anim_dur = 180;
    }
    lock_avatar_apply(lk);
}

static void lock_reset_progress(App *app, bool animate)
{
    LockScreen *lk = &app->lock;
    lk->presses = 0;
    lk->press_key = -1;
    lk->press_pending = false;
    lock_sync_dots(app, -1);
    lock_avatar_target(app, animate);
}

static void lock_avatar_tick(LockScreen *lk, uint32_t now)
{
    if (lk->avatar_anim_dur) {
        float t = (float)(now - lk->avatar_anim_at) /
                  (float)lk->avatar_anim_dur;
        if (t >= 1.0f) {
            lk->avatar_cur = lk->avatar_to;
            lk->avatar_anim_dur = 0;
        } else {
            if (t < 0.0f) t = 0.0f;
            float inv = 1.0f - t;
            float e = 1.0f - inv * inv * inv;
            lk->avatar_cur = lk->avatar_from +
                             (lk->avatar_to - lk->avatar_from) * e;
        }
        if (lk->avatar_wrap && lv_obj_is_valid(lk->avatar_wrap))
            lv_obj_set_style_translate_y(lk->avatar_wrap,
                                         (int)lroundf(lk->avatar_cur), 0);
    }
    if (lk->dots_anim_dur) {
        float t = (float)(now - lk->dots_anim_at) /
                  (float)lk->dots_anim_dur;
        if (t >= 1.0f) {
            lk->dots_cur = lk->dots_to;
            lk->dots_anim_dur = 0;
        } else {
            if (t < 0.0f) t = 0.0f;
            lk->dots_cur = lk->dots_from +
                           (lk->dots_to - lk->dots_from) * t;
        }
        int opa = (int)lroundf(lk->dots_cur);
        if (opa < 0) opa = 0;
        if (opa > 255) opa = 255;
        if (lk->dots_box && lv_obj_is_valid(lk->dots_box)) {
            lv_obj_set_style_opa(lk->dots_box, (lv_opa_t)opa, 0);
            if (opa <= 0) lv_obj_add_flag(lk->dots_box, LV_OBJ_FLAG_HIDDEN);
            else lv_obj_remove_flag(lk->dots_box, LV_OBJ_FLAG_HIDDEN);
        }
    }
}

static uint32_t lock_crt_duration_ms(void)
{
    const char *e = getenv("TAIJI_CRT_MS");
    if (e && *e) {
        int v = atoi(e);
        if (v >= 80 && v <= 5000) return (uint32_t)v;
    }
    return 240;
}

void lock_screen_clear_crt(App *app)
{
    if (!app) return;
    LockScreen *lk = &app->lock;
    bool was = lk->crt_playing || lk->crt_hold;
    lk->crt_playing = false;
    lk->crt_hold = false;
    lk->crt_start_ms = 0;
    lk->crt_done_ms = 0;
    present_set_crt(false, 0.0f);
    if (was) {
        app->backend.needs_present = true;
        if (lv_screen_active()) lv_obj_invalidate(lv_screen_active());
    }
}

bool lock_screen_start_crt(App *app)
{
    if (!app) return false;
    if (app->config.reduce_motion || !present_crt_supported()) return false;
    LockScreen *lk = &app->lock;
    if (lk->state != LOCK_STATE_LOCKED || !lk->overlay ||
        !lv_obj_is_valid(lk->overlay))
        return false;
    lk->crt_playing = true;
    lk->crt_hold = false;
    lk->crt_start_ms = lv_tick_get();
    lk->crt_done_ms = 0;
    present_set_crt(true, 0.0f);
    app->backend.needs_present = true;
    return true;
}

bool lock_screen_crt_playing(const App *app)
{
    return app && app->lock.crt_playing;
}

/* ── Lock screen build ──────────────────────────────────────────────────── */

static void lock_build_ui(App *app)
{
    LockScreen *lk = &app->lock;
    if (lk->overlay && lv_obj_is_valid(lk->overlay))
        lv_obj_del(lk->overlay);
    lk->overlay = NULL;
    lk->stage = NULL;
    lk->avatar_wrap = lk->avatar = lk->dots_box = NULL;
    lk->clock_label = lk->date_label = NULL;
    lk->batt_pill = NULL;
    lk->batt_fill = lk->batt_bolt = lk->batt_label = lk->batt_charge_label = NULL;
    lk->batt_base_w = 0;
    lk->batt_status_x = 0;
    lk->batt_status_w = 0;
    memset(lk->dots, 0, sizeof(lk->dots));
    memset(lk->dot_pop_active, 0, sizeof(lk->dot_pop_active));
    memset(lk->dot_pop_at, 0, sizeof(lk->dot_pop_at));

    lv_obj_t *layer = lv_layer_top();
    int W = lv_obj_get_width(lv_screen_active());
    int H = lv_obj_get_height(lv_screen_active());
    if (W < 320) W = app->backend.width > 0 ? app->backend.width : 1280;
    if (H < 240) H = app->backend.height > 0 ? app->backend.height : 720;
    lk->width = W;
    lk->height = H;
    lk->u = (float)H / 1080.0f;
    if (lk->u < 0.5f) lk->u = 0.5f;
    float u = lk->u;

    lv_obj_t *root = lv_obj_create(layer);
    lv_obj_remove_style_all(root);
    lv_obj_set_pos(root, 0, 0);
    lv_obj_set_size(root, W, H);
    lv_obj_add_flag(root, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    bool light = lk_light();
    uint32_t text_c = lk_text();
    uint32_t muted_c = lk_muted();
    uint32_t accent_c = lk_accent();
    uint32_t pill_bg = light ? 0xFFFFFF : 0xFFFFFF;
    uint32_t border_c = lk_border_ink();
    lv_opa_t pill_opa = light ? 172 : 26;
    lv_opa_t pill_border_opa = light ? 42 : 64;
    lv_obj_set_style_bg_color(root, lv_color_hex(PAL.bg & 0xFFFFFFu), 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    lv_obj_move_foreground(root);
    lk->overlay = root;

    /* Follow the dedicated lock-screen wallpaper (or the built-in light/dark
     * theme art), with a light or dark scrim matching the palette. */
    bool wall = lh_draw_lock_wallpaper(app, root, W, H, light ? 12 : 26, true);
    if (!wall) {
        lv_obj_t *bg = lh_box(root, 0, 0, W, H, 0, PAL.bg, LV_OPA_COVER);
        lv_obj_set_style_bg_grad_color(bg, lv_color_hex(PAL.bg_bottom), 0);
        lv_obj_set_style_bg_grad_dir(bg, LV_GRAD_DIR_VER, 0);
        lv_obj_set_style_bg_grad_opa(bg, 255, 0);
    }
    lv_obj_t *scrim = lh_box(root, 0, 0, W, H, 0,
                             light ? 0xF6FAFF : 0x040812,
                             light ? 46 : 128);
    lv_obj_set_style_bg_grad_color(scrim,
        lv_color_hex(light ? 0xBFD5F7 : 0x010206), 0);
    lv_obj_set_style_bg_grad_dir(scrim, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_grad_opa(scrim, light ? 125 : 220, 0);
    lv_obj_remove_flag(scrim, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *stage = lv_obj_create(root);
    lv_obj_remove_style_all(stage);
    lv_obj_set_pos(stage, 0, 0);
    lv_obj_set_size(stage, W, H);
    lv_obj_remove_flag(stage, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lk->stage = stage;

    int pad_x = (int)(64 * u);
    int top_y = (int)(54 * u);
    int md_line = lv_font_get_line_height(FONT_MD);
    int pill_h = md_line + (int)(28 * u);
    if (pill_h < (int)(68 * u)) pill_h = (int)(68 * u);

    /* Top-left lock badge. */
    const char *locked_txt = tr("已锁定");
    int icon_sz = (int)(38 * u);
    int badge_left = (int)(24 * u);
    int badge_gap = (int)(13 * u);
    int badge_right = (int)(28 * u);
    int locked_w = ui_text_width(locked_txt, 0, FONT_MD, 0);
    int badge_w = badge_left + icon_sz + badge_gap + locked_w + badge_right;
    if (badge_w < (int)(192 * u)) badge_w = (int)(192 * u);
    lv_obj_t *badge = lh_box(stage, pad_x, top_y, badge_w, pill_h,
                             pill_h / 2, pill_bg, pill_opa);
    lv_obj_set_style_border_width(badge, 1, 0);
    lv_obj_set_style_border_color(badge, lv_color_hex(border_c), 0);
    lv_obj_set_style_border_opa(badge, pill_border_opa, 0);
    lh_icon(badge, badge_left, (pill_h - icon_sz) / 2, icon_sz,
            ICON_LOCK, text_c, 240);
    lh_label(badge, "已锁定", FONT_MD, text_c, 245,
             badge_left + icon_sz + badge_gap, 0,
             badge_w - (badge_left + icon_sz + badge_gap + (int)(10 * u)),
             pill_h, LV_TEXT_ALIGN_LEFT);

    /* Top-right battery pill.  Percentage and charging/full status share
     * the capsule; the pill widens when a status label is visible. */
    int body_w = (int)(68 * u);
    int body_h = (int)(36 * u);
    int body_x = (int)(26 * u);
    int body_y = (pill_h - body_h) / 2;
    int cap_gap = (int)(4 * u);
    int cap_w = (int)(6 * u);
    int pct_x = body_x + body_w + cap_gap + cap_w + (int)(15 * u);
    int pct_w = ui_text_width("100%", 0, FONT_MD, 0) + (int)(4 * u);
    int right_pad = (int)(26 * u);
    int base_w = pct_x + pct_w + right_pad;
    const char *chg_txt = tr("充电中");
    const char *full_txt = tr("已充满");
    int status_w = ui_text_width(chg_txt, 0, FONT_SM, 0);
    int full_w = ui_text_width(full_txt, 0, FONT_SM, 0);
    if (full_w > status_w) status_w = full_w;
    status_w += (int)(4 * u);
    int status_x = pct_x + pct_w + (int)(16 * u);
    int batt_x = W - pad_x - base_w;
    lv_obj_t *bp = lh_box(stage, batt_x, top_y, base_w, pill_h,
                          pill_h / 2, pill_bg, pill_opa);
    lk->batt_pill = bp;
    lk->batt_base_w = base_w;
    lk->batt_status_x = status_x;
    lk->batt_status_w = status_w;
    lv_obj_set_style_border_width(bp, 1, 0);
    lv_obj_set_style_border_color(bp, lv_color_hex(border_c), 0);
    lv_obj_set_style_border_opa(bp, pill_border_opa, 0);
    int bw = (int)(3.0f * u);
    if (bw < 2) bw = 2;
    lv_obj_t *body = lh_box(bp, body_x, body_y, body_w, body_h,
                            (int)(10 * u), 0xFFFFFF, LV_OPA_TRANSP);
    lv_obj_set_style_border_width(body, bw, 0);
    lv_obj_set_style_border_color(body, lv_color_hex(text_c), 0);
    lv_obj_set_style_border_opa(body, 225, 0);
    lh_box(bp, body_x + body_w + cap_gap,
           body_y + (int)(body_h * 0.28f), cap_w,
           (int)(body_h * 0.44f), (int)(3 * u), text_c, 225);
    int inset = (int)(7 * u);
    int fill_h = body_h - inset * 2;
    if (fill_h < 2) fill_h = 2;
    int fill_w = body_w - inset * 2;
    if (fill_w < 2) fill_w = 2;
    lk->batt_fill_max_w = fill_w;
    lk->batt_fill = lh_box(bp, body_x + inset, body_y + inset, fill_w,
                           fill_h, (int)(5 * u), text_c, LV_OPA_COVER);
    int bolt_sz = (int)(30 * u);
    lk->batt_bolt = lh_icon(bp, body_x + (body_w - bolt_sz) / 2,
                            body_y + (body_h - bolt_sz) / 2, bolt_sz,
                            ICON_BOLT, light ? 0xFFFFFFFF : 0xFF0A1A12, 255);
    if (lk->batt_bolt) lv_obj_add_flag(lk->batt_bolt, LV_OBJ_FLAG_HIDDEN);
    lk->batt_label = lh_label(bp, "--", FONT_MD, text_c, 245,
                              pct_x, 0, pct_w, pill_h,
                              LV_TEXT_ALIGN_LEFT);
    lk->batt_charge_label = lh_label(bp, "", FONT_SM, lk_good(), 240,
                                     status_x, 0, status_w, pill_h,
                                     LV_TEXT_ALIGN_LEFT);
    lv_obj_add_flag(lk->batt_charge_label, LV_OBJ_FLAG_HIDDEN);

    /* Clock + date. */
    int clock_y = (int)(126 * u);
    int clock_h = lv_font_get_line_height(FONT_CLOCK) + 8;
    lk->clock_label = lh_label(stage, "--:--", FONT_CLOCK, text_c, 255,
                               0, clock_y, W, clock_h, LV_TEXT_ALIGN_CENTER);
    lv_obj_set_style_text_letter_space(lk->clock_label, (int)(2 * u), 0);
    int date_y = clock_y + clock_h - (int)(12 * u);
    int date_h = lv_font_get_line_height(FONT_LG) + 6;
    lk->date_label = lh_label(stage, "", FONT_LG,
                              light ? muted_c : 0xFFD5E0F2,
                              light ? 245 : 224,
                              0, date_y, W, date_h, LV_TEXT_ALIGN_CENTER);

    /* macOS-style circular user avatar: starts at bottom center, slides to
     * the screen center after the first accepted button press. */
    int av_d = (int)(196 * u);
    if (av_d < 96) av_d = 96;
    int lg_line = lv_font_get_line_height(FONT_LG);
    int hint_h = lg_line + 6;
    int hint_gap = (int)(22 * u);
    int group_h = av_d + hint_gap + hint_h;
    int center_top = H / 2 - av_d / 2;
    int rest_top = H - group_h - (int)(64 * u);
    lk->avatar_rest_offset = (float)(rest_top - center_top);
    lv_obj_t *wrap = lv_obj_create(stage);
    lv_obj_remove_style_all(wrap);
    lv_obj_set_pos(wrap, 0, center_top);
    lv_obj_set_size(wrap, W, group_h);
    lv_obj_remove_flag(wrap, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lk->avatar_wrap = wrap;

    lv_obj_t *avatar = lh_box(wrap, (W - av_d) / 2, 0, av_d, av_d,
                              LV_RADIUS_CIRCLE, accent_c, LV_OPA_COVER);
    lv_obj_set_style_bg_grad_color(avatar,
        lv_color_hex(PAL.accent2 ? PAL.accent2 : 0xFF00B4D8), 0);
    lv_obj_set_style_bg_grad_dir(avatar, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_grad_opa(avatar, 255, 0);
    lv_obj_set_style_border_width(avatar, light ? 4 : 3, 0);
    lv_obj_set_style_border_color(avatar, lv_color_hex(0xFFFFFFFF), 0);
    lv_obj_set_style_border_opa(avatar, light ? 235 : 120, 0);
    lv_obj_set_style_shadow_width(avatar, (int)(30 * u), 0);
    lv_obj_set_style_shadow_color(avatar, lv_color_hex(accent_c), 0);
    lv_obj_set_style_shadow_opa(avatar, light ? 80 : 110, 0);
    lv_obj_set_style_clip_corner(avatar, true, 0);
    lk->avatar = avatar;
    if (app->avatar_path[0] && file_exists(app->avatar_path)) {
        char *asrc = ui_img_src(app->avatar_path);
        if (asrc) {
            lv_obj_t *img = lv_image_create(avatar);
            lv_obj_remove_style_all(img);
            lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_pos(img, 0, 0);
            lv_obj_set_size(img, av_d, av_d);
            lv_image_set_src(img, asrc);
            lv_image_set_inner_align(img, LV_IMAGE_ALIGN_COVER);
            free(asrc);
        }
    } else {
        int head_d = (int)(av_d * 0.30f);
        lv_obj_t *head = lh_box(avatar, (av_d - head_d) / 2,
                                (int)(av_d * 0.17f), head_d, head_d,
                                LV_RADIUS_CIRCLE, 0xFFFFFF, 242);
        lv_obj_remove_flag(head, LV_OBJ_FLAG_CLICKABLE);
        int torso_w = (int)(av_d * 0.60f);
        int torso_h = (int)(av_d * 0.40f);
        lv_obj_t *torso = lh_box(avatar, (av_d - torso_w) / 2,
                                 (int)(av_d * 0.53f), torso_w, torso_h,
                                 (int)(av_d * 0.17f), 0xFFFFFF, 242);
        lv_obj_remove_flag(torso, LV_OBJ_FLAG_CLICKABLE);
    }

    lk->hint_label = lh_label(wrap, "按同一手柄按键 3 次解锁", FONT_LG,
                              light ? muted_c : 0xFFD5E0F2, 245,
                              pad_x, av_d + hint_gap, W - pad_x * 2,
                              hint_h, LV_TEXT_ALIGN_CENTER);

    /* Three progress rings appear at the bottom only after the first press. */
    int dot_sz = (int)(36 * u);
    if (dot_sz < 20) dot_sz = 20;
    int dot_gap = (int)(26 * u);
    int dots_total = LOCK_PRESS_TARGET * dot_sz +
                     (LOCK_PRESS_TARGET - 1) * dot_gap;
    int dots_x = (W - dots_total) / 2;
    int dots_y = H - (int)(118 * u) - dot_sz;
    if (dots_y < center_top + group_h + (int)(20 * u))
        dots_y = center_top + group_h + (int)(20 * u);
    lv_obj_t *dots_box = lv_obj_create(stage);
    lv_obj_remove_style_all(dots_box);
    lv_obj_set_pos(dots_box, 0, dots_y);
    lv_obj_set_size(dots_box, W, dot_sz);
    lv_obj_remove_flag(dots_box, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
    lk->dots_box = dots_box;
    for (int i = 0; i < LOCK_PRESS_TARGET; i++) {
        lv_obj_t *d = lh_box(dots_box, dots_x + i * (dot_sz + dot_gap), 0,
                             dot_sz, dot_sz, LV_RADIUS_CIRCLE, accent_c,
                             LV_OPA_TRANSP);
        lv_obj_set_style_border_width(d, 3, 0);
        lv_obj_set_style_border_color(d, lv_color_hex(lk_border_ink()), 0);
        lv_obj_set_style_border_opa(d, light ? 76 : 86, 0);
        lv_obj_set_style_transform_scale(d, 256, 0);
        lv_obj_set_style_transform_pivot_x(d, dot_sz / 2, 0);
        lv_obj_set_style_transform_pivot_y(d, dot_sz / 2, 0);
        lk->dots[i] = d;
    }

    lk->presses = 0;
    lk->press_key = -1;
    lk->crt_playing = false;
    lk->crt_hold = false;
    lk->crt_start_ms = 0;
    lk->crt_done_ms = 0;
    lk->avatar_cur = lk->avatar_from = lk->avatar_to =
        lk->avatar_rest_offset;
    lk->avatar_anim_dur = 0;
    lk->dots_cur = lk->dots_from = lk->dots_to = 0.0f;
    lk->dots_anim_dur = 0;
    lock_sync_dots(app, -1);
    lock_avatar_apply(lk);
    lock_update_status(app, true);
}

/* ── State transitions ──────────────────────────────────────────────────── */

static void lock_restore_ui(App *app)
{
    LockScreen *lk = &app->lock;
    if (lk->overlay && lv_obj_is_valid(lk->overlay))
        lv_obj_del(lk->overlay);
    lk->overlay = NULL;
    lk->stage = NULL;
    lk->avatar_wrap = lk->avatar = lk->dots_box = NULL;
    lk->clock_label = lk->date_label = NULL;
    lk->batt_pill = NULL;
    lk->batt_fill = lk->batt_bolt = lk->batt_label = lk->batt_charge_label = NULL;
    memset(lk->dots, 0, sizeof(lk->dots));
    memset(lk->dot_pop_active, 0, sizeof(lk->dot_pop_active));
}

static void lock_finish_unlock(App *app)
{
    LockScreen *lk = &app->lock;
    screen_power_wake();
    lock_screen_clear_crt(app);
    lock_restore_ui(app);
    lk->state = LOCK_STATE_POST_UNLOCK;
    lk->presses = 0;
    lk->press_key = -1;
    lk->press_pending = false;
    lk->unlock_waiting_db = false;
    lk->last_press_ms = 0;
    uint32_t now = lv_tick_get();
    lk->guard_until_ms = now + LOCK_WAKE_GUARD_MS;
    lock_snapshot_held(app);
    lv_obj_t *layer = lv_layer_top();
    if (layer && lv_obj_is_valid(layer)) lv_obj_invalidate(layer);
    if (lv_screen_active()) lv_obj_invalidate(lv_screen_active());
    ui_resume_current_page(app);
    backend_set_focus_rect(&app->backend, 0, 0, 0, 0, 0, false);
    ui_focus_rearm(app);
    if (lv_screen_active()) lv_obj_invalidate(lv_screen_active());
    backend_request_full_redraw(&app->backend);
}

void lock_screen_start_unlock_fade(App *app)
{
    LockScreen *lk = &app->lock;
    if (!app || lk->state == LOCK_STATE_IDLE) return;
    screen_power_wake();
    lock_screen_clear_crt(app);
    lk->unlock_waiting_db = false;
    lk->press_pending = false;
    if (app->config.reduce_motion) {
        lock_finish_unlock(app);
        return;
    }
    lk->state = LOCK_STATE_UNLOCKING;
    uint32_t now = lv_tick_get();
    lk->unlock_started_ms = now ? now : 1;
}

static void lock_begin_unlock(App *app, uint32_t now)
{
    LockScreen *lk = &app->lock;
    lk->presses = LOCK_PRESS_TARGET;
    lock_sync_dots(app, LOCK_PRESS_TARGET - 1);
    lk->press_pending = false;
    /* Closed loop with powerd: ask Lock1 to accept the gesture first.  When
     * powerd is absent/unavailable fall back to local unlock immediately. */
    if (lock_screen_epoch(app) != 0 &&
        power_lock_request_unlock(app, lk->epoch)) {
        lk->state = LOCK_STATE_UNLOCKING;
        lk->unlock_waiting_db = true;
        lk->unlock_started_ms = 0;
        return;
    }
    (void)now;
    lock_screen_start_unlock_fade(app);
}

void lock_screen_local_unlock_complete(App *app)
{
    if (!app) return;
    LockScreen *lk = &app->lock;
    if (lk->state != LOCK_STATE_UNLOCKING || !lk->unlock_waiting_db) return;
    lock_screen_start_unlock_fade(app);
}

bool lock_screen_unlock_waiting(const App *app)
{
    return app && app->lock.state == LOCK_STATE_UNLOCKING &&
           app->lock.unlock_waiting_db;
}

void lock_screen_external_unlock(App *app, uint32_t epoch)
{
    if (!app) return;
    LockScreen *lk = &app->lock;
    if (lk->state == LOCK_STATE_IDLE) return;
    if (epoch != 0 && lk->epoch != epoch) return;
    if (lk->state == LOCK_STATE_UNLOCKING) {
        if (!lk->unlock_waiting_db) return;
        lock_screen_start_unlock_fade(app);
        return;
    }
    if (lk->state == LOCK_STATE_LOCKED) {
        lk->presses = 0;
        lk->press_key = -1;
        lk->press_pending = false;
        lock_sync_dots(app, -1);
        lock_screen_start_unlock_fade(app);
    }
}

void lock_screen_force_clear(App *app)
{
    if (!app) return;
    LockScreen *lk = &app->lock;
    if (lk->state == LOCK_STATE_IDLE) return;
    if (lk->state == LOCK_STATE_POST_UNLOCK) {
        lk->state = LOCK_STATE_IDLE;
        return;
    }
    lk->unlock_waiting_db = false;
    lk->presses = 0;
    lk->press_key = -1;
    lk->press_pending = false;
    lock_finish_unlock(app);
}

static void lock_register_press(App *app, int raw_button, uint32_t now)
{
    LockScreen *lk = &app->lock;
    if (lk->state != LOCK_STATE_LOCKED) return;
    if (lk->presses > 0 &&
        (int32_t)(now - lk->last_press_ms) > LOCK_PRESS_TIMEOUT_MS) {
        lk->presses = 0;
        lk->press_key = -1;
    }
    if (lk->presses < 0) lk->presses = 0;
    if (lk->presses >= LOCK_PRESS_TARGET) return;
    /* Same physical button must be pressed three times in a row.  A different
     * allowed button breaks the run and starts a new run at count 1. */
    if (lk->presses > 0 && raw_button != lk->press_key) {
        lk->presses = 0;
        lk->press_key = -1;
    }
    if (lk->presses == 0) lk->press_key = raw_button;
    lk->presses++;
    lk->last_press_ms = now;
    if (lk->presses >= LOCK_PRESS_TARGET) {
        lock_begin_unlock(app, now);
    } else {
        lock_sync_dots(app, lk->presses - 1);
        lock_avatar_target(app, true);
    }
}

static void lock_maybe_finish_post(App *app)
{
    LockScreen *lk = &app->lock;
    if (lk->state != LOCK_STATE_POST_UNLOCK) return;
    uint32_t now = lv_tick_get();
    if ((int32_t)(now - lk->guard_until_ms) >= 0 && !lock_any_held(lk))
        lk->state = LOCK_STATE_IDLE;
}

static void lock_drop_modal(App *app)
{
    if (app->modal != MODAL_NONE) {
        app_close_modal(app);
        if (app->modal != MODAL_NONE) {
            app_control_overlay_hide();
            external_osk_hide(app);
            app->modal = MODAL_NONE;
            app->modal_closing = false;
            app->control_closing = false;
            ui_close_modal_visual(app);
            ui_resume_current_page(app);
        }
    }
    app_control_overlay_hide();
    external_osk_hide(app);
}

void lock_screen_enter_epoch(App *app, uint32_t epoch)
{
    if (!app) return;
    LockScreen *lk = &app->lock;
    uint32_t target = epoch ? epoch : (lk->epoch + 1);
    if (target == 0) target = 1;
    if (lk->state == LOCK_STATE_LOCKED && lk->epoch == target &&
        lk->overlay && lv_obj_is_valid(lk->overlay)) {
        /* Duplicate request for the same epoch: idempotent, keep progress. */
        lk->awake = true;
        return;
    }
    lock_screen_clear_crt(app);
    uint32_t now = lv_tick_get();
    lock_drop_modal(app);
    lk->state = LOCK_STATE_LOCKED;
    lk->awake = true;
    lk->epoch = target;
    lk->presses = 0;
    lk->press_key = -1;
    lk->press_pending = false;
    lk->last_press_ms = 0;
    lk->entered_ms = now;
    lk->guard_until_ms = now + LOCK_WAKE_GUARD_MS;
    lk->unlock_started_ms = 0;
    lk->unlock_waiting_db = false;
    lk->last_status_ms = 0;
    lock_snapshot_held(app);

    /* Stop the home GPU tile grid and cover prefetch while the lock owns the
     * screen; the cached page stays alive underneath for instant restore. */
    present_page_slide_clear();
    present_set_glass(NULL, 0);
    lh_cover_set_prefetch_paused(true);
    ui_glass_home_preview_hide();
    backend_set_focus_rect(&app->backend, 0, 0, 0, 0, 0, false);

    lk->last_minute = -1;
    lk->last_day = -1;
    lk->last_batt = -2;
    lk->last_charging = -1;
    lk->last_plugged = -1;
    lock_build_ui(app);
    backend_request_full_redraw(&app->backend);
}

void lock_screen_request_lock(App *app)
{
    lock_screen_enter_epoch(app, 0);
}

void lock_screen_wake(App *app)
{
    if (!app) return;
    screen_power_wake();
    LockScreen *lk = &app->lock;
    if (lk->state != LOCK_STATE_LOCKED) return;
    lock_screen_clear_crt(app);
    uint32_t now = lv_tick_get();
    lk->awake = true;
    lk->last_press_ms = 0;
    lk->guard_until_ms = now + LOCK_WAKE_GUARD_MS;
    lock_snapshot_held(app);
    lock_reset_progress(app, false);
    lock_update_status(app, true);
    if (lk->overlay && lv_obj_is_valid(lk->overlay)) {
        lv_obj_set_style_opa(lk->overlay, 255, 0);
        lv_obj_set_style_translate_y(lk->stage, 0, 0);
    }
    backend_request_full_redraw(&app->backend);
}

void lock_screen_handle_raw_button(App *app, int raw_button, bool down)
{
    if (!app) return;
    LockScreen *lk = &app->lock;
    if (lk->state == LOCK_STATE_IDLE) return;
    /* The system power menu sits above the lock screen and owns all buttons;
     * do not count its navigation presses as unlock gestures. */
    if (app->modal == MODAL_POWER) return;
    if (lk->crt_playing || lk->crt_hold) return;
    if (!lock_raw_allowed(raw_button)) return;
    bool was = lock_is_held(lk, raw_button);
    if (was == down) return;
    bool any_before = lock_any_held(lk);
    lock_set_held(lk, raw_button, down);

    if (lk->state == LOCK_STATE_LOCKED) {
        uint32_t now = lv_tick_get();
        bool guard_ok = lk->awake &&
                        (int32_t)(now - lk->guard_until_ms) >= 0;
        if (down) {
            if (!guard_ok || lk->press_pending || any_before) return;
            lk->press_pending = true;
        } else if (lk->press_pending && !lock_any_held(lk)) {
            lk->press_pending = false;
            if (!guard_ok) return;
            lock_register_press(app, raw_button, now);
        }
        return;
    }
    /* UNLOCKING / POST_UNLOCK: never count, only track releases. */
    lk->press_pending = false;
    lock_maybe_finish_post(app);
}

void lock_screen_tick(App *app)
{
    if (!app) return;
    LockScreen *lk = &app->lock;
    if (lk->state == LOCK_STATE_IDLE) return;
    uint32_t now = lv_tick_get();

    if (lk->state == LOCK_STATE_LOCKED) {
        if (lk->crt_playing) {
            uint32_t dur = lock_crt_duration_ms();
            uint32_t elapsed = now - lk->crt_start_ms;
            const uint32_t delay_ms = 20;
            float t = elapsed <= delay_ms
                          ? 0.0f
                          : (float)(elapsed - delay_ms) / (float)dur;
            if (t >= 1.0f) {
                t = 1.0f;
                lk->crt_playing = false;
                lk->crt_hold = true;
                lk->crt_done_ms = now ? now : 1;
            }
            present_set_crt(true, t);
            app->backend.needs_present = true;
            return;
        }
        if (lk->crt_hold) {
            present_set_crt(true, 1.0f);
            app->backend.needs_present = true;
            /* Safety: if powerd never blanks us, restore the lock screen. */
            if ((int32_t)(now - lk->crt_done_ms) > 1200) {
                lock_screen_clear_crt(app);
                lock_reset_progress(app, false);
                lock_update_status(app, true);
            }
            return;
        }
        if (lk->presses > 0 &&
            (int32_t)(now - lk->last_press_ms) > LOCK_PRESS_TIMEOUT_MS)
            lock_reset_progress(app, true);
        lock_avatar_tick(lk, now);
        if (now - lk->last_status_ms >= 500 || lk->last_status_ms == 0) {
            lk->last_status_ms = now ? now : 1;
            lock_update_status(app, false);
        }
        /* Small pop animation on the most recently filled ring. */
        if (!app->config.reduce_motion) {
            for (int i = 0; i < LOCK_PRESS_TARGET; i++) {
                if (!lk->dot_pop_active[i]) continue;
                lv_obj_t *d = lk->dots[i];
                if (!d || !lv_obj_is_valid(d)) {
                    lk->dot_pop_active[i] = false;
                    continue;
                }
                float t = (float)(now - lk->dot_pop_at[i]) / 260.0f;
                if (t >= 1.0f) {
                    lk->dot_pop_active[i] = false;
                    lv_obj_set_style_transform_scale(d, 256, 0);
                } else {
                    float s = 1.0f + 0.30f * (float)sinf(3.14159265f * t);
                    lv_obj_set_style_transform_scale(d, (int)(s * 256.0f), 0);
                }
            }
        }
        return;
    }

    if (lk->state == LOCK_STATE_UNLOCKING) {
        if (lk->unlock_waiting_db || lk->unlock_started_ms == 0) return;
        float t = (float)(now - lk->unlock_started_ms) /
                  (float)LOCK_UNLOCK_ANIM_MS;
        if (t >= 1.0f) {
            lock_finish_unlock(app);
            return;
        }
        if (t < 0.0f) t = 0.0f;
        lv_obj_t *root = lk->overlay;
        lv_obj_t *stage = lk->stage;
        if (root && lv_obj_is_valid(root)) {
            int opa = (int)(255.0f * (1.0f - t));
            if (opa < 0) opa = 0;
            lv_obj_set_style_opa(root, (lv_opa_t)opa, 0);
        }
        if (stage && lv_obj_is_valid(stage)) {
            int dy = (int)(-44.0f * lk->u * t);
            lv_obj_set_style_translate_y(stage, dy, 0);
        }
        return;
    }

    if (lk->state == LOCK_STATE_POST_UNLOCK)
        lock_maybe_finish_post(app);
}

bool lock_screen_is_active(const App *app)
{
    return app && app->lock.state != LOCK_STATE_IDLE;
}

bool lock_screen_ui_visible(const App *app)
{
    if (!app) return false;
    return app->lock.state == LOCK_STATE_LOCKED ||
           app->lock.state == LOCK_STATE_UNLOCKING;
}

bool lock_screen_swallow_input(const App *app)
{
    return lock_screen_is_active(app);
}

uint32_t lock_screen_epoch(const App *app)
{
    return app ? app->lock.epoch : 0;
}

const char *lock_screen_state_name(const App *app)
{
    if (!app) return "idle";
    switch (app->lock.state) {
        case LOCK_STATE_LOCKED: return "locked";
        case LOCK_STATE_UNLOCKING: return "unlocking";
        case LOCK_STATE_POST_UNLOCK: return "post_unlock";
        default: return "idle";
    }
}

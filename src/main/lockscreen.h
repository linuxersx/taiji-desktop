// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_LOCKSCREEN_H
#define TAIJI_LOCKSCREEN_H

#include <stdbool.h>
#include <stdint.h>
#include <lvgl.h>

struct App;

enum {
    LOCK_STATE_IDLE = 0,
    LOCK_STATE_LOCKED,
    LOCK_STATE_UNLOCKING,
    LOCK_STATE_POST_UNLOCK,
};

#define LOCK_PRESS_TARGET 3
#define LOCK_PRESS_TIMEOUT_MS 2500
#define LOCK_WAKE_GUARD_MS 150
#define LOCK_UNLOCK_ANIM_MS 220

typedef struct {
    int state;
    bool awake;                 /* woken from standby; false ignores presses */
    uint32_t epoch;             /* increments on every lock request */
    int presses;                /* accepted presses in the current window */
    int press_key;              /* raw button of the current same-key run */
    uint32_t last_press_ms;
    uint32_t entered_ms;
    uint32_t guard_until_ms;    /* ignore input until this tick */
    uint32_t unlock_started_ms;
    bool unlock_waiting_db;     /* waiting for powerd UnlockByGesture reply */
    bool crt_playing;           /* CRT power-off collapse animation running */
    bool crt_hold;              /* CRT finished (black) awaiting powerd blank */
    uint32_t crt_start_ms;
    uint32_t crt_done_ms;
    uint32_t last_status_ms;
    bool press_pending;         /* a valid press is down waiting for release */
    uint64_t down_mask;         /* raw SDL buttons currently held */
    bool lt_down;
    bool rt_down;

    lv_obj_t *overlay;
    lv_obj_t *stage;
    lv_obj_t *clock_label;
    lv_obj_t *date_label;
    lv_obj_t *batt_pill;
    lv_obj_t *batt_fill;
    lv_obj_t *batt_bolt;
    lv_obj_t *batt_label;
    lv_obj_t *batt_charge_label;
    lv_obj_t *avatar_wrap;
    lv_obj_t *avatar;
    lv_obj_t *dots_box;
    lv_obj_t *dots[LOCK_PRESS_TARGET];
    bool dot_pop_active[LOCK_PRESS_TARGET];
    uint32_t dot_pop_at[LOCK_PRESS_TARGET];
    lv_obj_t *hint_label;
    int batt_fill_max_w;
    int batt_base_w;
    int batt_status_x;
    int batt_status_w;

    /* Avatar slide + bottom dots reveal animation. */
    float avatar_cur;
    float avatar_from;
    float avatar_to;
    float avatar_rest_offset;
    uint32_t avatar_anim_at;
    uint32_t avatar_anim_dur;
    float dots_cur;
    float dots_from;
    float dots_to;
    uint32_t dots_anim_at;
    uint32_t dots_anim_dur;

    int last_minute;
    int last_day;
    int last_batt;
    int last_charging;
    int last_plugged;

    int width;
    int height;
    float u;
} LockScreen;

/* Enter the standby lock screen using a powerd-supplied epoch (0 = local
 * fallback, increments an internal epoch).  A new epoch overrides/reset the
 * current lock progress. */
void lock_screen_enter_epoch(struct App *app, uint32_t epoch);
/* Local debug/test entry (uses a local epoch). */
void lock_screen_request_lock(struct App *app);
/* Power-key wake: re-arm input drain guard and clear partial progress. */
void lock_screen_wake(struct App *app);
/* powerd confirmed Unlocked(epoch) or UnlockByGesture(epoch, 3) succeeded. */
void lock_screen_external_unlock(struct App *app, uint32_t epoch);
/* Authoritative unlocked state / clear any local lock immediately. */
void lock_screen_force_clear(struct App *app);
/* D-Bus unlock call failed/unavailable: finish the pending local unlock. */
void lock_screen_local_unlock_complete(struct App *app);
bool lock_screen_unlock_waiting(const struct App *app);
/* Begin the unlock animation immediately without powerd confirmation (used
 * by lock_screen_external_unlock/local fallback). */
void lock_screen_start_unlock_fade(struct App *app);

/* CRT-style screen-off animation for sleep/standby.  Returns true when the
 * animation started (caller delays AckLock until it completes). */
bool lock_screen_start_crt(struct App *app);
bool lock_screen_crt_playing(const struct App *app);
void lock_screen_clear_crt(struct App *app);
/* Raw gamepad press/release edge from the backend. */
void lock_screen_handle_raw_button(struct App *app, int raw_button, bool down);
/* Per-frame clock/battery/animation upkeep. */
void lock_screen_tick(struct App *app);

bool lock_screen_is_active(const struct App *app);
bool lock_screen_ui_visible(const struct App *app);
bool lock_screen_swallow_input(const struct App *app);
uint32_t lock_screen_epoch(const struct App *app);
const char *lock_screen_state_name(const struct App *app);

/* Test hook: map a diagnostic button name to a raw button id (-1 unknown). */
int lock_screen_raw_button_from_name(const char *name);

#endif

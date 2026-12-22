// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_BACKEND_H
#define TAIJI_BACKEND_H

#include <stdbool.h>
#include <stdint.h>
#include <SDL3/SDL.h>
#include <lvgl.h>


typedef enum {
    IN_NONE = 0,
    IN_UP, IN_DOWN, IN_LEFT, IN_RIGHT,
    IN_CONFIRM,       /* Enter / mouse double click */
    IN_CANCEL,        /* Escape */
    IN_PAD_CONFIRM,   /* gamepad A / confirm */
    IN_PAD_CANCEL,    /* gamepad B / cancel */
    IN_A, IN_B, IN_X, IN_Y,
    IN_START, IN_SELECT, IN_GUIDE, IN_SCAN,
    IN_LB, IN_RB, IN_LT, IN_RT,
    IN_SCROLL_UP, IN_SCROLL_DOWN,
    IN_TEXT,          /* utf8 text in `text` */
    IN_BACKSPACE,
    IN_FULLSCREEN,
    IN_VOLUME_UP,
    IN_VOLUME_DOWN,
    IN_VOLUME_MUTE,
    IN_QUIT,
    IN_MOUSE_MOVE,
    /* Raw physical B / Circle (or the Nintendo printed-B position), emitted
     * independently of the user's face-button mapping.  Used to guarantee
     * the control centre closes even when A/B are swapped. */
    IN_PAD_BACK,
    /* Horizontal swipe on the iiSU home grid (page prev/next). */
    IN_PAGE_PREV,
    IN_PAGE_NEXT,
} InputAction;

typedef struct Backend Backend;
typedef void (*BackendInputCb)(void *userdata, InputAction action, const char *text);
/* Raw controller input for the standby lock screen.  `raw_button` is the SDL
 * gamepad button index, or BACKEND_RAW_BTN_LT / BACKEND_RAW_BTN_RT for the
 * analog trigger axes.  Only physical press/release edges are reported. */
typedef void (*BackendLockInputCb)(void *userdata, int raw_button, bool down);
enum {
    BACKEND_RAW_BTN_LT = 64,
    BACKEND_RAW_BTN_RT = 65,
};
/* Called at the start of every backend_present(), before the frame is drawn.
 * Lets the UI refresh presenter-composited glass quads for frames presented
 * from event handlers (navigation, page switches) as well as the main loop. */
typedef void (*BackendPrePresentCb)(void *userdata);

struct Backend {
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_Texture *texture;
    lv_display_t *display;
    lv_indev_t *pointer;

    uint32_t *framebuffer;
    int width;         /* logical UI size (full layout) */
    int height;
    int render_width;  /* 3D scene render size (render scale) */
    int render_height;
    bool needs_present;
    /* Overlay damage accumulated from LVGL's flush callback. Only the union
     * rect is re-uploaded, so a clock tick no longer costs a full 1080p
     * texture upload. */
    bool overlay_dirty;
    bool overlay_full;
    int dirty_x1;
    int dirty_y1;
    int dirty_x2;
    int dirty_y2;
    /* Individual damaged rectangles (merged only when they touch) so a frame
     * that updates the title and the page dots does not upload the whole
     * screen bounding box between them. */
    int dirty_rect_count;
    int dirty_rects[8][4];
    bool running;
    bool resized;
    bool fullscreen;

    int mouse_x;
    int mouse_y;
    uint32_t mouse_last;
    bool mouse_seen;
    bool mouse_down;
    bool mouse_pressed;
    bool mouse_released;

    SDL_GameController *controller;
    SDL_JoystickID controller_id;
    char controller_name[128];
    int controller_family; /* 0 generic, 1 xbox, 2 playstation, 3 nintendo */

    BackendInputCb input_cb;
    void *input_userdata;
    BackendPrePresentCb pre_present_cb;
    void *pre_present_userdata;
    BackendLockInputCb lock_input_cb;
    void *lock_input_userdata;
    bool lock_raw_lt_down;
    bool lock_raw_rt_down;

    uint32_t last_frame_ms;
};

bool backend_init(Backend *b, int width, int height, BackendInputCb cb, void *userdata);
void backend_poll(Backend *b);
void backend_present(Backend *b);
void backend_set_pre_present(Backend *b, BackendPrePresentCb cb, void *userdata);
void backend_set_lock_input(Backend *b, BackendLockInputCb cb, void *userdata);
/* Force the next present to upload and redraw the entire overlay.  Used on
 * screen switches so no stale pixels from the previous page can survive. */
void backend_request_full_redraw(Backend *b);
void backend_clear_frame(Backend *b);
void backend_set_focus_rect(Backend *b, int x, int y, int w, int h, int radius, bool on);
void backend_shutdown(Backend *b);
void backend_toggle_fullscreen(Backend *b);
void backend_set_title(Backend *b, const char *title);
int backend_display_refresh_hz(Backend *b);
void backend_set_refresh_limit(Backend *b, int hz);
void backend_set_render_scale(Backend *b, int percent);
int backend_render_scale_percent(Backend *b);
void backend_refresh_size(Backend *b);
void backend_logical_to_window(Backend *b, int *x, int *y);
void backend_text_input(bool enabled);
void backend_configure_gamepad(bool swap_ab, bool swap_xy, bool swap_ps,
                               bool custom, int confirm_btn, int cancel_btn,
                               int menu1_btn, int menu2_btn);
void backend_set_capture(bool enabled);
int backend_take_captured_button(void);
const char *backend_controller_name(Backend *b);
int backend_controller_battery(Backend *b); /* 0..100, -1 unknown */
bool backend_controller_button(Backend *b, int button);
int backend_controller_axis(Backend *b, int axis);
const char *backend_shoulder_left_label(Backend *b);
const char *backend_shoulder_right_label(Backend *b);
const char *backend_trigger_left_label(Backend *b);
const char *backend_trigger_right_label(Backend *b); /* 0..100, -1 unknown */
const char *backend_button_confirm_label(Backend *b);
const char *backend_button_cancel_label(Backend *b);
const char *backend_button_west_label(Backend *b);
const char *backend_button_north_label(Backend *b);
const char *backend_start_label(Backend *b);
const char *backend_back_label(Backend *b);
const char *backend_guide_label(Backend *b);
const char *backend_layout_name(Backend *b);


#endif

bool backend_save_bmp(Backend *b, const char *path);

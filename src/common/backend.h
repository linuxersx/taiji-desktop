// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_BACKEND_H
#define TAIJI_BACKEND_H

#include <stdbool.h>
#include <stdint.h>
#include <SDL.h>
#include <lvgl.h>

#include "museum_game_detail.h"

typedef enum {
    IN_NONE = 0,
    IN_UP, IN_DOWN, IN_LEFT, IN_RIGHT,
    IN_CONFIRM,       /* Enter / mouse double click */
    IN_CANCEL,        /* Escape */
    IN_PAD_CONFIRM,   /* gamepad A / confirm */
    IN_PAD_CANCEL,    /* gamepad B / cancel */
    IN_A, IN_B, IN_X, IN_Y,
    IN_START, IN_SELECT, IN_SCAN,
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
} InputAction;

typedef struct Backend Backend;
typedef void (*BackendInputCb)(void *userdata, InputAction action, const char *text);

struct Backend {
    SDL_Window *window;
    SDL_Renderer *renderer;
    SDL_Texture *texture;
    void *mum;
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

    uint32_t last_frame_ms;
    int museum_mode;
    int museum_index;
};

bool backend_init(Backend *b, int width, int height, BackendInputCb cb, void *userdata);
void backend_poll(Backend *b);
void backend_present(Backend *b);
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

/* 0 = off, 1 = platform picker, 2 = exhibition hall. */
void backend_museum_set(Backend *b, int mode, int index);

int backend_museum_game_count(Backend *b);
bool backend_museum_game_info(Backend *b, int index, char *title, size_t title_size,
                              int *year, char *genre, size_t genre_size);
void backend_museum_select(Backend *b, int index);
void backend_museum_spin(Backend *b, float radians);
void backend_museum_reset_view(Backend *b);
void backend_museum_set_layout(Backend *b, int mode);
void backend_museum_set_settings_mode(Backend *b, bool on);
/* 0..1 dimming of the right-hand part of the scene behind the menu column. */
void backend_museum_set_side_dim(Backend *b, float amount);
/* Human-readable name of the active 3D backend (OpenGL/GLES/Vulkan). */
const char *backend_museum_gpu_name(Backend *b);
void backend_museum_set_hide_satellites(Backend *b, bool on);
void backend_museum_set_shelf_mode(Backend *b, bool on);
/* Empty 收藏 / 最近 hall: keep the room and floor ring, hide the exhibit. */
void backend_museum_set_shelf_empty(Backend *b, bool on);
/* Override the scene accent for one page (收藏 uses the reference purple). */
void backend_museum_set_accent(Backend *b, uint32_t accent, uint32_t accent2);
void backend_museum_set_shelf_slot(Backend *b, int slot, const unsigned char *rgba,
                                   int w, int h);
void backend_museum_set_series_row(Backend *b, bool on, int count);
void backend_museum_set_series_slot(Backend *b, int slot, const unsigned char *rgba,
                                    int w, int h);
void backend_museum_set_genre_row(Backend *b, bool on, const char *emblem,
                                  const char *initial, int count);
void backend_museum_set_genre_slot(Backend *b, int slot, const unsigned char *rgba,
                                   int w, int h);
void backend_museum_set_publisher_row(Backend *b, bool on, int count);
void backend_museum_set_publisher_rack(Backend *b, int slot, const unsigned char *rgba,
                                       int w, int h);
bool backend_museum_game_meta(Backend *b, int index, char *publisher, size_t publisher_size,
                              char *series, size_t series_size);
/* Full detail-page payload for one display-list index. */
bool backend_museum_game_detail(Backend *b, int index, MuseumGameDetail *out);
/* Version list of the game at `index`: count, per-version info and the
 * exhibit's current version.  cycle wraps and returns the new 0-based index. */
int backend_museum_version_count(Backend *b, int index);
bool backend_museum_version_info(Backend *b, int index, int version,
                                 char *region, size_t region_size, int *rev,
                                 char *note, size_t note_size,
                                 char *filename, size_t filename_size);
int backend_museum_version(Backend *b);
void backend_museum_set_version(Backend *b, int version);
int backend_museum_cycle_version(Backend *b, int index, int dir);
void backend_museum_game_title_latin(Backend *b, int index, char *out, size_t out_size);
bool backend_museum_series_meta(Backend *b, const char *series_zh, int lang,
                                char *name, size_t name_size,
                                char *summary, size_t summary_size);
void backend_museum_set_favorites_file(Backend *b, const char *path);
bool backend_museum_game_is_favorite(Backend *b, int index);
int backend_museum_game_toggle_favorite(Backend *b, int index);
void backend_museum_game_stats(Backend *b, int *games, int *genres, int *publishers);
unsigned char *backend_museum_game_thumb(Backend *b, int index, int bw, int bh,
                                         int *out_w, int *out_h);
/* Decode one media kind for the detail page's media viewer.  `kind` is a
 * TAIJI_MUM_ART_* value; returns RGB888, caller frees. */
unsigned char *backend_museum_game_art(Backend *b, int index, int kind, int bw, int bh,
                                       int *out_w, int *out_h);
int backend_museum_game_media_mask(Backend *b, int index);
/* Frame-edge peeks for the series shelf: direct catalog lookup by series name. */
int backend_museum_series_count(Backend *b, const char *series);
bool backend_museum_series_info(Backend *b, const char *series, int index, char *title,
                                size_t title_size, int *year, char *genre,
                                size_t genre_size);
unsigned char *backend_museum_series_thumb(Backend *b, const char *series, int index,
                                           int bw, int bh, int *out_w, int *out_h);
/* Publisher racks: direct catalog lookup by publisher name. */
int backend_museum_publisher_count(Backend *b, const char *publisher);
unsigned char *backend_museum_publisher_thumb(Backend *b, const char *publisher, int index,
                                              int bw, int bh, int *out_w, int *out_h);
void backend_museum_publisher_latin(Backend *b, const char *publisher, char *out,
                                    size_t out_size);
void backend_museum_set_media(Backend *b, const char *dir);

/* Shelf tab filter: TAIJI_MUM_FILTER_ALL / GENRE / PUBLISHER / SERIES /
 * FAVORITES / RECENT (see taiji_mum.h). */
void backend_museum_set_filter(Backend *b, int mode, const char *value);
int backend_museum_filter_mode(Backend *b);
const char *backend_museum_filter_value(Backend *b);
int backend_museum_filter_value_count(Backend *b, int mode);
bool backend_museum_filter_value_at(Backend *b, int mode, int index,
                                    char *value, size_t value_size, int *count);

/* Shelf page transitions (see taiji_mum.h).  dir: +1 forward, -1 back, 0
 * snap.  `on` is reduce_motion's inverse. */
void backend_museum_shelf_swap(Backend *b, int dir);
void backend_museum_shelf_bring_on(Backend *b);
void backend_museum_shelf_move(Backend *b, int dir);
void backend_museum_shelf_motion(Backend *b, bool on);

#endif

bool backend_save_bmp(Backend *b, const char *path);

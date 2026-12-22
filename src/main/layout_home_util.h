// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_LAYOUT_HOME_UTIL_H
#define TAIJI_LAYOUT_HOME_UTIL_H

#include <stdbool.h>
#include <stdint.h>
#include <lvgl.h>

#include "app.h"

/* Shared helpers for the Switch / iiSU / Desktop home layout plugins.  All
 * coordinates are physical pixels, matching ui_glass_home.c. */

typedef struct {
    uint32_t bg;
    uint32_t panel;
    uint32_t card;
    uint32_t text;
    uint32_t muted;
    uint32_t accent;
    uint32_t line;
    uint32_t danger;
    bool dark;
} HomeColors;

int lh_px(float v);
int lh_clamp_i(int v, int a, int b);
float lh_clamp_f(float v, float a, float b);
uint32_t lh_color_mix(uint32_t a, uint32_t b, float t);
uint32_t lh_glass_tint_color(int idx);
uint32_t lh_glass_tint_panel(uint32_t base, int idx, bool light);
int lh_glass_alpha(int percent);
float lh_layout_scale(App *app, int h);
void lh_colors(HomeColors *c);

lv_obj_t *lh_box(lv_obj_t *parent, int x, int y, int w, int h, int r,
                 uint32_t color, lv_opa_t opa);
lv_obj_t *lh_outline(lv_obj_t *parent, int x, int y, int w, int h, int r,
                     uint32_t color, int border_w, uint32_t border_color,
                     lv_opa_t border_opa);
lv_obj_t *lh_label(lv_obj_t *parent, const char *text, const lv_font_t *font,
                   uint32_t color, lv_opa_t opa, int x, int y, int w, int h,
                   lv_text_align_t align);
/* Draw a game title; pinned ("固定到首页") games get the same lock icon
 * immediately after the title as the Game Desktop home. */
void lh_title_with_lock(lv_obj_t *parent, const Game *g, const char *text,
                        const lv_font_t *font, uint32_t color, lv_opa_t opa,
                        int x, int y, int w, int h, lv_text_align_t align);
lv_obj_t *lh_icon(lv_obj_t *parent, int x, int y, int size, int icon,
                  uint32_t color, lv_opa_t opa);

/* Rounded game art tile.  Uses logo_path when use_logo is true and the file
 * exists, otherwise the cached WebP/cover.  Missing art falls back to a
 * platform-coloured gradient tile with the game's initials. */
lv_obj_t *lh_cover(lv_obj_t *parent, const Game *g, int x, int y, int w, int h,
                   int radius, bool contain, bool use_logo,
                   const lv_font_t *fallback_font, uint32_t fallback_text);

/* Same as lh_cover, but uses a cached, pre-scaled cover bitmap matching the
 * destination size so LVGL can blit it 1:1 instead of software-transforming
 * the 256x256 source on every redraw.  Falls back to lh_cover on any miss. */
lv_obj_t *lh_cover_cached(lv_obj_t *parent, const Game *g, int x, int y,
                          int w, int h, int radius, bool contain,
                          bool use_logo, const lv_font_t *fallback_font,
                          uint32_t fallback_text);

/* Decode any supported image (PNG/JPG/WebP/BMP) into a square center-cropped
 * ARGB buffer of `size` x `size`.  Used by the user-avatar cache. */
uint32_t *lh_image_decode_cover_square(const char *path, int size);

/* Asynchronous cover decode/pre-scale cache helpers.  Prefetch decodes WebP
 * covers on background threads; checks whether a size variant is ready. */
bool lh_cover_is_webp(const char *path);
void lh_cover_prefetch(const char *path, int w, int h);
bool lh_cover_ready(const char *path, int w, int h);
/* Non-blocking pointer to a ready pre-scaled ARGB cover bitmap (or NULL). */
const uint32_t *lh_cover_ready_pixels(const char *path, int w, int h);
/* Pause/resume background cover decoding while a gesture is active. */
void lh_cover_set_prefetch_paused(bool paused);

/* Circular user avatar badge: custom avatar image when configured, otherwise
 * the default head/torso silhouette on the accent gradient. */
void lh_avatar_badge(App *app, lv_obj_t *parent, int x, int y, int d,
                     uint32_t accent, uint32_t accent2);

const char *lh_game_name(const Game *g);
const char *lh_platform_name(App *app, const char *id);
const char *lh_art_path(const Game *g, bool use_logo);
void lh_home_prepare(App *app, lv_obj_t **root_out, int *w_out, int *h_out);
/* Draw the custom wallpaper (or, for the iiSU theme, the built-in Wii U
 * inspired wallpaper when allowed) plus the configured dim overlay. */
bool lh_draw_wallpaper(App *app, lv_obj_t *parent, int w, int h,
                       int dim_percent, bool allow_theme_default);
/* Same as lh_draw_wallpaper(), but using the separate lock-screen wallpaper. */
bool lh_draw_lock_wallpaper(App *app, lv_obj_t *parent, int w, int h,
                            int dim_percent, bool allow_theme_default);

#endif

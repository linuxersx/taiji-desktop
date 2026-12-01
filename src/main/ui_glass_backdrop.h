// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TGD_BACKDROP_H
#define TGD_BACKDROP_H

#include <lvgl.h>
#include <stdbool.h>

enum {
    GLASS_PANEL = 0, /* large surface (sidebar) */
    GLASS_BAR,       /* action bar */
    GLASS_PILL,      /* search pill (over the wallpaper) */
    GLASS_PILL_BAR,  /* play pill (over the action bar) */
    GLASS_ITEM       /* legacy */
};

/* Builds the soft icy-sky wallpaper and its blurred copy at this size. */
void backdrop_build(int w, int h);
void backdrop_destroy(void);

/* Dynamic wallpaper pipeline. Re-generates the base + blur and re-bakes every
 * registered glass surface from the new backdrop. */
void backdrop_refresh(void);
void backdrop_set_ui_refresh_cb(void (*cb)(void));
void backdrop_set_wallpaper(int kind); /* 0 icy, 1 night, 2 sunset, 3 photo */
void backdrop_set_wallpaper_file(const char *path);
void backdrop_next_wallpaper(void);
int backdrop_wallpaper_kind(void);

void ui_glass_snapshot_begin(void);
void ui_glass_snapshot_clear(void);

/* Mean luma (0-255) of the baked glass fill for a registered surface. */
int backdrop_surface_luma(lv_obj_t *panel);
/* Mean luma of the sharp wallpaper (sharp=true) or blurred backdrop. */
int backdrop_luma_at(int x, int y, int w, int h, bool sharp);

/* Full-screen wallpaper (bottom layer). */
void backdrop_draw(lv_obj_t *root);

/* Frosted glass: blurred backdrop crop with baked milky tint, white border,
 * inner top highlight and a soft drop shadow. Children added afterwards draw
 * on top of the glass. */
lv_obj_t *backdrop_glass(lv_obj_t *parent, int x, int y, int w, int h,
                         int radius, int tint_opa, int kind);

/* Apple-style liquid-glass pill: bakes a refracted crop of the blurred sky,
 * a directional specular rim, a top sheen, an inner bottom shadow and a
 * cool tint. Text added afterwards stays crisp on top. */
lv_obj_t *backdrop_liquid(lv_obj_t *parent, int x, int y, int w, int h,
                          int radius, bool active);

#endif

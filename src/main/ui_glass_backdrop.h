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
    GLASS_ITEM,      /* legacy */
    GLASS_CARD       /* raised inner card: stronger bevel and rim shading */
};

/* Builds the soft icy-sky wallpaper and its blurred copy at this size. */
void backdrop_build(int w, int h);
bool backdrop_is_ready(void);
void backdrop_destroy(void);

/* Dynamic wallpaper pipeline. Re-generates the base + blur and re-bakes every
 * registered glass surface from the new backdrop. */
void backdrop_refresh(void);
void backdrop_rebake_all(void);
/* Ask the live GPU material for a fresh backdrop.  No-op on the baked/solid
 * paths; safe to call from scroll/animation callbacks. */
void backdrop_live_invalidate(void);
void backdrop_live_track_motion(void);
void backdrop_push_glass(void);
bool backdrop_presenter_glass_active(void);
bool backdrop_wallpaper_state_changed(void);
void backdrop_set_modal_build(bool on);
/* Whether the next dialog glass samples the captured page or the wallpaper. */
void backdrop_modal_page_texture(bool use_page);
void backdrop_live_flush(void);
void backdrop_live_reposition(void);
void backdrop_reposition_all(void);
void backdrop_schedule_reposition(void);
/* Select the live page snapshot for glass surfaces created until the next
 * call.  Default is false: chrome samples the blue wallpaper backdrop like the
 * baked material.  Used only for the category bar/chips over scrolling icons. */
void backdrop_set_live_backdrop(bool on);
/* True when the live GPU material is actually running (not just requested). */
bool backdrop_gpu_live_active(void);
/* Surfaces created while live mode is on are the only ones re-baked by
 * backdrop_rebake_all(); everything else keeps its existing bake. */
void backdrop_set_live_mode(bool on);
void backdrop_set_gpu_ok(bool on);
void backdrop_debug_wallpaper(void);
void backdrop_set_ui_refresh_cb(void (*cb)(void));
void backdrop_set_wallpaper(int kind); /* 0 icy, 1 night, 2 sunset, 3 photo */
void backdrop_set_wallpaper_file(const char *path);
void backdrop_clear_wallpaper_file(void);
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
/* Sample the sharp wallpaper at full-screen coordinates.  Used to flatten
 * cached page previews so transparent gaps show the wallpaper instead of the
 * page underneath. */
void backdrop_wallpaper_rgb(int x, int y, uint8_t *r, uint8_t *g, uint8_t *b);
/* While a cached page preview covers this screen rect, hide the live GPU
 * glass canvases under it.  Those canvases are composited by the compositor
 * above the app surface, so LVGL z-order alone cannot cover them.  Pass a
 * zero/negative size to restore all surfaces. */
void backdrop_preview_region(int x, int y, int w, int h);
/* Temporarily attach an opaque copy of the wallpaper behind the page so a
 * snapshot has a real background instead of the transparent window buffer.
 * Returns the object to delete after lv_snapshot_take(). */
lv_obj_t *backdrop_snapshot_wallpaper(lv_obj_t *root);
/* True when the compositor advertises its own wallpaper layer.  In that mode
 * the app surface stays transparent and only glass/page content is drawn. */
bool backdrop_compositor_wallpaper(void);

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

/* Give an existing container the shared liquid-glass body.  `kind` selects
 * the material (GLASS_PILL / GLASS_PANEL / GLASS_BAR).  Returns the glass
 * surface so callers can add elevation shadows. */
lv_obj_t *ui_glass_attach_kind(lv_obj_t *o, int radius, bool active, int kind);
lv_obj_t *ui_glass_attach(lv_obj_t *o, int radius, bool active);

#endif

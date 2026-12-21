// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TGD_ART_H
#define TGD_ART_H

#include <lvgl.h>
#include <stdint.h>

enum {
    ICON_HOME = 0,
    ICON_HEART,
    ICON_CAMERA,
    ICON_BAG,
    ICON_FOLDER,
    ICON_GEAR,
    ICON_SEARCH,
    ICON_WIFI,
    ICON_BATTERY,
    ICON_BLUETOOTH,
    ICON_SLASH,
    ICON_SPEAKER,
    ICON_BOLT,
    ICON_LOCK,
    ICON_CLOCK,
    ICON_GAMEPAD,
    ICON_GRID,
    ICON_COUNT
};

/* Line-style icon rendered into an ARGB bitmap (white, recolorable). */
lv_obj_t *art_icon(lv_obj_t *parent, int size, int id);

/* Stylized cover art canvas. The bitmap is cached per (idx, w, h). */
lv_obj_t *art_cover(lv_obj_t *parent, int x, int y, int w, int h, int idx);
void art_cover_cache_reset(void);

/* Vertical alpha gradient (transparent -> color) used as a bottom scrim. */
lv_obj_t *art_scrim(lv_obj_t *parent, int x, int y, int w, int h,
                    uint32_t color, int alpha_top, int alpha_bottom);

#endif

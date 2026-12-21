// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_PRESENT_GLASS_H
#define TAIJI_PRESENT_GLASS_H

#include <stdbool.h>
#include <stdint.h>

/* One screen-space glass rectangle for the presenter to draw directly from
 * the wallpaper texture.  Coordinates are in the app framebuffer's top-left
 * space.  The presenter converts them to its own framebuffer and clips with
 * the scissor rectangle, so no GPU->CPU readback is needed. */
typedef struct {
    int x, y, w, h;      /* top-left rect */
    int radius;
    int cx1, cy1, cx2, cy2; /* clip rect (inclusive); skip if empty */
    uint32_t tint;       /* 0xRRGGBB body tint */
    float tint_amt;      /* 0..1 */
    float alpha;         /* overall coverage multiplier */
    int active;          /* accent-tinted selected state */
    int modal;           /* dialog surface (background may be a page capture) */
    int use_page;        /* sample the page capture instead of the wallpaper */
    int kind;            /* GLASS_* material kind (ui_glass_backdrop.h) */
    int liquid;          /* pill/dock liquid material */
    int card;            /* raised card: stronger bevel / rim */
    float blur_boost;    /* extra frosted blur mip levels from the theme config */
} PresentGlass;

#ifdef __cplusplus
extern "C" {
#endif

/* True when the active presenter can composite glass quads itself. */
bool present_glass_available(void);
/* Upload (once) / invalidate the wallpaper texture used by the glass quads. */
void present_set_wallpaper(const uint32_t *px, int w, int h);
void present_invalidate_wallpaper(void);
/* One captured page frame used as the modal glass backdrop. */
void present_set_page(const uint32_t *argb, int w, int h);
void present_clear_page(void);
/* Hand the last presented UI frame to the page-capture texture before the
 * next overlay upload (used as the dialog backdrop). */
void present_request_page_capture(void);
/* When true, the presenter keeps copying each normal frame into the page
 * texture.  Set false while a dialog is open so the last page frame is kept. */
void present_set_page_live(bool live);
/* Render the page-only pass (not presented) to refresh the live page texture. */
void present_set_page_pass(bool pass);
/* Submit the visible glass rectangles for the next present_frame(). */
void present_set_glass(const PresentGlass *items, int count);
/* Freeze focus-ring hue/motion animations when the Reduce motion option is on. */
void present_set_reduce_motion(bool on);
/* Two-colour focus gradient (0xRRGGBB) or classic flowing rainbow. */
void present_set_focus_style(uint32_t rgb1, uint32_t rgb2, bool rainbow);

#ifdef __cplusplus
}
#endif

#endif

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
} PresentGlass;

#ifdef __cplusplus
extern "C" {
#endif

/* True when the active presenter can composite glass quads itself. */
bool present_glass_available(void);
/* Upload (once) / invalidate the wallpaper texture used by the glass quads. */
void present_set_wallpaper(const uint32_t *px, int w, int h);
void present_invalidate_wallpaper(void);
/* Submit the visible glass rectangles for the next present_frame(). */
void present_set_glass(const PresentGlass *items, int count);

#ifdef __cplusplus
}
#endif

#endif

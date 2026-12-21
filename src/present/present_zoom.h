// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_PRESENT_ZOOM_H
#define TAIJI_PRESENT_ZOOM_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Presenter-side multitask zoom card.  When supported, the active presenter
 * draws a GPU textured rounded quad above the UI (no LVGL resize/redraw per
 * frame), so shrink/grow transitions stay smooth at display refresh rate. */
bool present_zoom_supported(void);
bool present_zoom_capture_overlay(void);
/* Upload a top-down RGBA8 image (w*h*4 bytes, straight alpha). */
void present_zoom_set_image(const uint8_t *rgba, int w, int h);
/* Set the on-screen quad in LVGL/UI coordinates; on=false hides it. */
void present_zoom_set_quad(float x, float y, float w, float h, float radius,
                           float alpha, bool on);
/* True while the quad is visible (backend keeps presenting animation frames). */
bool present_zoom_active(void);
/* Free the uploaded zoom image. */
void present_zoom_clear(void);

/* Presenter-side horizontal slide of the card band between the previous and
 * the next UI frame.  slide_px is the signed slot offset in UI pixels
 * (positive when the new layout is shifted left by one slot, i.e. focus moved
 * right); top/bottom are the band's vertical bounds in UI pixels. */
bool present_slide_supported(void);
bool present_slide_prepare(int slide_px, int top, int bottom);
void present_slide_set_progress(float t);
void present_slide_clear(void);
bool present_slide_active(void);

#ifdef __cplusplus
}
#endif

#endif

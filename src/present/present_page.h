// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_PRESENT_PAGE_H
#define TAIJI_PRESENT_PAGE_H

#include <stdbool.h>
#include <stdint.h>

/* Maximum number of tile placements in one home-grid page. */
#define PRESENT_GRID_MAX_TILES 40

#ifdef __cplusplus
extern "C" {
#endif

/* One tile placement on a home-grid page.  Coordinates are logical LVGL
 * units relative to the grid panel's top-left corner.  id == 0 draws a
 * rounded placeholder rectangle; otherwise it references a texture uploaded
 * with present_page_tile_upload(). */
typedef struct {
    int id;
    float x, y, w, h;
    float radius;
    uint32_t color; /* straight ARGB placeholder colour */
} PresentGridTile;

/* GPU-composited tiled home grid for the iiSU profile.
 *
 * Instead of caching full-page screenshots, the presenter keeps the static
 * grid-panel background plus a small cache of per-tile textures.  Pages are
 * lightweight tile-placement lists; sliding is a uniform translation and a
 * page flip only swaps the lists, so no multi-megabyte page texture has to be
 * rotated or uploaded on commit. */

bool present_page_slide_supported(void);

/* Drop cached tile textures/page lists and hide the GPU grid. */
void present_page_slide_reset(void);

/* Upload the static grid-panel background from a top-down ARGB framebuffer
 * region.  Called once per home build. */
bool present_grid_bg_upload(const uint32_t *fb, int fb_w, int fb_h,
                            int stride, int x, int y, int w, int h);

/* Clip rectangle (LVGL logical coordinates) and corner radius. */
void present_page_slide_geometry(int x, int y, int w, int h, int radius);

/* Upload/replace a per-tile texture; pixels are top-down straight ARGB. */
bool present_page_tile_upload(int id, const uint32_t *pixels, int w, int h,
                              int stride);
void present_page_tile_free(int id);

/* Replace the tile list for relative page offset -1 (previous), 0 (current)
 * or +1 (next).  Returns false for an invalid offset/count. */
bool present_grid_page_set(int offset, const PresentGridTile *tiles, int count);

/* Horizontal displacement of the current page in logical pixels (negative
 * when the next page slides in from the right). */
void present_page_slide_offset(float dx);
void present_page_slide_show(bool on);
void present_page_slide_clear(void);

bool present_page_slide_active(void);
/* True while the presenter-side focus ring is sliding between targets. */
bool present_focus_animating(void);

/* CRT-style power-off collapse applied to the composited UI overlay. */
bool present_crt_supported(void);
void present_set_crt(bool on, float t);

/* Consume the dirty flag so the backend presents when offset/visibility/tile
 * content changed, even if LVGL did not redraw anything. */
bool present_page_slide_take_dirty(void);

#ifdef __cplusplus
}
#endif

#endif /* TAIJI_PRESENT_PAGE_H */

/* SPDX-License-Identifier: GPL-3.0-or-later
 * taiji-mum: in-process Pocket Museum 3D core for Taiji. */
#ifndef TAIJI_MUM_H
#define TAIJI_MUM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <SDL.h>

#include "museum_game_detail.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TaijiMum TaijiMum;

TaijiMum *taiji_mum_create(SDL_Window *window, int width, int height,
                           const char *data_dir, char *error, size_t error_size);
void taiji_mum_destroy(TaijiMum *m);
bool taiji_mum_valid(const TaijiMum *m);
const char *taiji_mum_gpu_name(const TaijiMum *m);

void taiji_mum_resize(TaijiMum *m, int width, int height);
void taiji_mum_set_enabled(TaijiMum *m, bool enabled);
void taiji_mum_set_picker(TaijiMum *m, bool on, int index);
void taiji_mum_set_theme_accent(TaijiMum *m, uint32_t accent, uint32_t accent2,
                                uint32_t bg_top, uint32_t bg_bottom);
void taiji_mum_update(TaijiMum *m, double dt);

/* Media pack + catalog. `dir` is the unpacked pack root. */
void taiji_mum_set_media_root(TaijiMum *m, const char *dir);
int taiji_mum_game_count(TaijiMum *m);
bool taiji_mum_game_info(TaijiMum *m, int index, char *title, size_t title_size,
                         int *year, char *genre, size_t genre_size);
bool taiji_mum_game_meta(TaijiMum *m, int index, char *publisher, size_t publisher_size,
                         char *series, size_t series_size);
/* Everything the detail page / shelf eyebrow needs, flattened for one index. */
bool taiji_mum_game_detail(TaijiMum *m, int index, MuseumGameDetail *out);

/* ── Game versions ─────────────────────────────────────────────────────
 * Indices address the catalog's normalised version list (preferred region
 * first, then region rank, non-beta, rev, version id). */
int taiji_mum_version_count(TaijiMum *m, int index);
bool taiji_mum_version_info(TaijiMum *m, int index, int version,
                            char *region, size_t region_size, int *rev,
                            char *note, size_t note_size,
                            char *filename, size_t filename_size);
int taiji_mum_version(TaijiMum *m);
void taiji_mum_set_version(TaijiMum *m, int version);
/* dir +1 / -1, wraps; returns the new version index (0-based). */
int taiji_mum_cycle_version(TaijiMum *m, int index, int dir);

/* Latin/original title for the 全部 watermark (display_name_en then
 * original_name), falling back to the Chinese title. */
void taiji_mum_game_title_latin(TaijiMum *m, int index, char *out, size_t out_size);
/* Series name/summary in the requested locale (0 = zh, 1 = en).  English
 * prefers name_en, then name_original; Chinese uses name_zh. */
bool taiji_mum_series_meta(TaijiMum *m, const char *series_zh, int lang,
                           char *name, size_t name_size,
                           char *summary, size_t summary_size);
/* Catalog favourites: persisted as one game id per line in `path`. */
void taiji_mum_set_favorites_file(TaijiMum *m, const char *path);
bool taiji_mum_game_is_favorite(TaijiMum *m, int index);
/* Returns 1 when added, 0 when removed, -1 for an invalid index. */
int taiji_mum_game_toggle_favorite(TaijiMum *m, int index);
void taiji_mum_game_stats(TaijiMum *m, int *games, int *genres, int *publishers);
/* Decode the box front scaled into bw x bh (RGB888). Caller frees. */
unsigned char *taiji_mum_game_thumb(TaijiMum *m, int index, int bw, int bh,
                                    int *out_w, int *out_h);

/* Media art kinds (same order as pm::MediaKind). */
enum {
    TAIJI_MUM_ART_BOX_FRONT = 0,
    TAIJI_MUM_ART_BOX_BACK,
    TAIJI_MUM_ART_BOX_SPINE,
    TAIJI_MUM_ART_LABEL,
    TAIJI_MUM_ART_LOGO,
    TAIJI_MUM_ART_SCREENSHOT,
    TAIJI_MUM_ART_TITLE
};
/* Decode one media kind for the exhibit's current version (RGB888, scaled to
 * fit bw x bh, never distorted). Caller frees. NULL when the pack lacks it. */
unsigned char *taiji_mum_game_art(TaijiMum *m, int index, int kind, int bw, int bh,
                                  int *out_w, int *out_h);
/* MUSEUM_MEDIA_* bits that exist in the pack for the current version. */
int taiji_mum_game_media_mask(TaijiMum *m, int index);

/* ── Display filter (shelf tabs) ────────────────────────────────────────
 * Every index in the game_* / select / thumb calls above addresses the
 * filtered display list, not the full catalog.  Favorites come from the
 * persisted catalog-favourites set; recent has no play-history source yet and
 * deliberately resolves to an empty list. */
enum {
    TAIJI_MUM_FILTER_ALL = 0,
    TAIJI_MUM_FILTER_GENRE,
    TAIJI_MUM_FILTER_PUBLISHER,
    TAIJI_MUM_FILTER_SERIES,
    TAIJI_MUM_FILTER_FAVORITES,
    TAIJI_MUM_FILTER_RECENT
};
void taiji_mum_set_filter(TaijiMum *m, int mode, const char *value);
int taiji_mum_filter_mode(TaijiMum *m);
const char *taiji_mum_filter_value(TaijiMum *m);
/* Distinct facet values for GENRE / PUBLISHER / SERIES, most common first. */
int taiji_mum_filter_value_count(TaijiMum *m, int mode);
bool taiji_mum_filter_value_at(TaijiMum *m, int mode, int index,
                               char *value, size_t value_size, int *count);

/* Series row helpers. These look a series up in the catalog directly (sorted
 * by year, then id), independent of the active display filter, so the shelf
 * can peek at the neighbouring series without disturbing the selection. */
int taiji_mum_series_count(TaijiMum *m, const char *series);
/* Metadata of series member `index` (same ordering as series_thumb), so the
 * case art and the year/title plaques always describe the same game. */
bool taiji_mum_series_info(TaijiMum *m, const char *series, int index,
                           char *title, size_t title_size, int *year,
                           char *genre, size_t genre_size);
unsigned char *taiji_mum_series_thumb(TaijiMum *m, const char *series, int index,
                                      int bw, int bh, int *out_w, int *out_h);

/* Publisher rack helpers: same direct catalog lookup, sorted by year then id,
 * so the selected rack and its two frame-edge neighbours share one ordering. */
int taiji_mum_publisher_count(TaijiMum *m, const char *publisher);
unsigned char *taiji_mum_publisher_thumb(TaijiMum *m, const char *publisher, int index,
                                         int bw, int bh, int *out_w, int *out_h);
/* Latin/original publisher name for the watermark, falling back to the
 * Chinese name when the catalog has no Latin form. */
void taiji_mum_publisher_latin(TaijiMum *m, const char *publisher_zh, char *out,
                               size_t out_size);

/* Hall exhibit: platform index then the selected game. */
void taiji_mum_set_hall(TaijiMum *m, int platform);
void taiji_mum_select_game(TaijiMum *m, int index);
void taiji_mum_spin(TaijiMum *m, float radians);
void taiji_mum_reset_view(TaijiMum *m);
/* 0 = cartridge only, 1 = case + cartridge, 2 = case only. */
void taiji_mum_set_layout(TaijiMum *m, int mode);
void taiji_mum_set_settings_mode(TaijiMum *m, bool on);
/* Dim the right-hand part of the scene so the menu column reads on top of it. */
void taiji_mum_set_side_dim(TaijiMum *m, float amount);
/* Hide the side consoles for pages with a right-hand column. */
void taiji_mum_set_hide_satellites(TaijiMum *m, bool on);
/* New shelf hall: no pedestal, fixed front-facing exhibit. */
void taiji_mum_set_shelf_mode(TaijiMum *m, bool on);
/* Empty shelf (收藏 / 最近 without data): keep the room, ring and dust but
 * draw no exhibit or neighbour cases. */
void taiji_mum_set_shelf_empty(TaijiMum *m, bool on);
/* RGBA cover for neighbour slot 0..2 on the shelf page. */
void taiji_mum_set_shelf_slot(TaijiMum *m, int slot, const unsigned char *rgba,
                              int w, int h);
/* Series shelf: row of cases on a low stand, plus frame-edge peeks. */
void taiji_mum_set_series_row(TaijiMum *m, bool on, int count);
void taiji_mum_set_series_slot(TaijiMum *m, int slot, const unsigned char *rgba,
                               int w, int h);
/* Genre hall: a spinning voxel emblem over a two-tier dais, with the genre's
 * cases on low stands either side.  `emblem` names the voxel mesh
 * (emblems/<key>.json); `initial` is the fallback glyph when it is missing. */
void taiji_mum_set_genre_row(TaijiMum *m, bool on, const char *emblem,
                             const char *initial, int count);
void taiji_mum_set_genre_slot(TaijiMum *m, int slot, const unsigned char *rgba,
                              int w, int h);
/* Publisher hall: one publisher as a slanted 5x5 cartridge rack.  Slots:
 * 0 = selected publisher, 1 = previous peek, 2 = next peek.  Each slot's
 * texture is a single RGBA atlas of the 25 label cells. */
void taiji_mum_set_publisher_row(TaijiMum *m, bool on, int count);
void taiji_mum_set_publisher_rack(TaijiMum *m, int slot, const unsigned char *rgba,
                                  int w, int h);

/* ── Shelf page transitions (timings mirror the original showcase) ──────
 * dir: +1 forward ("right" / slides out to the left), -1 backward.
 * Swap = tab switch: the 3D stage slides out over SWAP_OUT (0.14 s,
 * ease-in) and the new hall slides in over SWAP_IN (0.30 s, ease-out), so
 * keep rebuilding the UI immediately.  Move = left/right within a tab: the
 * cases cross-fade over 0.42 s while the LVGL captions cross-fade.  dir 0 /
 * reduce_motion snap both.  Cancellable: a new call retargets the running
 * transition from wherever it is. */
void taiji_mum_shelf_swap(TaijiMum *m, int dir);
/* The rebuilt hall is installed: slide it in (SWAP_IN). */
void taiji_mum_shelf_bring_on(TaijiMum *m);
void taiji_mum_shelf_move(TaijiMum *m, int dir);
/* reduce_motion: false stops every shelf transition and settles it. */
void taiji_mum_shelf_motion(TaijiMum *m, bool on);

/* overlay: ARGB8888, top-down, stride in pixels. The GPU composites it over
 * the 3D scene and swaps the SDL window. */
void taiji_mum_present(TaijiMum *m, const uint32_t *overlay, int width,
                       int height, int stride);

/* Same, but only the (x, y, rw, rh) region of the overlay changed, so only
 * that part has to be re-uploaded. */
void taiji_mum_present_region(TaijiMum *m, const uint32_t *overlay, int width,
                              int height, int stride, int x, int y, int rw, int rh);

/* True while the 3D stage keeps drawing on its own (museum / shelf / picker).
 * When false the caller only has to present when the UI overlay changed. */
bool taiji_mum_animating(const TaijiMum *m);

#ifdef __cplusplus
}
#endif

#endif

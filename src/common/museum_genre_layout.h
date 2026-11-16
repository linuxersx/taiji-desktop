// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Shared geometry for the 「类型」 genre hall.
 *
 * The 3D stage floats a voxel emblem over a two-tier dais and parks the
 * genre's cases on low stands either side; the LVGL overlay puts the title
 * strips, the dais plaque and the bottom-left caption on top.  Both sides
 * derive their positions from the same camera model here so the 2D text
 * stays glued to the 3D props on 16:9, 3:2 and 4:3.
 *
 * The camera matches the shelf hall in pm_stage.cpp: eye (0.05, 0.52, 3.85),
 * target (0.005, 0.009, 0), 34 degree vertical FOV.  x fractions depend on
 * the surface aspect, y fractions do not.
 */
#ifndef TAIJI_MUSEUM_GENRE_LAYOUT_H
#define TAIJI_MUSEUM_GENRE_LAYOUT_H

#include <string.h>

/* ── genre -> voxel emblem mesh (taiji-mum_assets/emblems/<key>.json) ── */
typedef struct {
    const char *genre;
    const char *emblem;
} MuseumGenreEmblem;

static const MuseumGenreEmblem kMuseumGenreEmblems[] = {
    {"动作", "bolt"},
    {"平台", "steps"},
    {"冒险", "compass"},
    {"角色扮演", "sword"},
    {"战棋", "knight"},
    {"策略", "tower"},
    {"模拟", "house"},
    {"竞速", "flag"},
    {"体育", "ball"},
    {"格斗", "glove"},
    {"射击", "ship"},
    {"益智", "puzzle"},
    {"音乐", "note"},
    {"休闲", "balloon"},
    {"棋牌", "dice"},
};

/* Emblem key for a genre name, or "" when the genre has no mesh yet (the
 * stage then draws a voxel initial instead). */
static inline const char *museum_genre_emblem(const char *genre)
{
    if (!genre) return "";
    for (unsigned i = 0; i < sizeof(kMuseumGenreEmblems) / sizeof(kMuseumGenreEmblems[0]); ++i)
        if (strcmp(kMuseumGenreEmblems[i].genre, genre) == 0)
            return kMuseumGenreEmblems[i].emblem;
    return "";
}

/* Canonical hall order used for the "N/15" pager and left/right switching:
 * the order above, unknown genres trailing alphabetically. */
static inline int museum_genre_order(const char *genre)
{
    if (!genre) return 1000;
    for (unsigned i = 0; i < sizeof(kMuseumGenreEmblems) / sizeof(kMuseumGenreEmblems[0]); ++i)
        if (strcmp(kMuseumGenreEmblems[i].genre, genre) == 0)
            return (int)i;
    return 1000;
}

/* Canonical ordering comparator for the genre hall's left/right pager. */
static inline int museum_genre_before(const char *a, const char *b)
{
    const int oa = museum_genre_order(a), ob = museum_genre_order(b);
    if (oa != ob) return oa < ob;
    return strcmp(a, b) < 0;
}

/* ── camera / world constants ─────────────────────────────────────────── */
#define MUSEUM_GENRE_CAM_EYE_Y 0.52f
#define MUSEUM_GENRE_CAM_EYE_Z 3.85f
#define MUSEUM_GENRE_CAM_TGT_Y 0.009f
#define MUSEUM_GENRE_TAN_HALF_FOV 0.30573f /* tan(34 deg / 2) */

/* Dais: two elliptical tiers plus the small plinth puck under the emblem. */
#define MUSEUM_GENRE_FLOOR_Y (-0.144f)
#define MUSEUM_GENRE_BASE_TOP 0.00f
#define MUSEUM_GENRE_BASE_H 0.144f
#define MUSEUM_GENRE_BASE_RX 1.24f
#define MUSEUM_GENRE_BASE_RZ 0.60f
#define MUSEUM_GENRE_UPPER_TOP 0.095f
#define MUSEUM_GENRE_UPPER_H 0.095f
#define MUSEUM_GENRE_UPPER_RX 0.70f
#define MUSEUM_GENRE_UPPER_RZ 0.34f
#define MUSEUM_GENRE_SAUCER_TOP 0.128f
#define MUSEUM_GENRE_SAUCER_H 0.033f
#define MUSEUM_GENRE_SAUCER_RX 0.32f
#define MUSEUM_GENRE_SAUCER_RZ 0.17f

/* Emblem: normalised to a 0.68 world envelope, floating above the puck.
 * It sways a few degrees around the front pose instead of spinning, so the
 * silhouette always reads like the reference icon. */
#define MUSEUM_GENRE_EMBLEM_Y 0.44f
#define MUSEUM_GENRE_EMBLEM_SIZE 0.68f
#define MUSEUM_GENRE_EMBLEM_Z (-0.06f)

/* Flanking cases: two per side, on low stands behind the dais shoulder.
 * Portrait proportions (~0.66 w/h) and tall enough to dominate the wings. */
#define MUSEUM_GENRE_CASE_SLOTS 4
#define MUSEUM_GENRE_CASE_STAND_H 0.055f
#define MUSEUM_GENRE_CASE_INNER_X 0.95f
#define MUSEUM_GENRE_CASE_OUTER_X 1.70f
#define MUSEUM_GENRE_CASE_INNER_Z (-1.00f)
#define MUSEUM_GENRE_CASE_OUTER_Z (-1.50f)
#define MUSEUM_GENRE_CASE_INNER_H 0.76f
#define MUSEUM_GENRE_CASE_OUTER_H 0.66f
#define MUSEUM_GENRE_CASE_ASPECT 0.66f

/* Screen fraction of a world point: x needs the aspect, y does not. */
static inline float museum_genre_y_frac(float world_y, float world_z)
{
    float depth = MUSEUM_GENRE_CAM_EYE_Z - world_z;
    if (depth < 0.2f) depth = 0.2f;
    const float line = MUSEUM_GENRE_CAM_EYE_Y +
                       (MUSEUM_GENRE_CAM_TGT_Y - MUSEUM_GENRE_CAM_EYE_Y) *
                           (MUSEUM_GENRE_CAM_EYE_Z - world_z) / MUSEUM_GENRE_CAM_EYE_Z;
    return 0.5f + (line - world_y) / (2.0f * MUSEUM_GENRE_TAN_HALF_FOV * depth);
}

/* Screen fraction of a case centre (slot 0 left-inner, 1 left-outer,
 * 2 right-inner, 3 right-outer).  Derived from the world x / depth of the
 * slot so the overlay and the stage never drift apart. */
static inline float museum_genre_case_z(int slot)
{
    return (slot == 1 || slot == 3) ? MUSEUM_GENRE_CASE_OUTER_Z
                                    : MUSEUM_GENRE_CASE_INNER_Z;
}

static inline float museum_genre_case_k(int slot)
{
    const int outer = slot == 1 || slot == 3;
    const float x = outer ? MUSEUM_GENRE_CASE_OUTER_X : MUSEUM_GENRE_CASE_INNER_X;
    const float depth = MUSEUM_GENRE_CAM_EYE_Z - museum_genre_case_z(slot);
    return x / (2.0f * MUSEUM_GENRE_TAN_HALF_FOV * depth);
}

static inline float museum_genre_case_x_frac(int slot, float surface_aspect)
{
    if (surface_aspect <= 0.0f) surface_aspect = 1.6f;
    const float k = museum_genre_case_k(slot);
    return 0.5f + (slot >= 2 ? k : -k) / surface_aspect;
}

static inline float museum_genre_case_h(int slot)
{
    return (slot == 1 || slot == 3) ? MUSEUM_GENRE_CASE_OUTER_H
                                    : MUSEUM_GENRE_CASE_INNER_H;
}

/* Case height / width as surface fractions (height does not need the
 * aspect; width does, because the case keeps its physical proportions). */
static inline float museum_genre_case_h_frac(int slot)
{
    const float z = museum_genre_case_z(slot);
    const float depth = MUSEUM_GENRE_CAM_EYE_Z - z;
    return museum_genre_case_h(slot) / (2.0f * MUSEUM_GENRE_TAN_HALF_FOV * depth);
}

static inline float museum_genre_case_w_frac(int slot, float surface_aspect)
{
    if (surface_aspect <= 0.0f) surface_aspect = 1.6f;
    return museum_genre_case_h_frac(slot) * MUSEUM_GENRE_CASE_ASPECT / surface_aspect;
}

/* Bottom edge of a case: rests on its low stand. */
static inline float museum_genre_case_bottom_frac(int slot)
{
    return museum_genre_y_frac(MUSEUM_GENRE_FLOOR_Y + MUSEUM_GENRE_CASE_STAND_H,
                               museum_genre_case_z(slot));
}

/* Which case slots are used for a genre with `count` games: a full row of
 * four, the two inner cases, or just one. */
static inline int museum_genre_case_used(int slot, int count)
{
    if (count >= 4) return 1;
    if (count >= 2) return slot == 0 || slot == 2;
    if (count >= 1) return slot == 0;
    return 0;
}

/* Dais plaque: both sides of the reference sit it on the drum front, just
 * above the floor line.  Kept as surface fractions so the overlay text and
 * the 3D trim never need to know about each other. */
#define MUSEUM_GENRE_PLAQUE_CY_FRAC 0.604f
#define MUSEUM_GENRE_PLAQUE_W_FRAC 0.200f
#define MUSEUM_GENRE_PLAQUE_H_FRAC 0.055f

/* Giant watermark centre-line, a little above the emblem. */
#define MUSEUM_GENRE_WATERMARK_CY_FRAC 0.16f

#endif /* TAIJI_MUSEUM_GENRE_LAYOUT_H */

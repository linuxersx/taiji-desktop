// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Shared geometry for the 「系列」 shelf row.
 *
 * The 3D stage draws the cases, while the LVGL overlay places the year
 * plaques and title strips on top.  Both sides must agree on where each case
 * lands on screen, so the layout lives here as plain C that compiles in both
 * the C UI and the C++ renderer.
 *
 * All fractions are relative to the output surface: x 0..1 left..right,
 * y 0..1 top..bottom.  The stage un-projects the x fractions into world
 * space with the same camera it renders with, which keeps the plaques glued
 * to the cases at any aspect ratio.
 */
#ifndef TAIJI_MUSEUM_SERIES_LAYOUT_H
#define TAIJI_MUSEUM_SERIES_LAYOUT_H

/* Caps so the row stays legible; a "+N" marker tells the full count. */
#define MUSEUM_SERIES_MAX_VISIBLE 7
#define MUSEUM_SERIES_MAX_PEEK 2

/* Vertical world-space rate of the shelf camera: the stage keeps a fixed
 * 34 degree vertical FOV, so 1/(2*tan(17 deg)) of the screen height maps to
 * one world unit regardless of the surface aspect. */
#define MUSEUM_SERIES_FRAC_PER_WORLD 0.4254f

/* The low stand that the row stands on (world Y of its top face). */
#define MUSEUM_SERIES_STAND_TOP (-0.055f)

/* Screen Y of the stand top: the camera centre crosses Z=0 at Y ~= 0.009. */
#define MUSEUM_SERIES_ROW_BOTTOM_FRAC 0.527f

/* How tall/large the frame-edge peeks are relative to the selected row. */
#define MUSEUM_SERIES_PEEK_SCALE 0.60f

static inline int museum_series_visible(int count)
{
    if (count < 0) return 0;
    return count > MUSEUM_SERIES_MAX_VISIBLE ? MUSEUM_SERIES_MAX_VISIBLE : count;
}

static inline int museum_series_extra(int count)
{
    return count > MUSEUM_SERIES_MAX_VISIBLE ? count - MUSEUM_SERIES_MAX_VISIBLE : 0;
}

/* Case height as a fraction of the surface height.  Fewer cases stand
 * taller, exactly as in the reference: three big boxes, seven compact ones.
 * Measured from the reference sheets: 3-title cases ~0.24H, 7-title ~0.176H
 * on a 1080p surface. */
static inline float museum_series_height_frac(int visible)
{
    static const float k[11] = {
        0.000f, 0.300f, 0.272f, 0.241f, 0.209f, 0.190f,
        0.182f, 0.176f, 0.150f, 0.140f, 0.132f
    };
    if (visible < 1) return 0.0f;
    if (visible > MUSEUM_SERIES_MAX_VISIBLE) visible = MUSEUM_SERIES_MAX_VISIBLE;
    return k[visible];
}

/* Case face aspect (width / height).  Short series use wider boxes; a full
 * seven-case row is narrower and taller, matching the reference's perspective
 * fan rather than a flat row of identical quads. */
static inline float museum_series_box_aspect(int visible)
{
    static const float k[11] = {
        1.350f, 1.350f, 1.300f, 1.230f, 1.140f, 1.030f,
        0.940f, 0.875f, 0.840f, 0.820f, 0.800f
    };
    if (visible < 1) visible = 1;
    if (visible > MUSEUM_SERIES_MAX_VISIBLE) visible = MUSEUM_SERIES_MAX_VISIBLE;
    return k[visible];
}

/* Distance between two case centres, as a fraction of the surface width. */
static inline float museum_series_spacing_frac(int visible)
{
    static const float k[11] = {
        0.000f, 0.000f, 0.220f, 0.185f, 0.160f, 0.140f,
        0.115f, 0.096f, 0.088f, 0.082f, 0.077f
    };
    if (visible < 1) return 0.0f;
    if (visible > MUSEUM_SERIES_MAX_VISIBLE) visible = MUSEUM_SERIES_MAX_VISIBLE;
    return k[visible];
}

/* On-screen case width, given the surface aspect (w / h). */
static inline float museum_series_width_frac(int visible, float surface_aspect)
{
    if (surface_aspect <= 0.0f) surface_aspect = 1.6f;
    return museum_series_box_aspect(visible) * museum_series_height_frac(visible) /
           surface_aspect;
}

/* On a narrower surface (4:3) the cases physically widen as a fraction of the
 * width, so spacing grows to keep a small gap between neighbours. */
static inline float museum_series_spacing_aspect(int visible, float surface_aspect)
{
    const float base = museum_series_spacing_frac(visible);
    const float need = museum_series_width_frac(visible, surface_aspect) * 1.04f;
    return need > base ? need : base;
}

/* Centre of case `index` in a row of `visible` cases (0..1). */
static inline float museum_series_center_frac(int visible, int index, float surface_aspect)
{
    if (visible <= 0) return 0.5f;
    return 0.5f + ((float)index - (float)(visible - 1) * 0.5f) *
                      museum_series_spacing_aspect(visible, surface_aspect);
}

/* The frame-edge neighbour peeks only fit when the main row leaves a band at
 * least as wide as a peek case. */
static inline int museum_series_peeks_fit(int visible, float surface_aspect)
{
    if (visible <= 0) return 0;
    const float halfspan = (float)(visible - 1) * 0.5f *
                           museum_series_spacing_aspect(visible, surface_aspect);
    const float edge = 0.5f - halfspan -
                       museum_series_width_frac(visible, surface_aspect) * 0.5f;
    const float peek_h = museum_series_height_frac(visible) * MUSEUM_SERIES_PEEK_SCALE;
    const float peek_w = museum_series_box_aspect(visible) * peek_h / surface_aspect;
    return edge > peek_w * 0.45f + 0.012f;
}

/* World height passed to the stage's box scale. */
static inline float museum_series_world_height(int visible)
{
    return museum_series_height_frac(visible) / MUSEUM_SERIES_FRAC_PER_WORLD;
}

#endif /* TAIJI_MUSEUM_SERIES_LAYOUT_H */

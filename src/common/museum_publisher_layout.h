// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Shared geometry for the 「厂商」 publisher hall.
 *
 * The 3D stage shows one publisher as a slanted cartridge display rack: a
 * gold-framed board carrying a 5x5 grid of 2:1 cartridge labels, standing on
 * a wooden plinth whose front face carries the name plaque.  The previous and
 * next publisher racks peek in at the frame edges, smaller and dimmer.  The
 * LVGL overlay draws the name plate text, the watermark and the bottom-left
 * caption on top.
 *
 * Both sides derive positions from the same camera model used by the genre
 * hall in pm_stage.cpp, so the 2D text stays glued to the 3D props on 16:9,
 * 3:2 and 4:3.  Camera: eye (0.05, 0.52, 3.85), target (0.005, 0.009, 0),
 * 34 degree vertical FOV; x fractions depend on the surface aspect, y
 * fractions do not.
 */
#ifndef TAIJI_MUSEUM_PUBLISHER_LAYOUT_H
#define TAIJI_MUSEUM_PUBLISHER_LAYOUT_H

#include <math.h>

/* ── rack grid ────────────────────────────────────────────────────────── */
/* Reference rack: four columns by five rows, narrow/tall board. The cells
 * are a little wider than 3:2 so the board reads at roughly 1.33:1. */
#define MUSEUM_PUBLISHER_COLS 4
#define MUSEUM_PUBLISHER_ROWS 5
#define MUSEUM_PUBLISHER_CELLS (MUSEUM_PUBLISHER_COLS * MUSEUM_PUBLISHER_ROWS)
#define MUSEUM_PUBLISHER_CELL_ASPECT 1.6f
#define MUSEUM_PUBLISHER_CELL_W 0.252f
#define MUSEUM_PUBLISHER_CELL_H (MUSEUM_PUBLISHER_CELL_W / MUSEUM_PUBLISHER_CELL_ASPECT)
#define MUSEUM_PUBLISHER_INNER_W (MUSEUM_PUBLISHER_COLS * MUSEUM_PUBLISHER_CELL_W)
#define MUSEUM_PUBLISHER_INNER_H (MUSEUM_PUBLISHER_ROWS * MUSEUM_PUBLISHER_CELL_H)
/* Asymmetric frame: thick side posts, thinner top/bottom bars, like the
 * reference's lacquer display board. */
#define MUSEUM_PUBLISHER_FRAME_X 0.070f
#define MUSEUM_PUBLISHER_FRAME_Y 0.035f
#define MUSEUM_PUBLISHER_TRIM 0.008f
#define MUSEUM_PUBLISHER_OUTER_W (MUSEUM_PUBLISHER_INNER_W + 2.0f * MUSEUM_PUBLISHER_FRAME_X)
#define MUSEUM_PUBLISHER_OUTER_H (MUSEUM_PUBLISHER_INNER_H + 2.0f * MUSEUM_PUBLISHER_FRAME_Y)
#define MUSEUM_PUBLISHER_RAIL 0.010f

/* Board leans back 9 degrees, like the reference's display easel. */
#define MUSEUM_PUBLISHER_TILT 0.15708f /* radians */
#define MUSEUM_PUBLISHER_TILT_COS 0.98769f
#define MUSEUM_PUBLISHER_TILT_SIN 0.15643f

/* ── plinth / floor ───────────────────────────────────────────────────── */
#define MUSEUM_PUBLISHER_FLOOR_Y (-0.271f)
#define MUSEUM_PUBLISHER_PLINTH_TOP (-0.157f)
#define MUSEUM_PUBLISHER_PLINTH_H (MUSEUM_PUBLISHER_PLINTH_TOP - MUSEUM_PUBLISHER_FLOOR_Y)
#define MUSEUM_PUBLISHER_PLINTH_W (MUSEUM_PUBLISHER_OUTER_W + 0.08f)
#define MUSEUM_PUBLISHER_PLINTH_D 0.24f
#define MUSEUM_PUBLISHER_PLINTH_FRONT_Z 0.80f
/* Bottom edge of the board, in world space. */
#define MUSEUM_PUBLISHER_BOARD_BOTTOM_Z 0.75f
/* Board centre, derived from the bottom edge so the tilt pivots on the plinth. */
#define MUSEUM_PUBLISHER_BOARD_CY \
    (MUSEUM_PUBLISHER_PLINTH_TOP + MUSEUM_PUBLISHER_OUTER_H * 0.5f * MUSEUM_PUBLISHER_TILT_COS)
#define MUSEUM_PUBLISHER_BOARD_CZ \
    (MUSEUM_PUBLISHER_BOARD_BOTTOM_Z - MUSEUM_PUBLISHER_OUTER_H * 0.5f * MUSEUM_PUBLISHER_TILT_SIN)

/* ── side racks (previous / next publisher) ───────────────────────────── */
#define MUSEUM_PUBLISHER_SIDE_SCALE 0.56f
#define MUSEUM_PUBLISHER_SIDE_Z 0.30f
#define MUSEUM_PUBLISHER_SIDE_PLINTH_TOP (-0.117f)
#define MUSEUM_PUBLISHER_SIDE_YAW 0.30f
/* Centre of the side rack on screen; the world x is solved from the live
 * aspect so the neighbour stays cropped by the frame edge on 16:9 and 4:3.
 * At 16:9 this lands at about x = 1.70. */
#define MUSEUM_PUBLISHER_SIDE_FRAC 0.975f


/* ── camera / projection ──────────────────────────────────────────────── */
#define MUSEUM_PUBLISHER_CAM_EYE_Y 0.52f
#define MUSEUM_PUBLISHER_CAM_EYE_Z 3.85f
#define MUSEUM_PUBLISHER_CAM_TGT_Y 0.009f
#define MUSEUM_PUBLISHER_TAN_HALF_FOV 0.30573f /* tan(34 deg / 2) */

static inline float museum_publisher_side_x(float surface_aspect)
{
    if (surface_aspect <= 0.0f) surface_aspect = 1.6f;
    return (MUSEUM_PUBLISHER_SIDE_FRAC - 0.5f) * 2.0f *
           MUSEUM_PUBLISHER_TAN_HALF_FOV *
           (MUSEUM_PUBLISHER_CAM_EYE_Z - MUSEUM_PUBLISHER_SIDE_Z) * surface_aspect;
}

static inline float museum_publisher_y_frac(float world_y, float world_z)
{
    float depth = MUSEUM_PUBLISHER_CAM_EYE_Z - world_z;
    if (depth < 0.2f) depth = 0.2f;
    const float line = MUSEUM_PUBLISHER_CAM_EYE_Y +
                       (MUSEUM_PUBLISHER_CAM_TGT_Y - MUSEUM_PUBLISHER_CAM_EYE_Y) *
                           (MUSEUM_PUBLISHER_CAM_EYE_Z - world_z) /
                           MUSEUM_PUBLISHER_CAM_EYE_Z;
    return 0.5f + (line - world_y) / (2.0f * MUSEUM_PUBLISHER_TAN_HALF_FOV * depth);
}

static inline float museum_publisher_x_frac(float world_x, float world_z,
                                             float surface_aspect)
{
    if (surface_aspect <= 0.0f) surface_aspect = 1.6f;
    float depth = MUSEUM_PUBLISHER_CAM_EYE_Z - world_z;
    if (depth < 0.2f) depth = 0.2f;
    return 0.5f + world_x /
                      (2.0f * MUSEUM_PUBLISHER_TAN_HALF_FOV * depth * surface_aspect);
}

/* World width/height of a screen-fraction box at `world_z`; the 3D nameplate
 * and the LVGL pill use the same numbers so they never drift apart. */
static inline float museum_publisher_world_w(float frac, float world_z,
                                              float surface_aspect)
{
    if (surface_aspect <= 0.0f) surface_aspect = 1.6f;
    return frac * 2.0f * MUSEUM_PUBLISHER_TAN_HALF_FOV *
           (MUSEUM_PUBLISHER_CAM_EYE_Z - world_z) * surface_aspect;
}

static inline float museum_publisher_world_h(float frac, float world_z)
{
    return frac * 2.0f * MUSEUM_PUBLISHER_TAN_HALF_FOV *
           (MUSEUM_PUBLISHER_CAM_EYE_Z - world_z);
}

/* World y for a given screen fraction and depth (used by the 3D nameplate). */
static inline float museum_publisher_y_at(float frac, float world_z)
{
    float depth = MUSEUM_PUBLISHER_CAM_EYE_Z - world_z;
    if (depth < 0.2f) depth = 0.2f;
    const float line = MUSEUM_PUBLISHER_CAM_EYE_Y +
                       (MUSEUM_PUBLISHER_CAM_TGT_Y - MUSEUM_PUBLISHER_CAM_EYE_Y) *
                           (MUSEUM_PUBLISHER_CAM_EYE_Z - world_z) /
                           MUSEUM_PUBLISHER_CAM_EYE_Z;
    return line - (frac - 0.5f) * 2.0f * MUSEUM_PUBLISHER_TAN_HALF_FOV * depth;
}

/* Plinth nameplate: both sides of the reference sit it on the plinth front,
 * centred under the board.  Kept as surface fractions so the overlay text and
 * the 3D plate never need to know about each other. */
#define MUSEUM_PUBLISHER_PLAQUE_CY_FRAC 0.645f
#define MUSEUM_PUBLISHER_PLAQUE_W_FRAC 0.120f
#define MUSEUM_PUBLISHER_PLAQUE_H_FRAC 0.050f

/* Giant watermark centre-line, above the rack. */
#define MUSEUM_PUBLISHER_WATERMARK_CY_FRAC 0.095f

#endif /* TAIJI_MUSEUM_PUBLISHER_LAYOUT_H */

// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Dynamic frosted-glass backdrop.
 *
 * The wallpaper is generated at 1/8 resolution, blurred and upscaled with
 * integer bilinear maps into a full-size ARGB buffer. Every glass surface is
 * registered with its rect and bake parameters; a wallpaper change re-bakes
 * each registered surface in place from the current blurred backdrop.
 *
 * Glass recipe (macOS Control Center language): sample the blurred sky, boost
 * saturation 25% and value 3%, add only 7-8% white, then paint a dark outer
 * line, a 1.5px directional white rim, a 3px inner shadow and a soft radial
 * specular. No drop shadows.
 */
#include "ui_glass_backdrop.h"
#include "theme.h"
#include "util.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <png.h>

static int BW, BH;
static uint32_t *g_blur;   /* full-res blurred (glass) */
static uint32_t *g_snap_px; /* frozen frame for modal glass (half-res) */
static int g_snap_w, g_snap_h;
static bool g_snap_active;
void backdrop_invalidate_bakes(void);
static void blur_h(uint32_t *dst, const uint32_t *src, int w, int h, int r);
static void blur_v(uint32_t *dst, const uint32_t *src, int w, int h, int r);
static void sample_blur_bilinear(float fx, float fy, float *r, float *g,
                                 float *b);
static void sample_buf_bilinear(const uint32_t *buf, int w, int h,
                               float fx, float fy, float *r, float *g,
                               float *b)
{
    if (!buf || w < 2 || h < 2) { *r = *g = *b = 0; return; }
    if (fx < 0.0f) fx = 0.0f;
    if (fy < 0.0f) fy = 0.0f;
    if (fx > (float)(w - 1)) fx = (float)(w - 1);
    if (fy > (float)(h - 1)) fy = (float)(h - 1);
    int x0 = (int)fx, y0 = (int)fy;
    int x1 = x0 + 1 < w ? x0 + 1 : x0;
    int y1 = y0 + 1 < h ? y0 + 1 : y0;
    float wx = fx - (float)x0, wy = fy - (float)y0;
    uint32_t p00 = buf[(size_t)y0 * w + x0];
    uint32_t p10 = buf[(size_t)y0 * w + x1];
    uint32_t p01 = buf[(size_t)y1 * w + x0];
    uint32_t p11 = buf[(size_t)y1 * w + x1];
#define CH(p, sh) ((float)(((p) >> (sh)) & 0xFF))
    *r = (CH(p00,16)*(1-wx)+CH(p10,16)*wx)*(1-wy) +
         (CH(p01,16)*(1-wx)+CH(p11,16)*wx)*wy;
    *g = (CH(p00,8)*(1-wx)+CH(p10,8)*wx)*(1-wy) +
         (CH(p01,8)*(1-wx)+CH(p11,8)*wx)*wy;
    *b = (CH(p00,0)*(1-wx)+CH(p10,0)*wx)*(1-wy) +
         (CH(p01,0)*(1-wx)+CH(p11,0)*wx)*wy;
#undef CH
}

void ui_glass_snapshot_clear(void)
{
    if (g_snap_active) backdrop_invalidate_bakes();
    free(g_snap_px);
    g_snap_px = NULL;
    g_snap_w = g_snap_h = 0;
    g_snap_active = false;
}

void ui_glass_snapshot_begin(void)
{
    if (g_snap_active) return;
    lv_draw_buf_t *db = lv_snapshot_take(lv_screen_active(),
                                         LV_COLOR_FORMAT_ARGB8888);
    if (!db) return;
    int w = (int)db->header.w, h = (int)db->header.h;
    int stride = (int)db->header.stride;
    if (w < 8 || h < 8 || stride < w * 4) {
        lv_draw_buf_destroy(db);
        return;
    }
    int dw = w / 2, dh = h / 2;
    uint32_t *px = malloc((size_t)dw * (size_t)dh * 4u);
    if (!px) { lv_draw_buf_destroy(db); return; }
    const uint8_t *src = db->data;
    for (int y = 0; y < dh; ++y) {
        const uint32_t *s0 = (const uint32_t *)(src + (size_t)(y * 2) * stride);
        const uint32_t *s1 = (const uint32_t *)(src + (size_t)(y * 2 + 1) * stride);
        uint32_t *out = px + (size_t)y * dw;
        for (int x = 0; x < dw; ++x) {
            uint32_t a = s0[x * 2], b = s0[x * 2 + 1];
            uint32_t c = s1[x * 2], d = s1[x * 2 + 1];
            uint32_t r = ((a >> 16 & 0xFF) + (b >> 16 & 0xFF) +
                          (c >> 16 & 0xFF) + (d >> 16 & 0xFF)) / 4;
            uint32_t g = ((a >> 8 & 0xFF) + (b >> 8 & 0xFF) +
                          (c >> 8 & 0xFF) + (d >> 8 & 0xFF)) / 4;
            uint32_t bl = ((a & 0xFF) + (b & 0xFF) +
                           (c & 0xFF) + (d & 0xFF)) / 4;
            out[x] = 0xFF000000u | (r << 16) | (g << 8) | bl;
        }
    }
    lv_draw_buf_destroy(db);
    uint32_t *tmp = malloc((size_t)dw * (size_t)dh * 4u);
    if (tmp) {
        blur_h(tmp, px, dw, dh, 1);
        blur_v(px, tmp, dw, dh, 1);
        free(tmp);
    }
    g_snap_px = px;
    g_snap_w = dw;
    g_snap_h = dh;
    g_snap_active = true;
    backdrop_invalidate_bakes();
}

static void sample_source_bilinear(float fx, float fy, float *r, float *g,
                                   float *b)
{
    if (g_snap_active) {
        sample_buf_bilinear(g_snap_px, g_snap_w, g_snap_h,
                            fx * 0.5f, fy * 0.5f, r, g, b);
        return;
    }
    sample_blur_bilinear(fx, fy, r, g, b);
}

static void sample_blur_bilinear(float fx, float fy, float *r, float *g,
                                 float *b);

static uint32_t *g_sharp;  /* full-res sharp (root background) */
static uint32_t *g_small, *g_tmp, *g_dst, *g_hbuf;
static int g_sw, g_sh;
static int *g_x0, *g_x1, *g_y0, *g_y1;
static int *g_wx, *g_wy;
static int g_kind = 0;
static char g_file[512];
static lv_image_dsc_t g_blur_dsc, g_sharp_dsc;
static lv_obj_t *g_wall_img;

typedef struct GlassSurface GlassSurface;
struct GlassSurface {
    lv_obj_t *panel;
    lv_obj_t *canvas;
    uint32_t *buf;
    int x, y, w, h, radius;
    int kind;
    int tint;
    bool liquid;
    bool active;
    int mean_luma;
    lv_image_dsc_t dsc;
    GlassSurface *next;
};
static GlassSurface *g_surfaces;
static int g_surface_count;
static void (*g_ui_refresh_cb)(void);

/* ───────────────────────── small helpers ───────────────────────── */

static inline uint32_t pack(int r, int g, int b)
{
    if (r < 0) r = 0;
    if (r > 255) r = 255;
    if (g < 0) g = 0;
    if (g > 255) g = 255;
    if (b < 0) b = 0;
    if (b > 255) b = 255;
    return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) |
           (uint32_t)b;
}

static inline uint32_t pack_a(int a, int r, int g, int b)
{
    if (a < 0) a = 0;
    if (a > 255) a = 255;
    return ((uint32_t)a << 24) | pack(r, g, b);
}

static inline uint32_t hash_u32(uint32_t x)
{
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    x ^= x >> 16;
    return x;
}

static float hash2f(int x, int y, int seed)
{
    uint32_t h = hash_u32((uint32_t)x * 374761393u +
                          (uint32_t)y * 668265263u +
                          (uint32_t)seed * 2246822519u);
    return (float)(h & 0xFFFFFFu) / 16777215.0f;
}

static float clampf(float v, float a, float b)
{
    return v < a ? a : (v > b ? b : v);
}

static float lerpf(float a, float b, float t) { return a + (b - a) * t; }

static inline float smoothstep01(float t)
{
    t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
    return t * t * (3.0f - 2.0f * t);
}

static float sdf_rrect(float px, float py, float cx, float cy, float hx,
                       float hy, float rad)
{
    float qx = fabsf(px - cx) - (hx - rad);
    float qy = fabsf(py - cy) - (hy - rad);
    float ax = fmaxf(qx, 0.0f), ay = fmaxf(qy, 0.0f);
    return sqrtf(ax * ax + ay * ay) + fminf(fmaxf(qx, qy), 0.0f) - rad;
}

static void sample_blur_bilinear(float fx, float fy, float *r, float *g,
                                 float *b)
{
    if (fx < 0.0f) fx = 0.0f;
    if (fy < 0.0f) fy = 0.0f;
    if (fx > (float)(BW - 1)) fx = (float)(BW - 1);
    if (fy > (float)(BH - 1)) fy = (float)(BH - 1);
    int x0 = (int)fx, y0 = (int)fy;
    int x1 = x0 + 1 < BW ? x0 + 1 : x0;
    int y1 = y0 + 1 < BH ? y0 + 1 : y0;
    float wx = fx - (float)x0, wy = fy - (float)y0;
    uint32_t p00 = g_blur[(size_t)y0 * BW + x0];
    uint32_t p10 = g_blur[(size_t)y0 * BW + x1];
    uint32_t p01 = g_blur[(size_t)y1 * BW + x0];
    uint32_t p11 = g_blur[(size_t)y1 * BW + x1];
    float c00[3] = {(float)((p00 >> 16) & 0xFF), (float)((p00 >> 8) & 0xFF),
                    (float)(p00 & 0xFF)};
    float c10[3] = {(float)((p10 >> 16) & 0xFF), (float)((p10 >> 8) & 0xFF),
                    (float)(p10 & 0xFF)};
    float c01[3] = {(float)((p01 >> 16) & 0xFF), (float)((p01 >> 8) & 0xFF),
                    (float)(p01 & 0xFF)};
    float c11[3] = {(float)((p11 >> 16) & 0xFF), (float)((p11 >> 8) & 0xFF),
                    (float)(p11 & 0xFF)};
    *r = (c00[0] * (1 - wx) + c10[0] * wx) * (1 - wy) +
         (c01[0] * (1 - wx) + c11[0] * wx) * wy;
    *g = (c00[1] * (1 - wx) + c10[1] * wx) * (1 - wy) +
         (c01[1] * (1 - wx) + c11[1] * wx) * wy;
    *b = (c00[2] * (1 - wx) + c10[2] * wx) * (1 - wy) +
         (c01[2] * (1 - wx) + c11[2] * wx) * wy;
}

/* ───────────────────────── wallpaper kinds ───────────────────────── */

static void wallpaper_pixel(int x, int y, int w, int h, int kind,
                            int *rr, int *gg, int *bb)
{
    float u = (float)x / (float)(w > 1 ? w - 1 : 1);
    float v = (float)y / (float)(h > 1 ? h - 1 : 1);
    float asp = (float)w / (float)h;

    float cr, cg, cb;
    if (kind == 1) { /* night */
        cr = 8.0f + 16.0f * (1.0f - v);
        cg = 14.0f + 26.0f * (1.0f - v);
        cb = 34.0f + 50.0f * (1.0f - v);
        float dx = (u - 0.78f) * asp, dy = v - 0.16f;
        float moon = expf(-(dx * dx + dy * dy) * 70.0f);
        cr += moon * 85.0f;
        cg += moon * 85.0f;
        cb += moon * 90.0f;
        float st = hash2f((int)(u * 420.0f), (int)(v * 260.0f), 17);
        if (st > 0.997f) {
            float a = (st - 0.997f) * 260.0f;
            cr += a * 150.0f;
            cg += a * 155.0f;
            cb += a * 170.0f;
        }
        float cl = sinf(u * 28.0f + v * 11.0f) * 7.0f;
        cr += cl;
        cg += cl * 0.9f;
        cb += cl * 1.1f;
    } else if (kind == 2) { /* sunset */
        if (v < 0.45f) {
            float q = v / 0.45f;
            cr = lerpf(46.0f, 214.0f, q);
            cg = lerpf(62.0f, 118.0f, q);
            cb = lerpf(102.0f, 86.0f, q);
        } else {
            float q = (v - 0.45f) / 0.55f;
            cr = lerpf(214.0f, 247.0f, q);
            cg = lerpf(118.0f, 205.0f, q);
            cb = lerpf(86.0f, 150.0f, q);
        }
        float dx = (u - 0.66f) * asp, dy = v - 0.34f;
        float sun = expf(-(dx * dx + dy * dy) * 45.0f);
        cr += sun * 45.0f;
        cg += sun * 32.0f;
        cb += sun * 14.0f;
        float cl = sinf(u * 20.0f + v * 9.0f) * 8.0f;
        cr += cl;
        cg += cl * 0.8f;
        cb += cl * 0.5f;
    } else if (kind == 3) { /* bright photo-like alpine */
        cr = lerpf(247.0f, 200.0f, v);
        cg = lerpf(251.0f, 221.0f, v);
        cb = lerpf(255.0f, 242.0f, v);
        float dx = (u - 0.80f) * asp, dy = v - 0.12f;
        float sun = expf(-(dx * dx + dy * dy) * 40.0f) * 30.0f;
        cr += sun;
        cg += sun;
        cb += sun * 0.9f;
        float cl = sinf(u * 18.0f + v * 7.0f) * 7.0f;
        cr += cl;
        cg += cl;
        cb += cl;
        float r1 = 0.66f + 0.03f * sinf(u * 7.0f + 1.0f) +
                   0.015f * sinf(u * 17.0f);
        if (v > r1) {
            float a = clampf((v - r1) / 0.05f, 0.0f, 1.0f);
            cr = lerpf(cr, 84.0f, a);
            cg = lerpf(cg, 106.0f, a);
            cb = lerpf(cb, 132.0f, a);
        }
        float r2 = 0.76f + 0.02f * sinf(u * 5.0f + 3.0f);
        if (v > r2) {
            float a = clampf((v - r2) / 0.05f, 0.0f, 1.0f);
            cr = lerpf(cr, 56.0f, a);
            cg = lerpf(cg, 78.0f, a);
            cb = lerpf(cb, 104.0f, a);
        }
    } else { /* palette-derived sky */
        float t = v * v * (3.0f - 2.0f * v);
        if (PAL.is_light) {
            cr = lerpf(251.0f, 207.0f, t);
            cg = lerpf(253.0f, 227.0f, t);
            cb = lerpf(255.0f, 247.0f, t);
        } else {
            /* Dark presets: gradient from PAL.bg to PAL.bg_bottom so the
             * liquid glass and its labels follow the selected theme. */
            float tr = (float)((PAL.bg >> 16) & 0xFF);
            float tg = (float)((PAL.bg >> 8) & 0xFF);
            float tb = (float)(PAL.bg & 0xFF);
            float br = (float)((PAL.bg_bottom >> 16) & 0xFF);
            float bg = (float)((PAL.bg_bottom >> 8) & 0xFF);
            float bb = (float)(PAL.bg_bottom & 0xFF);
            cr = lerpf(tr, br, t);
            cg = lerpf(tg, bg, t);
            cb = lerpf(tb, bb, t);
            /* Accent glows keep the glass lively without washing it out. */
            float ax = (u - 0.22f) * asp, ay = v - 0.30f;
            float ag = expf(-(ax * ax + ay * ay) * 9.0f) * 0.16f;
            float ar = (float)((PAL.accent >> 16) & 0xFF);
            float agc = (float)((PAL.accent >> 8) & 0xFF);
            float ab = (float)(PAL.accent & 0xFF);
            cr = lerpf(cr, ar, ag); cg = lerpf(cg, agc, ag); cb = lerpf(cb, ab, ag);
            ax = (u - 0.78f) * asp; ay = v - 0.72f;
            ag = expf(-(ax * ax + ay * ay) * 12.0f) * 0.12f;
            ar = (float)((PAL.accent2 >> 16) & 0xFF);
            agc = (float)((PAL.accent2 >> 8) & 0xFF);
            ab = (float)(PAL.accent2 & 0xFF);
            cr = lerpf(cr, ar, ag); cg = lerpf(cg, agc, ag); cb = lerpf(cb, ab, ag);

            /* Aurora dark: lift the top so nothing is dead black. */
            cr += 1.0f * (1.0f - v);
            cg += 1.0f * (1.0f - v);
            cb += 1.0f * (1.0f - v);

            /* Three long diagonal ribbons, additive so overlaps brighten. */
            struct { float ang, off, width, amp, phase, fr; int hue; } rb[3] = {
                {-0.35f, -0.05f, 0.070f, 0.26f, 0.0f, 3.1f, 0},
                {-0.20f,  0.16f, 0.055f, 0.22f, 1.7f, 2.4f, 1},
                {-0.28f,  0.02f, 0.090f, 0.20f, 3.4f, 1.8f, 2},
            };
            float px = (u - 0.5f) * asp;
            float py = v - 0.5f;
            for (int i = 0; i < 3; i++) {
                float ca = cosf(rb[i].ang), sa = sinf(rb[i].ang);
                float d = px * sa + py * ca - rb[i].off;
                float along = px * ca - py * sa;
                float mod = 0.45f + 0.55f * sinf(along * rb[i].fr * 3.14159f + rb[i].phase);
                float g = expf(-(d * d) / (2.0f * rb[i].width * rb[i].width));
                float a = g * rb[i].amp * mod;
                float rr, gg, bb2;
                if (rb[i].hue == 0) {
                    rr = (float)((PAL.accent >> 16) & 0xFF);
                    gg = (float)((PAL.accent >> 8) & 0xFF);
                    bb2 = (float)(PAL.accent & 0xFF);
                } else if (rb[i].hue == 1) {
                    rr = (float)((PAL.accent2 >> 16) & 0xFF);
                    gg = (float)((PAL.accent2 >> 8) & 0xFF);
                    bb2 = (float)(PAL.accent2 & 0xFF);
                } else {
                    rr = 0.5f * ((PAL.accent >> 16 & 0xFF) + (PAL.accent2 >> 16 & 0xFF));
                    gg = 0.5f * ((PAL.accent >> 8 & 0xFF) + (PAL.accent2 >> 8 & 0xFF));
                    bb2 = 0.5f * ((PAL.accent & 0xFF) + (PAL.accent2 & 0xFF)) * 0.75f + 60.0f;
                }
                cr += rr * a * 0.24f; cg += gg * a * 0.24f; cb += bb2 * a * 0.24f;
            }
            /* Soft pool behind the sidebar for the rail glass to refract. */
            float qx = (u - 0.06f) * asp / 0.16f, qy = (v - 0.55f) / 0.42f;
            float pool = expf(-(qx * qx + qy * qy)) * 0.04f;
            cr += (float)((PAL.accent2 >> 16) & 0xFF) * pool * 0.6f;
            cg += (float)((PAL.accent2 >> 8) & 0xFF) * pool * 0.6f;
            cb += (float)(PAL.accent2 & 0xFF) * pool * 0.6f;
            /* Horizon glow. */
            if (v > 0.75f) {
                float hz = smoothstep01((v - 0.75f) / 0.25f) * 0.03f;
                cr += (float)((PAL.accent >> 16) & 0xFF) * hz;
                cg += (float)((PAL.accent >> 8) & 0xFF) * hz;
                cb += (float)(PAL.accent & 0xFF) * hz;
            }
            /* Vignette toward the corners. */
            float vx = (u - 0.5f) * 2.0f, vy = (v - 0.5f) * 2.0f;
            float rad = sqrtf(vx * vx + vy * vy) * 0.72f;
            float vig = 1.0f - 0.22f * smoothstep01(clampf(rad, 0.0f, 1.0f));
            cr *= vig; cg *= vig; cb *= vig;
            /* Keep the dark wall in the 12-26 mean-luma band. */
            cr *= 0.70f; cg *= 0.70f; cb *= 0.70f;
            /* Stable fine grain. */
            float gr = (hash2f(x, y, 23) - 0.5f) * 4.0f;
            cr += gr; cg += gr; cb += gr;
            if (cr < 4.0f) cr = 4.0f;
            if (cg < 4.0f) cg = 4.0f;
            if (cb < 4.0f) cb = 4.0f;
        }

        /* large white cloud band across the upper third */
        static const struct { float x, y, rx, ry, a; } band[] = {
            {0.02f, 0.17f, 0.40f, 0.12f, 0.62f},
            {0.33f, 0.13f, 0.42f, 0.11f, 0.70f},
            {0.62f, 0.17f, 0.40f, 0.12f, 0.62f},
            {0.88f, 0.12f, 0.30f, 0.10f, 0.56f},
        };
        for (size_t i = 0; PAL.is_light && i < sizeof(band) / sizeof(band[0]); ++i) {
            float dx = (u - band[i].x) * asp / band[i].rx;
            float dy = (v - band[i].y) / band[i].ry;
            float d = sqrtf(dx * dx + dy * dy);
            float a = clampf(1.0f - d, 0.0f, 1.0f);
            a = a * a * (3.0f - 2.0f * a) * band[i].a;
            cr = lerpf(cr, 255.0f, a);
            cg = lerpf(cg, 255.0f, a);
            cb = lerpf(cb, 255.0f, a);
        }

        /* bokeh discs */
        static const struct { float x, y, rad; } bokeh[] = {
            {0.72f, 0.12f, 0.050f},
            {0.86f, 0.28f, 0.050f},
        };
        for (size_t i = 0; PAL.is_light && i < sizeof(bokeh) / sizeof(bokeh[0]); ++i) {
            float dx = (u - bokeh[i].x) * asp, dy = v - bokeh[i].y;
            float d = sqrtf(dx * dx + dy * dy) / bokeh[i].rad;
            if (d < 1.8f) {
                float glow = smoothstep01(clampf((1.8f - d) / 1.0f, 0.0f, 1.0f)) * 0.55f;
                cr = lerpf(cr, 255.0f, glow);
                cg = lerpf(cg, 255.0f, glow);
                cb = lerpf(cb, 255.0f, glow);
            }
        }

        /* two colour pools behind the sidebar: cool blue-cyan and warm amber */
        static const struct { float x, y, rx, ry; float r, g, b, a; } pools[] = {
            {0.060f, 0.24f, 0.105f, 0.135f, 60.0f, 190.0f, 255.0f, 0.24f},
            {0.105f, 0.66f, 0.125f, 0.120f, 255.0f, 170.0f, 80.0f, 0.23f},
            {0.040f, 0.88f, 0.090f, 0.080f, 90.0f, 210.0f, 255.0f, 0.18f},
        };
        for (size_t i = 0; PAL.is_light && i < sizeof(pools) / sizeof(pools[0]); ++i) {
            float dx = (u - pools[i].x) * asp / pools[i].rx;
            float dy = (v - pools[i].y) / pools[i].ry;
            float d = sqrtf(dx * dx + dy * dy);
            float a = clampf(1.0f - d, 0.0f, 1.0f);
            a = a * a * (3.0f - 2.0f * a) * pools[i].a;
            cr = lerpf(cr, pools[i].r, a);
            cg = lerpf(cg, pools[i].g, a);
            cb = lerpf(cb, pools[i].b, a);
        }

        /* defined abstract blobs behind the sidebar: recognisable edges that
         * survive the small blur and bend visibly under the pill lens */
        static const struct { float x, y, rx, ry; float r, g, b; float a; } shapes[] = {
            {0.085f, 0.29f, 0.070f, 0.085f, 40.0f, 185.0f, 175.0f, 0.30f},
            {0.055f, 0.55f, 0.060f, 0.075f, 255.0f, 175.0f, 80.0f, 0.30f},
            {0.115f, 0.78f, 0.065f, 0.070f, 80.0f, 130.0f, 255.0f, 0.28f},
            {0.035f, 0.93f, 0.055f, 0.055f, 40.0f, 200.0f, 220.0f, 0.26f},
        };
        for (size_t i = 0; PAL.is_light && i < sizeof(shapes) / sizeof(shapes[0]); ++i) {
            float dx = (u - shapes[i].x) * asp / shapes[i].rx;
            float dy = (v - shapes[i].y) / shapes[i].ry;
            float d = sqrtf(dx * dx + dy * dy);
            float a = 1.0f - smoothstep01(clampf((d - 0.86f) / 0.18f, 0.0f, 1.0f));
            a *= shapes[i].a;
            cr = lerpf(cr, shapes[i].r, a);
            cg = lerpf(cg, shapes[i].g, a);
            cb = lerpf(cb, shapes[i].b, a);
        }

    }

    *rr = (int)clampf(cr, 0.0f, 255.0f);
    *gg = (int)clampf(cg, 0.0f, 255.0f);
    *bb = (int)clampf(cb, 0.0f, 255.0f);
}

/* ───────────────────────── wallpaper pipeline ───────────────────────── */

static void blur_h(uint32_t *dst, const uint32_t *src, int w, int h, int r)
{
    for (int y = 0; y < h; ++y) {
        const uint32_t *row = src + (size_t)y * w;
        uint32_t *out = dst + (size_t)y * w;
        for (int x = 0; x < w; ++x) {
            long sr = 0, sg = 0, sb = 0;
            int n = 0;
            int x0 = x - r < 0 ? 0 : x - r;
            int x1 = x + r >= w ? w - 1 : x + r;
            for (int xx = x0; xx <= x1; ++xx) {
                uint32_t p = row[xx];
                sr += (long)((p >> 16) & 0xFF);
                sg += (long)((p >> 8) & 0xFF);
                sb += (long)(p & 0xFF);
                n++;
            }
            out[x] = pack((int)(sr / n), (int)(sg / n), (int)(sb / n));
        }
    }
}

static void blur_v(uint32_t *dst, const uint32_t *src, int w, int h, int r)
{
    for (int y = 0; y < h; ++y) {
        int y0 = y - r < 0 ? 0 : y - r;
        int y1 = y + r >= h ? h - 1 : y + r;
        for (int x = 0; x < w; ++x) {
            long sr = 0, sg = 0, sb = 0;
            int n = 0;
            for (int yy = y0; yy <= y1; ++yy) {
                uint32_t p = src[(size_t)yy * w + x];
                sr += (long)((p >> 16) & 0xFF);
                sg += (long)((p >> 8) & 0xFF);
                sb += (long)(p & 0xFF);
                n++;
            }
            dst[(size_t)y * w + x] =
                pack((int)(sr / n), (int)(sg / n), (int)(sb / n));
        }
    }
}

static bool wallpaper_file_load(void)
{
    if (!g_file[0] || !g_sharp) return false;
    png_image im;
    memset(&im, 0, sizeof(im));
    im.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_file(&im, g_file)) return false;
    im.format = PNG_FORMAT_RGB;
    size_t sz = PNG_IMAGE_SIZE(im);
    uint8_t *data = malloc(sz);
    if (!data) {
        png_image_free(&im);
        return false;
    }
    if (!png_image_finish_read(&im, NULL, data, 0, NULL)) {
        free(data);
        png_image_free(&im);
        return false;
    }
    /* sharp full-size root */
    for (int y = 0; y < BH; ++y) {
        int sy = (int)((long)y * im.height / BH);
        if (sy >= (int)im.height) sy = im.height - 1;
        for (int x = 0; x < BW; ++x) {
            int sx = (int)((long)x * im.width / BW);
            if (sx >= (int)im.width) sx = im.width - 1;
            const uint8_t *p = data + ((size_t)sy * im.width + sx) * 3u;
            g_sharp[(size_t)y * BW + x] = pack(p[0], p[1], p[2]);
        }
    }
    /* low-res blurred source */
    for (int y = 0; y < g_sh; ++y) {
        int sy = (int)((long)y * im.height / g_sh);
        if (sy >= (int)im.height) sy = im.height - 1;
        for (int x = 0; x < g_sw; ++x) {
            int sx = (int)((long)x * im.width / g_sw);
            if (sx >= (int)im.width) sx = im.width - 1;
            const uint8_t *p = data + ((size_t)sy * im.width + sx) * 3u;
            g_small[(size_t)y * g_sw + x] = pack(p[0], p[1], p[2]);
        }
    }
    free(data);
    png_image_free(&im);
    return true;
}

static void wallpaper_generate(void)
{
    if (g_kind == -1 && wallpaper_file_load()) return;
    if (g_kind == -1) g_kind = 0;
    for (int y = 0; y < BH; ++y) {
        for (int x = 0; x < BW; ++x) {
            int r, g, b;
            wallpaper_pixel(x, y, BW, BH, g_kind, &r, &g, &b);
            g_sharp[(size_t)y * BW + x] = pack(r, g, b);
        }
    }
    for (int y = 0; y < g_sh; ++y) {
        int fy = (int)((long)y * BH / g_sh);
        if (fy > BH - 1) fy = BH - 1;
        for (int x = 0; x < g_sw; ++x) {
            int fx = (int)((long)x * BW / g_sw);
            if (fx > BW - 1) fx = BW - 1;
            g_small[(size_t)y * g_sw + x] = g_sharp[(size_t)fy * BW + fx];
        }
    }
}

static void wallpaper_blur_small(void)
{
    const GlassStyle *gs = &theme_style()->glass;
    int radius = gs->blur_px > 0 ? gs->blur_px / 4 : (int)((float)BH / 135.0f / 4.0f);
    if (radius < 1) radius = 1;
    if (radius > 8) radius = 8;
    int passes = gs->blur_passes > 0 ? gs->blur_passes : 1;
    if (passes > 4) passes = 4;
    for (int pass = 0; pass < passes; ++pass) {
        blur_h(g_tmp, g_small, g_sw, g_sh, radius);
        blur_v(g_dst, g_tmp, g_sw, g_sh, radius);
        memcpy(g_small, g_dst, (size_t)g_sw * g_sh * 4u);
    }
}

static inline uint32_t lerp8(uint32_t a, uint32_t b, int w)
{
    int ar = (int)((a >> 16) & 0xFF), ag = (int)((a >> 8) & 0xFF),
        ab = (int)(a & 0xFF);
    int br = (int)((b >> 16) & 0xFF), bg = (int)((b >> 8) & 0xFF),
        bb = (int)(b & 0xFF);
    int iw = 256 - w;
    return pack((ar * iw + br * w) >> 8, (ag * iw + bg * w) >> 8,
                (ab * iw + bb * w) >> 8);
}

static void wallpaper_upsample(void)
{
    if (!g_x0 || !g_y0 || !g_hbuf) return;
    int sw = g_sw;
    for (int y = 0; y < g_sh; ++y) {
        const uint32_t *srcrow = g_small + (size_t)y * sw;
        uint32_t *dstrow = g_hbuf + (size_t)y * BW;
        for (int x = 0; x < BW; ++x)
            dstrow[x] = lerp8(srcrow[g_x0[x]], srcrow[g_x1[x]], g_wx[x]);
    }
    for (int y = 0; y < BH; ++y) {
        const uint32_t *r0 = g_hbuf + (size_t)g_y0[y] * BW;
        const uint32_t *r1 = g_hbuf + (size_t)g_y1[y] * BW;
        int wy = g_wy[y];
        uint32_t *out = g_blur + (size_t)y * BW;
        for (int x = 0; x < BW; ++x)
            out[x] = lerp8(r0[x], r1[x], wy);
    }
}

static void dump_blur(void)
{
    if (!getenv("TGD_DUMP_BLUR") || !g_blur) return;
    FILE *f = fopen("/tmp/tgd_blur.raw", "wb");
    if (!f) return;
    fwrite(g_blur, 1, (size_t)BW * BH * 4u, f);
    fclose(f);
}

/* ───────────────────────── glass registry + bake ───────────────────────── */

static void surface_register(GlassSurface *s)
{
    s->next = g_surfaces;
    g_surfaces = s;
    g_surface_count++;
}

static void surface_delete_cb(lv_event_t *e)
{
    GlassSurface *s = lv_event_get_user_data(e);
    if (!s) return;
    GlassSurface **pp = &g_surfaces;
    while (*pp && *pp != s) pp = &(*pp)->next;
    if (*pp) *pp = s->next;
    if (g_surface_count > 0) g_surface_count--;
    free(s->buf);
    free(s);
}

void backdrop_set_ui_refresh_cb(void (*cb)(void)) { g_ui_refresh_cb = cb; }
void backdrop_invalidate_bakes(void);

/* ── bake cache ─────────────────────────────────────────────────────────────
 * Every rebuild used to re-bake every glass panel (the page frame is ~1500x800,
 * i.e. 4.8 M SDF samples), which cost 200-300 ms per key press.  The bake only
 * depends on the rect, the recipe and the wallpaper, so cache the result and
 * memcpy it into the new surface. */
#define BAKE_CACHE_MAX 24
typedef struct {
    int x, y, w, h, radius, kind, tint;
    bool liquid, active;
    bool light;          /* palette that the recipe used */
    uint32_t surface;    /* surface/accent tint baked into the buffer */
    uint32_t accent;
    uint32_t gen;
    size_t bytes;
    uint32_t *buf;
} BakeEntry;
static BakeEntry g_bake[BAKE_CACHE_MAX];
static uint32_t g_bake_gen;

void backdrop_invalidate_bakes(void) { g_bake_gen++; }

static BakeEntry *bake_lookup(const GlassSurface *s)
{
    for (int i = 0; i < BAKE_CACHE_MAX; i++) {
        BakeEntry *e = &g_bake[i];
        if (!e->buf) continue;
        if (e->gen != g_bake_gen) continue;
        if (e->x == s->x && e->y == s->y && e->w == s->w && e->h == s->h &&
            e->radius == s->radius && e->kind == s->kind && e->tint == s->tint &&
            e->liquid == s->liquid && e->active == s->active &&
            e->light == PAL.is_light && e->surface == PAL.surface &&
            e->accent == PAL.accent &&
            e->bytes == (size_t)s->w * (size_t)s->h * 4u)
            return e;
    }
    return NULL;
}

static void bake_store(const GlassSurface *s)
{
    if (!s || !s->buf) return;
    size_t bytes = (size_t)s->w * (size_t)s->h * 4u;
    if (bytes > 8u * 1024u * 1024u) return;   /* do not cache huge panels */
    if ((long)s->w * s->h < 40000L) return;    /* small chips are cheap */
    int slot = -1;
    for (int i = 0; i < BAKE_CACHE_MAX; i++) {
        if (!g_bake[i].buf) { slot = i; break; }
        if (g_bake[i].gen != g_bake_gen) { free(g_bake[i].buf); g_bake[i].buf = NULL; slot = i; break; }
    }
    if (slot < 0) {
        /* Cache full: replace the smallest cached entry if the new surface is
         * bigger (panels matter far more than chips). */
        size_t smallest = (size_t)-1;
        int victim = -1;
        for (int i = 0; i < BAKE_CACHE_MAX; i++) {
            if (!g_bake[i].buf) continue;
            size_t sz = (size_t)g_bake[i].w * (size_t)g_bake[i].h;
            if (sz < smallest) { smallest = sz; victim = i; }
        }
        if (victim < 0 || smallest >= (size_t)s->w * (size_t)s->h) return;
        free(g_bake[victim].buf);
        g_bake[victim].buf = NULL;
        slot = victim;
    }
    free(g_bake[slot].buf);
    g_bake[slot].buf = malloc(bytes);
    if (!g_bake[slot].buf) return;
    memcpy(g_bake[slot].buf, s->buf, bytes);
    g_bake[slot].x = s->x; g_bake[slot].y = s->y;
    g_bake[slot].w = s->w; g_bake[slot].h = s->h;
    g_bake[slot].radius = s->radius; g_bake[slot].kind = s->kind;
    g_bake[slot].tint = s->tint; g_bake[slot].liquid = s->liquid;
    g_bake[slot].active = s->active; g_bake[slot].gen = g_bake_gen;
    g_bake[slot].light = PAL.is_light;
    g_bake[slot].surface = PAL.surface;
    g_bake[slot].accent = PAL.accent;
    g_bake[slot].bytes = bytes;
}

/* one bake for panels, bar, search/play pills and sidebar pills */
/* Precomputed LiquidLens squircle+Snell profile (0 at the flat interior,
 * 1 at the outer edge).  Per-pixel pow/asin would be far too slow for the
 * large baked panels. */
static float g_lens_lut[65];
static bool g_lens_ready;
static void lens_lut_init(void)
{
    if (g_lens_ready) return;
    float raw[65];
    float maxv = 0.0f;
    for (int i = 0; i <= 64; ++i) {
        float t = (float)i / 64.0f;
        float e = 0.001f;
        float x0 = t - e < 0.0f ? 0.0f : t - e;
        float x1 = t + e > 1.0f ? 1.0f : t + e;
        float h0 = powf(1.0f - powf(1.0f - x0, 4.0f), 0.25f);
        float h1 = powf(1.0f - powf(1.0f - x1, 4.0f), 0.25f);
        float slope = (h1 - h0) / (x1 - x0 + 1e-6f);
        float th1 = atanf(slope);
        float sn = sinf(th1) * (1.0f / 1.5f);
        if (sn > 1.0f) sn = 1.0f;
        if (sn < -1.0f) sn = -1.0f;
        float th2 = asinf(sn);
        raw[i] = tanf(th1 - th2);
        if (raw[i] > maxv) maxv = raw[i];
    }
    if (maxv < 1e-5f) maxv = 1.0f;
    for (int i = 0; i <= 64; ++i) g_lens_lut[i] = raw[i] / maxv;
    g_lens_ready = true;
}

static float lens_lut_at(float t)
{
    if (t <= 0.0f) return g_lens_lut[0];
    if (t >= 1.0f) return g_lens_lut[64];
    float f = t * 64.0f;
    int i = (int)f;
    float a = f - (float)i;
    return g_lens_lut[i] * (1.0f - a) + g_lens_lut[i + 1] * a;
}

static void bake_surface(GlassSurface *s)
{
    if (!s || !s->buf || !g_blur) return;
    int w = s->w, h = s->h;
    int w2 = w * 2, h2 = h * 2;
    uint32_t *tmp = malloc((size_t)w2 * (size_t)h2 * 4u);
    if (!tmp) return;

    float cx = (float)w * 0.5f, cy = (float)h * 0.5f;
    float hx = (float)w * 0.5f, hy = (float)h * 0.5f;
    float rad = (float)s->radius;
    bool pill = s->liquid || s->kind == GLASS_PILL || s->kind == GLASS_PILL_BAR;
    bool active = s->active;
    const float Lx = -0.70710678f, Ly = -0.70710678f;
    lens_lut_init();
    float mag = 1.0f, A = 0.0f, R = 1.0f;
    if (s->liquid) {
        /* Dock-style pill: keep the body optically flat and put the lens
         * only in a narrow band at the rim. */
        mag = 1.0f;
        A = 4.0f * ((float)h / 84.0f);
        R = 0.16f * (float)h;
    } else if (pill) {
        mag = 1.08f;
        A = 10.0f * ((float)h / 84.0f);
        R = 0.30f * (float)h;
    } else if (s->kind == GLASS_BAR) {
        mag = 1.04f;
        A = 6.0f;
        R = (float)h * 0.55f;
    } else {
        /* Cards/panels: keep the sampled image aligned with the page and
         * restrict the lens to a narrow rim band, like the macOS dock. */
        mag = 1.0f;
        A = 2.5f;
        R = 14.0f;
    }

    double lum_sum = 0.0;
    long lum_cnt = 0;
    for (int y2 = 0; y2 < h2; ++y2) {
        uint32_t *row = tmp + (size_t)y2 * (size_t)w2;
        float py = ((float)y2 + 0.5f) * 0.5f;
        for (int x2 = 0; x2 < w2; ++x2) {
            float px = ((float)x2 + 0.5f) * 0.5f;
            float sd = sdf_rrect(px, py, cx, cy, hx, hy, rad);
            float d = -sd;
            if (d < 0.0f) { row[x2] = 0; continue; }

            float e = 1.0f;
            float gx = sdf_rrect(px + e, py, cx, cy, hx, hy, rad) -
                       sdf_rrect(px - e, py, cx, cy, hx, hy, rad);
            float gy = sdf_rrect(px, py + e, cx, cy, hx, hy, rad) -
                       sdf_rrect(px, py - e, cx, cy, hx, hy, rad);
            float gl = sqrtf(gx * gx + gy * gy);
            if (gl > 0.0001f) { gx /= gl; gy /= gl; }
            else { gx = 0.0f; gy = 0.0f; }

            float sx = cx + (px - cx) / mag;
            float sy = cy + (py - cy) / mag;
            if (A > 0.0f) {
                float t = clampf(d / R, 0.0f, 1.0f);
                float lens = theme_style()->glass.lens;
                if (lens < 0.0f) lens = 0.0f;
                float disp = A * lens * lens_lut_at(t);
                sx += gx * disp;
                sy += gy * disp;
            }
            float cr, cg, cb;
            sample_source_bilinear((float)s->x + sx, (float)s->y + sy,
                                   &cr, &cg, &cb);

            float lum0 = 0.2126f * cr + 0.7152f * cg + 0.0722f * cb;
            float lum = lum0;
            float sat = theme_style()->glass.saturate > 0.1f
                            ? theme_style()->glass.saturate : 1.25f;
            cr = (lum + (cr - lum) * sat) * 1.02f;
            cg = (lum + (cg - lum) * sat) * 1.02f;
            cb = (lum + (cb - lum) * sat) * 1.02f;
            if (active) {
                cr = cr * 0.45f + (float)((PAL.accent >> 16) & 0xFF) * 0.55f;
                cg = cg * 0.45f + (float)((PAL.accent >> 8) & 0xFF) * 0.55f;
                cb = cb * 0.45f + (float)(PAL.accent & 0xFF) * 0.55f;
                cr = cr * 0.96f + 255.0f * 0.04f;
                cg = cg * 0.96f + 255.0f * 0.04f;
                cb = cb * 0.96f + 255.0f * 0.04f;
            } else {
                float denom = 255.0f - lum0;
                if (denom < 40.0f) denom = 40.0f;
                float wa_panel = 7.0f / denom;
                if (wa_panel < 0.03f) wa_panel = 0.03f;
                if (wa_panel > 0.14f) wa_panel = 0.14f;
                float wa;
                if (s->liquid) wa = wa_panel * 0.80f;
                else if (s->kind == GLASS_BAR || s->kind == GLASS_PANEL)
                    wa = wa_panel;
                else wa = 9.0f / denom;
                if (wa < 0.04f) wa = 0.04f;
                if (wa > 0.20f) wa = 0.20f;
                if (PAL.is_light) wa *= 0.55f;
                float fw = theme_style()->glass.fill_white;
                if (fw > 0.005f) {
                    float scale = fw / 0.08f;
                    wa *= scale;
                    if (wa < 0.02f) wa = 0.02f;
                    if (wa > 0.45f) wa = 0.45f;
                }
                float tr = PAL.is_light ? 255.0f : (float)((PAL.surface >> 16) & 0xFF);
                float tg = PAL.is_light ? 255.0f : (float)((PAL.surface >> 8) & 0xFF);
                float tb = PAL.is_light ? 255.0f : (float)(PAL.surface & 0xFF);
                cr = cr * (1.0f - wa) + tr * wa;
                cg = cg * (1.0f - wa) + tg * wa;
                cb = cb * (1.0f - wa) + tb * wa;
            }
            /* Explicit theme tint for readable dialogs.  Applied to the body
             * before the rim/specular so the glass edge stays bright. */
            if (s->tint > 0) {
                float t = (float)s->tint / 255.0f;
                float tr = PAL.is_light ? 255.0f
                    : (float)((PAL.surface >> 16) & 0xFF);
                float tg = PAL.is_light ? 255.0f
                    : (float)((PAL.surface >> 8) & 0xFF);
                float tb = PAL.is_light ? 255.0f
                    : (float)(PAL.surface & 0xFF);
                cr = cr * (1.0f - t) + tr * t;
                cg = cg * (1.0f - t) + tg * t;
                cb = cb * (1.0f - t) + tb * t;
            }
            /* A soft white wash gives the glass the milky lift of the macOS
             * dock without increasing blur or hiding the page behind it. */
            {
                float ww = theme_style()->glass.white_wash;
                if (ww < 0.0f) ww = 0.0f;
                float wl = theme_style()->glass.fill_white * ww;
                if (wl > 0.001f) {
                    if (wl > 0.22f) wl = 0.22f;
                    cr = lerpf(cr, 255.0f, wl);
                    cg = lerpf(cg, 255.0f, wl);
                    cb = lerpf(cb, 255.0f, wl);
                }
            }
            /* Fine dither/noise breaks the smooth gradients and reads as the
             * frosted grain of the reference material. */
            {
                uint32_t hs = (uint32_t)x2 * 73856093u ^
                              (uint32_t)y2 * 19349663u ^
                              (uint32_t)s->x * 83492791u;
                float n = (float)(hs & 255u) / 255.0f - 0.5f;
                cr += n * 1.2f;
                cg += n * 1.2f;
                cb += n * 1.2f;
            }
            if (cr > 255.0f) cr = 255.0f;
            if (cg > 255.0f) cg = 255.0f;
            if (cb > 255.0f) cb = 255.0f;
            if (cr < 0.0f) cr = 0.0f;
            if (cg < 0.0f) cg = 0.0f;
            if (cb < 0.0f) cb = 0.0f;
            lum_sum += 0.299 * cr + 0.587 * cg + 0.114 * cb;
            lum_cnt++;

            float lit = gx * Lx + gy * Ly;
            if (lit < 0.0f) lit = 0.0f;

            if (d < 1.0f) {
                float a = theme_style()->glass.inner_shadow * (1.0f - d);
                if (a < 0.02f) a = 0.02f;
                cr = lerpf(cr, 0.0f, a);
                cg = lerpf(cg, 0.0f, a);
                cb = lerpf(cb, 0.0f, a);
            }
            float rim = 1.0f - fabsf(d - 1.55f) / 0.85f;
            if (rim > 0.0f) {
                float rl = theme_style()->glass.rim_light;
                if (rl <= 0.0f) rl = 0.35f;
                float ra = (active ? rl + 0.05f : rl) + 0.45f * lit;
                ra *= rim;
                cr = lerpf(cr, 255.0f, ra);
                cg = lerpf(cg, 255.0f, ra);
                cb = lerpf(cb, 255.0f, ra);
            }
            if (d > 2.4f && d < 3.4f && gy < 0.0f) {
                float a = 0.45f * (-gy) * (1.0f - (d - 2.4f));
                cr = lerpf(cr, 255.0f, a);
                cg = lerpf(cg, 255.0f, a);
                cb = lerpf(cb, 255.0f, a);
            }
            if (d > 2.4f && d < 5.4f && gy > 0.0f) {
                float a = 0.10f * gy * (1.0f - (d - 2.4f) / 3.0f);
                cr = lerpf(cr, 0.0f, a);
                cg = lerpf(cg, 0.0f, a);
                cb = lerpf(cb, 0.0f, a);
            }

            row[x2] = pack_a(255, (int)(cr + 0.5f), (int)(cg + 0.5f),
                             (int)(cb + 0.5f));
        }
    }

    /* box-downsample 2x, premultiplied, preserving soft alpha at the rim */
    for (int y = 0; y < h; ++y) {
        uint32_t *drow = s->buf + (size_t)y * (size_t)w;
        for (int x = 0; x < w; ++x) {
            int aa = 0;
            float sr = 0, sg = 0, sb = 0;
            for (int dy = 0; dy < 2; ++dy) {
                const uint32_t *r = tmp + (size_t)(y * 2 + dy) * (size_t)w2;
                for (int dx = 0; dx < 2; ++dx) {
                    uint32_t c = r[x * 2 + dx];
                    int a = (int)((c >> 24) & 0xFF);
                    aa += a;
                    sr += (float)((c >> 16) & 0xFF) * (float)a;
                    sg += (float)((c >> 8) & 0xFF) * (float)a;
                    sb += (float)(c & 0xFF) * (float)a;
                }
            }
            if (aa > 0) {
                sr /= (float)aa;
                sg /= (float)aa;
                sb /= (float)aa;
            }
            drow[x] = pack_a(aa / 4, (int)(sr + 0.5f), (int)(sg + 0.5f),
                             (int)(sb + 0.5f));
        }
    }
    s->mean_luma = lum_cnt > 0 ? (int)(lum_sum / (double)lum_cnt + 0.5) : 128;
    free(tmp);
    lv_obj_invalidate(s->canvas);
}

int backdrop_surface_luma(lv_obj_t *panel)
{
    for (GlassSurface *s = g_surfaces; s; s = s->next)
        if (s->panel == panel) return s->mean_luma;
    return 128;
}

int backdrop_luma_at(int x, int y, int w, int h, bool sharp)
{
    const uint32_t *src = sharp ? g_sharp : g_blur;
    if (!src || w <= 0 || h <= 0) return 128;
    long sum = 0;
    long n = 0;
    int x0 = x < 0 ? 0 : x;
    int y0 = y < 0 ? 0 : y;
    int x1 = x + w; if (x1 > BW) x1 = BW;
    int y1 = y + h; if (y1 > BH) y1 = BH;
    int step = 4;
    for (int yy = y0; yy < y1; yy += step) {
        for (int xx = x0; xx < x1; xx += step) {
            uint32_t c = src[(size_t)yy * BW + xx];
            sum += (long)(0.299 * ((c >> 16) & 0xFF) +
                          0.587 * ((c >> 8) & 0xFF) +
                          0.114 * (c & 0xFF));
            n++;
        }
    }
    return n > 0 ? (int)(sum / n) : 128;
}

/* ───────────────────────── build / refresh / API ───────────────────────── */

void backdrop_build(int w, int h)
{
    backdrop_invalidate_bakes();
    backdrop_destroy();
    if (w <= 0 || h <= 0) return;
    BW = w;
    BH = h;
    g_wall_img = NULL;

    const char *kp = getenv("TGD_WALLPAPER");
    g_kind = kp && *kp ? atoi(kp) : 0;
    const char *fp = getenv("TGD_WALLPAPER_FILE");
    g_file[0] = 0;
    if (fp && *fp) {
        snprintf(g_file, sizeof(g_file), "%s", fp);
        g_kind = -1;
    } else {
        /* Built-in artwork for the shipped colour themes.  Unknown/custom
         * themes keep the generated palette wallpaper. */
        const char *name = NULL;
        switch (theme_current_preset()) {
            case 0: name = "wallpapers/deep-space.png"; break;
            default: break;
        }
        if (name) {
            char *path = asset_path(name);
            if (path && file_exists(path)) {
                snprintf(g_file, sizeof(g_file), "%s", path);
                g_kind = -1;
            }
            free(path);
        }
    }

    g_sw = w / 4;
    g_sh = h / 4;
    if (g_sw < 8) g_sw = w;
    if (g_sh < 8) g_sh = h;

    g_blur = malloc((size_t)w * h * 4u);
    g_sharp = malloc((size_t)w * h * 4u);
    g_small = malloc((size_t)g_sw * g_sh * 4u);
    g_tmp = malloc((size_t)g_sw * g_sh * 4u);
    g_dst = malloc((size_t)g_sw * g_sh * 4u);
    g_hbuf = malloc((size_t)w * (size_t)g_sh * 4u);
    g_x0 = malloc(sizeof(int) * (size_t)w);
    g_x1 = malloc(sizeof(int) * (size_t)w);
    g_wx = malloc(sizeof(int) * (size_t)w);
    g_y0 = malloc(sizeof(int) * (size_t)h);
    g_y1 = malloc(sizeof(int) * (size_t)h);
    g_wy = malloc(sizeof(int) * (size_t)h);
    if (!g_blur || !g_sharp || !g_small || !g_tmp || !g_dst || !g_hbuf ||
        !g_x0 || !g_x1 || !g_wx || !g_y0 || !g_y1 || !g_wy) {
        backdrop_destroy();
        return;
    }
    for (int x = 0; x < w; ++x) {
        float fx = (float)x * (float)g_sw / (float)w;
        int x0 = (int)fx;
        int x1 = x0 + 1 < g_sw ? x0 + 1 : x0;
        g_x0[x] = x0;
        g_x1[x] = x1;
        int wx = (int)((fx - (float)x0) * 256.0f + 0.5f);
        g_wx[x] = wx > 255 ? 255 : wx;
    }
    for (int y = 0; y < h; ++y) {
        float fy = (float)y * (float)g_sh / (float)h;
        int y0 = (int)fy;
        int y1 = y0 + 1 < g_sh ? y0 + 1 : y0;
        g_y0[y] = y0;
        g_y1[y] = y1;
        int wy = (int)((fy - (float)y0) * 256.0f + 0.5f);
        g_wy[y] = wy > 255 ? 255 : wy;
    }

    struct timespec wg0, wg1;
    clock_gettime(CLOCK_MONOTONIC, &wg0);
    wallpaper_generate();
    clock_gettime(CLOCK_MONOTONIC, &wg1);
    fprintf(stderr, "[wallpaper] generate %.2f ms\n",
            (wg1.tv_sec - wg0.tv_sec) * 1000.0 +
            (wg1.tv_nsec - wg0.tv_nsec) / 1e6);
    wallpaper_blur_small();
    wallpaper_upsample();
    dump_blur();

    memset(&g_sharp_dsc, 0, sizeof(g_sharp_dsc));
    g_sharp_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    g_sharp_dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
    g_sharp_dsc.header.w = (uint32_t)w;
    g_sharp_dsc.header.h = (uint32_t)h;
    g_sharp_dsc.header.stride = (uint32_t)(w * 4);
    g_sharp_dsc.data = (const uint8_t *)g_sharp;
    g_sharp_dsc.data_size = (uint32_t)((size_t)w * h * 4u);

    memset(&g_blur_dsc, 0, sizeof(g_blur_dsc));
    g_blur_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    g_blur_dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
    g_blur_dsc.header.w = (uint32_t)w;
    g_blur_dsc.header.h = (uint32_t)h;
    g_blur_dsc.header.stride = (uint32_t)(w * 4);
    g_blur_dsc.data = (const uint8_t *)g_blur;
    g_blur_dsc.data_size = (uint32_t)((size_t)w * h * 4u);
}

void backdrop_destroy(void)
{
    free(g_blur);
    free(g_sharp);
    free(g_small);
    free(g_tmp);
    free(g_dst);
    free(g_hbuf);
    free(g_x0); free(g_x1); free(g_wx);
    free(g_y0); free(g_y1); free(g_wy);
    g_blur = NULL;
    g_sharp = NULL;
    g_small = NULL;
    g_tmp = NULL;
    g_dst = NULL;
    g_hbuf = NULL;
    g_x0 = g_x1 = g_y0 = g_y1 = NULL;
    g_wx = g_wy = NULL;
    g_wall_img = NULL;
    BW = BH = 0;
}

void backdrop_refresh(void)
{
    if (!g_blur || !g_small) return;
    struct timespec t0, t1, a, b, c;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    wallpaper_generate();
    clock_gettime(CLOCK_MONOTONIC, &a);
    wallpaper_blur_small();
    clock_gettime(CLOCK_MONOTONIC, &b);
    wallpaper_upsample();
    clock_gettime(CLOCK_MONOTONIC, &c);
    dump_blur();

    if (g_ui_refresh_cb) {
        g_wall_img = NULL;
        g_ui_refresh_cb();
    } else {
        if (g_wall_img) lv_obj_invalidate(g_wall_img);
        for (GlassSurface *s = g_surfaces; s; s = s->next) bake_surface(s);
    }

    clock_gettime(CLOCK_MONOTONIC, &t1);
    double ms = (t1.tv_sec - t0.tv_sec) * 1000.0 +
                (t1.tv_nsec - t0.tv_nsec) / 1e6;
    double gm = (a.tv_sec - t0.tv_sec) * 1000.0 + (a.tv_nsec - t0.tv_nsec) / 1e6;
    double bm = (b.tv_sec - a.tv_sec) * 1000.0 + (b.tv_nsec - a.tv_nsec) / 1e6;
    double um = (c.tv_sec - b.tv_sec) * 1000.0 + (c.tv_nsec - b.tv_nsec) / 1e6;
    fprintf(stderr,
            "[tgd] wallpaper %d refresh: %.1f ms (gen %.1f, blur %.1f, up %.1f, bake %.1f), %d surfaces\n",
            g_kind, ms, gm, bm, um, ms - gm - bm - um, g_surface_count);
}

void backdrop_set_wallpaper(int kind)
{
    g_kind = kind;
    g_file[0] = 0;
    backdrop_refresh();
}

void backdrop_set_wallpaper_file(const char *path)
{
    if (!path || !*path) return;
    snprintf(g_file, sizeof(g_file), "%s", path);
    g_kind = -1;
    backdrop_refresh();
}

void backdrop_next_wallpaper(void)
{
    int next = (g_kind == 0) ? 3 : (g_kind == 3) ? 2 : (g_kind == 2) ? 1 : 0;
    backdrop_set_wallpaper(next);
}

int backdrop_wallpaper_kind(void) { return g_kind; }

void backdrop_draw(lv_obj_t *root)
{
    if (!g_sharp) return;
    lv_obj_t *img = lv_image_create(root);
    lv_image_set_src(img, &g_sharp_dsc);
    lv_obj_set_pos(img, 0, 0);
    lv_obj_set_size(img, BW, BH);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_SCROLLABLE);
    g_wall_img = img;
}

/* ───────────────────────── glass object creation ───────────────────────── */

static GlassSurface *create_surface(lv_obj_t *p, int x, int y, int w, int h,
                                    int radius, int kind, int tint,
                                    bool liquid, bool active)
{
    if (!p || w <= 0 || h <= 0) return NULL;
    /* Keep the bake inside the backdrop even if the widget was placed before
     * the layout settled.  Out-of-range rects used to clamp every sample to
     * the last backdrop pixel, which baked a flat grey card. */
    if (BW > 0 && BH > 0) {
        int max_x = BW - w; if (max_x < 0) max_x = 0;
        int max_y = BH - h; if (max_y < 0) max_y = 0;
        if (x < 0) x = 0;
        if (y < 0) y = 0;
        if (x > max_x) x = max_x;
        if (y > max_y) y = max_y;
    }
    GlassSurface *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->panel = p;
    s->x = x; s->y = y; s->w = w; s->h = h;
    s->radius = radius;
    s->kind = kind;
    s->tint = tint;
    s->liquid = liquid;
    s->active = active;
    s->buf = malloc((size_t)w * (size_t)h * 4u);
    if (!s->buf) { free(s); return NULL; }
    /* Opaque safety fill: if the backdrop is unavailable or a bake is skipped
     * the card must never be left transparent/garbage, otherwise the previous
     * page (or uninitialised heap) shows through the glass. */
    {
        uint32_t base = PAL.surface & 0x00FFFFFFu;
        uint32_t fill = 0xFF000000u | base;
        size_t n = (size_t)w * (size_t)h;
        for (size_t i = 0; i < n; i++) s->buf[i] = fill;
    }
    memset(&s->dsc, 0, sizeof(s->dsc));
    s->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s->dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
    s->dsc.header.w = (uint32_t)w;
    s->dsc.header.h = (uint32_t)h;
    s->dsc.header.stride = (uint32_t)(w * 4);
    s->dsc.data = (const uint8_t *)s->buf;
    s->dsc.data_size = (uint32_t)((size_t)w * (size_t)h * 4u);
    s->canvas = lv_image_create(p);
    lv_image_set_src(s->canvas, &s->dsc);
    lv_obj_set_pos(s->canvas, 0, 0);
    lv_obj_set_size(s->canvas, w, h);
    lv_obj_set_style_bg_opa(s->canvas, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s->canvas, 0, 0);
    lv_obj_set_style_outline_width(s->canvas, 0, 0);
    lv_obj_set_style_shadow_width(s->canvas, 0, 0);
    lv_obj_set_style_pad_all(s->canvas, 0, 0);
    lv_obj_set_style_radius(s->canvas, s->radius, 0);
    lv_obj_clear_flag(s->canvas, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(s->canvas, LV_OBJ_FLAG_SCROLLABLE);
    /* Every glass surface floats: a wider, softer shadow with a little more
     * downward offset reads as depth above the page instead of a painted
     * rectangle. */
    if (liquid) {
        lv_obj_set_style_shadow_width(p, (int)(BH * 0.0300f), 0);
        lv_obj_set_style_shadow_offset_y(p, (int)(BH * 0.0090f), 0);
        lv_obj_set_style_shadow_color(p, lv_color_hex(0xFF000000), 0);
        lv_obj_set_style_shadow_opa(p, 95, 0);
        lv_obj_set_style_shadow_spread(p, (int)(BH * 0.0020f), 0);
    } else {
        lv_obj_set_style_shadow_width(p, (int)(BH * 0.0500f), 0);
        lv_obj_set_style_shadow_offset_y(p, (int)(BH * 0.0140f), 0);
        lv_obj_set_style_shadow_color(p, lv_color_hex(0xFF000000), 0);
        lv_obj_set_style_shadow_opa(p, 115, 0);
        lv_obj_set_style_shadow_spread(p, (int)(BH * 0.0030f), 0);
    }
    surface_register(s);
    lv_obj_add_event_cb(p, surface_delete_cb, LV_EVENT_DELETE, s);
    BakeEntry *hit = bake_lookup(s);
    if (hit && hit->bytes == (size_t)s->w * (size_t)s->h * 4u) {
        memcpy(s->buf, hit->buf, hit->bytes);
    } else if (g_blur) {
        bake_surface(s);
        bake_store(s);
    } else {
        /* No backdrop yet: the opaque fill above keeps the card solid.  Do
         * not cache this placeholder, or every same-sized card would inherit
         * the flat colour. */
        static bool logged;
        if (!logged) {
            logged = true;
            fprintf(stderr, "[glass] backdrop unavailable; using solid fallback\n");
        }
    }
    return s;
}

lv_obj_t *backdrop_glass(lv_obj_t *parent, int x, int y, int w, int h,
                         int radius, int tint_opa, int kind)
{
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_remove_style_all(p);
    lv_obj_set_pos(p, x, y);
    lv_obj_set_size(p, w, h);
    lv_obj_set_style_radius(p, radius, 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    {
        /* Cards are often created before the parent grid has been laid out;
         * sampling with stale (0,0) coords painted a different part of the
         * wallpaper inside each card.  Resolve layout first and account for
         * the parent's scroll offset. */
        lv_obj_update_layout(parent);
        lv_area_t pa;
        lv_obj_get_coords(parent, &pa);
        int ox = pa.x1 - lv_obj_get_scroll_x(parent);
        int oy = pa.y1 - lv_obj_get_scroll_y(parent);
        create_surface(p, x + ox, y + oy, w, h, radius, kind,
                       tint_opa, false, false);
    }
    return p;
}

lv_obj_t *backdrop_liquid(lv_obj_t *parent, int x, int y, int w, int h,
                          int radius, bool active)
{
    if (radius <= 0) radius = h / 2;
    if (active) {
        lv_obj_t *glow = lv_obj_create(parent);
        lv_obj_remove_style_all(glow);
        lv_obj_set_pos(glow, x, y);
        lv_obj_set_size(glow, w, h);
        lv_obj_set_style_radius(glow, radius, 0);
        lv_obj_set_style_bg_opa(glow, LV_OPA_TRANSP, 0);
        lv_obj_clear_flag(glow, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_clear_flag(glow, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_shadow_width(glow, (int)(BH * 0.0210f), 0);
        lv_obj_set_style_shadow_offset_y(glow, 0, 0);
        lv_obj_set_style_shadow_color(glow, lv_color_hex(0xFF4F8FFF), 0);
        lv_obj_set_style_shadow_opa(glow, 140, 0);
        lv_obj_set_style_shadow_spread(glow, 3, 0);
    }
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_remove_style_all(p);
    lv_obj_set_pos(p, x, y);
    lv_obj_set_size(p, w, h);
    lv_obj_set_style_radius(p, radius, 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    {
        lv_obj_update_layout(parent);
        lv_area_t pa;
        lv_obj_get_coords(parent, &pa);
        int ox = pa.x1 - lv_obj_get_scroll_x(parent);
        int oy = pa.y1 - lv_obj_get_scroll_y(parent);
        create_surface(p, x + ox, y + oy, w, h, radius, GLASS_PILL,
                       0, true, active);
    }
    if (active) {
        lv_obj_t *edge = lv_obj_create(p);
        lv_obj_remove_style_all(edge);
        lv_obj_set_pos(edge, 0, 0);
        lv_obj_set_size(edge, w, h);
        lv_obj_set_style_radius(edge, radius, 0);
        lv_obj_set_style_bg_opa(edge, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(edge, 2, 0);
        lv_obj_set_style_border_color(edge, lv_color_hex(0xFF4FA8FF), 0);
        lv_obj_set_style_border_opa(edge, 255, 0);
        lv_obj_remove_flag(edge, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    }
    return p;
}

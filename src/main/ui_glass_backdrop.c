// SPDX-License-Identifier: GPL-3.0-or-later
#include <unistd.h>
/*
 * Dynamic frosted-glass backdrop.
 *
 * The wallpaper is generated at 1/8 resolution, blurred and upscaled with
 * integer bilinear maps into a full-size ARGB buffer. Every glass surface is
 * registered with its rect and bake parameters; a wallpaper change re-bakes
 * each registered surface in place from the current blurred backdrop.
 *
 * Glass recipe (macOS Dock language): sample the heavily blurred backdrop,
 * boost saturation, keep the body dark and nearly milk-free with a slight
 * vertical falloff, then paint a very subtle dark outer edge, a 1px specular
 * rim that is bright on the top and sides and darker at the bottom, and a
 * short soft refraction band under the top rim. No drop shadows.
 */
#include "ui_glass_backdrop.h"
#include "glass_backend.h"
#include "glass_gpu.h"
#include "../present/present_glass.h"
#include "theme.h"
#include "backend.h"
#include "ui.h"
extern int ui_overview_slide_band_dx(int y, int h);
#include "util.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <png.h>

static int BW, BH;
static uint32_t *g_blur;   /* full-res blurred (glass) */
static uint32_t *g_snap_px; /* frozen frame for modal glass (half-res) */
static int g_snap_w, g_snap_h;
static bool g_snap_active;
static bool g_snap_use_page;
static bool g_modal_use_page;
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
    g_snap_use_page = false;
    present_clear_page();
}

/* Select whether the next modal glass samples the captured page (content
 * pages) or just the wallpaper (home/overview). */
void backdrop_modal_page_texture(bool use_page)
{
    g_snap_use_page = use_page;
    g_modal_use_page = use_page;
}

/* Capture the current screen at half resolution.  Unlike the old one-shot
 * helper this always replaces the previous frame; the live GPU path needs a
 * fresh backdrop for every refresh tick. */
static void snapshot_capture_full(void)
{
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
            /* The app surface is transparent, so the snapshot has no
             * wallpaper: transparent pixels would bake to black and make
             * modal glass a dark slab.  Composite the snapshot over the
             * blurred wallpaper (premultiplied) so the frozen page reads as
             * real frosted glass. */
            uint32_t sr = ((a >> 16 & 0xFF) + (b >> 16 & 0xFF) +
                           (c >> 16 & 0xFF) + (d >> 16 & 0xFF)) / 4;
            uint32_t sg = ((a >> 8 & 0xFF) + (b >> 8 & 0xFF) +
                           (c >> 8 & 0xFF) + (d >> 8 & 0xFF)) / 4;
            uint32_t sb = ((a & 0xFF) + (b & 0xFF) +
                           (c & 0xFF) + (d & 0xFF)) / 4;
            uint32_t sa = ((a >> 24) + (b >> 24) +
                           (c >> 24) + (d >> 24)) / 4;
            uint32_t wr = 32, wg = 40, wb = 60;
            if (g_blur && BW > 0 && BH > 0) {
                int wx = x * 2, wy = y * 2;
                if (wx >= BW) wx = BW - 1;
                if (wy >= BH) wy = BH - 1;
                uint32_t w = g_blur[(size_t)wy * BW + wx];
                wr = (w >> 16) & 0xFF; wg = (w >> 8) & 0xFF; wb = w & 0xFF;
            }
            uint32_t ia = 255u - sa;
            uint32_t r = sr + (wr * ia) / 255u;
            uint32_t g = sg + (wg * ia) / 255u;
            uint32_t bl = sb + (wb * ia) / 255u;
            if (r > 255) r = 255;
            if (g > 255) g = 255;
            if (bl > 255) bl = 255;
            out[x] = 0xFF000000u | (r << 16) | (g << 8) | bl;
        }
    }
    lv_draw_buf_destroy(db);
    uint32_t *tmp = malloc((size_t)dw * (size_t)dh * 4u);
    if (tmp) {
        /* Frost the frozen page enough that text underneath becomes soft
         * colour, not a legible ghost copy inside the dialog material.  The
         * texture is half resolution, so a radius of ~24 here is a ~48 px
         * blur at panel resolution: heavy iOS Control Centre frost where
         * icons read as soft colour blobs and nothing is legible. */
        blur_h(tmp, px, dw, dh, 5);
        blur_v(px, tmp, dw, dh, 5);
        blur_h(tmp, px, dw, dh, 8);
        blur_v(px, tmp, dw, dh, 8);
        blur_h(tmp, px, dw, dh, 12);
        blur_v(px, tmp, dw, dh, 12);
        blur_h(tmp, px, dw, dh, 16);
        blur_v(px, tmp, dw, dh, 16);
        blur_h(tmp, px, dw, dh, 24);
        blur_v(px, tmp, dw, dh, 24);
        free(tmp);
        /* Dialogs sit over a dimmed backdrop: without this the page text
         * behind the sheet competes with the dialog text. */
        for (size_t i = 0; i < (size_t)dw * (size_t)dh; ++i) {
            uint32_t p = px[i];
            uint32_t r = (p >> 16) & 0xFF, g = (p >> 8) & 0xFF, b = p & 0xFF;
            r = r * 68u / 100u;
            g = g * 68u / 100u;
            b = b * 68u / 100u;
            px[i] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    }
    free(g_snap_px);
    g_snap_px = px;
    g_snap_w = dw;
    g_snap_h = dh;
    g_snap_active = true;

}

void ui_glass_snapshot_begin(void)
{
    if (!g_snap_active) snapshot_capture_full();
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

/* Baked panels (cards, modals, control centre, page frames) must never sample
 * the live page snapshot: it contains page text and would leave ghost copies
 * inside the frozen material.  In GPU mode they always read the wallpaper,
 * exactly like the original baked path. */


static void sample_blur_bilinear(float fx, float fy, float *r, float *g,
                                 float *b);

static uint32_t *g_sharp;  /* full-res sharp (root background) */
static uint32_t *g_small, *g_tmp, *g_dst, *g_hbuf;
static int g_sw, g_sh;
static int *g_x0, *g_x1, *g_y0, *g_y1;
static int *g_wx, *g_wy;
static int g_kind = 0;
static char g_file[1024];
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
    bool live;
    bool gpu;
    bool modal;
    bool use_page;
    bool from_wallpaper;
    bool snap_was_hidden;
    int mean_luma;
    lv_image_dsc_t dsc;
    GlassSurface *next;
};
static GlassSurface *g_surfaces;
static int g_surface_count;
static bool g_live_mode;
static bool g_gpu_ok = true;
static bool g_gpu_live;
static bool g_built_compositor_wallpaper;
static bool g_presenter_glass;
static bool g_presenter_checked;
static bool g_modal_build;
static bool g_gpu_logged;
static bool g_live_backdrop_next;
static bool g_live_refreshing;
static bool g_live_pending;
static bool g_live_dirty;
static int64_t g_live_due_ms;
static lv_timer_t *g_live_timer;
static void bake_surface(GlassSurface *s);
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

/* Glass material colour is fixed and neutral: switching the UI theme must
 * not repaint the glass itself (theme still controls text, accents and
 * non-glass surfaces). */
#define GLASS_TINT_COLOR 0x1A1E2Bu
#define GLASS_TINT_AMT_BAR 0.05f
#define GLASS_TINT_AMT_DEFAULT 0.08f

/* Neutral frosted slab lift.  The Dock body is a cool grey-blue that sits
 * slightly *lighter* than the wallpaper behind it; tinting toward the dark
 * theme surface made the chrome read as black cut-outs. */
static void slab_material(int kind, bool liquid, float *amt, uint32_t *color)
{
    (void)liquid;
    float a;
    if (g_modal_build && kind == GLASS_PANEL) {
        /* Dialog sheet: iOS Control Centre milky body over the frosted page. */
        *amt = 0.42f;
        *color = 0xE4E9F1u;
        return;
    }
    if (g_modal_build) {
        /* Dialog rows: the body the row style paints over this bake is a
         * milky 72/255; the baked slab itself stays light so both layers
         * together are milky but still let the frost show through. */
        *amt = 0.48f;
        *color = 0xE6EBF2u;
        return;
    }
    if (kind == GLASS_BAR) a = 0.085f;
    else if (kind == GLASS_PANEL) a = 0.080f;
    else if (kind == GLASS_CARD) a = 0.120f;
    else a = 0.075f;
    *amt = a;
    *color = 0xB4BAC4u;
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
    int radius = gs->blur_px > 0 ? (int)(gs->blur_px / 4.0f) : (int)((float)BH / 135.0f / 4.0f);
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
    if (!g_x0 || !g_y0) return;
    /* Temporary horizontal pass buffer: do not keep it resident for the
     * whole session. */
    uint32_t *hbuf = (uint32_t *)malloc((size_t)BW * (size_t)g_sh * 4u);
    if (!hbuf) return;
    int sw = g_sw;
    for (int y = 0; y < g_sh; ++y) {
        const uint32_t *srcrow = g_small + (size_t)y * sw;
        uint32_t *dstrow = hbuf + (size_t)y * BW;
        for (int x = 0; x < BW; ++x)
            dstrow[x] = lerp8(srcrow[g_x0[x]], srcrow[g_x1[x]], g_wx[x]);
    }
    for (int y = 0; y < BH; ++y) {
        const uint32_t *r0 = hbuf + (size_t)g_y0[y] * BW;
        const uint32_t *r1 = hbuf + (size_t)g_y1[y] * BW;
        int wy = g_wy[y];
        uint32_t *out = g_blur + (size_t)y * BW;
        for (int x = 0; x < BW; ++x)
            out[x] = lerp8(r0[x], r1[x], wy);
    }
    free(hbuf);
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
    bool from_wallpaper;  /* source provenance must be part of the key */
    bool modal;          /* dialog bake: milky body + heavy frost */
    bool light;          /* palette that the recipe used */
    uint32_t surface;    /* surface/accent tint baked into the buffer */
    uint32_t accent;
    uint32_t gen;
    size_t bytes;
    uint32_t *buf;
} BakeEntry;
static BakeEntry g_bake[BAKE_CACHE_MAX];
static uint32_t g_bake_gen;

void backdrop_invalidate_bakes(void)
{
    g_bake_gen++;
    for (int i = 0; i < BAKE_CACHE_MAX; i++) {
        if (g_bake[i].buf && g_bake[i].gen != g_bake_gen) {
            free(g_bake[i].buf);
            g_bake[i].buf = NULL;
            g_bake[i].bytes = 0;
        }
    }
}

void backdrop_set_live_mode(bool on) { g_live_mode = on; }
void backdrop_set_gpu_ok(bool on) { g_gpu_ok = on; }
void backdrop_debug_wallpaper(void)
{
    if (!g_wall_img || !lv_obj_is_valid(g_wall_img)) return;
    lv_area_t a;
    lv_obj_get_coords(g_wall_img, &a);
    lv_obj_t *p = lv_obj_get_parent(g_wall_img);
    fprintf(stderr, "[wall] x=%d y=%d parent=%p parent_scroll=%d\n",
            a.x1, a.y1, (void *)p,
            p ? (int)lv_obj_get_scroll_y(p) : -999);
}

void backdrop_set_live_backdrop(bool on) { g_live_backdrop_next = on; }

void backdrop_rebake_all(void)
{
    if (ui_flat_mode()) return;
    if (g_gpu_live) {
        g_live_dirty = true;
        backdrop_live_invalidate();
        return;
    }
    for (GlassSurface *s = g_surfaces; s; s = s->next) {
        if (!s->buf) continue;
        if (g_blur && s->live) bake_surface(s);
        if (s->canvas && lv_obj_is_valid(s->canvas)) {
            lv_obj_invalidate(s->canvas);
        }
        if (s->panel && lv_obj_is_valid(s->panel)) lv_obj_invalidate(s->panel);
    }
}

/* ── live GPU glass ────────────────────────────────────────────────────────
 * One shared backdrop (the screen with every glass material hidden) feeds a
 * single GLES2 pass for every registered rectangle.  The material lives in an
 * lv_image under the widget's children, so labels/icons are still rendered by
 * LVGL on top and never pass through the shader. */
static bool live_backend_enable(void)
{
    if (g_gpu_live) return true;
    if (glass_backend_active() != GLASS_BACKEND_GPU_LIQUID) return false;
    if (!glass_gpu_init()) {
        if (!g_gpu_logged) {
            g_gpu_logged = true;
            fprintf(stderr, "[glass] GPU glass unavailable; keeping baked\n");
        }
        return false;
    }
    g_gpu_live = true;
    fprintf(stderr, "[glass] live GPU liquid glass enabled\n");
    return true;
}

static int job_area_cmp(const void *a, const void *b)
{
    const GlassGpuJob *ja = a;
    const GlassGpuJob *jb = b;
    long aa = (long)ja->w * ja->h;
    long bb = (long)jb->w * jb->h;
    if (aa < bb) return 1;
    if (aa > bb) return -1;
    return 0;
}

static bool area_intersect(lv_area_t *r, const lv_area_t *o)
{
    int32_t x1 = r->x1 > o->x1 ? r->x1 : o->x1;
    int32_t y1 = r->y1 > o->y1 ? r->y1 : o->y1;
    int32_t x2 = r->x2 < o->x2 ? r->x2 : o->x2;
    int32_t y2 = r->y2 < o->y2 ? r->y2 : o->y2;
    if (x1 > x2 || y1 > y2) return false;
    r->x1 = x1;
    r->y1 = y1;
    r->x2 = x2;
    r->y2 = y2;
    return true;
}

/* A surface that leaves its scroll/clip container keeps the last material it
 * had.  Rendering it anyway would paint a stale glass crop at the clipped
 * position (the ghost row seen after scrolling the category strip). */
static bool surface_fully_in_clip(const GlassSurface *s, const lv_area_t *rect)
{
    if (s == NULL || s->panel == NULL || rect == NULL) return false;
    lv_area_t vis = *rect;
    lv_obj_t *p = lv_obj_get_parent(s->panel);
    while (p != NULL) {
        if (!lv_obj_has_flag(p, LV_OBJ_FLAG_OVERFLOW_VISIBLE)) {
            lv_area_t pa;
            lv_obj_get_coords(p, &pa);
            if (!area_intersect(&vis, &pa)) return false;
        }
        p = lv_obj_get_parent(p);
    }
    return vis.x1 == rect->x1 && vis.y1 == rect->y1 &&
           vis.x2 == rect->x2 && vis.y2 == rect->y2;
}

static bool surface_visible(GlassSurface *s)
{
    lv_obj_t *o = s->panel;
    while (o) {
        if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return false;
        o = lv_obj_get_parent(o);
    }
    return true;
}

/* A panel created under a temporary draw scale can settle at a different
 * size.  Resize its GPU buffer instead of demoting it to the baked material
 * (baking is reserved for a compositor without the transparency protocol). */
static void surface_resize(GlassSurface *s, int w, int h)
{
    if (!s || w <= 0 || h <= 0 || (w == s->w && h == s->h)) return;
    uint32_t *nbuf = realloc(s->buf, (size_t)w * (size_t)h * 4u);
    if (!nbuf) return;
    s->buf = nbuf;
    s->w = w;
    s->h = h;
    s->dsc.header.w = (uint32_t)w;
    s->dsc.header.h = (uint32_t)h;
    s->dsc.header.stride = (uint32_t)(w * 4);
    s->dsc.data = (const uint8_t *)nbuf;
    s->dsc.data_size = (uint32_t)((size_t)w * (size_t)h * 4u);
    if (s->canvas && lv_obj_is_valid(s->canvas)) {
        lv_obj_set_size(s->canvas, w, h);
        lv_image_set_src(s->canvas, &s->dsc);
    }
}

void backdrop_set_modal_build(bool on)
{
    g_modal_build = on;
}


static bool presenter_glass_active(void)
{
    if (!g_presenter_checked) {
        g_presenter_checked = true;
        /* Presenter-side glass needs a text layer that is fully cleared every
         * frame.  LVGL's partial redraw leaves glyph ghosts in transparent
         * panels, so keep it opt-in until the overlay path is reworked. */
        const char *e = getenv("TAIJI_PRESENTER_GLASS");
        g_presenter_glass = !(e && *e == '0') && present_glass_available();
        if (g_presenter_glass)
            fprintf(stderr, "[glass] presenter-side compositing enabled\n");
    }
    return g_presenter_glass;
}

bool backdrop_presenter_glass_active(void)
{
    if (ui_flat_mode()) return false;
    return presenter_glass_active();
}

void backdrop_push_glass(void)
{
    if (ui_flat_mode()) return;
    if (!presenter_glass_active()) return;
    /* The glass shader does its own blur/refraction on the GPU from the
     * sharp wallpaper (mip chain generated on the GPU), so hand it the
     * unblurred backdrop.  The CPU-blurred copy is only the baked fallback. */
    const uint32_t *wall_src = g_sharp ? g_sharp : g_blur;
    if (wall_src && BW > 0 && BH > 0)
        present_set_wallpaper(wall_src, BW, BH);

    PresentGlass q[256];
    int n = 0;
    for (GlassSurface *s = g_surfaces; s && n < 256; s = s->next) {
        if (!s->gpu || !s->panel || !lv_obj_is_valid(s->panel)) continue;
        if (!surface_visible(s)) continue;
        if (!s->canvas || !lv_obj_is_valid(s->canvas) ||
            !lv_obj_has_flag(s->canvas, LV_OBJ_FLAG_HIDDEN)) continue;
        lv_area_t a;
        lv_obj_get_coords(s->panel, &a);
        lv_area_t vis = a;
        lv_obj_t *p = lv_obj_get_parent(s->panel);
        while (p) {
            if (!lv_obj_has_flag(p, LV_OBJ_FLAG_OVERFLOW_VISIBLE)) {
                lv_area_t pa;
                lv_obj_get_coords(p, &pa);
                if (!area_intersect(&vis, &pa)) {
                    vis.x2 = vis.x1 - 1;
                    break;
                }
            }
            p = lv_obj_get_parent(p);
        }
        if (vis.x2 < vis.x1 || vis.y2 < vis.y1) continue;
        if (a.x2 <= a.x1 || a.y2 <= a.y1) continue;

        PresentGlass *g = &q[n++];
        g->x = a.x1;
        g->y = a.y1;
        g->w = a.x2 - a.x1 + 1;
        g->h = a.y2 - a.y1 + 1;
        g->radius = s->radius;
        g->cx1 = vis.x1; g->cy1 = vis.y1;
        g->cx2 = vis.x2; g->cy2 = vis.y2;
        g->tint = GLASS_TINT_COLOR;
        g->tint_amt = s->kind == GLASS_BAR ? GLASS_TINT_AMT_BAR
                                           : GLASS_TINT_AMT_DEFAULT;
        if (s->modal) {
            /* Dialog glass is body-less: just blur + rim. */
            g->tint_amt = 0.0f;
        }

        g->alpha = s->modal ? 1.0f : (s->active ? 0.95f : 0.92f);
        g->active = s->active ? 1 : 0;
        g->modal = s->modal ? 1 : 0;
        g->use_page = s->use_page ? 1 : 0;
        g->kind = s->kind;
        g->liquid = s->liquid ? 1 : 0;
        g->card = s->kind == GLASS_CARD ? 1 : 0;
        g->blur_boost = theme_style()->glass.blur_boost;
        int sdx = ui_overview_slide_band_dx(g->y, g->h);
        if (sdx != 0) {
            g->x += sdx;
            g->cx1 += sdx;
            g->cx2 += sdx;
        }
    }
    /* g_surfaces is prepended (LIFO), so this array is in reverse creation
     * order.  Glass must paint in creation order: the sidebar panel first,
     * then its buttons, cards over the page frame, icon tiles over cards.
     * Without this reversal the panel painted over its own buttons and every
     * child surface looked like a faint outline. */
    for (int i = 0, j = n - 1; i < j; i++, j--) {
        PresentGlass t = q[i];
        q[i] = q[j];
        q[j] = t;
    }
    if (getenv("TAIJI_GLASS_DEBUG") && n > 0) {
        int modal = 0;
        for (int i = 0; i < n; i++) if (q[i].modal) modal++;
        static int last_n = -1, last_modal = -1;
        if (n != last_n || modal != last_modal) {
            last_n = n;
            last_modal = modal;
            fprintf(stderr, "[glass] presenter quads=%d modal=%d\n", n, modal);
        }
    }
    present_set_glass(q, n);
}

static void backdrop_live_refresh(void)
{
    if (!g_gpu_live || g_live_refreshing || g_surface_count <= 0) return;
    if (presenter_glass_active()) {
        /* Presenter-side glass renders every visible surface directly from
         * the wallpaper each frame; no GPU bake targets are needed. */
        g_live_dirty = false;
        g_live_pending = false;
        return;
    }
    g_live_refreshing = true;

    bool need_snapshot = false;
    for (GlassSurface *s = g_surfaces; s; s = s->next) {
        if (s->gpu && !s->from_wallpaper) {
            need_snapshot = true;
            break;
        }
    }

    lv_obj_t *restore[512];
    int restore_n = 0;
    if (need_snapshot) {
        for (GlassSurface *s = g_surfaces; s; s = s->next) {
            /* Wallpaper-sourced chrome is not read from this snapshot, so it
             * stays visible while the live-page source is captured. */
            if (!s->gpu || s->from_wallpaper || !s->canvas ||
                !lv_obj_is_valid(s->canvas)) {
                s->snap_was_hidden = true;
                continue;
            }
            s->snap_was_hidden = lv_obj_has_flag(s->canvas, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(s->canvas, LV_OBJ_FLAG_HIDDEN);
            /* Chrome glass (sidebar buttons, search, bars, chips) carries its
             * labels inside the same panel.  Hide that foreground for the
             * snapshot so the material does not sample its own text; the labels
             * are drawn crisp by LVGL afterwards. */
            bool chrome = s->liquid || s->kind == GLASS_PILL ||
                          s->kind == GLASS_PILL_BAR || s->kind == GLASS_BAR;
            if (!chrome || !s->panel || !lv_obj_is_valid(s->panel)) continue;
            uint32_t nch = lv_obj_get_child_count(s->panel);
            for (uint32_t i = 0; i < nch && restore_n < 512; i++) {
                lv_obj_t *ch = lv_obj_get_child(s->panel, (int32_t)i);
                if (!ch || ch == s->canvas) continue;
                if (lv_obj_has_flag(ch, LV_OBJ_FLAG_HIDDEN)) continue;
                lv_obj_add_flag(ch, LV_OBJ_FLAG_HIDDEN);
                restore[restore_n++] = ch;
            }
        }
        snapshot_capture_full();
        for (int i = 0; i < restore_n; i++)
            if (lv_obj_is_valid(restore[i]))
                lv_obj_remove_flag(restore[i], LV_OBJ_FLAG_HIDDEN);
        for (GlassSurface *s = g_surfaces; s; s = s->next) {
            if (!s->canvas || !lv_obj_is_valid(s->canvas)) continue;
            if (!s->snap_was_hidden)
                lv_obj_remove_flag(s->canvas, LV_OBJ_FLAG_HIDDEN);
        }
        /* The snapshot pass temporarily hid chrome; repaint the restored
         * widgets immediately so they never appear missing for a frame. */
        for (int i = 0; i < restore_n; i++)
            if (lv_obj_is_valid(restore[i]))
                lv_obj_invalidate(restore[i]);
        if (lv_obj_t *scr = lv_screen_active()) lv_obj_invalidate(scr);
    }

    if (!g_snap_active && !g_blur) {
        g_live_refreshing = false;
        return;
    }

    int out_w = BW > 0 ? BW : g_snap_w * 2;
    int out_h = BH > 0 ? BH : g_snap_h * 2;
    int n = 0;
    for (GlassSurface *s = g_surfaces; s; s = s->next) {
        if (!s->buf || !s->panel || !s->gpu ||
            !lv_obj_is_valid(s->panel) || !surface_visible(s)) continue;
        if (s->canvas && lv_obj_is_valid(s->canvas) &&
            lv_obj_has_flag(s->canvas, LV_OBJ_FLAG_HIDDEN)) continue;
        n++;
    }
    if (n == 0) {
        g_live_refreshing = false;
        return;
    }
    GlassGpuJob *jobs = calloc((size_t)n, sizeof(*jobs));
    GlassGpuJob *wjobs = calloc((size_t)n, sizeof(*wjobs));
    if (!jobs || !wjobs) {
        free(jobs);
        free(wjobs);
        g_live_refreshing = false;
        return;
    }

    int count = 0;
    int wcount = 0;
    for (GlassSurface *s = g_surfaces; s; s = s->next) {
        if (!s->buf || !s->panel || !s->gpu ||
            !lv_obj_is_valid(s->panel) || !surface_visible(s)) continue;
        if (s->canvas && lv_obj_is_valid(s->canvas) &&
            lv_obj_has_flag(s->canvas, LV_OBJ_FLAG_HIDDEN)) continue;
        lv_area_t a;
        lv_obj_get_coords(s->panel, &a);
        s->x = a.x1;
        s->y = a.y1;
        if (a.x2 - a.x1 + 1 != s->w || a.y2 - a.y1 + 1 != s->h) {
            surface_resize(s, a.x2 - a.x1 + 1, a.y2 - a.y1 + 1);
            if (a.x2 - a.x1 + 1 != s->w || a.y2 - a.y1 + 1 != s->h)
                continue;
        }
        /* Never demote a surface to the CPU bake just because its clip
         * container cuts it.  The bake stores the wallpaper crop relative to
         * the card, so as soon as the card scrolls, that crop travels with it
         * and the background looks like it is scrolling too.  Render the
         * full card rect in screen space and let LVGL clip the canvas. */
        (void)surface_fully_in_clip;
        if (s->x + s->w <= 0 || s->y + s->h <= 0 ||
            s->x >= out_w || s->y >= out_h)
            continue;
        GlassGpuJob *j = s->from_wallpaper ? &wjobs[wcount++] : &jobs[count++];
        j->x = s->x;
        j->y = s->y;
        j->w = s->w;
        j->h = s->h;
        j->radius = s->radius;
        j->kind = s->kind;
        j->tint = s->tint;
        /* Carry the same neutral slab lift into the GPU path.  Without this
         * the GPU chrome used slab_amt=0 while the baked fallback used the
         * Dock-style lift, so live glass read darker and more saturated. */
        slab_material(s->kind, s->liquid, &j->slab_amt, &j->slab_color);
        /* Cool slab body, matching the presenter's fixed neutral glass tint;
         * theme changes never recolor the glass. */
        j->tint_color = GLASS_TINT_COLOR;
        j->liquid = s->liquid;
        j->active = s->active;
        j->is_bar = s->kind == GLASS_BAR;
        j->card = s->kind == GLASS_CARD;
        j->dst = s->buf;
    }

    bool ok = false;
    if (wcount > 0 && g_blur && BW > 0 && BH > 0) {
        if (wcount > 1)
            qsort(wjobs, (size_t)wcount, sizeof(*wjobs), job_area_cmp);
        ok |= glass_gpu_render(g_blur, BW, BH, out_w, out_h, wjobs, wcount);
    }
    if (count > 0 && g_snap_active && g_snap_px) {
        if (count > 1)
            qsort(jobs, (size_t)count, sizeof(*jobs), job_area_cmp);
        ok |= glass_gpu_render(g_snap_px, g_snap_w, g_snap_h, out_w, out_h,
                               jobs, count);
    }
    free(jobs);
    free(wjobs);
    if (ok) {
        for (GlassSurface *s = g_surfaces; s; s = s->next) {
            if (s->canvas && lv_obj_is_valid(s->canvas))
                lv_obj_invalidate(s->canvas);
        }
        g_live_dirty = false;
    }
    g_live_refreshing = false;
}

static void live_timer_cb(lv_timer_t *timer)
{
    (void)timer;
    if (!g_gpu_live || !g_live_pending) return;
    if ((int64_t)lv_tick_get() < g_live_due_ms) return;
    /* One settle pass per burst.  Re-snapshotting at 25 Hz while the user
     * scrolls made the chrome visibly blink, and every pass also forced a
     * full-screen redraw. */
    g_live_pending = false;
    backdrop_live_refresh();
}

void backdrop_live_flush(void)
{
    if (ui_flat_mode()) return;
    if (!g_gpu_live || !g_live_dirty || g_live_refreshing) return;
    backdrop_live_refresh();
}

/* Scrolling moves glass widgets across a fixed wallpaper.  Re-render their
 * materials at the new screen rects; otherwise the wallpaper crop travels
 * with the card and the background appears to scroll. */
void backdrop_reposition_all(void)
{
    if (ui_flat_mode()) return;
    if (!g_blur) return;
    int ng = 0, nb = 0;
    for (GlassSurface *s = g_surfaces; s; s = s->next) {
        if (s->gpu) ng++; else nb++;
        if (!s->panel || !lv_obj_is_valid(s->panel) ||
            !surface_visible(s)) continue;
        lv_area_t a;
        lv_obj_get_coords(s->panel, &a);
        s->x = a.x1;
        s->y = a.y1;
        if (s->gpu) {
            g_live_dirty = true;
        } else if (s->live && s->buf) {
            bake_surface(s);
            if (s->canvas && lv_obj_is_valid(s->canvas))
                lv_obj_invalidate(s->canvas);
        }
    }
    if (getenv("TAIJI_SCROLL_DEBUG"))
        fprintf(stderr, "[repos] gpu=%d baked=%d\n", ng, nb);
    if (g_gpu_live) backdrop_live_flush();
}

static bool g_preview_on;
static int g_pre_x, g_pre_y, g_pre_w, g_pre_h;

static bool rect_hits_preview(int x, int y, int w, int h)
{
    if (!g_preview_on || w <= 0 || h <= 0) return false;
    return x < g_pre_x + g_pre_w && x + w > g_pre_x &&
           y < g_pre_y + g_pre_h && y + h > g_pre_y;
}

void backdrop_preview_region(int x, int y, int w, int h)
{
    /* Kept for the preview layer, but deliberately not touching glass
     * canvases: hiding them and then rebuilding the page left the GPU job
     * list pointing at freed canvases.  The cached preview is already opaque,
     * so painting it in the app surface is enough. */
    g_preview_on = w > 0 && h > 0;
    g_pre_x = x; g_pre_y = y; g_pre_w = w; g_pre_h = h;
    (void)rect_hits_preview;
}

static lv_timer_t *g_reposition_timer;

static void reposition_timer_cb(lv_timer_t *t)
{
    (void)t;
    g_reposition_timer = NULL;
    lv_timer_delete(t);
    backdrop_reposition_all();
}

void backdrop_schedule_reposition(void)
{
    if (!g_gpu_live) return;
    if (!g_reposition_timer) {
        g_reposition_timer = lv_timer_create(reposition_timer_cb, 120, NULL);
    } else {
        lv_timer_reset(g_reposition_timer);
    }
    if (g_reposition_timer) lv_timer_set_repeat_count(g_reposition_timer, 1);
}

/* Called once per frame.  Any glass panel whose screen coordinates changed
 * gets its wallpaper crop re-sampled immediately, whatever moved it: a page
 * scroll, a list animation, a page transition or a parent scroll container.
 * Without this, the material stayed glued to the card and the wallpaper
 * appeared to scroll with the content. */
void backdrop_live_track_motion(void)
{
    if (ui_flat_mode()) return;
    if (!g_gpu_live || g_live_refreshing) return;
    bool moved = false;
    for (GlassSurface *s = g_surfaces; s; s = s->next) {
        if (!s->gpu || !s->buf || !s->panel ||
            !lv_obj_is_valid(s->panel) || !surface_visible(s)) continue;
        lv_area_t a;
        lv_obj_get_coords(s->panel, &a);
        if (a.x1 != s->x || a.y1 != s->y) { moved = true; break; }
    }
    if (!moved) return;
    g_live_dirty = true;
    backdrop_live_flush();
}

void backdrop_live_reposition(void)
{
    if (ui_flat_mode()) return;
    if (!g_gpu_live) return;
    /* The scroll event can run before LVGL has committed the new child
     * coordinates; resolve layout first so the GPU job rects reflect the
     * scrolled position (otherwise the wallpaper crop stays on the card). */
    if (lv_screen_active()) lv_obj_update_layout(lv_screen_active());
    g_live_dirty = true;
    backdrop_live_flush();
}

void backdrop_live_invalidate(void)
{
    if (ui_flat_mode()) return;
    if (!live_backend_enable()) return;
    if (presenter_glass_active()) {
        g_live_dirty = false;
        g_live_pending = false;
        return;
    }
    /* Movement/focus and scrollbar events used to re-render every chrome job
     * from an unchanged wallpaper, which blinked the old flat material for a
     * frame.  Only a genuinely new/changed surface or wallpaper needs a pass. */
    if (!g_live_dirty) return;
    g_live_pending = true;
    g_live_due_ms = (int64_t)lv_tick_get() + 140;
    if (g_live_timer == NULL) {
        g_live_timer = lv_timer_create(live_timer_cb, 16, NULL);
    }
}

bool backdrop_gpu_live_active(void)
{
    if (ui_flat_mode()) return false;
    return g_gpu_live;
}


static BakeEntry *bake_lookup(const GlassSurface *s)
{
    for (int i = 0; i < BAKE_CACHE_MAX; i++) {
        BakeEntry *e = &g_bake[i];
        if (!e->buf) continue;
        if (e->gen != g_bake_gen) continue;
        if (e->x == s->x && e->y == s->y && e->w == s->w && e->h == s->h &&
            e->radius == s->radius && e->kind == s->kind && e->tint == s->tint &&
            e->liquid == s->liquid && e->active == s->active &&
            e->from_wallpaper == s->from_wallpaper && e->modal == s->modal &&
            e->light == PAL.is_light && e->surface == PAL.surface &&
            e->accent == PAL.accent &&
            e->bytes == (size_t)s->w * (size_t)s->h * 4u)
            return e;
    }
    return NULL;
}

#define BAKE_CACHE_BYTES_MAX (8u * 1024u * 1024u)

static void bake_store(const GlassSurface *s)
{
    if (!s || !s->buf) return;
    size_t bytes = (size_t)s->w * (size_t)s->h * 4u;
    if (bytes > 8u * 1024u * 1024u) return;   /* do not cache huge panels */
    if ((long)s->w * s->h < 40000L) return;    /* small chips are cheap */
    /* Keep the total cache footprint bounded; evict smallest entries first. */
    size_t total = 0;
    for (int i = 0; i < BAKE_CACHE_MAX; i++)
        if (g_bake[i].buf && g_bake[i].gen == g_bake_gen)
            total += g_bake[i].bytes;
    while (total + bytes > BAKE_CACHE_BYTES_MAX) {
        size_t smallest = (size_t)-1;
        int victim = -1;
        for (int i = 0; i < BAKE_CACHE_MAX; i++) {
            if (!g_bake[i].buf || g_bake[i].gen != g_bake_gen) continue;
            size_t sz = g_bake[i].bytes;
            if (sz < smallest) { smallest = sz; victim = i; }
        }
        if (victim < 0) return;
        total -= g_bake[victim].bytes;
        free(g_bake[victim].buf);
        g_bake[victim].buf = NULL;
        g_bake[victim].bytes = 0;
    }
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
    g_bake[slot].from_wallpaper = s->from_wallpaper;
    g_bake[slot].modal = s->modal;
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

static void sample_surface_bilinear(const struct GlassSurface *s,
                                    float fx, float fy, float *r, float *g,
                                    float *b)
{
    if (s && s->from_wallpaper) {
        sample_blur_bilinear(fx, fy, r, g, b);
        return;
    }
    sample_source_bilinear(fx, fy, r, g, b);
}

static void bake_surface(GlassSurface *s)
{
    if (!s || !s->buf || !g_blur) return;
    int w = s->w, h = s->h;
    /* Chrome/pills get 4x supersampling so the 1px rim and rounded corners
     * are genuinely antialiased; large page panels stay at 2x to bound memory
     * (4x4 samples per output pixel). */
    /* 2x is enough with the analytic silhouette coverage; 4x quadrupled
     * preview rebuild time when a page contains many cards. */
    bool chrome = s->liquid || s->kind == GLASS_PILL ||
                  s->kind == GLASS_PILL_BAR || s->kind == GLASS_BAR ||
                  s->kind == GLASS_CARD;
    /* Raised cards need 4x for the capsule silhouette; the large sheet and
     * other chrome stay at 2x to bound rebuild time. */
    int ss = chrome ? (s->kind == GLASS_CARD ? 4 : 2) : 1;
    int w2 = w * ss, h2 = h * ss;
    float inv_ss = 1.0f / (float)ss;
    uint32_t *tmp = malloc((size_t)w2 * (size_t)h2 * 4u);
    if (!tmp) return;

    float cx = (float)w * 0.5f, cy = (float)h * 0.5f;
    float hx = (float)w * 0.5f, hy = (float)h * 0.5f;
    float rad = (float)s->radius;
    float slab_amt = 0.0f;
    uint32_t slab_col = 0;
    slab_material(s->kind, s->liquid, &slab_amt, &slab_col);
    float slab_r = (float)((slab_col >> 16) & 0xFF);
    float slab_g = (float)((slab_col >> 8) & 0xFF);
    float slab_b = (float)(slab_col & 0xFF);
    bool pill = s->liquid || s->kind == GLASS_PILL || s->kind == GLASS_PILL_BAR;
    bool active = s->active;
    /* A glass row inside a dialog sheet: the sheet already has the rounded
     * outline and the rim; the row must read as a plain milky inset body
     * with its own rounded fill, not as a hairline capsule with a bevel on
     * every edge. */
    bool dialog_inset = g_modal_build && s->kind != GLASS_PANEL &&
                        s->kind != GLASS_BAR;
    lens_lut_init();
    float mag = 1.0f, A = 0.0f, R = 1.0f;
    if (s->liquid) {
        /* Dock-style pill: keep the body optically flat and put the lens
         * only in a narrow band at the rim.  Cap the scale on large panels so
         * the rim does not turn into a huge fisheye. */
        float lh = (float)h < 140.0f ? (float)h : 140.0f;
        mag = 1.0f;
        A = 4.0f * (lh / 84.0f);
        R = 0.16f * lh;
    } else if (pill) {
        mag = 1.08f;
        A = 10.0f * ((float)h / 84.0f);
        R = 0.30f * (float)h;
    } else if (s->kind == GLASS_BAR) {
        mag = 1.04f;
        A = 6.0f;
        R = (float)h * 0.55f;
    } else if (s->kind == GLASS_CARD) {
        /* Raised card: a deeper bevel lens for a Mac-Control-Centre edge. */
        mag = 1.03f;
        A = 9.0f;
        R = (float)h * 0.45f;
    } else {
        /* Cards/panels: no lens displacement.  They already sit on the
         * blurred wallpaper; skipping the normal/lens path removes four SDF
         * evaluations per subpixel and keeps preview rebuilds fast. */
        mag = 1.0f;
        A = 0.0f;
        R = 14.0f;
    }

    double lum_sum = 0.0;
    long lum_cnt = 0;
    for (int y2 = 0; y2 < h2; ++y2) {
        uint32_t *row = tmp + (size_t)y2 * (size_t)w2;
        float py = ((float)y2 + 0.5f) * inv_ss;
        for (int x2 = 0; x2 < w2; ++x2) {
            float px = ((float)x2 + 0.5f) * inv_ss;
            float sd = sdf_rrect(px, py, cx, cy, hx, hy, rad);
            float d = -sd;
            /* Analytic 1px coverage plus supersampling: the silhouette has
             * soft alpha instead of the old hard 0/255 subpixel edge. */
            float cov = d >= 0.5f ? 1.0f :
                        (d <= -0.5f ? 0.0f : smoothstep01(d + 0.5f));
            if (cov <= 0.001f) { row[x2] = 0; continue; }
            float dc = d < 0.0f ? 0.0f : d;

            float sx = cx + (px - cx) / mag;
            float sy = cy + (py - cy) / mag;
            if (A > 0.0f) {
                float e = 1.0f;
                float gx = sdf_rrect(px + e, py, cx, cy, hx, hy, rad) -
                           sdf_rrect(px - e, py, cx, cy, hx, hy, rad);
                float gy = sdf_rrect(px, py + e, cx, cy, hx, hy, rad) -
                           sdf_rrect(px, py - e, cx, cy, hx, hy, rad);
                float gl = sqrtf(gx * gx + gy * gy);
                if (gl > 0.0001f) { gx /= gl; gy /= gl; }
                else { gx = 0.0f; gy = 0.0f; }
                float t = clampf(dc / R, 0.0f, 1.0f);
                float lens = theme_style()->glass.lens;
                if (lens < 0.0f) lens = 0.0f;
                float disp = A * lens * lens_lut_at(t);
                sx += gx * disp;
                sy += gy * disp;
            }
            float cr, cg, cb;
            sample_surface_bilinear(s, (float)s->x + sx, (float)s->y + sy,
                                   &cr, &cg, &cb);

            float lum0 = 0.2126f * cr + 0.7152f * cg + 0.0722f * cb;
            float lum = lum0;
            float sat = theme_style()->glass.saturate > 0.1f
                            ? theme_style()->glass.saturate : 1.25f;
            /* The dialog sheet is milky, not a saturated copy of the page:
             * pull the boosted colour back toward neutral so the icons
             * behind read as soft pastel blobs, not vivid posters. */
            bool dialog_sheet = g_modal_build && s->kind == GLASS_PANEL;
            if (g_modal_build) sat = dialog_sheet ? 0.72f : 0.80f;
            cr = (lum + (cr - lum) * sat) * 1.02f;
            cg = (lum + (cg - lum) * sat) * 1.02f;
            cb = (lum + (cb - lum) * sat) * 1.02f;
            {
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
                cr = cr * (1.0f - wa) + 255.0f * wa;
                cg = cg * (1.0f - wa) + 255.0f * wa;
                cb = cb * (1.0f - wa) + 255.0f * wa;
            }
            /* Neutral frosted lift: a low-opacity cool grey that makes the
             * slab sit slightly above the wallpaper instead of darkening it.
             * Explicit dialog tints are applied afterwards. */
            if (slab_amt > 0.0f) {
                cr = cr * (1.0f - slab_amt) + slab_r * slab_amt;
                cg = cg * (1.0f - slab_amt) + slab_g * slab_amt;
                cb = cb * (1.0f - slab_amt) + slab_b * slab_amt;
                /* Frosted Dock body is muted, not a saturated copy of the
                 * wallpaper; keep the colour but take out ~15% saturation.
                 * A milky dialog body is averaged further into the slab, so
                 * it must not be re-saturated back to the blue page. */
                float slab_sat = 1.0f - slab_amt * 2.0f;
                if (slab_sat < 0.0f) slab_sat = 0.0f;
                float mute = 0.85f + 0.15f * (1.0f - slab_sat);
                float ls = 0.2126f * cr + 0.7152f * cg + 0.0722f * cb;
                cr = ls + (cr - ls) * mute;
                cg = ls + (cg - ls) * mute;
                cb = ls + (cb - ls) * mute;
            }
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
            /* Dock body: no milky lift, just a dark translucent falloff.
             * The reference slab is slightly deeper at the bottom while the
             * rim carries the only bright edge. */
            {
                float vy = (float)y2 / (float)(h2 > 1 ? h2 - 1 : 1);
                /* Cards get a stronger top-lit / bottom-shaded falloff so
                 * the bevel reads even on a flat backdrop. */
                float vg = s->kind == GLASS_CARD
                               ? 1.12f - 0.24f * vy
                               : 1.00f - 0.04f * vy;
                cr *= vg;
                cg *= vg;
                cb *= vg;
            }
            /* Fine dither/noise breaks the smooth gradients and reads as the
             * frosted grain of the reference material. */
            {
                uint32_t hs = (uint32_t)x2 * 73856093u ^
                              (uint32_t)y2 * 19349663u ^
                              (uint32_t)s->x * 83492791u;
                float n = (float)(hs & 255u) / 255.0f - 0.5f;
                cr += n * 0.7f;
                cg += n * 0.7f;
                cb += n * 0.7f;
            }
            if (cr > 255.0f) cr = 255.0f;
            if (cg > 255.0f) cg = 255.0f;
            if (cb > 255.0f) cb = 255.0f;
            if (cr < 0.0f) cr = 0.0f;
            if (cg < 0.0f) cg = 0.0f;
            if (cb < 0.0f) cb = 0.0f;
            lum_sum += 0.299 * cr + 0.587 * cg + 0.114 * cb;
            lum_cnt++;

            /* Use explicit screen-space Y for the edge lighting.  Deriving
             * "top" from the SDF normal sign is correct only if the readback
             * is known to be top-down; screen-space py removes that
             * ambiguity.  py is 0 at the top and h at the bottom. */
            float topw = 1.0f - py / ((float)h * 0.5f);
            if (topw < 0.0f) topw = 0.0f;
            if (topw > 1.0f) topw = 1.0f;
            float botw = (py - (float)h * 0.5f) / ((float)h * 0.5f);
            if (botw < 0.0f) botw = 0.0f;
            if (botw > 1.0f) botw = 1.0f;
            float sidew = 1.0f - smoothstep01(clampf(
                fminf(px, (float)w - px) / 2.5f, 0.0f, 1.0f));

            if (dc < 1.0f && !dialog_inset) {
                float a = theme_style()->glass.inner_shadow * (1.0f - dc);
                if (s->kind == GLASS_CARD) a *= 1.7f;
                if (a < 0.02f) a = 0.02f;
                if (a > 0.55f) a = 0.55f;
                cr = lerpf(cr, 0.0f, a);
                cg = lerpf(cg, 0.0f, a);
                cb = lerpf(cb, 0.0f, a);
            }
            float rimt = fabsf(dc - 1.50f) / 0.90f;
            float rim = dialog_inset ? 0.0f : 1.0f - smoothstep01(rimt);
            if (rim > 0.0f && topw + sidew > 0.0f) {
                float rl = theme_style()->glass.rim_light;
                if (rl <= 0.0f) rl = 0.60f;
                /* No base term: the bottom edge gets no bright rim at all.
                 * Top dominates; sides are a weaker line. */
                /* Reference: top is strongest, bottom is ~0.82x top with a
                 * thin bright line, sides medium. */
                float ra = rl * (0.95f * topw + 0.55f * sidew +
                                 0.82f * botw);
                if (s->kind == GLASS_CARD) ra *= 1.70f;
                /* iOS Control Centre: the dialog sheet carries a distinctly
                 * brighter top highlight than the page chrome behind it. */
                if (dialog_sheet)
                    ra = rl * (1.35f * topw + 0.60f * sidew + 0.65f * botw);
                else if (g_modal_build)
                    ra *= 0.80f;
                if (ra > 1.0f) ra = 1.0f;
                if (active) ra += 0.03f;
                if (ra > 0.94f) ra = 0.94f;
                ra *= rim;
                cr = lerpf(cr, 247.0f, ra);
                cg = lerpf(cg, 249.0f, ra);
                cb = lerpf(cb, 252.0f, ra);
            }
            /* Very small top refraction falloff; no broad glow. */
            if (topw > 0.0f && dc > 1.2f && !dialog_inset) {
                float gw = (float)h * 0.10f;
                if (gw < 2.0f) gw = 2.0f;
                if (gw > 10.0f) gw = 10.0f;
                if (dialog_sheet) gw = 26.0f;
                float t = (dc - 1.2f) / gw;
                if (t < 1.0f) {
                    float a = (s->kind == GLASS_CARD ? 0.22f :
                               (dialog_sheet ? 0.16f : 0.06f)) *
                              topw * (1.0f - t) * (1.0f - t);
                    cr = lerpf(cr, 247.0f, a);
                    cg = lerpf(cg, 249.0f, a);
                    cb = lerpf(cb, 252.0f, a);
                }
            }
            /* Bottom lip: only a darkening, never a rim. */
            if (dc > 1.0f && dc < 5.0f && botw > 0.0f) {
                float lip = s->kind == GLASS_CARD ? 0.13f : 0.02f;
                float a = lip * botw * (1.0f - (dc - 1.0f) / 4.0f);
                cr = lerpf(cr, 0.0f, a);
                cg = lerpf(cg, 0.0f, a);
                cb = lerpf(cb, 0.0f, a);
            }

            row[x2] = pack_a((int)(cov * 255.0f + 0.5f),
                             (int)(cr + 0.5f), (int)(cg + 0.5f),
                             (int)(cb + 0.5f));
        }
    }

    /* box-downsample 2x, premultiplied, preserving soft alpha at the rim */
    for (int y = 0; y < h; ++y) {
        uint32_t *drow = s->buf + (size_t)y * (size_t)w;
        for (int x = 0; x < w; ++x) {
            int aa = 0;
            float sr = 0, sg = 0, sb = 0;
            for (int dy = 0; dy < ss; ++dy) {
                const uint32_t *r = tmp + (size_t)(y * ss + dy) * (size_t)w2;
                for (int dx = 0; dx < ss; ++dx) {
                    uint32_t c = r[x * ss + dx];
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
            drow[x] = pack_a(aa / (ss * ss), (int)(sr + 0.5f),
                             (int)(sg + 0.5f), (int)(sb + 0.5f));
        }
    }
    s->mean_luma = lum_cnt > 0 ? (int)(lum_sum / (double)lum_cnt + 0.5) : 128;
    free(tmp);
    lv_obj_invalidate(s->canvas);
}

int backdrop_surface_luma(lv_obj_t *panel)
{
    if (ui_flat_mode()) return PAL.is_light ? 230 : 28;
    for (GlassSurface *s = g_surfaces; s; s = s->next)
        if (s->panel == panel) return s->mean_luma;
    return 128;
}

int backdrop_luma_at(int x, int y, int w, int h, bool sharp)
{
    if (ui_flat_mode()) return PAL.is_light ? 230 : 28;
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

void backdrop_wallpaper_rgb(int x, int y, uint8_t *r, uint8_t *g, uint8_t *b)
{
    if (ui_flat_mode()) {
        uint32_t c = PAL.bg;
        if (r) *r = (uint8_t)((c >> 16) & 0xFF);
        if (g) *g = (uint8_t)((c >> 8) & 0xFF);
        if (b) *b = (uint8_t)(c & 0xFF);
        return;
    }
    const uint32_t *src = g_sharp;
    uint32_t c = 0;
    if (src && x >= 0 && y >= 0 && x < BW && y < BH)
        c = src[(size_t)y * BW + x];
    if (r) *r = (uint8_t)((c >> 16) & 0xFF);
    if (g) *g = (uint8_t)((c >> 8) & 0xFF);
    if (b) *b = (uint8_t)(c & 0xFF);
}

/* ───────────────────────── build / refresh / API ───────────────────────── */

bool backdrop_wallpaper_state_changed(void)
{
    /* Flat layouts paint their own solid surface and never bake the
     * compositor wallpaper; without this guard every 500 ms wallpaper check
     * rebuilt the whole page and reset dock/grid focus. */
    if (ui_flat_mode()) return false;
    return backdrop_compositor_wallpaper() != g_built_compositor_wallpaper;
}

void backdrop_build(int w, int h)
{
    if (ui_flat_mode()) {
        backdrop_destroy();
        g_built_compositor_wallpaper = true;
        return;
    }
    g_built_compositor_wallpaper = backdrop_compositor_wallpaper();
    backdrop_invalidate_bakes();
    backdrop_destroy();
    if (w <= 0 || h <= 0) return;
    BW = w;
    BH = h;
    g_wall_img = NULL;

    const char *kp = getenv("TGD_WALLPAPER");
    g_kind = kp && *kp ? atoi(kp) : 0;
    char comp_wall[1024];
    comp_wall[0] = 0;
    const char *fp = getenv("TGD_WALLPAPER_FILE");
    bool env_file = fp && *fp;
    char builtin_path[1024];
    builtin_path[0] = 0;
    if (!env_file) {
        /* Theme-file wallpaper wins; otherwise use built-in artwork for the
         * shipped colour themes and keep the compositor wallpaper for
         * unknown/custom themes without an explicit image. */
        const ThemeStyle *ts = theme_style();
        if (ts && ts->wallpaper[0] && file_exists(ts->wallpaper)) {
            snprintf(builtin_path, sizeof(builtin_path), "%s", ts->wallpaper);
        } else {
            const char *name = NULL;
            int preset = theme_current_preset();
            if (preset == 1) name = "wallpapers/paper-white.png";
            else if (preset == 2) name = "wallpapers/sunset.png";
            else if (preset == 3) name = "wallpapers/forest.png";
            else if (preset >= 0 && preset < 4) name = "wallpapers/deep-space.png";
            if (name) {
                char *path = asset_path(name);
                if (path && file_exists(path))
                    snprintf(builtin_path, sizeof(builtin_path), "%s", path);
                free(path);
            }
        }
    }
    if (!env_file && !builtin_path[0]) {
        /* Follow the compositor's actual wallpaper so app glass and the
         * desktop background always sample the same image. */
        const char *rt = getenv("XDG_RUNTIME_DIR");
        if (rt && *rt) {
            char mp[1200];
            snprintf(mp, sizeof(mp), "%s/taiji/wallpaper_path", rt);
            FILE *mf = fopen(mp, "r");
            if (mf) {
                if (fgets(comp_wall, sizeof(comp_wall), mf)) {
                    size_t n = strlen(comp_wall);
                    while (n && (comp_wall[n - 1] == '\n' || comp_wall[n - 1] == '\r'))
                        comp_wall[--n] = 0;
                }
                fclose(mf);
            }
        }
        if (comp_wall[0]) fp = comp_wall;
    }
    g_file[0] = 0;
    if (env_file) {
        snprintf(g_file, sizeof(g_file), "%s", fp);
        g_kind = -1;
    } else if (builtin_path[0]) {
        /* Tell the compositor to switch its backdrop layer to the same
         * theme artwork before sampling it for glass. */
        const char *rt = getenv("XDG_RUNTIME_DIR");
        if (rt && *rt) {
            char dir[512], req[600], tmp[640];
            snprintf(dir, sizeof(dir), "%s/taiji", rt);
            mkdir(dir, 0700);
            snprintf(req, sizeof(req), "%s/wallpaper_request", dir);
            snprintf(tmp, sizeof(tmp), "%s/.wallpaper_request.tmp", dir);
            FILE *rf = fopen(tmp, "w");
            if (rf) {
                fprintf(rf, "%s\n", builtin_path);
                if (fclose(rf) == 0) rename(tmp, req);
                else unlink(tmp);
            }
        }
        snprintf(g_file, sizeof(g_file), "%s", builtin_path);
        g_kind = -1;
    } else if (fp && *fp) {
        snprintf(g_file, sizeof(g_file), "%s", fp);
        g_kind = -1;
    } else {
        const char *name = "wallpapers/deep-space.png";
        char *path = asset_path(name);
        if (path && file_exists(path)) {
            snprintf(g_file, sizeof(g_file), "%s", path);
            g_kind = -1;
        }
        free(path);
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
    g_x0 = malloc(sizeof(int) * (size_t)w);
    g_x1 = malloc(sizeof(int) * (size_t)w);
    g_wx = malloc(sizeof(int) * (size_t)w);
    g_y0 = malloc(sizeof(int) * (size_t)h);
    g_y1 = malloc(sizeof(int) * (size_t)h);
    g_wy = malloc(sizeof(int) * (size_t)h);
    if (!g_blur || !g_sharp || !g_small || !g_tmp || !g_dst ||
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
    glass_gpu_invalidate_source();
    present_invalidate_wallpaper();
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

bool backdrop_is_ready(void)
{
    return g_sharp != NULL && g_blur != NULL && BW > 0 && BH > 0;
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
    g_x0 = g_x1 = g_y0 = g_y1 = NULL;
    g_wx = g_wy = NULL;
    g_wall_img = NULL;
    BW = BH = 0;
}

void backdrop_refresh(void)
{
    if (ui_flat_mode()) return;
    if (!g_blur || !g_small) return;
    backdrop_invalidate_bakes();
    struct timespec t0, t1, a, b, c;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    wallpaper_generate();
    clock_gettime(CLOCK_MONOTONIC, &a);
    wallpaper_blur_small();
    clock_gettime(CLOCK_MONOTONIC, &b);
    wallpaper_upsample();
    glass_gpu_invalidate_source();
    present_invalidate_wallpaper();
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

void backdrop_clear_wallpaper_file(void)
{
    if (!g_file[0]) return;
    g_file[0] = 0;
    g_kind = 0;
    backdrop_refresh();
}

void backdrop_next_wallpaper(void)
{
    int next = (g_kind == 0) ? 3 : (g_kind == 3) ? 2 : (g_kind == 2) ? 1 : 0;
    backdrop_set_wallpaper(next);
}

int backdrop_wallpaper_kind(void) { return g_kind; }

bool backdrop_compositor_wallpaper(void)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return false;
    char path[512];
    snprintf(path, sizeof(path), "%s/taiji/wallpaper_live", rt);
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

void backdrop_draw(lv_obj_t *root)
{
    if (ui_flat_mode()) {
        if (!root) return;
        lv_obj_set_style_bg_color(root, lv_color_hex(PAL.bg), 0);
        lv_obj_set_style_bg_grad_color(root, lv_color_hex(PAL.bg_bottom), 0);
        lv_obj_set_style_bg_grad_dir(root, LV_GRAD_DIR_VER, 0);
        lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
        g_wall_img = NULL;
        return;
    }
    /* The presenter draws glass quads *under* the LVGL overlay texture.  An
     * opaque wallpaper copy inside that overlay therefore covers every glass
     * rect, which is exactly the "all the liquid glass vanished" regression.
     * Only bake the copy when nothing else paints the wallpaper. */
    if (backdrop_compositor_wallpaper() || backdrop_presenter_glass_active()) {
        g_wall_img = NULL;
        return;
    }
    if (!g_sharp) return;
    lv_obj_t *img = lv_image_create(root);
    lv_image_set_src(img, &g_sharp_dsc);
    lv_obj_set_pos(img, 0, 0);
    lv_obj_set_size(img, BW, BH);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_SCROLLABLE);
    g_wall_img = img;
}

lv_obj_t *backdrop_snapshot_wallpaper(lv_obj_t *root)
{
    if (ui_flat_mode() && root) {
        lv_obj_t *bg = lv_obj_create(root);
        lv_obj_remove_style_all(bg);
        lv_obj_set_pos(bg, 0, 0);
        lv_obj_set_size(bg, 1920, 1080);
        lv_obj_set_style_bg_color(bg, lv_color_hex(PAL.bg), 0);
        lv_obj_set_style_bg_opa(bg, LV_OPA_COVER, 0);
        lv_obj_remove_flag(bg, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_move_background(bg);
        return bg;
    }
    if (!root || !g_sharp) return NULL;
    lv_obj_t *img = lv_image_create(root);
    lv_image_set_src(img, &g_sharp_dsc);
    lv_obj_set_pos(img, 0, 0);
    lv_obj_set_size(img, BW, BH);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(img, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_move_background(img);
    return img;
}

/* ───────────────────────── glass object creation ───────────────────────── */

/* Portable no-bake fallback: a translucent themed pill/panel with the same
 * shadow language, used when neither GPU glass nor wallpaper baking works. */
static GlassSurface *create_solid_surface(lv_obj_t *p, int x, int y, int w,
                                          int h, int radius, int tint,
                                          bool liquid, bool active)
{
    (void)x; (void)y; (void)w; (void)h; (void)tint; (void)active;
    if (!p) return NULL;
    lv_obj_set_style_radius(p, radius, 0);
    lv_obj_set_style_bg_color(p, lv_color_hex(PAL.surface), 0);
    lv_obj_set_style_bg_opa(p, liquid ? 150 : 195, 0);
    lv_obj_set_style_border_width(p, 1, 0);
    lv_obj_set_style_border_color(p, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(p, 55, 0);
    lv_obj_set_style_shadow_width(p, liquid ? 0 : (int)(BH * 0.050f), 0);
    lv_obj_set_style_shadow_offset_y(p, (int)(BH * 0.014f), 0);
    lv_obj_set_style_shadow_color(p, lv_color_hex(0x000000), 0);
    lv_obj_set_style_shadow_opa(p, 115, 0);
    return NULL;
}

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
    if (glass_backend_active() == GLASS_BACKEND_SOLID ||
        (glass_backend_active() == GLASS_BACKEND_BAKED &&
         (!g_blur || !g_sharp))) {
        /* No compositor transparency, and no wallpaper data to bake either:
         * the documented last tier is the translucent solid material. */
        return create_solid_surface(p, x, y, w, h, radius, tint, liquid,
                                    active);
    }
    bool gpu_live = live_backend_enable();
    GlassSurface *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->panel = p;
    s->x = x; s->y = y; s->w = w; s->h = h;
    s->radius = radius;
    s->kind = kind;
    /* The neutral slab lift now carries every glass surface.  Old dark
     * surface tints made control-centre cards/panels read as opaque navy
     * rectangles next to genuinely liquid siblings. */
    s->tint = 0;
    /* Everything uses the liquid material; large panels keep their shape and
     * get the same rim/refraction language as the sidebar pills. */
    s->liquid = liquid || kind == GLASS_PANEL;
    s->active = active;
    s->live = gpu_live || g_live_mode;
    /* Only chrome gets the live shader.  Panels (cards, modals, control
     * centre, page frames, settings rows) stay on the baked material: the
     * shader would otherwise sample their own foreground and produce offset
     * ghost copies and edge bands. */
    /* Every glass surface is GPU liquid now, not just chrome.  They all
     * sample the static wallpaper (never the live page), so cards/panels can
     * skip the per-pixel CPU bake and still keep text on top crisp. */
    /* Modal/dialog glass bakes its own frosted canvas from the page
     * snapshot; letting the presenter draw it samples only the wallpaper and
     * leaves the page text sharp underneath the sheet. */
    /* In-app dialogs also use the live GPU liquid material.  With presenter
     * glass they sample the presenter's page texture; without it the GPU pass
     * renders into s->buf.  CPU bake is only the fallback when GPU glass is
     * unavailable (s->gpu == false). */
    s->gpu = gpu_live;
    /* Always sample the wallpaper for the live chrome as well.  Sampling the
     * live page snapshot made the category strip pick up app icons and text
     * underneath it, and every refresh had to hide/restore the chrome.  The
     * wallpaper source is stable, matches the search bar and action bar, and
     * removes the scroll-time blinking entirely. */
    (void)g_live_backdrop_next;
    /* Every glass surface samples the static wallpaper.  A baked fallback
     * that sampled the page snapshot would move its crop with the scrolled
     * card, making the background appear to scroll. */
    /* Page chrome samples the static wallpaper.  Dialog glass samples the
     * frozen page capture instead, so the rounded sheet refracts the app grid
     * behind it the way the reference Control Centre does. */
    s->modal = g_modal_build;
    s->use_page = g_modal_build && g_modal_use_page;
    s->from_wallpaper = !s->use_page;
    bool presenter_gpu = s->gpu && presenter_glass_active();
    static uint32_t empty_px;
    if (presenter_gpu) {
        /* The presenter draws this surface per frame from the static
         * wallpaper; its hidden LVGL canvas never displays pixels.  Skip the
         * w*h*4 backing store (tens of MB across cached pages). */
        s->buf = NULL;
        memset(&s->dsc, 0, sizeof(s->dsc));
        s->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
        s->dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
        s->dsc.header.w = 1;
        s->dsc.header.h = 1;
        s->dsc.header.stride = 4;
        s->dsc.data = (const uint8_t *)&empty_px;
        s->dsc.data_size = 4;
    } else {
        s->buf = malloc((size_t)w * (size_t)h * 4u);
        if (!s->buf) {
            free(s);
            return create_solid_surface(p, x, y, w, h, radius, tint, liquid,
                                        active);
        }
        /* Opaque safety fill: if the backdrop is unavailable or a bake is skipped
         * the card must never be left transparent/garbage, otherwise the previous
         * page (or uninitialised heap) shows through the glass. */
        {
            /* Start from a wallpaper-tinted frosted colour, not the dark surface
             * navy.  The GPU pass replaces this within a frame or two; until then
             * the panel reads as muted glass instead of a black rectangle. */
            uint32_t base = PAL.surface & 0x00FFFFFFu;
            uint8_t wr = 128, wg = 128, wb = 128;
            backdrop_wallpaper_rgb(x + w / 2, y + h / 2, &wr, &wg, &wb);
            uint32_t br = (base >> 16) & 0xFF, bg = (base >> 8) & 0xFF,
                     bb = base & 0xFF;
            uint32_t rr = (br * 5 + wr * 4) / 9;
            uint32_t rg = (bg * 5 + wg * 4) / 9;
            uint32_t rb = (bb * 5 + wb * 4) / 9;
            uint32_t fill = 0xFF000000u | (rr << 16) | (rg << 8) | rb;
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
    }
    s->canvas = lv_image_create(p);
    lv_image_set_src(s->canvas, &s->dsc);
    lv_obj_set_pos(s->canvas, 0, 0);
    lv_obj_set_size(s->canvas, w, h);
    /* The baked material is already at framebuffer resolution; never let an
     * inherited image zoom resample the rim. */
    lv_image_set_scale(s->canvas, LV_SCALE_NONE);
    lv_obj_set_style_bg_opa(s->canvas, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(s->canvas, 0, 0);
    lv_obj_set_style_outline_width(s->canvas, 0, 0);
    lv_obj_set_style_shadow_width(s->canvas, 0, 0);
    lv_obj_set_style_pad_all(s->canvas, 0, 0);
    lv_obj_set_style_radius(s->canvas, s->radius, 0);
    lv_obj_clear_flag(s->canvas, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_clear_flag(s->canvas, LV_OBJ_FLAG_SCROLLABLE);
    /* A scrollable glass container (e.g. a capped dialog panel) must keep its
     * material fixed; otherwise the baked canvas scrolls away with content. */
    if (lv_obj_has_flag(p, LV_OBJ_FLAG_SCROLLABLE))
        lv_obj_add_flag(s->canvas, LV_OBJ_FLAG_FLOATING);
    if (s->gpu && presenter_glass_active()) {
        lv_obj_add_flag(s->canvas, LV_OBJ_FLAG_HIDDEN);
        /* LVGL must still paint the panel rect so old text is erased.  A
         * 1/255 alpha fill is invisible over the presenter glass but forces
         * the redraw to clear the area. */
        lv_obj_set_style_bg_color(p, lv_color_black(), 0);
        lv_obj_set_style_bg_opa(p, 1, 0);
    }
    /* Every glass surface floats: a wider, softer shadow with a little more
     * downward offset reads as depth above the page instead of a painted
     * rectangle. */
    /* macOS Dock-style glass has no drop shadow: the floating read comes
     * from the rim/fresnel and the refracted backdrop, not a dark halo. */
    lv_obj_set_style_shadow_width(p, 0, 0);
    surface_register(s);
    lv_obj_add_event_cb(p, surface_delete_cb, LV_EVENT_DELETE, s);
    if (s->buf) {
        BakeEntry *hit = bake_lookup(s);
        if (hit && hit->bytes == (size_t)s->w * (size_t)s->h * 4u && !s->modal) {
            memcpy(s->buf, hit->buf, hit->bytes);
        } else if (hit && hit->bytes == (size_t)s->w * (size_t)s->h * 4u) {
            /* Dialog rows are 70-100px wide and tiny on this screen; many share a
             * size but sit over different page content.  A size-only cache hit
             * would paint them with another row's frosted crop, so always bake. */
            bake_surface(s);
        } else if (g_blur && !s->gpu) {
            bake_surface(s);
            bake_store(s);
        } else if (g_blur) {
            /* GPU chrome is rendered by backdrop_live_flush() before the page is
             * presented.  The CPU bake is only a fallback, so do not pay for it on
             * every preview rebuild.  The opaque fill above prevents garbage. */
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
    }
    if (s->gpu && !presenter_glass_active()) {
        g_live_dirty = true;
        backdrop_live_invalidate();
        /* A brand-new panel must get its material immediately; the 140 ms
         * settle delay is only meant for focus/scroll moves. */
        g_live_due_ms = (int64_t)lv_tick_get();
    }
    if (g_modal_build && getenv("TAIJI_GLASS_DEBUG")) {
        fprintf(stderr,
                "[glass] surface kind=%d rect=%d,%d %dx%d gpu=%d modal=%d "
                "use_page=%d\n", kind, x, y, w, h, (int)s->gpu,
                (int)s->modal, (int)s->use_page);
    }
    return s;
}

static void flat_surface_style(lv_obj_t *p, int radius, int kind, bool liquid)
{
    uint32_t fill = liquid ? PAL.card : (kind == GLASS_CARD || kind == GLASS_ITEM
                                             ? PAL.card : PAL.surface);
    if (kind == GLASS_PILL || kind == GLASS_PILL_BAR) fill = PAL.card;
    lv_obj_set_style_radius(p, radius, 0);
    lv_obj_set_style_bg_color(p, lv_color_hex(fill), 0);
    lv_obj_set_style_bg_opa(p, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(p, 1, 0);
    lv_obj_set_style_border_color(p, lv_color_hex(PAL.border), 0);
    lv_obj_set_style_border_opa(p, PAL.is_light ? 220 : 180, 0);
    lv_obj_set_style_shadow_width(p, 0, 0);
}

lv_obj_t *backdrop_glass(lv_obj_t *parent, int x, int y, int w, int h,
                         int radius, int tint_opa, int kind)
{
    if (ui_flat_mode()) {
        lv_obj_t *p = lv_obj_create(parent);
        lv_obj_remove_style_all(p);
        lv_obj_set_pos(p, x, y);
        lv_obj_set_size(p, w, h);
        flat_surface_style(p, radius, kind, false);
        lv_obj_remove_flag(p, LV_OBJ_FLAG_SCROLLABLE);
        return p;
    }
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
    if (ui_flat_mode()) {
        lv_obj_t *p = lv_obj_create(parent);
        lv_obj_remove_style_all(p);
        lv_obj_set_pos(p, x, y);
        lv_obj_set_size(p, w, h);
        (void)active;
        flat_surface_style(p, radius, GLASS_PILL, true);
        lv_obj_remove_flag(p, LV_OBJ_FLAG_SCROLLABLE);
        return p;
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

/* Turn an existing container into a liquid-glass component: place a glass
 * surface directly behind it and make the container itself transparent, so
 * rows/cards created with ui_rect() share the same material as the home page.
 * Borders, shadows and focus glow stay on the container and draw above the
 * glass. */
lv_obj_t *ui_glass_attach_kind(lv_obj_t *o, int radius, bool active, int kind)
{
    (void)active;
    if (!o) return NULL;
    if (ui_flat_mode()) {
        if (radius <= 0) radius = 10;
        lv_obj_set_style_radius(o, radius, 0);
        lv_obj_set_style_border_width(o, 1, 0);
        lv_obj_set_style_border_color(o, lv_color_hex(PAL.border), 0);
        lv_obj_set_style_border_opa(o, 180, 0);
        lv_obj_set_style_shadow_width(o, 0, 0);
        return o;
    }
    lv_obj_t *parent = lv_obj_get_parent(o);
    if (!parent) return NULL;
    lv_obj_update_layout(parent);
    lv_area_t a, pa;
    lv_obj_get_coords(o, &a);
    lv_obj_get_coords(parent, &pa);
    int sx = lv_obj_get_scroll_x(parent);
    int sy = lv_obj_get_scroll_y(parent);
    int x = a.x1 - pa.x1 + sx;
    int y = a.y1 - pa.y1 + sy;
    int w = a.x2 - a.x1 + 1, h = a.y2 - a.y1 + 1;
    if (w <= 4 || h <= 4) return NULL;
    if (radius <= 0) radius = 10;
    lv_obj_t *g = backdrop_glass(parent, x, y, w, h, radius, 0, kind);
    if (!g) return NULL;
    lv_obj_clear_flag(g, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_move_to_index(g, lv_obj_get_index(o));
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    return g;
}

lv_obj_t *ui_glass_attach(lv_obj_t *o, int radius, bool active)
{
    return ui_glass_attach_kind(o, radius, active, GLASS_PILL);
}

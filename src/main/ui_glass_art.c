// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Small procedural art kit: anti-aliased line icons and stylized cover art.
 * Everything is baked into ARGB8888 bitmaps once per build, so the LVGL draw
 * cost stays flat (no vector work at render time).
 */
#include "ui_glass_art.h"

#include <math.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

/* ───────────────────────── tiny math helpers ───────────────────────── */

static inline float clampf(float v, float a, float b)
{
    return v < a ? a : (v > b ? b : v);
}

static inline float lerpf(float a, float b, float t) { return a + (b - a) * t; }

static inline uint32_t pack_argb(int a, int r, int g, int b)
{
    if (a < 0) a = 0;
    if (a > 255) a = 255;
    if (r < 0) r = 0;
    if (r > 255) r = 255;
    if (g < 0) g = 0;
    if (g > 255) g = 255;
    if (b < 0) b = 0;
    if (b > 255) b = 255;
    return ((uint32_t)a << 24) | ((uint32_t)r << 16) | ((uint32_t)g << 8) |
           (uint32_t)b;
}

static uint32_t hash_u32(uint32_t x)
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
                          (uint32_t)y * 668265263u + (uint32_t)seed * 2246822519u);
    return (float)(h & 0xFFFFFFu) / 16777215.0f;
}

static float vnoise(float x, float y, int seed)
{
    int xi = (int)floorf(x), yi = (int)floorf(y);
    float fx = x - (float)xi, fy = y - (float)yi;
    fx = fx * fx * (3.0f - 2.0f * fx);
    fy = fy * fy * (3.0f - 2.0f * fy);
    float a = hash2f(xi, yi, seed);
    float b = hash2f(xi + 1, yi, seed);
    float c = hash2f(xi, yi + 1, seed);
    float d = hash2f(xi + 1, yi + 1, seed);
    return lerpf(lerpf(a, b, fx), lerpf(c, d, fx), fy);
}

static float fbm(float x, float y, int seed, int oct)
{
    float v = 0.0f, amp = 0.5f, f = 1.0f, norm = 0.0f;
    for (int i = 0; i < oct; ++i) {
        v += vnoise(x * f, y * f, seed + i * 17) * amp;
        norm += amp;
        amp *= 0.5f;
        f *= 2.03f;
    }
    return v / norm;
}

/* ───────────────────────── icon mask rasterizer ─────────────────────── */

#define ICON_SS 4

typedef struct {
    int w, h;
    uint8_t *cov;
} Mask;

static Mask *mask_new(int w, int h)
{
    if (w <= 0 || h <= 0) return NULL;
    Mask *m = calloc(1, sizeof(*m));
    if (!m) return NULL;
    m->w = w;
    m->h = h;
    m->cov = calloc((size_t)w * (size_t)h, 1);
    if (!m->cov) {
        free(m);
        return NULL;
    }
    return m;
}

static void mask_free(Mask *m)
{
    if (!m) return;
    free(m->cov);
    free(m);
}

static inline void mask_put(Mask *m, int x, int y,
                            uint8_t v)
{
    if (x < 0 || y < 0 || x >= m->w || y >= m->h) return;
    uint8_t *p = &m->cov[(size_t)y * (size_t)m->w + (size_t)x];
    if (v > *p) *p = v;
}

static float dist_seg(float px, float py, float x0, float y0, float x1, float y1)
{
    float vx = x1 - x0, vy = y1 - y0;
    float wx = px - x0, wy = py - y0;
    float len2 = vx * vx + vy * vy;
    float t = len2 > 0.0001f ? (wx * vx + wy * vy) / len2 : 0.0f;
    t = clampf(t, 0.0f, 1.0f);
    float dx = wx - vx * t, dy = wy - vy * t;
    return sqrtf(dx * dx + dy * dy);
}

static void mask_line(Mask *m, float x0, float y0, float x1, float y1,
                      float width)
{
    float r = width * 0.5f;
    int bx0 = (int)floorf(fminf(x0, x1) - r - 1.0f);
    int bx1 = (int)ceilf(fmaxf(x0, x1) + r + 1.0f);
    int by0 = (int)floorf(fminf(y0, y1) - r - 1.0f);
    int by1 = (int)ceilf(fmaxf(y0, y1) + r + 1.0f);
    for (int y = by0; y <= by1; ++y) {
        for (int x = bx0; x <= bx1; ++x) {
            float d = dist_seg((float)x + 0.5f, (float)y + 0.5f, x0, y0, x1, y1);
            if (d <= r) mask_put(m, x, y, 255);
        }
    }
}

static void mask_poly(Mask *m, const float *pts, int n, float width, bool close)
{
    for (int i = 0; i + 1 < n; ++i)
        mask_line(m, pts[i * 2], pts[i * 2 + 1], pts[i * 2 + 2], pts[i * 2 + 3],
                  width);
    if (close && n > 2)
        mask_line(m, pts[(n - 1) * 2], pts[(n - 1) * 2 + 1], pts[0], pts[1],
                  width);
}

static void mask_fill_poly(Mask *m, const float *pts, int n)
{
    if (n < 3) return;
    float minx = pts[0], maxx = pts[0], miny = pts[1], maxy = pts[1];
    for (int i = 1; i < n; ++i) {
        float x = pts[i * 2], y = pts[i * 2 + 1];
        if (x < minx) minx = x;
        if (x > maxx) maxx = x;
        if (y < miny) miny = y;
        if (y > maxy) maxy = y;
    }
    int bx0 = (int)floorf(minx) - 1, bx1 = (int)ceilf(maxx) + 1;
    int by0 = (int)floorf(miny) - 1, by1 = (int)ceilf(maxy) + 1;
    for (int py = by0; py <= by1; ++py) {
        for (int px = bx0; px <= bx1; ++px) {
            float x = (float)px + 0.5f, y = (float)py + 0.5f;
            bool inside = false;
            for (int i = 0, j = n - 1; i < n; j = i++) {
                float xi = pts[i * 2], yi = pts[i * 2 + 1];
                float xj = pts[j * 2], yj = pts[j * 2 + 1];
                if (((yi > y) != (yj > y)) &&
                    (x < (xj - xi) * (y - yi) / (yj - yi) + xi))
                    inside = !inside;
            }
            if (inside) mask_put(m, px, py, 255);
        }
    }
}

static void mask_disc(Mask *m, float cx, float cy, float r)
{
    int bx0 = (int)floorf(cx - r - 1.0f);
    int bx1 = (int)ceilf(cx + r + 1.0f);
    int by0 = (int)floorf(cy - r - 1.0f);
    int by1 = (int)ceilf(cy + r + 1.0f);
    for (int y = by0; y <= by1; ++y) {
        for (int x = bx0; x <= bx1; ++x) {
            float dx = (float)x + 0.5f - cx, dy = (float)y + 0.5f - cy;
            if (dx * dx + dy * dy <= r * r) mask_put(m, x, y, 255);
        }
    }
}

static void mask_ring(Mask *m, float cx, float cy, float r, float width)
{
    float half = width * 0.5f;
    int bx0 = (int)floorf(cx - r - half - 1.0f);
    int bx1 = (int)ceilf(cx + r + half + 1.0f);
    int by0 = (int)floorf(cy - r - half - 1.0f);
    int by1 = (int)ceilf(cy + r + half + 1.0f);
    for (int y = by0; y <= by1; ++y) {
        for (int x = bx0; x <= bx1; ++x) {
            float dx = (float)x + 0.5f - cx, dy = (float)y + 0.5f - cy;
            float d = sqrtf(dx * dx + dy * dy);
            if (fabsf(d - r) <= half) mask_put(m, x, y, 255);
        }
    }
}

static float rrect_dist(float px, float py, float x, float y, float w, float h,
                        float rad)
{
    float cx = x + w * 0.5f, cy = y + h * 0.5f;
    float hx = w * 0.5f - rad, hy = h * 0.5f - rad;
    float dx = fabsf(px - cx) - hx, dy = fabsf(py - cy) - hy;
    float ax = fmaxf(dx, 0.0f), ay = fmaxf(dy, 0.0f);
    return sqrtf(ax * ax + ay * ay) + fminf(fmaxf(dx, dy), 0.0f) - rad;
}

static void mask_roundrect(Mask *m, float x, float y, float w, float h,
                           float rad, float width)
{
    float half = width * 0.5f;
    int bx0 = (int)floorf(x - half - 1.0f);
    int bx1 = (int)ceilf(x + w + half + 1.0f);
    int by0 = (int)floorf(y - half - 1.0f);
    int by1 = (int)ceilf(y + h + half + 1.0f);
    for (int py = by0; py <= by1; ++py) {
        for (int px = bx0; px <= bx1; ++px) {
            float d = rrect_dist((float)px + 0.5f, (float)py + 0.5f, x, y, w, h,
                                 rad);
            if (fabsf(d) <= half) mask_put(m, px, py, 255);
        }
    }
}

static void mask_fill_roundrect(Mask *m, float x, float y, float w, float h,
                                float rad)
{
    int bx0 = (int)floorf(x - 1.0f);
    int bx1 = (int)ceilf(x + w + 1.0f);
    int by0 = (int)floorf(y - 1.0f);
    int by1 = (int)ceilf(y + h + 1.0f);
    for (int py = by0; py <= by1; ++py) {
        for (int px = bx0; px <= bx1; ++px) {
            float d = rrect_dist((float)px + 0.5f, (float)py + 0.5f, x, y, w, h,
                                 rad);
            if (d <= 0.0f) mask_put(m, px, py, 255);
        }
    }
}

static void mask_arc(Mask *m, float cx, float cy, float r, float a0, float a1,
                     float width)
{
    float pts[2 * 64 + 2];
    int n = 0;
    int steps = 48;
    for (int i = 0; i <= steps && n < 64; ++i) {
        float t = a0 + (a1 - a0) * (float)i / (float)steps;
        pts[n * 2] = cx + cosf(t) * r;
        pts[n * 2 + 1] = cy + sinf(t) * r;
        n++;
    }
    mask_poly(m, pts, n, width, false);
}

static uint32_t *mask_to_argb(const Mask *m, int outw, int outh, int ss,
                              uint32_t color)
{
    uint32_t *out = malloc((size_t)outw * (size_t)outh * 4u);
    if (!out) return NULL;
    uint32_t cr = (color >> 16) & 0xFF, cg = (color >> 8) & 0xFF,
             cb = color & 0xFF;
    int area = ss * ss;
    for (int y = 0; y < outh; ++y) {
        for (int x = 0; x < outw; ++x) {
            unsigned sum = 0;
            for (int sy = 0; sy < ss; ++sy) {
                const uint8_t *row =
                    m->cov + (size_t)(y * ss + sy) * (size_t)m->w + (size_t)x * ss;
                for (int sx = 0; sx < ss; ++sx) sum += row[sx];
            }
            int a = (int)(sum / (unsigned)area);
            out[(size_t)y * (size_t)outw + (size_t)x] =
                pack_argb(a, (int)cr, (int)cg, (int)cb);
        }
    }
    return out;
}



/* ───────────────────────── icon paths ───────────────────────── */

/* Draw one icon in a 24x24 design space; k maps design units to mask pixels. */
static void icon_draw(Mask *m, int id, float k)
{
    const float w = 1.8f * k; /* stroke width in mask px */
#define K(v) ((v) * k)
    switch (id) {
        case ICON_HOME: {
            float roof[] = {K(3.6f), K(11.2f), K(12.0f), K(4.0f), K(20.4f), K(11.2f)};
            mask_poly(m, roof, 3, w, false);
            mask_roundrect(m, K(6.3f), K(10.0f), K(11.4f), K(9.6f), K(1.6f), w);
            mask_roundrect(m, K(10.3f), K(14.2f), K(3.4f), K(5.4f), K(0.7f),
                           w * 0.95f);
            break;
        }
        case ICON_HEART: {
            float pts[2 * 49];
            int n = 0;
            for (int i = 0; i <= 48; ++i) {
                float t = (float)i / 48.0f * 6.2831853f;
                float hx = 16.0f * powf(sinf(t), 3.0f);
                float hy = -(13.0f * cosf(t) - 5.0f * cosf(2.0f * t) -
                             2.0f * cosf(3.0f * t) - cosf(4.0f * t));
                pts[n * 2] = K(12.0f + hx * 0.47f);
                pts[n * 2 + 1] = K(12.4f + hy * 0.47f);
                n++;
            }
            mask_poly(m, pts, n, w, true);
            break;
        }
        case ICON_CAMERA: {
            mask_roundrect(m, K(3.0f), K(7.4f), K(18.0f), K(12.0f), K(3.0f), w);
            float top[] = {K(8.4f), K(7.4f), K(9.6f), K(5.2f), K(14.4f),
                           K(5.2f), K(15.6f), K(7.4f)};
            mask_poly(m, top, 4, w, false);
            mask_ring(m, K(12.0f), K(13.4f), K(3.7f), w);
            mask_disc(m, K(17.3f), K(10.4f), K(0.85f));
            break;
        }
        case ICON_BAG: {
            mask_roundrect(m, K(5.0f), K(8.2f), K(14.0f), K(11.4f), K(2.2f), w);
            mask_arc(m, K(12.0f), K(8.4f), K(3.3f), 3.14159f, 6.28318f, w);
            mask_disc(m, K(12.0f), K(12.4f), K(0.75f));
            break;
        }
        case ICON_FOLDER: {
            float pts[] = {K(3.4f), K(19.2f), K(3.4f), K(6.4f), K(9.4f),
                           K(6.4f), K(11.5f), K(9.2f), K(20.6f), K(9.2f),
                           K(20.6f), K(19.2f)};
            mask_poly(m, pts, 6, w, true);
            break;
        }
        case ICON_GEAR: {
            mask_ring(m, K(12.0f), K(12.0f), K(5.2f), w);
            for (int i = 0; i < 8; ++i) {
                float a = (float)i * 0.7853982f + 0.1963495f;
                mask_line(m, K(12.0f + cosf(a) * 6.7f), K(12.0f + sinf(a) * 6.7f),
                          K(12.0f + cosf(a) * 8.6f), K(12.0f + sinf(a) * 8.6f),
                          w * 1.15f);
            }
            break;
        }
        case ICON_LOCK: {
            mask_arc(m, K(12.0f), K(10.8f), K(4.2f), 3.14159f, 6.28318f,
                     w * 1.15f);
            mask_line(m, K(7.8f), K(10.8f), K(7.8f), K(13.0f), w * 1.15f);
            mask_line(m, K(16.2f), K(10.8f), K(16.2f), K(13.0f), w * 1.15f);
            mask_roundrect(m, K(5.2f), K(12.2f), K(13.6f), K(9.2f), K(2.2f),
                           w * 1.05f);
            mask_disc(m, K(12.0f), K(16.5f), K(1.5f));
            break;
        }
        case ICON_SEARCH: {
            mask_ring(m, K(10.6f), K(10.6f), K(5.4f), w * 1.05f);
            mask_line(m, K(14.8f), K(14.8f), K(20.2f), K(20.2f), w * 1.15f);
            break;
        }
        case ICON_WIFI: {
            mask_arc(m, K(12.0f), K(18.4f), K(4.4f), 3.58f, 5.85f, w);
            mask_arc(m, K(12.0f), K(18.4f), K(8.2f), 3.58f, 5.85f, w);
            mask_arc(m, K(12.0f), K(18.4f), K(12.0f), 3.58f, 5.85f, w);
            mask_disc(m, K(12.0f), K(19.0f), K(1.5f));
            break;
        }
        case ICON_BATTERY: {
            /* Outline + terminal only; the inner charge bar is drawn as a
             * separate live widget so it reflects the current percentage. */
            mask_roundrect(m, K(2.4f), K(8.0f), K(16.0f), K(9.0f), K(2.4f),
                           w * 0.9f);
            mask_fill_roundrect(m, K(19.2f), K(10.6f), K(2.4f), K(3.8f), K(1.0f));
            break;
        }
        case ICON_BLUETOOTH: {
            /* Bluetooth rune: vertical stem with the two crossing strokes. */
            mask_line(m, K(12.0f), K(2.6f), K(12.0f), K(21.4f), w);
            mask_line(m, K(12.0f), K(2.6f), K(18.2f), K(8.0f), w);
            mask_line(m, K(18.2f), K(8.0f), K(5.8f), K(16.0f), w);
            mask_line(m, K(12.0f), K(21.4f), K(18.2f), K(16.0f), w);
            mask_line(m, K(18.2f), K(16.0f), K(5.8f), K(8.0f), w);
            break;
        }
        case ICON_SLASH: {
            /* Disabled/off overlay: one diagonal stroke across the glyph. */
            mask_line(m, K(4.2f), K(19.8f), K(19.8f), K(4.2f), w * 1.15f);
            break;
        }
        case ICON_SPEAKER: {
            /* Speaker body + two sound waves opening to the right. */
            float body[] = {K(3.0f), K(9.0f), K(7.4f), K(9.0f), K(12.2f),
                            K(4.6f), K(12.2f), K(19.4f), K(7.4f), K(15.0f),
                            K(3.0f), K(15.0f)};
            mask_poly(m, body, 6, w, true);
            mask_arc(m, K(13.0f), K(12.0f), K(4.2f), -0.95f, 0.95f, w);
            mask_arc(m, K(13.0f), K(12.0f), K(7.6f), -0.95f, 0.95f, w);
            break;
        }
        case ICON_BOLT: {
            /* Charging bolt centred over the battery body in the same
             * 24x24 design space as ICON_BATTERY. */
            float bolt[] = {
                K(12.9f), K(4.4f),
                K(6.7f), K(13.1f),
                K(10.1f), K(13.1f),
                K(8.4f), K(20.6f),
                K(15.0f), K(10.7f),
                K(11.6f), K(10.7f),
            };
            mask_fill_poly(m, bolt, 6);
            break;
        }
        case ICON_CLOCK: {
            mask_ring(m, K(12.0f), K(12.0f), K(8.1f), w);
            mask_line(m, K(12.0f), K(12.0f), K(12.0f), K(7.0f), w);
            mask_line(m, K(12.0f), K(12.0f), K(16.1f), K(14.3f), w);
            break;
        }
        case ICON_GAMEPAD: {
            /* Rounded controller body with a d-pad and two face buttons. */
            mask_roundrect(m, K(2.6f), K(7.0f), K(18.8f), K(11.0f), K(4.4f), w);
            mask_line(m, K(7.0f), K(10.4f), K(7.0f), K(14.6f), w * 0.95f);
            mask_line(m, K(4.9f), K(12.5f), K(9.1f), K(12.5f), w * 0.95f);
            mask_disc(m, K(15.8f), K(11.0f), K(1.25f));
            mask_disc(m, K(18.0f), K(13.4f), K(1.25f));
            break;
        }
        case ICON_GRID: {
            /* 3x3 app-grid tiles, matching the iiSU dock glyph. */
            for (int gy = 0; gy < 3; ++gy) {
                for (int gx = 0; gx < 3; ++gx) {
                    mask_fill_roundrect(m, K(4.4f + (float)gx * 5.4f),
                                        K(4.4f + (float)gy * 5.4f),
                                        K(3.8f), K(3.8f), K(1.0f));
                }
            }
            break;
        }
        default: break;
    }
#undef K
}

typedef struct {
    lv_image_dsc_t dsc;
    uint32_t *buf;
} IconImage;

static void icon_image_free(lv_event_t *e)
{
    IconImage *ii = lv_event_get_user_data(e);
    if (!ii) return;
    free(ii->buf);
    free(ii);
}

lv_obj_t *art_icon(lv_obj_t *parent, int size, int id)
{
    if (size < 8) size = 8;
    if (id < 0 || id >= ICON_COUNT) id = ICON_HOME;
    int mw = size * ICON_SS;
    Mask *m = mask_new(mw, mw);
    if (!m) return NULL;
    icon_draw(m, id, (float)mw / 24.0f);
    uint32_t *buf = mask_to_argb(m, size, size, ICON_SS, 0xFFFFFF);
    mask_free(m);
    if (!buf) return NULL;

    IconImage *ii = calloc(1, sizeof(*ii));
    if (!ii) {
        free(buf);
        return NULL;
    }
    ii->buf = buf;
    ii->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    ii->dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
    ii->dsc.header.w = (uint32_t)size;
    ii->dsc.header.h = (uint32_t)size;
    ii->dsc.header.stride = (uint32_t)(size * 4);
    ii->dsc.data = (const uint8_t *)buf;
    ii->dsc.data_size = (uint32_t)((size_t)size * (size_t)size * 4u);

    lv_obj_t *img = lv_image_create(parent);
    lv_image_set_src(img, &ii->dsc);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(img, icon_image_free, LV_EVENT_DELETE, ii);
    return img;
}

/* ───────────────────────── cover art ───────────────────────── */

typedef struct {
    uint32_t c0, c1, c2;
    int motif;
} ArtPal;

static const ArtPal ART[] = {
    /* 艾尔登法环: cold steel + old gold ring */
    {0xFF2C3B5C, 0xFF7D93B8, 0xFFE2C27A, 0},
    /* 原神: violet dusk + white sparks */
    {0xFF4A3F7E, 0xFFB9A8E4, 0xFFF3EEFF, 1},
    /* 星穹铁道: midnight + neon rails */
    {0xFF1B2450, 0xFF6D4F9E, 0xFF63D8FF, 2},
    /* 马里奥赛车: warm red + checker */
    {0xFF8E2B2B, 0xFFF0A05A, 0xFFFFE08A, 3},
    /* 王国之泪: deep teal + moon */
    {0xFF1E3B44, 0xFF7FA695, 0xFFF2E6B0, 4},
    /* 星空: space navy + stars */
    {0xFF101A3A, 0xFF43598F, 0xFFDCE8FF, 5},
    /* 极限竞速: racing green + speed */
    {0xFF12493F, 0xFF7FC9A0, 0xFFDFFFF2, 6},
    /* 牧场物语: sky + pasture */
    {0xFF4E8FC4, 0xFFA9D77E, 0xFFFFF2B8, 7},
};
#define ART_COUNT ((int)(sizeof(ART) / sizeof(ART[0])))

typedef struct {
    int w, h;
    uint32_t *buf;
    int idx;
} CoverCache;

static CoverCache g_covers[8];
static int g_cover_count;

void art_cover_cache_reset(void)
{
    for (int i = 0; i < g_cover_count; ++i) {
        free(g_covers[i].buf);
        g_covers[i].buf = NULL;
        g_covers[i].w = g_covers[i].h = 0;
    }
    g_cover_count = 0;
}

static void blend_px(uint32_t *buf, int w, int h, int x, int y, float r,
                     float g, float b, float a)
{
    if (x < 0 || y < 0 || x >= w || y >= h || a <= 0.0f) return;
    if (a > 1.0f) a = 1.0f;
    uint32_t *p = &buf[(size_t)y * (size_t)w + (size_t)x];
    float dr = (float)((*p >> 16) & 0xFF);
    float dg = (float)((*p >> 8) & 0xFF);
    float db = (float)(*p & 0xFF);
    *p = pack_argb(255, (int)(lerpf(dr, r, a) + 0.5f),
                   (int)(lerpf(dg, g, a) + 0.5f),
                   (int)(lerpf(db, b, a) + 0.5f));
}

static void cover_gradient(uint32_t *buf, int w, int h, const ArtPal *pal,
                           int seed)
{
    float c0r = (float)((pal->c0 >> 16) & 0xFF);
    float c0g = (float)((pal->c0 >> 8) & 0xFF);
    float c0b = (float)(pal->c0 & 0xFF);
    float c1r = (float)((pal->c1 >> 16) & 0xFF);
    float c1g = (float)((pal->c1 >> 8) & 0xFF);
    float c1b = (float)(pal->c1 & 0xFF);
    float c2r = (float)((pal->c2 >> 16) & 0xFF);
    float c2g = (float)((pal->c2 >> 8) & 0xFF);
    float c2b = (float)(pal->c2 & 0xFF);

    for (int y = 0; y < h; ++y) {
        float v = (float)y / (float)(h > 1 ? h - 1 : 1);
        for (int x = 0; x < w; ++x) {
            float u = (float)x / (float)(w > 1 ? w - 1 : 1);
            float t = clampf(0.58f * v + 0.42f * u, 0.0f, 1.0f);
            float r = lerpf(c0r, c1r, t);
            float g = lerpf(c0g, c1g, t);
            float b = lerpf(c0b, c1b, t);

            /* key light in the upper left */
            float dx = u - 0.28f, dy = v - 0.20f;
            float light = expf(-(dx * dx + dy * dy) * 5.2f) * 0.40f;
            r += (c2r - r) * light;
            g += (c2g - g) * light;
            b += (c2b - b) * light;

            /* soft cloudy structure */
            float n = fbm(u * 3.4f + (float)seed * 3.7f,
                          v * 3.4f + (float)seed * 1.9f, seed + 3, 4);
            float amt = (n - 0.5f) * 46.0f;
            r += amt;
            g += amt;
            b += amt * 1.05f;

            /* diagonal sheen */
            float s = u * 0.70f + v * 0.58f - 0.62f;
            float sheen = expf(-s * s * 46.0f) * 0.11f;
            r = lerpf(r, 255.0f, sheen);
            g = lerpf(g, 255.0f, sheen);
            b = lerpf(b, 255.0f, sheen);

            /* fine grain */
            float gn = (hash2f(x >> 1, y >> 1, seed * 7 + 11) - 0.5f) * 8.0f;
            r += gn;
            g += gn;
            b += gn;

            /* vignette */
            float vx = (u - 0.5f) * 1.62f, vy = (v - 0.5f) * 1.25f;
            float vg = 1.0f - 0.40f * (vx * vx + vy * vy);
            if (vg < 0.55f) vg = 0.55f;
            r *= vg;
            g *= vg;
            b *= vg;

            buf[(size_t)y * (size_t)w + (size_t)x] = pack_argb(255, (int)r,
                                                               (int)g, (int)b);
        }
    }
}

/* soft filled ellipse with a gaussian-ish edge */
static void soft_disc(uint32_t *buf, int w, int h, float cx, float cy,
                      float rx, float ry, uint32_t color, float alpha)
{
    int x0 = (int)((cx - rx) * w) - 2, x1 = (int)((cx + rx) * w) + 2;
    int y0 = (int)((cy - ry) * h) - 2, y1 = (int)((cy + ry) * h) + 2;
    float cr = (float)((color >> 16) & 0xFF);
    float cg = (float)((color >> 8) & 0xFF);
    float cb = (float)(color & 0xFF);
    for (int y = y0; y <= y1; ++y) {
        for (int x = x0; x <= x1; ++x) {
            float dx = ((float)x + 0.5f) / (float)w - cx;
            float dy = ((float)y + 0.5f) / (float)h - cy;
            float q = (dx * dx) / (rx * rx) + (dy * dy) / (ry * ry);
            float a = clampf(1.0f - q, 0.0f, 1.0f);
            a = a * a * alpha;
            blend_px(buf, w, h, x, y, cr, cg, cb, a);
        }
    }
}

static void cover_motif(uint32_t *buf, int w, int h, const ArtPal *pal,
                        int idx)
{
    int seed = idx * 31 + 5;
    switch (pal->motif) {
        case 0: { /* gold ring + drifting embers */
            float cx = 0.52f, cy = 0.40f;
            for (int i = 0; i < 26; ++i) {
                float a = (float)i / 26.0f * 6.2831853f;
                float rr = 0.225f + (hash2f(i, 1, seed) - 0.5f) * 0.012f;
                float px = cx + cosf(a) * rr * (float)w / (float)h;
                float py = cy + sinf(a) * rr;
                soft_disc(buf, w, h, px, py, 0.012f, 0.012f, 0xFFE8C878, 0.55f);
            }
            soft_disc(buf, w, h, 0.2f, 0.62f, 0.05f, 0.05f, 0xFFFFD98A, 0.30f);
            for (int i = 0; i < 30; ++i) {
                float u = hash2f(i, 7, seed);
                float v = 0.55f + hash2f(i, 8, seed) * 0.45f;
                soft_disc(buf, w, h, u, v, 0.008f, 0.008f, 0xFFFFDF9A,
                          0.15f + 0.3f * hash2f(i, 9, seed));
            }
            break;
        }
        case 1: { /* lavender sparks */
            for (int i = 0; i < 90; ++i) {
                float u = hash2f(i, 3, seed);
                float v = hash2f(i, 4, seed) * 0.92f;
                float r = 0.004f + hash2f(i, 5, seed) * 0.010f;
                soft_disc(buf, w, h, u, v, r, r, 0xFFFFFFFF,
                          0.25f + 0.45f * hash2f(i, 6, seed));
            }
            soft_disc(buf, w, h, 0.62f, 0.30f, 0.30f, 0.26f, 0xFFEADFFF, 0.22f);
            break;
        }
        case 2: { /* neon rails */
            for (int i = 0; i < 3; ++i) {
                float off = 0.18f + 0.23f * (float)i;
                for (int x = 0; x < w; ++x) {
                    float u = (float)x / (float)w;
                    float base = off + u * 0.16f;
                    for (int dy = -6; dy <= 6; ++dy) {
                        float v = base + (float)dy / (float)h;
                        int y = (int)(v * h);
                        float a = expf(-(float)(dy * dy) / 10.0f) * 0.40f;
                        uint32_t c = i == 1 ? 0xFFFF7BD0 : 0xFF6FE3FF;
                        blend_px(buf, w, h, x, y, (float)((c >> 16) & 0xFF),
                                 (float)((c >> 8) & 0xFF), (float)(c & 0xFF),
                                 a);
                    }
                }
            }
            soft_disc(buf, w, h, 0.5f, 0.52f, 0.34f, 0.12f, 0xFFB06BFF, 0.22f);
            break;
        }
        case 3: { /* checker + warm sun */
            int cell = w / 9;
            if (cell < 4) cell = 4;
            int rows = (int)(h * 0.34f) / cell + 1;
            for (int j = 0; j < rows; ++j) {
                for (int i = 0; i < 9; ++i) {
                    if (((i + j) & 1) == 0) {
                        for (int y = 0; y < cell; ++y) {
                            for (int x = 0; x < cell; ++x) {
                                int px = i * cell + x;
                                int py = h - (j + 1) * cell + y;
                                blend_px(buf, w, h, px, py, 255, 255, 255, 0.13f);
                            }
                        }
                    }
                }
            }
            soft_disc(buf, w, h, 0.72f, 0.24f, 0.20f, 0.20f, 0xFFFFE9A8, 0.40f);
            break;
        }
        case 4: { /* moon over layered hills */
            soft_disc(buf, w, h, 0.52f, 0.25f, 0.16f, 0.16f, 0xFFF6E7B4, 0.55f);
            soft_disc(buf, w, h, 0.52f, 0.25f, 0.30f, 0.30f, 0xFFF6E7B4, 0.10f);
            const uint32_t layers[3] = {0xFF24424C, 0xFF305058, 0xFF3E605C};
            for (int l = 0; l < 3; ++l) {
                float base = 0.70f + 0.09f * (float)l;
                for (int x = 0; x < w; ++x) {
                    float u = (float)x / (float)w;
                    float hh = base + 0.05f * sinf(u * 6.0f + (float)l * 1.7f) +
                               0.022f * sinf(u * 17.0f + (float)l);
                    int y0 = (int)(hh * h);
                    for (int y = y0; y < h; ++y)
                        blend_px(buf, w, h, x, y, (float)((layers[l] >> 16) & 0xFF),
                                 (float)((layers[l] >> 8) & 0xFF),
                                 (float)(layers[l] & 0xFF), 0.9f);
                }
            }
            break;
        }
        case 5: { /* starfield + nebula band */
            for (int i = 0; i < 110; ++i) {
                float u = hash2f(i, 11, seed);
                float v = hash2f(i, 12, seed);
                float r = 0.002f + hash2f(i, 13, seed) * 0.006f;
                soft_disc(buf, w, h, u, v, r, r, 0xFFFFFFFF,
                          0.2f + 0.7f * hash2f(i, 14, seed));
            }
            for (int i = 0; i < 14; ++i) {
                soft_disc(buf, w, h, 0.28f + 0.035f * (float)i,
                          0.55f + 0.012f * (float)i, 0.03f, 0.02f,
                          0xFF8FA9FF, 0.16f);
            }
            soft_disc(buf, w, h, 0.45f, 0.5f, 0.4f, 0.3f, 0xFF5A78C8, 0.14f);
            break;
        }
        case 6: { /* motion streaks */
            for (int i = 0; i < 22; ++i) {
                float v = 0.42f + 0.022f * (float)i;
                float len = 0.2f + hash2f(i, 21, seed) * 0.6f;
                float x0 = 0.5f - len * 0.5f;
                for (int x = 0; x < w; ++x) {
                    float u = (float)x / (float)w;
                    if (u < x0 || u > x0 + len) continue;
                    float fade = 1.0f - fabsf(u - (x0 + len * 0.5f)) / (len * 0.5f);
                    int y = (int)(v * h);
                    for (int dy = -3; dy <= 3; ++dy)
                        blend_px(buf, w, h, x, y + dy, 235, 255, 248,
                                 fade * expf(-(float)(dy * dy) / 4.0f) * 0.20f);
                }
            }
            soft_disc(buf, w, h, 0.35f, 0.62f, 0.28f, 0.16f, 0xFFB6FFE0, 0.18f);
            break;
        }
        case 7: { /* pasture hills + sun */
            soft_disc(buf, w, h, 0.74f, 0.20f, 0.12f, 0.12f, 0xFFFFF3C0, 0.65f);
            for (int x = 0; x < w; ++x) {
                float u = (float)x / (float)w;
                float hh = 0.62f + 0.055f * sinf(u * 4.4f + 0.6f) +
                           0.02f * sinf(u * 13.0f);
                int y0 = (int)(hh * h);
                for (int y = y0; y < h; ++y) {
                    float v = (float)(y - y0) / (float)(h - y0 + 1);
                    blend_px(buf, w, h, x, y, 92.0f - 24.0f * v,
                             150.0f - 36.0f * v, 78.0f - 20.0f * v, 0.78f);
                }
            }
            for (int i = 0; i < 26; ++i) {
                float u = hash2f(i, 31, seed);
                float v = 0.78f + hash2f(i, 32, seed) * 0.18f;
                soft_disc(buf, w, h, u, v, 0.007f, 0.007f,
                          (i & 1) ? 0xFFFFF0A8 : 0xFFFFD2E0, 0.6f);
            }
            break;
        }
        default: break;
    }
}

static uint32_t *cover_build(int w, int h, int idx)
{
    if (idx < 0 || idx >= ART_COUNT) idx = 0;
    uint32_t *buf = malloc((size_t)w * (size_t)h * 4u);
    if (!buf) return NULL;
    const ArtPal *pal = &ART[idx % ART_COUNT];
    cover_gradient(buf, w, h, pal, idx * 13 + 2);
    cover_motif(buf, w, h, pal, idx % ART_COUNT);
    return buf;
}

static uint32_t *cover_get(int w, int h, int idx)
{
    for (int i = 0; i < g_cover_count; ++i) {
        if (g_covers[i].idx == idx && g_covers[i].w == w && g_covers[i].h == h)
            return g_covers[i].buf;
    }
    if (g_cover_count >= (int)(sizeof(g_covers) / sizeof(g_covers[0]))) return NULL;
    uint32_t *buf = cover_build(w, h, idx);
    if (!buf) return NULL;
    g_covers[g_cover_count].idx = idx;
    g_covers[g_cover_count].w = w;
    g_covers[g_cover_count].h = h;
    g_covers[g_cover_count].buf = buf;
    g_cover_count++;
    return buf;
}

lv_obj_t *art_cover(lv_obj_t *parent, int x, int y, int w, int h, int idx)
{
    uint32_t *buf = cover_get(w, h, idx);
    if (!buf) return NULL;
    lv_obj_t *cv = lv_canvas_create(parent);
    lv_canvas_set_buffer(cv, buf, w, h, LV_COLOR_FORMAT_ARGB8888);
    lv_obj_set_pos(cv, x, y);
    lv_obj_set_size(cv, w, h);
    lv_obj_remove_flag(cv, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return cv;
}

static void scrim_delete_cb(lv_event_t *e)
{
    free(lv_event_get_user_data(e));
}

lv_obj_t *art_scrim(lv_obj_t *parent, int x, int y, int w, int h,
                    uint32_t color, int alpha_top, int alpha_bottom)
{
    typedef struct {
        lv_image_dsc_t dsc;
        uint32_t *buf;
    } Scrim;
    Scrim *s = calloc(1, sizeof(*s));
    if (!s) return NULL;
    uint32_t *buf = malloc((size_t)w * (size_t)h * 4u);
    if (!buf) {
        free(s);
        return NULL;
    }
    s->buf = buf;
    int cr = (int)((color >> 16) & 0xFF), cg = (int)((color >> 8) & 0xFF),
        cb = (int)(color & 0xFF);
    for (int yy = 0; yy < h; ++yy) {
        float t = (float)yy / (float)(h > 1 ? h - 1 : 1);
        int a = (int)(lerpf((float)alpha_top, (float)alpha_bottom, t) + 0.5f);
        uint32_t px = pack_argb(a, cr, cg, cb);
        for (int xx = 0; xx < w; ++xx)
            buf[(size_t)yy * (size_t)w + (size_t)xx] = px;
    }
    s->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    s->dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
    s->dsc.header.w = (uint32_t)w;
    s->dsc.header.h = (uint32_t)h;
    s->dsc.header.stride = (uint32_t)(w * 4);
    s->dsc.data = (const uint8_t *)buf;
    s->dsc.data_size = (uint32_t)((size_t)w * (size_t)h * 4u);
    lv_obj_t *img = lv_image_create(parent);
    lv_image_set_src(img, &s->dsc);
    lv_obj_set_pos(img, x, y);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(img, scrim_delete_cb, LV_EVENT_DELETE, s);
    return img;
}

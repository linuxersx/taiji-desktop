// SPDX-License-Identifier: GPL-3.0-or-later
#include "layout_home_util.h"
#include "../../third_party/lvgl/src/image/lv_image_decoder_private.h"

#include "theme.h"
#include "ui.h"
#include "ui_glass_art.h"
#include "i18n.h"
#include "util.h"

#include <limits.h>
#include <webp/decode.h>
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

int lh_px(float v) { return (int)lroundf(v); }
int lh_clamp_i(int v, int a, int b) { return v < a ? a : (v > b ? b : v); }
float lh_clamp_f(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }

uint32_t lh_color_mix(uint32_t a, uint32_t b, float t)
{
    t = lh_clamp_f(t, 0.0f, 1.0f);
    int ar = (int)((a >> 16) & 0xFF), ag = (int)((a >> 8) & 0xFF),
        ab = (int)(a & 0xFF);
    int br = (int)((b >> 16) & 0xFF), bg = (int)((b >> 8) & 0xFF),
        bb = (int)(b & 0xFF);
    int r = (int)lroundf((float)ar + ((float)br - (float)ar) * t);
    int g = (int)lroundf((float)ag + ((float)bg - (float)ag) * t);
    int bl = (int)lroundf((float)ab + ((float)bb - (float)ab) * t);
    return (a & 0xFF000000u) | ((uint32_t)lh_clamp_i(r, 0, 255) << 16) |
           ((uint32_t)lh_clamp_i(g, 0, 255) << 8) |
           (uint32_t)lh_clamp_i(bl, 0, 255);
}

uint32_t lh_glass_tint_color(int idx)
{
    switch (idx) {
        case 1: return 0xFF4FC3FF; /* ice blue */
        case 2: return 0xFF9B6BFF; /* violet */
        case 3: return 0xFFFF79B8; /* sakura pink */
        case 4: return 0xFF4FE3A1; /* emerald */
        case 5: return 0xFFFFC56B; /* warm gold */
        default: return 0;
    }
}

uint32_t lh_glass_tint_panel(uint32_t base, int idx, bool light)
{
    uint32_t tint = lh_glass_tint_color(idx);
    if (!tint) return base;
    return lh_color_mix(base, tint, light ? 0.16f : 0.28f);
}

int lh_glass_alpha(int percent)
{
    if (percent < 20) percent = 20;
    if (percent > 100) percent = 100;
    int a = (percent * 255 + 50) / 100;
    if (a < 30) a = 30;
    if (a > 255) a = 255;
    return a;
}

float lh_layout_scale(App *app, int h)
{
    float zoom = app ? (float)app_effective_ui_scale(app) / 150.0f : 1.0f;
    zoom = lh_clamp_f(zoom, 0.60f, 2.0f);
    return lh_clamp_f(fmaxf((float)h / 1080.0f, 0.25f), 0.60f, 2.6f) * zoom;
}

void lh_colors(HomeColors *c)
{
    if (!c) return;
    c->dark = !PAL.is_light;
    c->bg = PAL.bg;
    c->panel = PAL.surface;
    c->card = PAL.card;
    c->text = PAL.text;
    c->muted = PAL.text2;
    c->accent = PAL.accent;
    c->line = PAL.border;
    c->danger = PAL.danger;
}

lv_obj_t *lh_box(lv_obj_t *parent, int x, int y, int w, int h, int r,
                 uint32_t color, lv_opa_t opa)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w > 0 ? w : 1, h > 0 ? h : 1);
    lv_obj_set_style_radius(o, r, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(o, opa, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

lv_obj_t *lh_outline(lv_obj_t *parent, int x, int y, int w, int h, int r,
                     uint32_t color, int border_w, uint32_t border_color,
                     lv_opa_t border_opa)
{
    lv_obj_t *o = lh_box(parent, x, y, w, h, r, color, LV_OPA_COVER);
    lv_obj_set_style_border_width(o, border_w, 0);
    lv_obj_set_style_border_color(o, lv_color_hex(border_color), 0);
    lv_obj_set_style_border_opa(o, border_opa, 0);
    return o;
}

lv_obj_t *lh_label(lv_obj_t *parent, const char *text, const lv_font_t *font,
                   uint32_t color, lv_opa_t opa, int x, int y, int w, int h,
                   lv_text_align_t align)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_remove_style_all(l);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_label_set_text(l, text ? tr(text) : "");
    if (font) lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_style_text_opa(l, opa, 0);
    lv_obj_set_style_text_align(l, align, 0);
    int lh = font ? font->line_height : h;
    if (font && h > lh && lh > 0) {
        y += (h - lh) / 2;
        h = lh;
    }
    lv_obj_set_pos(l, x, y);
    lv_obj_set_size(l, w > 0 ? w : 1, h > 0 ? h : 1);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    return l;
}

lv_obj_t *lh_icon(lv_obj_t *parent, int x, int y, int size, int icon,
                  uint32_t color, lv_opa_t opa)
{
    lv_obj_t *img = art_icon(parent, size > 1 ? size : 1, icon);
    if (!img) return NULL;
    lv_obj_set_pos(img, x, y);
    lv_obj_set_style_image_opa(img, opa, 0);
    lv_obj_set_style_image_recolor(img, lv_color_hex(color), 0);
    lv_obj_set_style_image_recolor_opa(img, LV_OPA_COVER, 0);
    return img;
}

void lh_title_with_lock(lv_obj_t *parent, const Game *g, const char *text,
                        const lv_font_t *font, uint32_t color, lv_opa_t opa,
                        int x, int y, int w, int h, lv_text_align_t align)
{
    if (!parent) return;
    if (!g || !g->fixed || !text) {
        lh_label(parent, text, font, color, opa, x, y, w, h, align);
        return;
    }
    char buf[256];
    snprintf(buf, sizeof(buf), "%s", tr(text));
    int lh = font ? font->line_height : h;
    int isz = lh_px((float)lh * 0.78f);
    if (isz < 12) isz = 12;
    if (isz > 28) isz = 28;
    int gap = lh_px(4.0f);
    int tw = ui_text_width(buf, strlen(buf), font, 0);
    int max_tw = w - isz - gap - lh_px(4.0f);
    if (max_tw < 20) max_tw = 20;
    if (tw > max_tw) tw = max_tw;
    int total = tw + gap + isz;
    int tx = x;
    if (align == LV_TEXT_ALIGN_CENTER) tx = x + (w - total) / 2;
    else if (align == LV_TEXT_ALIGN_RIGHT) tx = x + w - total;
    if (tx < x) tx = x;
    lh_label(parent, text, font, color, opa, tx, y, tw, h,
             align == LV_TEXT_ALIGN_LEFT ? LV_TEXT_ALIGN_LEFT : LV_TEXT_ALIGN_CENTER);
    int iy = y + h / 2 - isz / 2;
    lh_icon(parent, tx + tw + gap, iy, isz, ICON_LOCK, color, opa);
}
const char *lh_game_name(const Game *g)
{
    return (g && g->name && g->name[0]) ? g->name : "未命名";
}

const char *lh_platform_name(App *app, const char *id)
{
    if (!id || !*id) return "";
    if (app) {
        for (int i = 0; i < app->library.platform_count; i++) {
            const Platform *p = &app->library.platforms[i];
            if (p->id && strcmp(p->id, id) == 0) {
                if (p->name && p->name[0]) return p->name;
                if (p->short_name && p->short_name[0]) return p->short_name;
            }
        }
    }
    return id;
}

const char *lh_art_path(const Game *g, bool use_logo)
{
    if (!g) return NULL;
    if (use_logo && g->logo_path && g->logo_path[0] && file_exists(g->logo_path))
        return g->logo_path;
    return game_cover_path(g);
}

static void cover_fallback(lv_obj_t *parent, const Game *g, int w, int h,
                           int radius, const lv_font_t *font, uint32_t text_color)
{
    uint32_t base = platform_accent(g ? g->platform_id : NULL);
    uint32_t dark = (base & 0x00FEFEFE) >> 1;
    lv_obj_t *bg = lh_box(parent, 0, 0, w, h, radius, base, LV_OPA_COVER);
    lv_obj_set_style_bg_grad_color(bg, lv_color_hex(dark), 0);
    lv_obj_set_style_bg_grad_dir(bg, LV_GRAD_DIR_VER, 0);
    char initials[8] = "?";
    const char *name = lh_game_name(g);
    if (name[0]) {
        unsigned char c0 = (unsigned char)name[0];
        int n = (c0 >= 0x80) ? 3 : 1;
        int len = (int)strlen(name);
        if (len > n) n += ((unsigned char)name[n] >= 0x80) ? 3 : 1;
        if (n > (int)sizeof(initials) - 1) n = (int)sizeof(initials) - 1;
        memcpy(initials, name, (size_t)n);
        initials[n] = '\0';
    }
    lh_label(parent, initials, font ? font : FONT_XL, text_color, 255, 0, 0,
             w, h, LV_TEXT_ALIGN_CENTER);
}

lv_obj_t *lh_cover(lv_obj_t *parent, const Game *g, int x, int y, int w, int h,
                   int radius, bool contain, bool use_logo,
                   const lv_font_t *fallback_font, uint32_t fallback_text)
{
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    lv_obj_t *c = lh_box(parent, x, y, w, h, radius, 0xFF101827, LV_OPA_COVER);
    lv_obj_set_style_clip_corner(c, true, 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    const char *path = lh_art_path(g, use_logo);
    bool drawn = false;
    if (path && *path && file_exists(path)) {
        char *src = ui_img_src(path);
        if (src) {
            lv_obj_t *img = lv_image_create(c);
            lv_obj_remove_style_all(img);
            lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_pos(img, 0, 0);
            lv_obj_set_size(img, w, h);
            lv_image_set_src(img, src);
            lv_image_set_inner_align(img, contain ? LV_IMAGE_ALIGN_CONTAIN
                                                   : LV_IMAGE_ALIGN_COVER);
            free(src);
            drawn = true;
        }
    }
    if (!drawn) cover_fallback(c, g, w, h, radius, fallback_font, fallback_text);
    return c;
}

typedef struct LhCoverCache {
    char *path;
    int w, h;
    uint32_t *px;
    lv_image_dsc_t dsc;
    bool ready;
    bool failed;
    bool queued;
    struct LhCoverCache *next;
} LhCoverCache;

typedef struct LhCoverJob {
    LhCoverCache *entry;
    struct LhCoverJob *next;
} LhCoverJob;

static LhCoverCache *g_cover_cache;
static LhCoverJob *g_cover_jobs_head;
static LhCoverJob *g_cover_jobs_tail;
static pthread_mutex_t g_cover_mu = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t g_cover_cv = PTHREAD_COND_INITIALIZER;
static bool g_cover_workers_started;
static bool g_cover_paused;
static bool g_cover_pause_state;

static bool lh_cover_path_is_webp(const char *path)
{
    if (!path) return false;
    size_t n = strlen(path);
    return n > 5 && strcmp(path + n - 5, ".webp") == 0;
}

static uint32_t *lh_cover_decode_webp(const char *path, int w, int h)
{
    size_t fsz = 0;
    char *data = read_file(path, &fsz);
    if (!data || fsz == 0) {
        free(data);
        return NULL;
    }
    uint32_t *px = NULL;
    int iw = 0, ih = 0;
    if (WebPGetInfo((const uint8_t *)data, fsz, &iw, &ih)) {
        uint32_t *buf = (uint32_t *)malloc((size_t)w * (size_t)h * 4u);
        if (buf) {
            WebPDecoderConfig cfg;
            WebPInitDecoderConfig(&cfg);
            cfg.output.colorspace = MODE_BGRA;
            cfg.options.use_scaling = 1;
            cfg.options.scaled_width = w;
            cfg.options.scaled_height = h;
            cfg.output.is_external_memory = 1;
            cfg.output.u.RGBA.rgba = (uint8_t *)buf;
            cfg.output.u.RGBA.stride = w * 4;
            cfg.output.u.RGBA.size = (size_t)w * (size_t)h * 4u;
            VP8StatusCode st = WebPDecode((const uint8_t *)data, fsz, &cfg);
            if (st == VP8_STATUS_OK && cfg.output.width == w &&
                cfg.output.height == h)
                px = buf;
            else
                free(buf);
        }
    }
    free(data);
    return px;
}

static uint32_t *lh_cover_resize(const uint8_t *src, int sw, int sh, int sstride,
                                 int dw, int dh)
{
    if (!src || sw <= 0 || sh <= 0 || dw <= 0 || dh <= 0) return NULL;
    uint32_t *out = (uint32_t *)malloc((size_t)dw * (size_t)dh * 4u);
    if (!out) return NULL;
    float scale = (float)dw / (float)sw;
    float sy = (float)dh / (float)sh;
    if (sy > scale) scale = sy;
    float vis_w = (float)dw / scale;
    float vis_h = (float)dh / scale;
    float ox = ((float)sw - vis_w) * 0.5f;
    float oy = ((float)sh - vis_h) * 0.5f;
    for (int y = 0; y < dh; y++) {
        float fy = oy + ((float)y + 0.5f) / scale - 0.5f;
        if (fy < 0.0f) fy = 0.0f;
        if (fy > (float)(sh - 1)) fy = (float)(sh - 1);
        int y0 = (int)fy;
        int y1 = y0 + 1 < sh ? y0 + 1 : y0;
        float wy = fy - (float)y0;
        const uint8_t *row0 = src + (size_t)y0 * (size_t)sstride;
        const uint8_t *row1 = src + (size_t)y1 * (size_t)sstride;
        uint32_t *dst = out + (size_t)y * (size_t)dw;
        for (int x = 0; x < dw; x++) {
            float fx = ox + ((float)x + 0.5f) / scale - 0.5f;
            if (fx < 0.0f) fx = 0.0f;
            if (fx > (float)(sw - 1)) fx = (float)(sw - 1);
            int x0 = (int)fx;
            int x1 = x0 + 1 < sw ? x0 + 1 : x0;
            float wx = fx - (float)x0;
            float w00 = (1.0f - wx) * (1.0f - wy);
            float w10 = wx * (1.0f - wy);
            float w01 = (1.0f - wx) * wy;
            float w11 = wx * wy;
            uint32_t p00 = *(const uint32_t *)(row0 + (size_t)x0 * 4u);
            uint32_t p10 = *(const uint32_t *)(row0 + (size_t)x1 * 4u);
            uint32_t p01 = *(const uint32_t *)(row1 + (size_t)x0 * 4u);
            uint32_t p11 = *(const uint32_t *)(row1 + (size_t)x1 * 4u);
            float a00 = (float)((p00 >> 24) & 0xFFu) * w00;
            float a10 = (float)((p10 >> 24) & 0xFFu) * w10;
            float a01 = (float)((p01 >> 24) & 0xFFu) * w01;
            float a11 = (float)((p11 >> 24) & 0xFFu) * w11;
            float sa = a00 + a10 + a01 + a11;
            if (sa < 0.5f) {
                dst[x] = 0;
                continue;
            }
            float sr = ((float)((p00 >> 16) & 0xFFu) * a00 +
                        (float)((p10 >> 16) & 0xFFu) * a10 +
                        (float)((p01 >> 16) & 0xFFu) * a01 +
                        (float)((p11 >> 16) & 0xFFu) * a11) / sa;
            float sg = ((float)((p00 >> 8) & 0xFFu) * a00 +
                        (float)((p10 >> 8) & 0xFFu) * a10 +
                        (float)((p01 >> 8) & 0xFFu) * a01 +
                        (float)((p11 >> 8) & 0xFFu) * a11) / sa;
            float sb = ((float)(p00 & 0xFFu) * a00 +
                        (float)(p10 & 0xFFu) * a10 +
                        (float)(p01 & 0xFFu) * a01 +
                        (float)(p11 & 0xFFu) * a11) / sa;
            uint32_t oa = (uint32_t)(sa + 0.5f);
            if (oa > 255u) oa = 255u;
            uint32_t rr = (uint32_t)(sr + 0.5f);
            uint32_t gg = (uint32_t)(sg + 0.5f);
            uint32_t bb = (uint32_t)(sb + 0.5f);
            if (rr > 255u) rr = 255u;
            if (gg > 255u) gg = 255u;
            if (bb > 255u) bb = 255u;
            dst[x] = (oa << 24) | (rr << 16) | (gg << 8) | bb;
        }
    }
    return out;
}

static uint32_t *lh_cover_decode_lvgl(const char *path, int w, int h)
{
    char src[PATH_MAX + 4];
    snprintf(src, sizeof(src), "A:%s", path);
    lv_image_decoder_dsc_t dsc;
    memset(&dsc, 0, sizeof(dsc));
    lv_image_decoder_args_t args;
    memset(&args, 0, sizeof(args));
    /* Callers decode files by path to snapshot their pixels (avatar
     * normalization/caching).  Bypass LVGL's path-keyed image cache so a
     * replaced file at the same path (e.g. AccountsService icon) is never
     * decoded from stale cached pixels. */
    args.no_cache = true;
    uint32_t *px = NULL;
    if (lv_image_decoder_open(&dsc, (const void *)src, &args) == LV_RESULT_OK &&
        dsc.decoded) {
        const lv_draw_buf_t *db = dsc.decoded;
        if (db->data && db->header.cf == LV_COLOR_FORMAT_ARGB8888 &&
            db->header.w > 0 && db->header.h > 0) {
            px = lh_cover_resize(db->data, (int)db->header.w,
                                 (int)db->header.h, (int)db->header.stride,
                                 w, h);
        }
        lv_image_decoder_close(&dsc);
    }
    return px;
}

uint32_t *lh_image_decode_cover_square(const char *path, int size)
{
    if (!path || !*path || size < 1) return NULL;
    uint32_t *px = lh_cover_decode_webp(path, size, size);
    if (!px) px = lh_cover_decode_lvgl(path, size, size);
    return px;
}

static void lh_cover_fill_dsc(LhCoverCache *e, uint32_t *px)
{
    e->px = px;
    memset(&e->dsc, 0, sizeof(e->dsc));
    e->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    e->dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
    e->dsc.header.flags = 0;
    e->dsc.header.w = (uint32_t)e->w;
    e->dsc.header.h = (uint32_t)e->h;
    e->dsc.header.stride = (uint32_t)(e->w * 4);
    e->dsc.data_size = (uint32_t)((size_t)e->w * (size_t)e->h * 4u);
    e->dsc.data = (const uint8_t *)px;
}

static LhCoverCache *lh_cover_find_locked(const char *path, int w, int h)
{
    for (LhCoverCache *e = g_cover_cache; e; e = e->next)
        if (e->w == w && e->h == h && strcmp(e->path, path) == 0) return e;
    return NULL;
}

static void *lh_cover_worker(void *arg)
{
    (void)arg;
    /* One background decoder is plenty: the main thread consumes at most
     * one cached cover per frame, while decoding takes ~4 ms.  Lower its
     * scheduling priority so it never competes with the UI thread. */
    nice(10);
    for (;;) {
        pthread_mutex_lock(&g_cover_mu);
        while (!g_cover_jobs_head || g_cover_paused)
            pthread_cond_wait(&g_cover_cv, &g_cover_mu);
        LhCoverJob *job = g_cover_jobs_head;
        g_cover_jobs_head = job->next;
        if (!g_cover_jobs_head) g_cover_jobs_tail = NULL;
        LhCoverCache *e = job->entry;
        free(job);
        pthread_mutex_unlock(&g_cover_mu);
        uint32_t *px = lh_cover_decode_webp(e->path, e->w, e->h);
        pthread_mutex_lock(&g_cover_mu);
        if (px) {
            lh_cover_fill_dsc(e, px);
            e->ready = true;
        } else {
            e->failed = true;
        }
        pthread_cond_broadcast(&g_cover_cv);
        pthread_mutex_unlock(&g_cover_mu);
    }
    return NULL;
}

static void lh_cover_enqueue_locked(LhCoverCache *e)
{
    if (!g_cover_workers_started) {
        g_cover_workers_started = true;
        pthread_t th;
        if (pthread_create(&th, NULL, lh_cover_worker, NULL) == 0)
            pthread_detach(th);
    }
    LhCoverJob *job = (LhCoverJob *)calloc(1, sizeof(*job));
    if (!job) {
        e->failed = true;
        return;
    }
    job->entry = e;
    e->queued = true;
    if (g_cover_jobs_tail) g_cover_jobs_tail->next = job;
    else g_cover_jobs_head = job;
    g_cover_jobs_tail = job;
    pthread_cond_broadcast(&g_cover_cv);
}

bool lh_cover_is_webp(const char *path)
{
    return lh_cover_path_is_webp(path);
}

void lh_cover_prefetch(const char *path, int w, int h)
{
    if (!path || !*path || w < 1 || h < 1 || !lh_cover_path_is_webp(path))
        return;
    pthread_mutex_lock(&g_cover_mu);
    LhCoverCache *e = lh_cover_find_locked(path, w, h);
    if (!e) {
        e = (LhCoverCache *)calloc(1, sizeof(*e));
        if (e) {
            e->path = xstrdup(path);
            if (!e->path) {
                free(e);
                e = NULL;
            } else {
                e->w = w;
                e->h = h;
                e->next = g_cover_cache;
                g_cover_cache = e;
            }
        }
    }
    if (e && !e->ready && !e->failed && !e->queued)
        lh_cover_enqueue_locked(e);
    pthread_mutex_unlock(&g_cover_mu);
}

void lh_cover_set_prefetch_paused(bool paused)
{
    if (g_cover_pause_state == paused) return;
    g_cover_pause_state = paused;
    pthread_mutex_lock(&g_cover_mu);
    g_cover_paused = paused;
    if (!paused) pthread_cond_broadcast(&g_cover_cv);
    pthread_mutex_unlock(&g_cover_mu);
}

bool lh_cover_ready(const char *path, int w, int h)
{
    if (!path || !*path || !lh_cover_path_is_webp(path)) return false;
    pthread_mutex_lock(&g_cover_mu);
    LhCoverCache *e = lh_cover_find_locked(path, w, h);
    bool ready = e && e->ready;
    pthread_mutex_unlock(&g_cover_mu);
    return ready;
}

const uint32_t *lh_cover_ready_pixels(const char *path, int w, int h)
{
    if (!path || !*path || w < 1 || h < 1 ||
        !lh_cover_path_is_webp(path))
        return NULL;
    pthread_mutex_lock(&g_cover_mu);
    LhCoverCache *e = lh_cover_find_locked(path, w, h);
    const uint32_t *px = (e && e->ready) ? e->px : NULL;
    pthread_mutex_unlock(&g_cover_mu);
    return px;
}

static LhCoverCache *lh_cover_get_or_decode(const char *path, int w, int h)
{
    /* Synchronous decode waiters must never block behind a paused prefetch
     * worker (e.g. a software-fallback drag while the gesture pause is on). */
    if (g_cover_pause_state) lh_cover_set_prefetch_paused(false);
    if (lh_cover_path_is_webp(path)) {
        pthread_mutex_lock(&g_cover_mu);
        LhCoverCache *e = lh_cover_find_locked(path, w, h);
        if (e && e->ready) {
            pthread_mutex_unlock(&g_cover_mu);
            return e;
        }
        if (e && e->failed) {
            pthread_mutex_unlock(&g_cover_mu);
            return NULL;
        }
        if (!e) {
            e = (LhCoverCache *)calloc(1, sizeof(*e));
            if (e) {
                e->path = xstrdup(path);
                if (!e->path) {
                    free(e);
                    e = NULL;
                } else {
                    e->w = w;
                    e->h = h;
                    e->next = g_cover_cache;
                    g_cover_cache = e;
                }
            }
        }
        if (e && !e->queued && !e->failed)
            lh_cover_enqueue_locked(e);
        while (e && !e->ready && !e->failed)
            pthread_cond_wait(&g_cover_cv, &g_cover_mu);
        LhCoverCache *ret = (e && e->ready) ? e : NULL;
        pthread_mutex_unlock(&g_cover_mu);
        return ret;
    }
    LhCoverCache *e = (LhCoverCache *)calloc(1, sizeof(*e));
    if (!e) return NULL;
    e->path = xstrdup(path);
    e->w = w;
    e->h = h;
    if (!e->path) {
        free(e);
        return NULL;
    }
    uint32_t *px = lh_cover_decode_lvgl(path, w, h);
    if (!px) {
        free(e->path);
        free(e);
        return NULL;
    }
    lh_cover_fill_dsc(e, px);
    e->ready = true;
    pthread_mutex_lock(&g_cover_mu);
    e->next = g_cover_cache;
    g_cover_cache = e;
    pthread_mutex_unlock(&g_cover_mu);
    return e;
}

lv_obj_t *lh_cover_cached(lv_obj_t *parent, const Game *g, int x, int y,
                          int w, int h, int radius, bool contain,
                          bool use_logo, const lv_font_t *fallback_font,
                          uint32_t fallback_text)
{
    if (contain || w < 1 || h < 1)
        return lh_cover(parent, g, x, y, w, h, radius, contain, use_logo,
                        fallback_font, fallback_text);
    const char *path = lh_art_path(g, use_logo);
    if (!path || !*path || !file_exists(path))
        return lh_cover(parent, g, x, y, w, h, radius, contain, use_logo,
                        fallback_font, fallback_text);
    LhCoverCache *e = lh_cover_get_or_decode(path, w, h);
    if (!e || !e->dsc.data)
        return lh_cover(parent, g, x, y, w, h, radius, contain, use_logo,
                        fallback_font, fallback_text);
    lv_obj_t *c = lh_box(parent, x, y, w, h, radius, 0xFF101827, LV_OPA_COVER);
    lv_obj_set_style_clip_corner(c, true, 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *img = lv_image_create(c);
    lv_obj_remove_style_all(img);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(img, 0, 0);
    lv_obj_set_size(img, w, h);
    lv_image_set_src(img, &e->dsc);
    lv_image_set_inner_align(img, LV_IMAGE_ALIGN_COVER);
    return c;
}

void lh_avatar_badge(App *app, lv_obj_t *parent, int x, int y, int d,
                     uint32_t accent, uint32_t accent2)
{
    if (!parent || d < 8) return;
    int bw = d / 26;
    if (bw < 2) bw = 2;
    /* A configured avatar replaces the default badge completely: fill the
     * whole circle with the picture (white rim only), never draw the blue
     * default gradient/silhouette underneath or as a thick ring around it. */
    if (app && app->avatar_path[0] && file_exists(app->avatar_path)) {
        char *src = ui_img_src(app->avatar_path);
        if (src) {
            lv_obj_t *wrap = lh_box(parent, x, y, d, d, d / 2, 0xFFFFFF,
                                    LV_OPA_TRANSP);
            lv_obj_set_style_clip_corner(wrap, true, 0);
            lv_obj_set_style_border_width(wrap, bw, 0);
            lv_obj_set_style_border_color(wrap, lv_color_hex(0xFFFFFFFF), 0);
            lv_obj_set_style_border_opa(wrap,
                                        PAL.is_light ? 235 : 140, 0);
            lv_obj_remove_flag(wrap, LV_OBJ_FLAG_CLICKABLE |
                                     LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_t *img = lv_image_create(wrap);
            lv_obj_remove_style_all(img);
            lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE |
                                    LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_pos(img, 0, 0);
            lv_obj_set_size(img, d, d);
            lv_image_set_src(img, src);
            lv_image_set_inner_align(img, LV_IMAGE_ALIGN_COVER);
            free(src);
            return;
        }
    }
    lv_obj_t *ring = lh_box(parent, x, y, d, d, d / 2, accent, LV_OPA_COVER);
    lv_obj_set_style_bg_grad_color(ring, lv_color_hex(accent2), 0);
    lv_obj_set_style_bg_grad_dir(ring, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_border_width(ring, bw, 0);
    lv_obj_set_style_border_color(ring, lv_color_hex(0xFFFFFFFF), 0);
    lv_obj_set_style_border_opa(ring, PAL.is_light ? 235 : 120, 0);
    lv_obj_remove_flag(ring, LV_OBJ_FLAG_CLICKABLE);
    int inset = d / 19;
    if (inset < 2) inset = 2;
    int inner_d = d - inset * 2;
    lv_obj_t *inner = lh_box(ring, inset, inset, inner_d, inner_d,
                             inner_d / 2, accent, LV_OPA_COVER);
    lv_obj_set_style_bg_grad_color(inner, lv_color_hex(accent2), 0);
    lv_obj_set_style_bg_grad_dir(inner, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_clip_corner(inner, true, 0);
    lv_obj_remove_flag(inner, LV_OBJ_FLAG_CLICKABLE);
    int head_d = (int)(inner_d * 0.30f);
    if (head_d < 4) head_d = 4;
    lv_obj_t *head = lh_box(inner, (inner_d - head_d) / 2,
                            (int)(inner_d * 0.17f), head_d, head_d,
                            LV_RADIUS_CIRCLE, 0xFFFFFF, 242);
    lv_obj_remove_flag(head, LV_OBJ_FLAG_CLICKABLE);
    int torso_w = (int)(inner_d * 0.60f);
    int torso_h = (int)(inner_d * 0.40f);
    lv_obj_t *torso = lh_box(inner, (inner_d - torso_w) / 2,
                             (int)(inner_d * 0.53f), torso_w, torso_h,
                             (int)(inner_d * 0.17f), 0xFFFFFF, 242);
    lv_obj_remove_flag(torso, LV_OBJ_FLAG_CLICKABLE);
}

static bool lh_draw_wallpaper_path(const char *custom,
                                   const char *theme_image, lv_obj_t *parent,
                                   int w, int h, int dim_percent,
                                   bool allow_theme_default)
{
    if (!parent || w <= 0 || h <= 0) return false;
    char path[PATH_MAX];
    path[0] = '\0';
    if (custom && *custom && file_exists(custom)) {
        snprintf(path, sizeof(path), "%s", custom);
    } else if (theme_image && *theme_image && file_exists(theme_image)) {
        snprintf(path, sizeof(path), "%s", theme_image);
    } else if (allow_theme_default) {
        const char *root = taiji_asset_root();
        if (root && *root) {
            snprintf(path, sizeof(path), "%s/wallpapers/%s", root,
                     PAL.is_light ? "wiiu-light.png" : "wiiu-dark.png");
            if (!file_exists(path)) {
                snprintf(path, sizeof(path), "%s/wallpapers/%s", root,
                         PAL.is_light ? "paper-white.png" : "deep-space.png");
            }
        }
    }
    if (!path[0] || !file_exists(path)) return false;
    char *src = ui_img_src(path);
    if (!src) return false;
    lv_obj_t *img = lv_image_create(parent);
    lv_obj_remove_style_all(img);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(img, 0, 0);
    lv_obj_set_size(img, w, h);
    lv_image_set_src(img, src);
    lv_image_set_inner_align(img, LV_IMAGE_ALIGN_COVER);
    free(src);
    int dim = dim_percent;
    if (dim < 0) dim = 0;
    if (dim > 100) dim = 100;
    if (dim > 0) {
        lv_obj_t *ov = lh_box(parent, 0, 0, w, h, 0,
                              PAL.is_light ? 0xFFF2F8FF : 0xFF070C1A,
                              (lv_opa_t)((dim * 255 + 50) / 100));
        lv_obj_remove_flag(ov, LV_OBJ_FLAG_CLICKABLE);
    }
    return true;
}

bool lh_draw_wallpaper(App *app, lv_obj_t *parent, int w, int h,
                       int dim_percent, bool allow_theme_default)
{
    const char *custom = app && app->config.wallpaper_path
                             ? app->config.wallpaper_path : NULL;
    const ThemeStyle *ts = theme_style();
    const char *theme_image = ts && ts->wallpaper[0] ? ts->wallpaper : NULL;
    return lh_draw_wallpaper_path(custom, theme_image, parent, w, h,
                                  dim_percent, allow_theme_default);
}

bool lh_draw_lock_wallpaper(App *app, lv_obj_t *parent, int w, int h,
                            int dim_percent, bool allow_theme_default)
{
    const char *custom = app && app->config.lock_wallpaper_path
                             ? app->config.lock_wallpaper_path : NULL;
    const ThemeStyle *ts = theme_style();
    const char *theme_image = ts
        ? (ts->lock_wallpaper[0] ? ts->lock_wallpaper
                                 : (ts->wallpaper[0] ? ts->wallpaper : NULL))
        : NULL;
    return lh_draw_wallpaper_path(custom, theme_image, parent, w, h,
                                  dim_percent, allow_theme_default);
}

void lh_home_prepare(App *app, lv_obj_t **root_out, int *w_out, int *h_out)
{
    lv_obj_t *root = app->ui.root;
    int w = app->backend.width > 0 ? app->backend.width : app->layout.w;
    int h = app->backend.height > 0 ? app->backend.height : app->layout.h;
    ui_focus_forget_all();
    ui_overview_forget_widgets();
    lv_obj_clean(root);
    lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, 0);
    ui_page_glass_backdrop(app);
    if (root_out) *root_out = root;
    if (w_out) *w_out = w;
    if (h_out) *h_out = h;
}

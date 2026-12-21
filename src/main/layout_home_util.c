// SPDX-License-Identifier: GPL-3.0-or-later
#include "layout_home_util.h"

#include "theme.h"
#include "ui.h"
#include "ui_glass_art.h"
#include "i18n.h"
#include "util.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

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

bool lh_draw_wallpaper(App *app, lv_obj_t *parent, int w, int h,
                       int dim_percent, bool allow_theme_default)
{
    if (!parent || w <= 0 || h <= 0) return false;
    char path[PATH_MAX];
    path[0] = '\0';
    const char *custom = app && app->config.wallpaper_path
                             ? app->config.wallpaper_path : NULL;
    if (custom && *custom && file_exists(custom)) {
        snprintf(path, sizeof(path), "%s", custom);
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

// SPDX-License-Identifier: GPL-3.0-or-later
/* Reusable liquid-glass components.
 *
 * These wrap the same primitives the desktop shell uses (baked backdrop glass,
 * theme palette, presenter-drawn focus frame) so new pages do not re-implement
 * the material by hand.
 */
#include "ui_glass_components.h"
#include "ui_glass_backdrop.h"

#include "app.h"
#include "theme.h"
#include "ui.h"
#include "util.h"
#include "i18n.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

lv_obj_t *ui_comp_card(lv_obj_t *parent, int x, int y, int w, int h, int radius)
{
    if (!parent) return NULL;
    if (radius <= 0) radius = 18;
    lv_obj_t *c = ui_glass_card(parent, x, y, w, h, radius);
    if (!c) return NULL;
    /* Opaque base under the baked glass image.  The canvas is normally fully
     * opaque, but if a bake is ever skipped the card must not let the previous
     * page show through its translucent card style. */
    lv_obj_set_style_bg_color(c, lv_color_hex(PAL.surface), 0);
    /* With presenter glass the card's material is drawn under the content
     * layer; an opaque base here would cover it and read as a black tile. */
    lv_obj_set_style_bg_opa(c, backdrop_presenter_glass_active()
                               ? 64 : LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(c, 0, 0);
    /* The baked glass already carries the directional rim (bright top and
     * sides, darker bottom).  A flat 1px border on top of it made cards read
     * as outlined rectangles instead of Dock-style slabs. */
    return c;
}

lv_obj_t *ui_comp_row(lv_obj_t *parent, int x, int y, int w, int h, int radius)
{
    if (!parent) return NULL;
    if (radius <= 0) radius = 10;
    lv_obj_t *r = backdrop_liquid(parent, ui_scale_x(x), ui_scale_y(y),
                                  ui_scale_x(w), ui_scale_y(h),
                                  ui_scale_y(radius), false);
    if (!r) return NULL;
    lv_obj_set_style_border_width(r, 0, 0);
    lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);
    return r;
}

lv_obj_t *ui_comp_pill(lv_obj_t *parent, int x, int y, int w, int h)
{
    return ui_glass_chip(parent, x, y, w, h, false);
}

lv_obj_t *ui_comp_icon_button(lv_obj_t *parent, int x, int y, int d,
                              const char *symbol, lv_event_cb_t cb, void *user_data)
{
    if (!parent || !symbol) return NULL;
    lv_obj_t *b = ui_glass_chip(parent, x, y, d, d, false);
    if (!b) return NULL;
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    ui_label_center(b, symbol, FONT_SM, PAL.text2, 0, 0, d, d);
    if (cb) lv_obj_add_event_cb(b, cb, LV_EVENT_CLICKED, user_data);
    return b;
}

lv_obj_t *ui_comp_primary(lv_obj_t *parent, int x, int y, int w, int h,
                          const char *text)
{
    if (!parent || !text) return NULL;
    lv_obj_t *b = ui_rect(parent, x, y, w, h, h / 2, PAL.accent);
    if (!b) return NULL;
    lv_obj_set_style_bg_grad_color(b, lv_color_hex(PAL.accent2), 0);
    lv_obj_set_style_bg_grad_dir(b, LV_GRAD_DIR_HOR, 0);
    lv_obj_set_style_shadow_width(b, 18, 0);
    lv_obj_set_style_shadow_color(b, lv_color_hex(PAL.accent), 0);
    lv_obj_set_style_shadow_opa(b, 70, 0);
    lv_obj_set_style_shadow_offset_y(b, 4, 0);
    lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
    int lh = ui_text_height(FONT_MD);
    ui_label_center(b, text, FONT_MD, 0xFFFFFFFF, 0, (h - lh) / 2, w, lh);
    return b;
}

void ui_comp_section(lv_obj_t *parent, const char *text, int x, int y, int w)
{
    if (!parent || !text) return;
    int h = ui_text_height(FONT_XS);
    lv_obj_t *l = ui_label(parent, text, FONT_XS, PAL.text3, x, y, w, h);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_t *line = ui_rect(parent, x, y + h + 2, w, 1, 0, PAL.border);
    lv_obj_set_style_bg_opa(line, 180, 0);
}

void ui_comp_page(struct App *app, const char *title,
                  void (*build)(struct App *app))
{
    if (!app || !build) return;
    lv_obj_t *panel = ui_page_frame(app, title);
    if (!panel) return;
    ui_embed_page(app, panel, build);
}

lv_obj_t *ui_comp_setting_row(lv_obj_t *parent, int x, int y, int w, int h,
                              const char *title, const lv_font_t *title_font,
                              const char *value, const lv_font_t *value_font,
                              bool value_accent)
{
    lv_obj_t *r = ui_rect(parent, x, y, w, h, ui_clamp(h / 4, 8, 14),
                          0xFFFFFF);
    lv_obj_set_style_bg_opa(r, 0, 0);
    lv_obj_set_style_border_width(r, 0, 0);
    lv_obj_set_style_shadow_width(r, 0, 0);
    lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
    /* Size the value column from its real text instead of a fixed 48 %.
     * A long date needs the room, while a short "开启" must leave the title
     * ("自动时间同步") intact on 3:2 panels. */
    int value_w = 0;
    if (value && *value)
        value_w = ui_unscale_x(ui_text_width(value, 0,
                                             (lv_font_t *)value_font, 0)) + 12;
    int value_max = w * 65 / 100;
    if (value_w > value_max) value_w = value_max;
    int value_min = w * 22 / 100;
    if (value_w < value_min) value_w = value_min;
    int title_w = w - value_w - 24;
    lv_obj_t *tl = ui_label(r, title, (lv_font_t *)title_font, PAL.text, 12,
                            (h - lv_font_get_line_height(title_font)) / 2,
                            title_w, lv_font_get_line_height(title_font) + 2);
    lv_label_set_long_mode(tl, LV_LABEL_LONG_DOT);
    lv_obj_t *v = ui_label(r, value ? value : "",
                           (lv_font_t *)value_font,
                           value_accent ? PAL.accent2 : PAL.text2,
                           w - value_w - 4,
                           (h - lv_font_get_line_height(value_font)) / 2,
                           value_w, lv_font_get_line_height(value_font) + 2);
    lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
    lv_label_set_long_mode(v, LV_LABEL_LONG_DOT);
    return r;
}

lv_obj_t *ui_comp_tab(lv_obj_t *parent, int x, int y, int w, int h,
                      const char *text, const lv_font_t *font, bool selected)
{
    lv_obj_t *tab = ui_rect(parent, x, y, w, h, h / 2, 0xFFFFFF);
    lv_obj_set_style_bg_opa(tab, 0, 0);
    lv_obj_set_style_border_width(tab, 0, 0);
    lv_obj_set_style_shadow_width(tab, 0, 0);
    lv_obj_add_flag(tab, LV_OBJ_FLAG_CLICKABLE);
    int line_h = lv_font_get_line_height(font);
    (void)ui_label_center(tab, text, (lv_font_t *)font,
                          selected ? PAL.accent2 : PAL.text2,
                          0, (h - line_h) / 2 + 2, w, line_h);
    if (selected && !ui_flat_mode()) {
        int uw = w / 2 < 64 ? w / 2 : 64;
        ui_rect(tab, (w - uw) / 2, h - 3, uw, 2, 1, PAL.accent2);
    }
    return tab;
}

void ui_report_focus_widget(lv_obj_t *widget)
{
    ui_focus_rainbow_animate(widget);
}

/* ── action bar ──────────────────────────────────────────────────────────── */

static lv_obj_t *phys_obj(lv_obj_t *parent, int x, int y, int w, int h, int r,
                          uint32_t color)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_radius(o, r, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static lv_obj_t *phys_label(lv_obj_t *parent, const char *text, lv_font_t *font,
                            uint32_t color, int x, int y, int w, int h,
                            lv_text_align_t align)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_remove_style_all(l);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    lv_label_set_text(l, text ? tr(text) : "");
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_style_text_align(l, align, 0);
    lv_obj_set_style_text_letter_space(l, 1, 0);
    int lh = font ? font->line_height : h;
    if (lh <= 0) lh = h;
    lv_obj_set_pos(l, x, y + (h - lh) / 2);
    lv_obj_set_size(l, w, lh);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_SCROLLABLE);
    return l;
}

UiPadKind ui_pad_kind(const char *controller_name)
{
    /* Same verification override as the backend label functions. */
    const char *ov = getenv("TAIJI_PAD_KIND");
    if (ov && *ov) {
        if (strcmp(ov, "xbox") == 0) return UI_PAD_XBOX;
        if (strcmp(ov, "ps") == 0) return UI_PAD_PS;
        if (strcmp(ov, "switch") == 0) return UI_PAD_SWITCH;
        if (strcmp(ov, "steam") == 0 || strcmp(ov, "deck") == 0)
            return UI_PAD_STEAM;
        if (strcmp(ov, "generic") == 0) return UI_PAD_GENERIC;
    }
    if (!controller_name || !controller_name[0]) return UI_PAD_GENERIC;
    char low[160];
    size_t n = strlen(controller_name);
    if (n >= sizeof(low)) n = sizeof(low) - 1;
    for (size_t i = 0; i < n; i++) {
        char ch = controller_name[i];
        low[i] = (ch >= 'A' && ch <= 'Z') ? (char)(ch - 'A' + 'a') : ch;
    }
    low[n] = 0;
    if (strstr(low, "xbox") || strstr(low, "x-box") ||
        strstr(low, "microsoft"))
        return UI_PAD_XBOX;
    if (strstr(low, "playstation") || strstr(low, "dualsense") ||
        strstr(low, "dualshock") || strstr(low, "sony") ||
        strstr(low, "ps4") || strstr(low, "ps5") ||
        strstr(low, "wireless controller"))
        return UI_PAD_PS;
    if (strstr(low, "nintendo") || strstr(low, "switch") ||
        strstr(low, "joy-con") || strstr(low, "joycon") ||
        strstr(low, "pro controller"))
        return UI_PAD_SWITCH;
    if (strstr(low, "steam") || strstr(low, "valve") ||
        strstr(low, "deck"))
        return UI_PAD_STEAM;
    return UI_PAD_GENERIC;
}

lv_obj_t *ui_comp_pad_badge(lv_obj_t *parent, int x, int y, int d,
                            const char *controller_name)
{
    if (!parent || d <= 0) return NULL;
    UiPadKind kind = ui_pad_kind(controller_name);
    uint32_t top = 0xFF33415C, bottom = 0xFF5A6B8C;
    const char *file = "images/pad_ps.png";
    if (kind == UI_PAD_PS) {
        top = 0xFF1D4C97; bottom = 0xFF2F7BD6;
        file = "images/pad_ps.png";
    } else if (kind == UI_PAD_XBOX) {
        top = 0xFF0B6B0B; bottom = 0xFF3FAE33;
        file = "images/pad_xbox.png";
    } else if (kind == UI_PAD_SWITCH) {
        top = 0xFFB30E16; bottom = 0xFFFF3C3C;
        file = "images/pad_switch.png";
    } else if (kind == UI_PAD_STEAM) {
        top = 0xFF102A43; bottom = 0xFF1B6FA8;
        file = "images/pad_steam.png";
    }
    lv_obj_t *b = phys_obj(parent, x, y, d, d, d / 2, top);
    lv_obj_set_style_bg_grad_color(b, lv_color_hex(bottom), 0);
    lv_obj_set_style_bg_grad_dir(b, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(0xFFFFFFFF), 0);
    lv_obj_set_style_border_opa(b, 110, 0);
    lv_obj_set_style_shadow_width(b, d / 4, 0);
    lv_obj_set_style_shadow_color(b, lv_color_hex(0xFF0C2348), 0);
    lv_obj_set_style_shadow_opa(b, 90, 0);

    /* White glyph, scaled to sit inside the badge. */
    char *path = asset_path(file);
    char *src = ui_img_src(path);
    free(path);
    int isz = d * 62 / 100;
    if (isz < 8) isz = 8;
    lv_obj_t *img = lv_image_create(b);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
    lv_image_set_src(img, src);
    free(src);
    lv_obj_set_style_image_recolor(img, lv_color_hex(0xFFFFFFFF), 0);
    lv_obj_set_style_image_recolor_opa(img, LV_OPA_COVER, 0);
    lv_image_set_scale(img, (uint32_t)(256u * (uint32_t)isz / 160u));
    lv_obj_align(img, LV_ALIGN_CENTER, 0, 0);
    return b;
}

lv_obj_t *ui_comp_ps_badge(lv_obj_t *parent, int x, int y, int d)
{
    return ui_comp_pad_badge(parent, x, y, d, "PlayStation");
}

static char g_key_pad_name[128];

static void key_badge_colors(const char *key, uint32_t *top, uint32_t *bottom)
{
    *top = 0xFF2C74E0;
    *bottom = 0xFF63ACFF;
    if (!key || !*key) return;
    UiPadKind kind = ui_pad_kind(g_key_pad_name);
    char k = key[0];
    if (kind == UI_PAD_PS) {
        if (strcmp(key, "×") == 0) {          /* Cross */
            *top = 0xFF1D4C97; *bottom = 0xFF2F7BD6;
        } else if (strcmp(key, "○") == 0) {   /* Circle */
            *top = 0xFFB3121C; *bottom = 0xFFF0444C;
        } else if (strcmp(key, "□") == 0) {   /* Square */
            *top = 0xFF8E1B7A; *bottom = 0xFFE04FB7;
        } else if (strcmp(key, "△") == 0) {   /* Triangle */
            *top = 0xFF0B7A25; *bottom = 0xFF38C24E;
        }
    } else if (kind == UI_PAD_XBOX) {
        switch (k) {
            case 'A': *top = 0xFF0B7A25; *bottom = 0xFF38C24E; break;
            case 'B': *top = 0xFFA51018; *bottom = 0xFFF0444C; break;
            case 'X': *top = 0xFF1D4C97; *bottom = 0xFF2F7BD6; break;
            case 'Y': *top = 0xFF9A7500; *bottom = 0xFFF0C532; break;
            default: break;
        }
    } else if (kind == UI_PAD_SWITCH) {
        switch (k) {
            case 'A': *top = 0xFFA51018; *bottom = 0xFFF0444C; break;
            case 'B': *top = 0xFF9A7500; *bottom = 0xFFF0C532; break;
            case 'X': *top = 0xFF1D4C97; *bottom = 0xFF2F7BD6; break;
            case 'Y': *top = 0xFF0B7A25; *bottom = 0xFF38C24E; break;
            default: break;
        }
    } else if (kind == UI_PAD_STEAM) {
        switch (k) {
            case 'A': *top = 0xFF0B7A25; *bottom = 0xFF38C24E; break;
            case 'B': *top = 0xFFA51018; *bottom = 0xFFF0444C; break;
            case 'X': *top = 0xFF1D4C97; *bottom = 0xFF2F7BD6; break;
            case 'Y': *top = 0xFF9A7500; *bottom = 0xFFF0C532; break;
            default: break;
        }
    }
}

lv_obj_t *ui_comp_key_badge(lv_obj_t *parent, int x, int y, int d,
                            const char *key)
{
    if (!parent || d <= 0) return NULL;
    uint32_t top, bottom;
    key_badge_colors(key, &top, &bottom);
    lv_obj_t *b = phys_obj(parent, x, y, d, d, d / 2, top);
    lv_obj_set_style_bg_grad_color(b, lv_color_hex(bottom), 0);
    lv_obj_set_style_bg_grad_dir(b, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(0xFFFFFFFF), 0);
    lv_obj_set_style_border_opa(b, 120, 0);
    phys_label(b, key, FONT_SM, 0xFFFFFFFF, 0, 0, d, d, LV_TEXT_ALIGN_CENTER);
    return b;
}

typedef struct {
    lv_image_dsc_t top_dsc;
    lv_image_dsc_t bot_dsc;
    uint32_t *top_px;
    uint32_t *bot_px;
    lv_obj_t *top_img;
    lv_obj_t *bot_img;
} BarGlow;

static void bar_glow_delete_cb(lv_event_t *e)
{
    BarGlow *g = lv_event_get_user_data(e);
    if (!g) return;
    free(g->top_px);
    free(g->bot_px);
    free(g);
}

/* Soft luminous streak: a thin white-hot core hugging the bar edge, a blue
 * halo bleeding inward/outward, and a horizontal window that is brightest at
 * the centre and fades to nothing toward the rounded ends. */
static uint32_t *bar_glow_layer(int gw, int gh, float strength)
{
    if (gw < 16 || gh < 8) return NULL;
    uint32_t *px = calloc((size_t)gw * (size_t)gh, sizeof(uint32_t));
    if (!px) return NULL;
    float yc = (float)(gh - 1) * 0.5f;
    float sx = (float)gw * 0.24f;
    float sy = (float)gh * 0.22f;
    if (sy < 4.0f) sy = 4.0f;
    for (int y = 0; y < gh; y++) {
        float dy = (float)y - yc;
        float line_y = expf(-(dy * dy) / (2.0f * 1.35f * 1.35f));
        float halo_y = expf(-(dy * dy) / (2.0f * sy * sy));
        for (int x = 0; x < gw; x++) {
            float dx = (float)x - (float)(gw - 1) * 0.5f;
            float hx = expf(-(dx * dx) / (2.0f * sx * sx));
            float u = ((float)(x + 0.5f) / (float)gw) * 2.0f - 1.0f;
            float win = 1.0f - u * u;
            if (win <= 0.0f) continue;
            win *= win;
            float core = hx * line_y * win * strength * 0.62f;
            float halo = hx * halo_y * win * strength * 0.38f;
            float a = core + halo;
            if (a > 1.0f) a = 1.0f;
            if (a < 0.004f) continue;
            float t = core / (core + halo + 1e-6f);
            float r = 0.26f + (0.92f - 0.26f) * t;
            float g = 0.58f + (0.97f - 0.58f) * t;
            uint32_t ai = (uint32_t)(a * 255.0f + 0.5f);
            uint32_t ri = (uint32_t)(r * 255.0f + 0.5f);
            uint32_t gi = (uint32_t)(g * 255.0f + 0.5f);
            px[(size_t)y * (size_t)gw + (size_t)x] =
                (ai << 24) | (ri << 16) | (gi << 8) | 0xFFu;
        }
    }
    return px;
}

void ui_comp_bar_glow(lv_obj_t *bar, bool on)
{
    if (!bar) return;
    lv_obj_set_style_border_width(bar, 0, 0);
    lv_obj_set_style_shadow_width(bar, 0, 0);
    BarGlow *g = lv_obj_get_user_data(bar);
    if (!on) {
        if (g) {
            if (g->top_img) lv_obj_add_flag(g->top_img, LV_OBJ_FLAG_HIDDEN);
            if (g->bot_img) lv_obj_add_flag(g->bot_img, LV_OBJ_FLAG_HIDDEN);
        }
        return;
    }
    if (g) {
        if (g->top_img) lv_obj_remove_flag(g->top_img, LV_OBJ_FLAG_HIDDEN);
        if (g->bot_img) lv_obj_remove_flag(g->bot_img, LV_OBJ_FLAG_HIDDEN);
        return;
    }
    int w = lv_obj_get_width(bar);
    int h = lv_obj_get_height(bar);
    if (w < 120 || h < 20) return;
    int gw = (int)((float)w * 0.80f);
    if (gw > w - 80) gw = w - 80;
    if (gw < 120) return;
    int gh = (int)((float)h * 0.52f);
    if (gh < 24) gh = 24;
    if (gh > 72) gh = 72;
    g = calloc(1, sizeof(*g));
    if (!g) return;
    g->top_px = bar_glow_layer(gw, gh, 1.0f);
    g->bot_px = bar_glow_layer(gw, gh, 0.85f);
    if (!g->top_px || !g->bot_px) {
        free(g->top_px);
        free(g->bot_px);
        free(g);
        return;
    }
    lv_obj_add_flag(bar, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_set_user_data(bar, g);
    lv_obj_add_event_cb(bar, bar_glow_delete_cb, LV_EVENT_DELETE, g);
    int gx = (w - gw) / 2;
    g->top_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    g->top_dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
    g->top_dsc.header.w = (uint32_t)gw;
    g->top_dsc.header.h = (uint32_t)gh;
    g->top_dsc.header.stride = (uint32_t)(gw * 4);
    g->top_dsc.data = (const uint8_t *)g->top_px;
    g->top_dsc.data_size = (uint32_t)((size_t)gw * (size_t)gh * 4u);
    g->bot_dsc = g->top_dsc;
    g->bot_dsc.data = (const uint8_t *)g->bot_px;

    g->top_img = lv_image_create(bar);
    lv_obj_remove_style_all(g->top_img);
    lv_obj_remove_flag(g->top_img, LV_OBJ_FLAG_CLICKABLE);
    lv_image_set_src(g->top_img, &g->top_dsc);
    lv_obj_set_pos(g->top_img, gx, -gh / 2);
    lv_obj_move_background(g->top_img);

    g->bot_img = lv_image_create(bar);
    lv_obj_remove_style_all(g->bot_img);
    lv_obj_remove_flag(g->bot_img, LV_OBJ_FLAG_CLICKABLE);
    lv_image_set_src(g->bot_img, &g->bot_dsc);
    lv_obj_set_pos(g->bot_img, gx, h - gh / 2);
    lv_obj_move_background(g->bot_img);
}

void ui_comp_bar_content(lv_obj_t *bar, const UiCompBarContent *c,
                         lv_obj_t **out_title, lv_obj_t **out_count)
{
    if (out_title) *out_title = NULL;
    if (out_count) *out_count = NULL;
    if (!bar || !c) return;
    snprintf(g_key_pad_name, sizeof(g_key_pad_name), "%s",
             c->controller ? c->controller : "");
    lv_obj_update_layout(bar);
    lv_obj_add_flag(bar, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    int w = lv_obj_get_width(bar);
    int h = lv_obj_get_height(bar);
    if (w < 120 || h < 20) return;
    ui_comp_bar_glow(bar, c->title && c->title[0]);

    /* Same proportions as the home action bar. */
    int bs = (int)(h * 0.65f + 0.5f);
    if (bs < 14) bs = 14;
    int bx = (int)(h * 0.28f + 0.5f);
    int by = (h - bs) / 2;
    /* Outer halo ring behind the controller badge: the badge interior stays
     * opaque and unlit, only the ring outside bleeds soft brand-coloured
     * light. */
    UiPadKind pad_kind = ui_pad_kind(c->controller);
    uint32_t glow = 0x9FB8D8;
    if (pad_kind == UI_PAD_PS) glow = 0x3E8BFF;
    else if (pad_kind == UI_PAD_XBOX) glow = 0x3FCF55;
    else if (pad_kind == UI_PAD_SWITCH) glow = 0xFF4A52;
    else if (pad_kind == UI_PAD_STEAM) glow = 0x1A9FFF;
    int halo_pad = bs >= 30 ? 3 : 2;
    lv_obj_t *halo = lv_obj_create(bar);
    lv_obj_remove_style_all(halo);
    lv_obj_set_pos(halo, bx - halo_pad, by - halo_pad);
    lv_obj_set_size(halo, bs + halo_pad * 2, bs + halo_pad * 2);
    lv_obj_set_style_radius(halo, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(halo, lv_color_hex(glow), 0);
    lv_obj_set_style_bg_opa(halo, 150, 0);
    lv_obj_set_style_shadow_color(halo, lv_color_hex(glow), 0);
    lv_obj_set_style_shadow_opa(halo, 180, 0);
    lv_obj_set_style_shadow_width(halo, (int)((float)bs * 1.25f), 0);
    lv_obj_set_style_shadow_spread(halo, 0, 0);
    lv_obj_set_style_shadow_offset_x(halo, 0, 0);
    lv_obj_set_style_shadow_offset_y(halo, 0, 0);
    lv_obj_remove_flag(halo, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_t *badge = ui_comp_pad_badge(bar, bx, by, bs, c->controller);
    if (badge) lv_obj_set_style_shadow_width(badge, 0, 0);

    int gap = (int)(h * 0.20f + 0.5f);
    int lx = bx + bs + gap;
    if (c->left && c->left[0]) {
        int lw = (int)((float)w * (w < 1000 ? 0.40f : 0.34f));
        if (lx + lw > w) lw = w - lx - 8;
        if (lw > 20)
            /* Chrome labels sit on the dark slab; use the primary light
             * foreground so they never lose contrast against the backdrop.
             * Compact bars need a smaller hint font or the fourth chord is
             * clipped ("B 返回 上..." on 960/640). */
            phys_label(bar, c->left, w < 1000 ? FONT_XS : FONT_SM,
                       PAL.text, lx, 0, lw, h, LV_TEXT_ALIGN_LEFT);
    }

    int tw = (int)((float)w * 0.42f);
    int tx = (w - tw) / 2;
    if (tx < lx + 10) tx = lx + 10;
    if (c->title && c->title[0]) {
        lv_obj_t *t = phys_label(bar, c->title, FONT_LG, PAL.text, tx, 0, tw, h,
                                 LV_TEXT_ALIGN_CENTER);
        if (out_title) *out_title = t;
    }

    if (c->primary_key && c->primary_key[0] && c->primary_text) {
        int ph = (int)((float)h * 0.70f);
        int ks = (int)((float)ph * 0.667f);
        int gap1 = (int)((float)ph * 0.14f);
        int gap2 = (int)((float)ph * 0.16f);
        int pre_w = ui_text_width(tr("按"), 0, FONT_MD, 1);
        int tw = ui_text_width(tr(c->primary_text), 0, FONT_MD, 1);
        int group = pre_w + gap1 + ks + gap2 + tw;
        /* Shrink the pill to just wrap "按 A 启动", with even padding. */
        int padx = (int)((float)ph * 0.36f);
        int pw = group + padx * 2;
        if (pw < ph) pw = ph;
        if (pw > w / 2) pw = w / 2;
        int px0 = w - pw - (int)(h * 0.28f + 0.5f);
        int py0 = (h - ph) / 2;
        /* Same liquid-glass pill material as the sidebar / main-menu
         * buttons (instead of the old flat translucent surface). */
        lv_obj_t *pill = backdrop_liquid(bar, px0, py0, pw, ph, ph / 2, false);
        if (pill) {
            int gx = (pw - group) / 2;
            if (gx < 4) gx = 4;
            int lw = pw - (gx + pre_w + gap1 + ks + gap2) - gx;
            if (lw < 4) lw = 4;
            /* Centre the "按 A 启动" group both ways inside the pill. */
            phys_label(pill, "按", FONT_MD, PAL.text, gx, 0, pre_w, ph,
                       LV_TEXT_ALIGN_LEFT);
            ui_comp_key_badge(pill, gx + pre_w + gap1, (ph - ks) / 2, ks,
                              c->primary_key);
            phys_label(pill, c->primary_text, FONT_MD, PAL.text,
                       gx + pre_w + gap1 + ks + gap2, 0, lw, ph,
                       LV_TEXT_ALIGN_LEFT);
            if (c->on_primary) {
                lv_obj_add_flag(pill, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_add_event_cb(pill, c->on_primary, LV_EVENT_CLICKED,
                                    c->primary_user_data);
                /* Labels/badges inside the pill must not swallow the tap. */
                uint32_t cc = lv_obj_get_child_count(pill);
                for (uint32_t ci = 0; ci < cc; ci++)
                    lv_obj_remove_flag(lv_obj_get_child(pill, (int32_t)ci),
                                       LV_OBJ_FLAG_CLICKABLE);
            }
        }
    } else if (c->count > 0) {
        char cb[32];
        snprintf(cb, sizeof(cb), "%d 项", c->count);
        int cw = (int)((float)w * 0.12f);
        if (cw < 60) cw = 60;
        /* The caller may replace the placeholder with a longer suffix, and a
         * fixed slice used to cut "12 个应用" with an ellipsis. */
        int need = ui_text_width(cb, 0, FONT_SM, 1) + 16;
        if (cw < need) cw = need;
        if (cw > w - 24) cw = w - 24;
        lv_obj_t *cl = phys_label(bar, cb, FONT_SM, PAL.text2, w - cw - 16, 0,
                                  cw, h, LV_TEXT_ALIGN_RIGHT);
        if (out_count) *out_count = cl;
    }
}

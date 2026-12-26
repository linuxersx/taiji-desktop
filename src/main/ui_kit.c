// SPDX-License-Identifier: GPL-3.0-or-later
#include "ui_kit.h"
#include "util.h"

#include <stdlib.h>

UikTokens uik = {
    .bg = 0x0A0F18,
    .card_top = 0x15202E,
    .card_bot = 0x060A10,
    .row = 0x0A0F18,
    .pill = 0x202A36,
    .white = 0xFFFFFF,
    .text = 0xFFFFFF,
    .subtext = 0xFFFFFF,
    .dim = 0xFFFFFF,
    .accent = 0x0A84FF,
    .accent2 = 0x64D2FF,
    .ok = 0x30D158,
    .warn = 0xFFD60A,
    .danger = 0xFF453A,
    .line = 0xFFFFFF,
    .shadow = 0x000000,
    .light = false,
    .radius_panel = 34,
    .radius_card = 28,
    .radius_row = 20,
    .radius_pill = 23,
    .radius_chip = 12,
};

void uik_apply_palette(const Palette *pal)
{
    if (!pal) return;
    bool light = pal->is_light;
    uint32_t text = pal->text & 0xFFFFFFu;
    uint32_t text2 = pal->text2 & 0xFFFFFFu;
    uint32_t text3 = pal->text3 & 0xFFFFFFu;
    uik.light = light;
    if (light) {
        /* Frosted paper: light milky sheets with dark text and slate rims. */
        uik.bg = pal->surface & 0xFFFFFFu;
        uik.card_top = 0xFFFFFFu;
        uik.card_bot = pal->bg & 0xFFFFFFu;
        uik.row = 0xFFFFFFu;
        uik.pill = pal->bg_bottom & 0xFFFFFFu;
        uik.white = text;
        uik.text = text;
        uik.subtext = text2;
        uik.dim = (pal->icon_dim & 0xFFFFFFu) ? (pal->icon_dim & 0xFFFFFFu)
                                             : text3;
        uik.accent = pal->accent & 0xFFFFFFu;
        uik.accent2 = pal->accent2 & 0xFFFFFFu;
        uik.ok = pal->success & 0xFFFFFFu;
        uik.warn = pal->warning & 0xFFFFFFu;
        uik.danger = pal->danger & 0xFFFFFFu;
        uik.line = 0x5B6B82u;
        uik.shadow = 0x1E2A3Au;
    } else {
        uik.bg = pal->bg & 0xFFFFFFu;
        uik.card_top = pal->card & 0xFFFFFFu;
        uik.card_bot = pal->bg & 0xFFFFFFu;
        uik.row = pal->bg & 0xFFFFFFu;
        uik.pill = pal->elevated & 0xFFFFFFu;
        uik.white = text;
        uik.text = text;
        uik.subtext = text2;
        uik.dim = text3;
        uik.accent = pal->accent & 0xFFFFFFu;
        uik.accent2 = pal->accent2 & 0xFFFFFFu;
        uik.ok = pal->success & 0xFFFFFFu;
        uik.warn = pal->warning & 0xFFFFFFu;
        uik.danger = pal->danger & 0xFFFFFFu;
        uik.line = 0xFFFFFFu;
        uik.shadow = 0x000000u;
    }
}

lv_obj_t *uik_box(lv_obj_t *parent, int x, int y, int w, int h, int radius,
                  uint32_t color, int opa)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(o, opa, 0);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    return o;
}

lv_obj_t *uik_label(lv_obj_t *parent, const char *text, const lv_font_t *font,
                    uint32_t color, int x, int y, int w, int h)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_remove_style_all(l);
    lv_label_set_text(l, text ? text : "");
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_pos(l, x, y);
    lv_obj_set_size(l, w, h);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    return l;
}

void uik_set_text(lv_obj_t *label, const char *text)
{
    if (label) lv_label_set_text(label, text ? text : "");
}

lv_obj_t *uik_divider(lv_obj_t *parent, int x, int y, int w)
{
    return uik_box(parent, x, y, w, 1, 0, uik.line, 28);
}

lv_obj_t *uik_glass_panel(lv_obj_t *parent, int x, int y, int w, int h,
                          int radius, int tint_opa)
{
    (void)tint_opa;
    lv_obj_t *p = lv_obj_create(parent);
    lv_obj_remove_style_all(p);
    lv_obj_set_pos(p, x, y);
    lv_obj_set_size(p, w, h);
    lv_obj_set_style_radius(p, radius, 0);
    /* The liquid glass itself is pure transparent: the compositor supplies
     * the slight frosted blur behind the overlay.  Only the rim is drawn
     * here; option widgets inside carry the theme colours. */
    lv_obj_set_style_bg_opa(p, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(p, 1, 0);
    lv_obj_set_style_border_color(p, lv_color_hex(uik.line), 0);
    lv_obj_set_style_border_opa(p, 36, 0);
    lv_obj_remove_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    return p;
}

void uik_style_glass_row(lv_obj_t *c)
{
    if (!c) return;
    lv_obj_set_style_radius(c, uik.radius_card, 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_TRANSP, 0);
    lv_obj_set_style_bg_grad_dir(c, LV_GRAD_DIR_NONE, 0);
    lv_obj_set_style_border_width(c, 1, 0);
    lv_obj_set_style_border_color(c, lv_color_hex(uik.line), 0);
    lv_obj_set_style_border_opa(c, 26, 0);
    lv_obj_set_style_shadow_width(c, 0, 0);
    lv_obj_set_style_shadow_opa(c, 0, 0);
}

void uik_style_glass_pill(lv_obj_t *c, int radius)
{
    uik_style_glass_row(c);
    if (!c) return;
    lv_obj_set_style_radius(c, radius, 0);
}

void uik_style_glass_card(lv_obj_t *c)
{
    int w = lv_obj_get_width(c), h = lv_obj_get_height(c);
    uik_style_glass_row(c);
    lv_obj_t *top = uik_box(c, 20, 1, w - 40, 1, 1,
                            uik.light ? 0xFFFFFFu : uik.line, 70);
    (void)top;
    lv_obj_t *bot = uik_box(c, 24, h - 3, w - 48, 1, 1, uik.shadow,
                            uik.light ? 42 : 105);
    (void)bot;
}

lv_obj_t *uik_glass_card(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *c = lv_obj_create(parent);
    lv_obj_remove_style_all(c);
    lv_obj_set_pos(c, x, y);
    lv_obj_set_size(c, w, h);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    uik_style_glass_card(c);
    return c;
}

lv_obj_t *uik_pane(lv_obj_t *parent, int x, int y, int w, int h, int radius,
                   int tint_opa)
{
    lv_obj_t *p = uik_glass_panel(parent, x, y, w, h, radius, tint_opa);
    lv_obj_set_style_border_opa(p, 22, 0);
    lv_obj_set_style_radius(p, radius, 0);
    return p;
}

lv_obj_t *uik_detail_pane(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *p = uik_pane(parent, x, y, w, h, 24, 38);
    lv_obj_set_style_pad_left(p, 16, 0);
    lv_obj_set_style_pad_right(p, 10, 0);
    lv_obj_set_style_pad_top(p, 14, 0);
    lv_obj_set_scroll_dir(p, LV_DIR_VER);
    uik_scrollbar_style(p);
    lv_obj_add_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    return p;
}

lv_obj_t *uik_badge(lv_obj_t *parent, int x, int y, int size, uint32_t color,
                    const char *symbol, const lv_font_t *font)
{
    lv_obj_t *b = uik_box(parent, x, y, size, size, LV_RADIUS_CIRCLE,
                          color, 235);
    if (symbol && *symbol) {
        /* A full-size label puts the glyph at the top of the box; use exactly
         * one line box and centre it so the symbol is optically in the middle
         * both ways. */
        int lh = lv_font_get_line_height(font);
        lv_obj_t *l = uik_label(b, symbol, font, 0xFFFFFF, 0, 0, size, lh);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(l, LV_ALIGN_CENTER, 0, 0);
    }
    return b;
}

lv_obj_t *uik_gradient_badge(lv_obj_t *parent, int x, int y, int size,
                             uint32_t c1, uint32_t c2, const char *symbol,
                             const lv_font_t *font)
{
    int r = size * 28 / 100;
    if (r < 4) r = 4;
    lv_obj_t *b = uik_box(parent, x, y, size, size, r, c1, 255);
    lv_obj_set_style_bg_grad_color(b, lv_color_hex(c2), 0);
    lv_obj_set_style_bg_grad_dir(b, LV_GRAD_DIR_VER, 0);
    if (symbol && *symbol) {
        int lh = lv_font_get_line_height(font);
        lv_obj_t *l = uik_label(b, symbol, font, 0xFFFFFF, 0, 0, size, lh);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(l, LV_ALIGN_CENTER, 0, 0);
    }
    return b;
}

lv_obj_t *uik_pad_profile_badge(lv_obj_t *parent, int x, int y, int size,
                                int profile_id, const lv_font_t *symbol_font)
{
    if (!parent || size <= 0) return NULL;
    uint32_t top = 0xFF4E3A7A, bottom = 0xFF9B6BE6;
    const char *glyph = NULL;
    const char *symbol = LV_SYMBOL_GPS;
    if (profile_id == 1) {
        top = 0xFF102A43; bottom = 0xFF1B6FA8; glyph = "images/pad_steam.png";
    } else if (profile_id == 2) {
        top = 0xFFB30E16; bottom = 0xFFFF3C3C; glyph = "images/pad_switch.png";
    } else if (profile_id == 3) {
        top = 0xFF0B6B0B; bottom = 0xFF3FAE33; glyph = "images/pad_xbox.png";
    } else if (profile_id == 4) {
        top = 0xFF1D4C97; bottom = 0xFF2F7BD6; glyph = "images/pad_ps.png";
    }
    int r = size / 2;
    lv_obj_t *b = uik_box(parent, x, y, size, size, r, top, 255);
    lv_obj_set_style_bg_grad_color(b, lv_color_hex(bottom), 0);
    lv_obj_set_style_bg_grad_dir(b, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_border_width(b, 1, 0);
    lv_obj_set_style_border_color(b, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(b, 110, 0);
    lv_obj_set_style_shadow_width(b, size / 4, 0);
    lv_obj_set_style_shadow_color(b, lv_color_hex(uik.shadow), 0);
    lv_obj_set_style_shadow_opa(b, 90, 0);
    if (glyph) {
        char *path = asset_path(glyph);
        char *src = path ? xasprintf("A:%s", path) : NULL;
        free(path);
        if (src) {
            int isz = size * 64 / 100;
            if (isz < 8) isz = 8;
            lv_obj_t *img = lv_image_create(b);
            lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_remove_style_all(img);
            lv_image_set_src(img, src);
            lv_obj_set_style_image_recolor(img, lv_color_hex(0xFFFFFF), 0);
            lv_obj_set_style_image_recolor_opa(img, LV_OPA_COVER, 0);
            lv_image_set_scale(img, (uint32_t)(256u * (uint32_t)isz / 160u));
            lv_obj_align(img, LV_ALIGN_CENTER, 0, 0);
            free(src);
            return b;
        }
    }
    if (symbol_font) {
        int lh = lv_font_get_line_height(symbol_font);
        lv_obj_t *l = uik_label(b, symbol, symbol_font, 0xFFFFFF, 0, 0,
                                size, lh);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(l, LV_ALIGN_CENTER, 0, 0);
    }
    return b;
}

lv_obj_t *uik_chevron(lv_obj_t *parent, int x, int y, const lv_font_t *font)
{
    lv_obj_t *l = uik_label(parent, LV_SYMBOL_RIGHT, font, uik.text, x, y,
                            24, 24);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    return l;
}

void uik_scrollbar_style(lv_obj_t *obj)
{
    if (!obj) return;
    /* Reference scrollbar (control-centre Wi-Fi list): thin accent capsule
     * with a small right gutter and no outline. */
    lv_obj_set_scrollbar_mode(obj, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_width(obj, 5, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(obj, lv_color_hex(uik.accent), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(obj, 200, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(obj, LV_RADIUS_CIRCLE, LV_PART_SCROLLBAR);
    lv_obj_set_style_border_width(obj, 0, LV_PART_SCROLLBAR);
    lv_obj_set_style_shadow_width(obj, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_shadow_color(obj,
        lv_color_hex(uik.light ? 0x334155u : uik.accent), LV_PART_SCROLLBAR);
    lv_obj_set_style_shadow_opa(obj, uik.light ? 70 : 90, LV_PART_SCROLLBAR);
    lv_obj_set_style_shadow_offset_x(obj, 0, LV_PART_SCROLLBAR);
    lv_obj_set_style_shadow_offset_y(obj, 1, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(obj, 4, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_top(obj, 6, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_bottom(obj, 6, LV_PART_SCROLLBAR);
}

lv_obj_t *uik_list(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *list = lv_obj_create(parent);
    lv_obj_remove_style_all(list);
    lv_obj_set_pos(list, x, y);
    lv_obj_set_size(list, w, h);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    uik_scrollbar_style(list);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);
    return list;
}

lv_obj_t *uik_row(lv_obj_t *parent, int x, int y, int w, int h, int radius,
                  bool selected)
{
    lv_obj_t *row = uik_box(parent, x, y, w, h, radius, uik.row,
                            selected ? 58 : 38);
    lv_obj_set_style_border_width(row, 1, 0);
    lv_obj_set_style_border_color(row, lv_color_hex(uik.line), 0);
    lv_obj_set_style_border_opa(row, 22, 0);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    return row;
}

lv_obj_t *uik_pill(lv_obj_t *parent, int x, int y, int w, int h,
                   const char *text, const lv_font_t *font, bool selected)
{
    lv_obj_t *pill = uik_box(parent, x, y, w, h, h / 2,
                             selected ? uik.accent : uik.pill,
                             selected ? 150 : 235);
    lv_obj_set_style_border_width(pill, 1, 0);
    lv_obj_set_style_border_color(pill, lv_color_hex(uik.line), 0);
    lv_obj_set_style_border_opa(pill, 26, 0);
    lv_obj_add_flag(pill, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *l = uik_label(pill, text, font, uik.text, 0, 0, w, h);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(l);
    return pill;
}

lv_obj_t *uik_slider(lv_obj_t *parent, int x, int y, int w, int pct)
{
    int bar_h = 6, knob = 18;
    if (pct < 0) pct = 0;
    if (pct > 100) pct = 100;
    uik_box(parent, x, y, w, bar_h, bar_h / 2, uik.line, 36);
    int fw = w * pct / 100;
    if (fw < 2) fw = 2;
    uik_box(parent, x, y, fw, bar_h, bar_h / 2, uik.accent, 235);
    lv_obj_t *k = uik_box(parent, x + fw - knob / 2,
                          y + bar_h / 2 - knob / 2, knob, knob,
                          knob / 2, uik.light ? 0xFFFFFFu : uik.line, 255);
    lv_obj_set_style_shadow_width(k, 8, 0);
    lv_obj_set_style_shadow_color(k, lv_color_hex(uik.shadow), 0);
    lv_obj_set_style_shadow_opa(k, 70, 0);
    lv_obj_t *hit = lv_obj_create(parent);
    lv_obj_remove_style_all(hit);
    lv_obj_set_pos(hit, x - 8, y - 10);
    lv_obj_set_size(hit, w + 16, bar_h + 20);
    lv_obj_set_style_bg_opa(hit, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(hit, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(hit, LV_OBJ_FLAG_CLICKABLE);
    return hit;
}

lv_obj_t *uik_toggle(lv_obj_t *parent, int x, int y, int w, int h, bool on,
                     const char *text, const lv_font_t *font)
{
    lv_obj_t *t = uik_box(parent, x, y, w, h, h / 2,
                          on ? uik.accent : uik.pill, 235);
    lv_obj_set_style_border_width(t, 1, 0);
    lv_obj_set_style_border_color(t, lv_color_hex(uik.line), 0);
    lv_obj_set_style_border_opa(t, 30, 0);
    lv_obj_add_flag(t, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *l = uik_label(t, text, font, uik.text, 0, 0, w, h);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_center(l);
    return t;
}

lv_obj_t *uik_focus_marker(lv_obj_t *parent, int x, int y, int w, int h,
                           int radius)
{
    lv_obj_t *f = lv_obj_create(parent);
    lv_obj_remove_style_all(f);
    lv_obj_set_pos(f, x, y);
    lv_obj_set_size(f, w, h);
    lv_obj_set_style_radius(f, radius, 0);
    lv_obj_set_style_bg_opa(f, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(f, 0, 0);
    lv_obj_remove_flag(f, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(f, LV_OBJ_FLAG_CLICKABLE);
    return f;
}

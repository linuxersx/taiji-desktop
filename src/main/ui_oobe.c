// SPDX-License-Identifier: GPL-3.0-or-later
#define _GNU_SOURCE
#include "app.h"
#include "i18n.h"
#include "oobe.h"
#include "layout_home_util.h"
#include "theme.h"
#include "user_avatar.h"
#include "ui_glass_components.h"
#include "ui.h"

#include <math.h>

/* OOBE copy must follow the active theme: Paper White's light backdrop needs
 * dark ink, while the dark presets keep crisp white labels. */
static uint32_t oobe_fg(void)
{
    return PAL.is_light ? PAL.text : 0xFFFFFFFFu;
}

/* Accent-coloured copy: cyan is too pale on the paper-white backdrop, so use
 * the stronger primary accent there. */
static uint32_t oobe_accent(void)
{
    return PAL.is_light ? PAL.accent : PAL.accent2;
}

static uint32_t oobe_ok(void)
{
    return PAL.is_light ? 0xFF1B8A4B : PAL.success;
}

static double oobe_rel_lum(uint32_t c)
{
    double ch[3];
    for (int i = 0; i < 3; i++) {
        double v = (double)((c >> (16 - i * 8)) & 0xFF) / 255.0;
        ch[i] = v <= 0.03928 ? v / 12.92 : pow((v + 0.055) / 1.055, 2.4);
    }
    return 0.2126 * ch[0] + 0.7152 * ch[1] + 0.0722 * ch[2];
}

/* Primary CTA background: darken the theme accent until white copy keeps a
 * solid contrast ratio on every preset (Forest's yellow-green and Sunset's
 * peach made white-on-accent2 unreadable). */
static uint32_t oobe_cta_bg(void)
{
    int r = (int)((PAL.accent >> 16) & 0xFF);
    int g = (int)((PAL.accent >> 8) & 0xFF);
    int b = (int)(PAL.accent & 0xFF);
    for (double f = 1.0; f >= 0.40; f -= 0.05) {
        uint32_t c = 0xFF000000u |
                     ((uint32_t)lround(r * f) << 16) |
                     ((uint32_t)lround(g * f) << 8) |
                     (uint32_t)lround(b * f);
        if (oobe_rel_lum(c) <= 0.17) return c;
    }
    return 0xFF1F2A44u;
}

/* Soft dark halo for white text that sits directly on a dark theme backdrop
 * (Sunset's bright lower glow otherwise washes out the footer hint). */
static void oobe_halo(lv_obj_t *l)
{
    if (!l || PAL.is_light) return;
    lv_obj_set_style_text_outline_stroke_width(l, 1, 0);
    lv_obj_set_style_text_outline_stroke_color(l, lv_color_hex(0xFF000000), 0);
    lv_obj_set_style_text_outline_stroke_opa(l, 130, 0);
}
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    App *app;
    int index;
} OobeClickCtx;

static void oobe_click_free(lv_event_t *e)
{
    free(lv_event_get_user_data(e));
}

static void oobe_clicked(lv_event_t *e)
{
    OobeClickCtx *ctx = lv_event_get_user_data(e);
    if (!ctx || !ctx->app) return;
    ctx->app->oobe_focus = ctx->index;
    if (ctx->app->oobe_step == OOBE_STEP_LAYOUT)
        oobe_layout_mark_touched();
    oobe_input(ctx->app, IN_CONFIRM);
}

static void oobe_clickable(App *app, lv_obj_t *obj, int index)
{
    lv_obj_add_flag(obj, LV_OBJ_FLAG_CLICKABLE);
    OobeClickCtx *ctx = xmalloc(sizeof(*ctx));
    ctx->app = app;
    ctx->index = index;
    lv_obj_add_event_cb(obj, oobe_clicked, LV_EVENT_CLICKED, ctx);
    lv_obj_add_event_cb(obj, oobe_click_free, LV_EVENT_DELETE, ctx);
}

static void oobe_zone_time(const char *tz, const char *fmt, char *out,
                           size_t out_size)
{
    char prev[160];
    bool changed = false;
    const char *old = getenv("TZ");
    if (tz && *tz) {
        if (old) snprintf(prev, sizeof(prev), "%s", old);
        setenv("TZ", tz, 1);
        tzset();
        changed = true;
    }
    time_t now = time(NULL);
    struct tm tm;
    localtime_r(&now, &tm);
    strftime(out, out_size, fmt, &tm);
    if (changed) {
        if (old) setenv("TZ", prev, 1);
        else unsetenv("TZ");
        tzset();
    }
}

static void oobe_set_label(lv_obj_t *label, const char *text)
{
    if (!label || !text) return;
    const char *cur = lv_label_get_text(label);
    if (cur && strcmp(cur, text) == 0) return;
    lv_label_set_text(label, text);
}

/* Theme/layout names in the INI files are bilingual ("中文 / English").
 * Keep the matching half for the active OOBE language. */
static void oobe_display_name(const char *full, char *out, size_t n)
{
    if (!out || n == 0) return;
    out[0] = '\0';
    if (!full || !*full) return;
    const char *sep = strstr(full, " / ");
    if (i18n_language() == 1) {
        if (sep && sep[3]) snprintf(out, n, "%s", sep + 3);
        else snprintf(out, n, "%s", full);
        return;
    }
    const char *slash = strstr(full, " /");
    size_t len = slash ? (size_t)(slash - full) : strlen(full);
    if (len >= n) len = n - 1;
    memcpy(out, full, len);
    out[len] = '\0';
}

static const char *const OOBE_WORLD_ZONES[] = {
    "Asia/Shanghai", "Asia/Tokyo", "Europe/London", "America/New_York"
};
static const char *const OOBE_WORLD_NAMES[] = { "北京", "东京", "伦敦", "纽约" };
#define OOBE_WORLD_COUNT 4

static void oobe_date_clicked(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (app) app_oobe_date_open(app);
}

void ui_oobe_tick(App *app)
{
    if (!app || !app->oobe || app->files_pick != FILES_PICK_NONE) return;
    static uint32_t last = 0;
    uint32_t now = lv_tick_get();
    if (last && now - last < 1000) return;
    last = now;

    if (app->ui.oobe_date_label) {
        char buf[64];
        oobe_zone_time(NULL, "%Y-%m-%d  %H:%M", buf, sizeof(buf));
        oobe_set_label(app->ui.oobe_date_label, buf);
    }
    if (app->ui.oobe_big_clock && app->ui.oobe_big_zone[0]) {
        char t[16], d[40];
        oobe_zone_time(app->ui.oobe_big_zone, "%H:%M", t, sizeof(t));
        oobe_zone_time(app->ui.oobe_big_zone, "%Y-%m-%d", d, sizeof(d));
        oobe_set_label(app->ui.oobe_big_clock, t);
        oobe_set_label(app->ui.oobe_big_date, d);
    }
    for (int i = 0; i < app->ui.oobe_clock_count; i++) {
        char t[16];
        oobe_zone_time(app->ui.oobe_clock_zones[i], "%H:%M", t, sizeof(t));
        oobe_set_label(app->ui.oobe_clock_labels[i], t);
    }
}

static const char *oobe_step_hint(App *app)
{
    switch (app->oobe_step) {
        case OOBE_STEP_WELCOME:  return "{A} 开始";
        case OOBE_STEP_LANGUAGE: return "{A} 下一步 / {B} 上一步";
        case OOBE_STEP_TIMEZONE: return "{A} 应用 / {Y} 日期 / {B} 上一步";
        case OOBE_STEP_THEME:    return "{A} 下一步 / {B} 上一步";
        case OOBE_STEP_LAYOUT:   return "{A} 下一步 / {B} 上一步";
        case OOBE_STEP_AVATAR:   return "{A} 选择 / {B} 上一步";
        case OOBE_STEP_NETWORK:
        case OOBE_STEP_GAMES:    return "{A} 确认 / {B} 上一步";
        case OOBE_STEP_OTHER:
            return "{A} 确认 / {B} 上一步";
        default: return "";
    }
}

static void oobe_welcome(App *app, lv_obj_t *parent, int x, int w, int y, int h)
{
    (void)x;
    const char *pad = backend_controller_name(&app->backend);
    char line[200];
    if (pad && *pad)
        snprintf(line, sizeof(line), "%s%s", tr("已识别手柄："), pad);
    else
        snprintf(line, sizeof(line), "%s", tr("未检测到手柄，可使用触摸操作"));
    char start[64];
    ui_button_hint(app, start, sizeof(start), tr("按 {A} 开始"));

    int sm_h = ui_text_height(FONT_SM);
    int md_h = ui_text_height(FONT_MD);
    if (h < 200) {
        int xl = ui_text_height(FONT_XL);
        int xs = ui_text_height(FONT_XS);
        int cy = y;
        oobe_halo(ui_label_center(parent, "太极", FONT_XL, oobe_fg(), x, cy, w, xl));
        oobe_halo(ui_label_center(parent, "TAIJI / NOVARETRO DESKTOP", FONT_XS,
                        oobe_fg(), x, cy + xl + 2, w, xs));
        lv_obj_t *cl = ui_label_center(parent, line, FONT_XS, oobe_fg(), x,
                                       cy + xl + xs + 8, w, xs);
        lv_label_set_long_mode(cl, LV_LABEL_LONG_DOT);
        oobe_halo(cl);
        oobe_halo(ui_label_center(parent, start, FONT_MD, oobe_accent(), x,
                        cy + xl + xs * 2 + 16, w, md_h));
        return;
    }

    int hero_h = ui_text_height(FONT_HERO);
    int cy = y + h / 2 - hero_h - 40;
    if (cy < y) cy = y;
    oobe_halo(ui_label_center(parent, "太极", FONT_HERO, oobe_fg(), x, cy, w, hero_h));
    oobe_halo(ui_label_center(parent, "TAIJI / NOVARETRO DESKTOP", FONT_SM,
                    oobe_fg(), x, cy + hero_h + 6, w, sm_h));
    lv_obj_t *cl = ui_label_center(parent, line, FONT_SM, oobe_fg(), x,
                                   cy + hero_h + sm_h + 24, w, sm_h);
    lv_label_set_long_mode(cl, LV_LABEL_LONG_DOT);
    oobe_halo(cl);
    oobe_halo(ui_label_center(parent, start, FONT_MD, oobe_accent(), x,
                    cy + hero_h + sm_h + 68, w, md_h));
}

static void oobe_language(App *app, lv_obj_t *parent, int x, int w, int y, int h)
{
    int gap = 24;
    int cw = (w - gap) / 2;
    int ch = ui_clamp(h * 30 / 100, 92, 170);
    if (ch > h) ch = h;
    int cy = y + (h - ch) / 2;
    if (cy < y) cy = y;
    static const char *names[2] = { "简体中文", "English" };
    static const char *subs[2] = { "界面与系统语言", "UI and system language" };
    for (int i = 0; i < 2; i++) {
        bool sel = app->oobe_focus == i;
        lv_obj_t *card = ui_comp_card(parent, x + i * (cw + gap), cy, cw, ch, 16);
        if (sel) {
            ui_report_focus_widget(card);
            app->ui.oobe_focus_obj = card;
        }
        int lg = ui_text_height(FONT_LG);
        int xs = ui_text_height(FONT_XS);
        ui_label_center(card, names[i], FONT_LG, oobe_fg(),
                        0, ch / 2 - lg - 2, cw, lg);
        ui_label_center(card, subs[i], FONT_XS, oobe_fg(),
                        0, ch / 2 + 6, cw, xs);
        oobe_clickable(app, card, i);
    }
}

static void oobe_timezone(App *app, lv_obj_t *parent, int x, int w, int y,
                          int h)
{
    int gap = 14;
    int xs = ui_text_height(FONT_XS);
    bool compact = h < 200 || w < 420;
    int lw = compact ? w : (w - gap) * 56 / 100;
    int rw = compact ? 0 : w - lw - gap;
    int date_h = 8 + xs + 2 + ui_text_height(FONT_SM) + 8;
    if (date_h < 44) date_h = 44;
    int list_h = h - date_h - 10;
    if (list_h < 44) list_h = 44;
    int n = app_timezone_option_count(app);

    lv_obj_t *list = lv_obj_create(parent);
    lv_obj_remove_style_all(list);
    lv_obj_set_pos(list, ui_scale_x(x), ui_scale_y(y));
    lv_obj_set_size(list, ui_scale_x(lw), ui_scale_y(list_h));
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    ui_scrollbar_style(list);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);
    app->ui.oobe_tz_list = list;

    int rh = ui_clamp(app->layout.h * 8 / 100, 30, 48);
    /* Reserve a right gutter for the overlay scrollbar so it never sits on
     * the row capsules / check mark. */
    int gutter = 16;
    int row_w = lw - gutter;
    if (row_w < 120) row_w = lw;
    lv_obj_t *focus_obj = NULL;
    for (int i = 0; i < n; i++) {
        bool sel = app->oobe_focus == i;
        bool current = app->oobe_tz == i;
        lv_obj_t *row = ui_comp_row(list, 0, i * (rh + 4), row_w, rh, 8);
        if (sel) ui_report_focus_widget(row);
        int sh = ui_text_height(FONT_SM);
        lv_obj_t *lbl = ui_label(row, app_timezone_option_id(app, i), FONT_SM,
                                  oobe_fg(), 14,
                                  (rh - sh) / 2, row_w - 50, sh);
        lv_label_set_long_mode(lbl, LV_LABEL_LONG_DOT);
        if (current) {
            ui_label_center(row, LV_SYMBOL_OK, FONT_SM, oobe_ok(),
                            row_w - 34, (rh - sh) / 2, 22, sh);
        }
        oobe_clickable(app, row, i);
        if (sel) focus_obj = row;
    }
    lv_obj_update_layout(list);
    if (app->oobe_tz_scroll > 0)
        lv_obj_scroll_to_y(list, app->oobe_tz_scroll, LV_ANIM_OFF);
    if (focus_obj) ui_scroll_into_view(focus_obj, false);

    /* 日期与时间 */
    lv_obj_t *dc = ui_comp_card(parent, x, y + list_h + 10, lw, date_h, 12);
    lv_obj_add_flag(dc, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(dc, oobe_date_clicked, LV_EVENT_CLICKED, app);
    ui_label(dc, tr("当前日期与时间"), FONT_XS, oobe_fg(), 14, 8,
             lw * 55 / 100, xs);
    char datebuf[64];
    oobe_zone_time(NULL, "%Y-%m-%d  %H:%M", datebuf, sizeof(datebuf));
    app->ui.oobe_date_label = ui_label(dc, datebuf, FONT_SM, oobe_fg(), 14,
                                       8 + xs + 2, lw * 62 / 100,
                                       ui_text_height(FONT_SM));
    char adjust[64];
    ui_button_hint(app, adjust, sizeof(adjust), tr("按 {Y} 调整"));
    ui_label_center(dc, adjust, FONT_XS, oobe_accent(), lw * 58 / 100,
                    (date_h - xs) / 2, lw * 40 / 100, xs);

    if (compact) return;

    /* 右侧世界时间 */
    lv_obj_t *card = ui_comp_card(parent, x + lw + gap, y, rw, h, 14);

    const char *tz = app_timezone_option_id(app, app->oobe_focus);
    snprintf(app->ui.oobe_big_zone, sizeof(app->ui.oobe_big_zone), "%s", tz);
    int xl = ui_text_height(FONT_XL);
    ui_label(card, tr("所选时区"), FONT_XS, oobe_fg(), 16, 12, rw - 32, xs);
    char big[16], big_date[40];
    oobe_zone_time(tz, "%H:%M", big, sizeof(big));
    oobe_zone_time(tz, "%Y-%m-%d", big_date, sizeof(big_date));
    app->ui.oobe_big_clock = ui_label(card, big, FONT_XL, oobe_fg(), 16,
                                      12 + xs + 2, rw - 32, xl);
    app->ui.oobe_big_date = ui_label(card, big_date, FONT_XS, oobe_fg(), 16,
                                     12 + xs + xl + 4, rw - 32, xs);
    lv_obj_t *zl = ui_label(card, tz, FONT_XS, oobe_accent(), 16,
                            12 + xs + xl + xs + 6, rw - 32, xs);
    lv_label_set_long_mode(zl, LV_LABEL_LONG_DOT);

    int head_h = 12 + xs + 2 + xl + 4 + xs + 6 + xs + 8;
    lv_obj_t *divider = ui_rect(card, 16, head_h - 8, rw - 32, 1, 0,
                                PAL.border);
    lv_obj_set_style_bg_opa(divider, 180, 0);

    int rows = OOBE_WORLD_COUNT;
    int avail = h - head_h - 8;
    if (avail / rows < 24 && avail / 24 < rows) rows = avail / 24;
    if (rows < 1) rows = 1;
    int wrh = ui_clamp(avail / rows, 20, 40);
    int sm = ui_text_height(FONT_SM);
    app->ui.oobe_clock_count = 0;
    for (int i = 0; i < rows; i++) {
        int ry = head_h + i * wrh;
        ui_label(card, tr(OOBE_WORLD_NAMES[i]), FONT_SM, oobe_fg(), 16,
                 ry + (wrh - sm) / 2, rw / 2, sm);
        char t[16];
        oobe_zone_time(OOBE_WORLD_ZONES[i], "%H:%M", t, sizeof(t));
        lv_obj_t *lab = ui_label(card, t, FONT_SM, oobe_accent(),
                                 rw / 2, ry + (wrh - sm) / 2, rw / 2 - 16, sm);
        lv_obj_set_style_text_align(lab, LV_TEXT_ALIGN_RIGHT, 0);
        int idx = app->ui.oobe_clock_count;
        if (idx < 8) {
            app->ui.oobe_clock_labels[idx] = lab;
            snprintf(app->ui.oobe_clock_zones[idx],
                     sizeof(app->ui.oobe_clock_zones[idx]), "%s",
                     OOBE_WORLD_ZONES[i]);
            app->ui.oobe_clock_count = idx + 1;
        }
    }
}

static void oobe_theme(App *app, lv_obj_t *parent, int x, int w, int y, int h)
{
    int n = theme_builtin_count() + 1;
    int gap = 10;
    int cw = (w - gap * (n - 1)) / n;
    int ch = ui_clamp(h * 45 / 100, 92, 150);
    if (ch > h) ch = h;
    int cy = y + (h - ch) / 2;
    if (cy < y) cy = y;
    int title_h = ui_text_height(FONT_SM);
    int sub_h = ui_text_height(FONT_XS);
    for (int i = 0; i < n; i++) {
        bool sel = app->oobe_focus == i;
        lv_obj_t *card = ui_comp_card(parent, x + i * (cw + gap), cy, cw, ch, 14);
        if (sel) {
            ui_report_focus_widget(card);
            app->ui.oobe_focus_obj = card;
        }
        int sw = cw - 20;
        int sh = ch - title_h - sub_h - 22;
        if (sh < 24) sh = 24;
        /* Opaque preview swatches must stay flat colour, not be picked up by
         * the deferred ui_rect()->liquid-glass conversion (that washed every
         * preview to transparent glass and hid the theme colours). */
        lv_obj_t *swatch = ui_obj(card, 10, 10, sw, sh, 10, PAL.card_soft);
        lv_obj_set_style_bg_opa(swatch, 255, 0);
        lv_obj_add_flag(swatch, LV_OBJ_FLAG_USER_1);
        uint32_t bg = 0;
        if (i == 0) {
            lv_obj_t *light = ui_obj(swatch, 0, 0, sw / 2, sh, 10, 0xFFFFFFFF);
            lv_obj_t *dark = ui_obj(swatch, sw / 2, 0, sw - sw / 2, sh, 10,
                                    0xFF1A1E2A);
            lv_obj_t *dot = ui_obj(swatch, sw / 2 - 6, sh / 2 - 6, 12, 12, 6,
                                   PAL.accent);
            lv_obj_set_style_bg_opa(dot, 220, 0);
            (void)light; (void)dark;
        } else {
            uint32_t cc = 0, ac = 0;
            theme_preview_colors(i - 1, &bg, &cc, &ac);
            lv_obj_set_style_bg_color(swatch, lv_color_hex(bg), 0);
            lv_obj_t *inner = ui_obj(swatch, sw / 6, sh / 4, sw * 2 / 3,
                                     sh / 2, 8, cc);
            (void)inner;
            lv_obj_t *dot = ui_obj(swatch, sw - 18, 8, 10, 10, 5, ac);
            (void)dot;
        }
        char label[64];
        if (i == 0) {
            snprintf(label, sizeof(label), "%s", tr("自动"));
        } else {
            oobe_display_name(theme_preset_name(i - 1), label, sizeof(label));
        }
        lv_obj_t *name = ui_label_center(card, label, FONT_SM, oobe_fg(),
                                         0, ch - title_h - sub_h - 10,
                                         cw, title_h);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        if (i == 0) {
            ui_label_center(card, "19:00–07:00", FONT_XS, oobe_fg(),
                            0, ch - sub_h - 6, cw, sub_h);
        } else {
            int lum = ((int)((bg >> 16) & 0xFF) * 299 +
                       (int)((bg >> 8) & 0xFF) * 587 +
                       (int)(bg & 0xFF) * 114) / 1000;
            lv_obj_t *mode = ui_label_center(card, lum > 140 ? "浅色" : "深色",
                                             FONT_XS, oobe_fg(),
                                             0, ch - sub_h - 6, cw, sub_h);
            lv_label_set_long_mode(mode, LV_LABEL_LONG_DOT);
        }
        oobe_clickable(app, card, i);
    }
}

static void oobe_layout(App *app, lv_obj_t *parent, int x, int w, int y, int h)
{
    int n = oobe_layout_option_count();
    int gap = 12;
    int cw = (w - gap * (n - 1)) / n;
    int ch = ui_clamp(h * 48 / 100, 104, 168);
    if (ch > h) ch = h;
    int cy = y + (h - ch) / 2;
    if (cy < y) cy = y;
    int title_h = ui_text_height(FONT_SM);
    int sub_h = ui_text_height(FONT_XS);
    for (int i = 0; i < n; i++) {
        bool sel = app->oobe_focus == i;
        lv_obj_t *card = ui_comp_card(parent, x + i * (cw + gap), cy, cw, ch, 14);
        if (sel) {
            ui_report_focus_widget(card);
            app->ui.oobe_focus_obj = card;
        }
        int sw = cw - 20;
        int sh = ch - title_h - sub_h - 24;
        if (sh < 24) sh = 24;
        lv_obj_t *pv = ui_obj(card, 10, 10, sw, sh, 10, PAL.card_soft);
        lv_obj_set_style_bg_opa(pv, 210, 0);
        lv_obj_add_flag(pv, LV_OBJ_FLAG_USER_1);
        lv_obj_t *bar = ui_obj(pv, sw / 12, 5, sw * 5 / 6, 5, 2, PAL.accent);
        lv_obj_set_style_bg_opa(bar, 190, 0);
        int gx = sw / 12, gy = 14;
        int gw = (sw * 5 / 6 - 6) / 2;
        int gh = sh - 20;
        if (gh < 8) gh = 8;
        if (i % 3 == 1) {
            lv_obj_t *left = ui_obj(pv, gx, gy, gw, gh, 4, PAL.accent2);
            lv_obj_set_style_bg_opa(left, 120, 0);
            lv_obj_t *r1 = ui_obj(pv, gx + gw + 6, gy, gw, (gh - 4) / 2, 4, PAL.border);
            lv_obj_set_style_bg_opa(r1, 150, 0);
            lv_obj_t *r2 = ui_obj(pv, gx + gw + 6, gy + (gh + 4) / 2, gw,
                                   (gh - 4) / 2, 4, PAL.border);
            lv_obj_set_style_bg_opa(r2, 150, 0);
        } else if (i % 3 == 2) {
            int rw = (sw * 5 / 6) / 3;
            for (int k = 0; k < 3; k++) {
                lv_obj_t *p = ui_obj(pv, gx + k * (rw + 2), gy, rw - 2, gh, 4,
                                     k == 1 ? PAL.accent2 : PAL.border);
                lv_obj_set_style_bg_opa(p, k == 1 ? 140 : 130, 0);
            }
        } else {
            int rows = 2, cols = 3;
            int bw = (sw * 5 / 6 - (cols - 1) * 3) / cols;
            int bh = (gh - 3) / rows;
            for (int r = 0; r < rows; r++)
                for (int c = 0; c < cols; c++) {
                    lv_obj_t *b = ui_obj(pv, gx + c * (bw + 3),
                                         gy + r * (bh + 3), bw, bh, 3,
                                         r == 0 && c == 0 ? PAL.accent2 : PAL.border);
                    lv_obj_set_style_bg_opa(b, r == 0 && c == 0 ? 140 : 110, 0);
                }
        }
        char label[96];
        if (i == 0) {
            snprintf(label, sizeof(label), "%s", tr("原生桌面"));
        } else {
            oobe_display_name(theme_layout_name(i - 1), label, sizeof(label));
        }
        lv_obj_t *name = ui_label_center(card, label, FONT_SM, oobe_fg(),
                                         0, ch - title_h - sub_h - 10,
                                         cw, title_h);
        lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
        const char *desc = "原生游戏桌面布局";
        if (i > 0) {
            const char *full = theme_layout_name(i - 1);
            if (strstr(full, "iiSU") || strstr(full, "iisu"))
                desc = "玻璃卡片与封面宫格";
            else if (strcasestr(full, "switch"))
                desc = "状态栏与居中游戏栏";
            else if (strcasestr(full, "desktop"))
                desc = "桌面图标与封面侧栏";
            else
                desc = "可选首页布局";
        }
        lv_obj_t *dl = ui_label_center(card, tr(desc), FONT_XS, oobe_fg(),
                                       0, ch - sub_h - 6, cw, sub_h);
        lv_label_set_long_mode(dl, LV_LABEL_LONG_DOT);
        oobe_clickable(app, card, i);
    }
}

static void oobe_avatar_preview(App *app, lv_obj_t *parent, int x, int y,
                                int w, int h)
{
    int xs = ui_text_height(FONT_XS);
    int sm = ui_text_height(FONT_SM);
    lv_obj_t *card = ui_comp_card(parent, x, y, w, h, 16);
    int av_d = ui_clamp(ui_min(w - 32, h - xs - sm - 48), 56, 150);
    int ax = (w - av_d) / 2;
    int group_h = av_d + 10 + xs + 2 + sm;
    int ay = (h - group_h) / 2;
    if (ay < 12) ay = 12;
    lv_obj_t *circle = ui_obj(card, ax, ay, av_d, av_d, av_d / 2,
                              PAL.accent);
    lv_obj_set_style_bg_opa(circle, 255, 0);
    lv_obj_set_style_bg_grad_color(circle, lv_color_hex(PAL.accent2), 0);
    lv_obj_set_style_bg_grad_dir(circle, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_clip_corner(circle, true, 0);
    lv_obj_add_flag(circle, LV_OBJ_FLAG_USER_1);
    if (app->avatar_path[0] && file_exists(app->avatar_path)) {
        char *src = ui_img_src(app->avatar_path);
        if (src) {
            lv_obj_t *img = lv_image_create(circle);
            lv_obj_remove_style_all(img);
            lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
            int cw = lv_obj_get_width(circle);
            int ch = lv_obj_get_height(circle);
            if (cw <= 0 || ch <= 0) {
                cw = ui_scale_x(av_d);
                ch = ui_scale_y(av_d);
            }
            lv_obj_set_size(img, cw, ch);
            lv_obj_center(img);
            lv_image_set_src(img, src);
            lv_image_set_inner_align(img, LV_IMAGE_ALIGN_COVER);
            free(src);
        }
    } else {
        int hd = av_d * 30 / 100;
        lv_obj_t *head = ui_obj(circle, (av_d - hd) / 2, av_d * 17 / 100,
                                hd, hd, hd / 2, 0xFFFFFFFF);
        lv_obj_set_style_bg_opa(head, 242, 0);
        lv_obj_add_flag(head, LV_OBJ_FLAG_USER_1);
        int tw = av_d * 60 / 100, th = av_d * 40 / 100;
        lv_obj_t *torso = ui_obj(circle, (av_d - tw) / 2, av_d * 53 / 100,
                                 tw, th, av_d * 17 / 100, 0xFFFFFFFF);
        lv_obj_set_style_bg_opa(torso, 242, 0);
        lv_obj_add_flag(torso, LV_OBJ_FLAG_USER_1);
    }
    int ty = ay + av_d + 10;
    ui_label_center(card, tr("当前头像"), FONT_XS, oobe_fg(), 0, ty,
                    w, xs);
    lv_obj_t *st = ui_label_center(card,
                    app->avatar_path[0] ? tr("已自定义") : tr("默认"),
                    FONT_SM, oobe_accent(), 0, ty + xs + 2, w, sm);
    lv_label_set_long_mode(st, LV_LABEL_LONG_DOT);
}

static int g_oobe_avatar_cols = 4;

int ui_oobe_avatar_cols(void)
{
    return g_oobe_avatar_cols > 0 ? g_oobe_avatar_cols : 4;
}

static void oobe_avatar(App *app, lv_obj_t *parent, int x, int w, int y, int h)
{
    user_avatar_builtin_rescan();
    int nb = user_avatar_builtin_count();
    if (nb > 8) nb = 8;
    int rows = nb + 3;
    if (app->oobe_focus < 0) app->oobe_focus = 0;
    if (app->oobe_focus >= rows) app->oobe_focus = rows - 1;
    bool compact = h < 240 || w < 460;
    int gap = 16;
    int lw = compact ? w : (w - gap) * 36 / 100;
    int rw = compact ? w : w - lw - gap;
    int preview_h = compact ? ui_clamp(h * 36 / 100, 96, 150)
                            : ui_clamp(h * 62 / 100, 180, 260);
    oobe_avatar_preview(app, parent, x, y, lw, preview_h);
    int lx = compact ? x : x + lw + gap;
    int ly = compact ? y + preview_h + 8 : y;
    int lh = compact ? h - preview_h - 8 : h;
    if (lh < 40) lh = 40;

    lv_obj_t *list = lv_obj_create(parent);
    lv_obj_remove_style_all(list);
    lv_obj_set_pos(list, ui_scale_x(lx), ui_scale_y(ly));
    lv_obj_set_size(list, ui_scale_x(rw), ui_scale_y(lh));
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    ui_scrollbar_style(list);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);

    int rh = ui_clamp(app->layout.h * 8 / 100, 34, 48);
    int gutter = 14;
    int row_w = rw - gutter;
    if (row_w < 140) row_w = rw;
    int cols = row_w >= 420 ? 4 : (row_w >= 280 ? 3 : 2);
    g_oobe_avatar_cols = cols;
    int tile_gap = 12;
    int tile_w = (row_w - tile_gap * (cols - 1)) / cols;
    if (tile_w < 56) tile_w = 56;
    int xs = ui_text_height(FONT_XS);
    int sm = ui_text_height(FONT_SM);
    int td = ui_clamp(tile_w - 26, 40, 88);
    int label_h = xs * 2;
    int tile_h = 10 + td + 6 + label_h + 10;
    int grid_rows = nb > 0 ? (nb + cols - 1) / cols : 0;
    int grid_h = grid_rows > 0 ? grid_rows * tile_h + (grid_rows - 1) * tile_gap : 0;
    for (int i = 0; i < nb; i++) {
        int col = i % cols;
        int row_i = i / cols;
        int tx = col * (tile_w + tile_gap);
        int ty = row_i * (tile_h + tile_gap);
        bool sel = app->oobe_focus == i;
        lv_obj_t *tile = ui_comp_card(list, tx, ty, tile_w, tile_h, 14);
        if (sel) {
            ui_report_focus_widget(tile);
            app->ui.oobe_focus_obj = tile;
        }
        lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
        const char *path = user_avatar_builtin_path(i);
        lv_obj_t *th = ui_obj(tile, (tile_w - td) / 2, 10, td, td, td / 2,
                              PAL.accent);
        lv_obj_set_style_bg_opa(th, 255, 0);
        lv_obj_set_style_clip_corner(th, true, 0);
        lv_obj_add_flag(th, LV_OBJ_FLAG_USER_1);
        if (path && file_exists(path)) {
            char *src = ui_img_src(path);
            if (src) {
                lv_obj_t *img = lv_image_create(th);
                lv_obj_remove_style_all(img);
                lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE |
                                            LV_OBJ_FLAG_SCROLLABLE);
                int tw = lv_obj_get_width(th);
                int thh = lv_obj_get_height(th);
                if (tw <= 0 || thh <= 0) {
                    tw = ui_scale_x(td);
                    thh = ui_scale_y(td);
                }
                lv_obj_set_size(img, tw, thh);
                lv_obj_center(img);
                lv_image_set_src(img, src);
                lv_image_set_inner_align(img, LV_IMAGE_ALIGN_COVER);
                free(src);
            }
        }
        const char *lbl = user_avatar_builtin_label(i);
        lv_obj_t *ll = ui_label(tile, lbl ? lbl : "avatar", FONT_XS,
                                oobe_fg(), 6, 10 + td + 6,
                                tile_w - 12, label_h);
        lv_obj_set_style_text_align(ll, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(ll, LV_LABEL_LONG_WRAP);
        oobe_clickable(app, tile, i);
    }
    for (int i = nb; i < rows; i++) {
        int ai = i - nb;
        int ay = grid_h + (grid_h > 0 ? 16 : 0) + ai * (rh + 6);
        bool sel = app->oobe_focus == i;
        lv_obj_t *row = ui_comp_row(list, 0, ay, row_w, rh, 10);
        if (sel) {
            ui_report_focus_widget(row);
            app->ui.oobe_focus_obj = row;
        }
        const char *label = i == nb ? tr("选择图片…") :
                            (i == nb + 1 ? tr("恢复默认头像") :
                                           tr("下一步"));
        lv_obj_t *ll = ui_label(row, label, FONT_SM,
                                i == nb + 2 ? oobe_accent() : oobe_fg(),
                                14, (rh - sm) / 2, row_w - 28, sm);
        lv_obj_set_style_text_align(ll, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(ll, LV_LABEL_LONG_DOT);
        oobe_clickable(app, row, i);
    }
    lv_obj_update_layout(list);
    if (app->ui.oobe_focus_obj)
        ui_scroll_into_view(app->ui.oobe_focus_obj, false);
}

static void oobe_choice_rows(App *app, lv_obj_t *parent, int x, int y, int w,
                             const char *t0, const char *s0,
                             const char *t1, const char *s1)
{
    /* Two text lines per option: the row must be taller than both lines plus
     * padding, otherwise the subtitle is cut at the bottom.  Derive the
     * height from the real font metrics so it scales with the UI scale. */
    int sm = ui_text_height(FONT_SM);
    int xs = ui_text_height(FONT_XS);
    int inner = sm + 4 + xs;
    int rh = inner + 20;
    int min_rh = ui_clamp(app->layout.h * 10 / 100, 40, 64);
    if (rh < min_rh) rh = min_rh;
    int top = (rh - inner) / 2;
    for (int i = 0; i < 2; i++) {
        bool sel = app->oobe_focus == i;
        lv_obj_t *row = ui_comp_row(parent, x, y + i * (rh + 8), w, rh, 12);
        if (sel) {
            ui_report_focus_widget(row);
            app->ui.oobe_focus_obj = row;
        }
        lv_obj_t *tl = ui_label(row, i == 0 ? t0 : t1, FONT_SM, oobe_fg(),
                                16, top, w - 32, sm);
        lv_label_set_long_mode(tl, LV_LABEL_LONG_DOT);
        lv_obj_t *sl = ui_label(row, i == 0 ? s0 : s1, FONT_XS, oobe_fg(),
                                16, top + sm + 4, w - 32, xs);
        lv_label_set_long_mode(sl, LV_LABEL_LONG_DOT);
        oobe_clickable(app, row, i);
    }
}

static int oobe_status_card_height(const char *sub)
{
    int xs = ui_text_height(FONT_XS);
    int sm = ui_text_height(FONT_SM);
    int ch = 12 + xs + 6 + sm;
    if (sub && *sub) ch += 10 + xs;
    return ch + 12;
}

static int oobe_choice_rows_height(App *app)
{
    int sm = ui_text_height(FONT_SM);
    int xs = ui_text_height(FONT_XS);
    int inner = sm + 4 + xs;
    int rh = inner + 20;
    int min_rh = ui_clamp(app->layout.h * 10 / 100, 40, 64);
    if (rh < min_rh) rh = min_rh;
    return 2 * rh + 8;
}

static int oobe_status_card(App *app, lv_obj_t *parent, int x, int y, int w,
                            const char *title, const char *value,
                            const char *sub)
{
    (void)app;
    int xs = ui_text_height(FONT_XS);
    int sm = ui_text_height(FONT_SM);
    /* Title + value + optional sub line, with the same padding rhythm.  The
     * previous fixed 62..96 px card cut the third line on small layouts. */
    int ch = oobe_status_card_height(sub);
    lv_obj_t *card = ui_comp_card(parent, x, y, w, ch, 14);
    ui_label(card, title, FONT_XS, oobe_fg(), 16, 12, w - 32, xs);
    lv_obj_t *v = ui_label(card, value, FONT_SM, oobe_fg(), 16, 12 + xs + 6,
                           w - 32, sm);
    lv_label_set_long_mode(v, LV_LABEL_LONG_DOT);
    if (sub && *sub) {
        lv_obj_t *sl = ui_label(card, sub, FONT_XS, oobe_fg(), 16,
                                12 + xs + 6 + sm + 10, w - 32, xs);
        lv_label_set_long_mode(sl, LV_LABEL_LONG_DOT);
    }
    return ch;
}

static void oobe_network(App *app, lv_obj_t *parent, int x, int w, int y, int h)
{
    char status[256];
    if (app->wifi.current_ssid[0])
        snprintf(status, sizeof(status), "%s", app->wifi.current_ssid);
    else if (!app->wifi.enabled)
        snprintf(status, sizeof(status), "%s", "Wi-Fi 已关闭");
    else
        snprintf(status, sizeof(status), "%s", "未连接");
    char sub[192];
    const char *bt = app->bt.enabled ? tr("蓝牙已开启") : tr("蓝牙已关闭");
    if (app->wifi.current_ssid[0]) {
        if (i18n_language() == 1)
            snprintf(sub, sizeof(sub), "Connected, %s", bt);
        else
            snprintf(sub, sizeof(sub), "已连接，%s", bt);
    } else {
        if (i18n_language() == 1)
            snprintf(sub, sizeof(sub), "Connect to use the app store, %s", bt);
        else
            snprintf(sub, sizeof(sub), "连接后才能使用应用商店，%s", bt);
    }
    int card_h_est = oobe_status_card_height(sub);
    int total = card_h_est + 14 + oobe_choice_rows_height(app);
    int cy = y + (h > total ? (h - total) / 2 : 0);
    if (cy < y) cy = y;
    int card_h = oobe_status_card(app, parent, x, cy, w, "当前网络与蓝牙",
                                  status, sub);
    cy += card_h + 14;
    oobe_choice_rows(app, parent, x, cy, w,
                     "打开网络与蓝牙设置", "扫描并连接 Wi-Fi / 蓝牙设备",
                     "下一步", "稍后也可以在控制中心连接");
}

static void oobe_games(App *app, lv_obj_t *parent, int x, int w, int y, int h)
{
    const char *value = app->oobe_rom[0] ? app->oobe_rom : "未选择";
    const char *sub = app->oobe_rom[0] ? "完成后会扫描这个目录" :
                      "选择存放 ROM 的文件夹";
    char base_sub[128];
    char sub0[192];
    ui_button_hint(app, base_sub, sizeof(base_sub), tr("输入路径，或按 {Y} 浏览选择"));
    snprintf(sub0, sizeof(sub0), "%s", base_sub);
    int card_h_est = oobe_status_card_height(sub);
    int total = card_h_est + 14 + oobe_choice_rows_height(app);
    int cy = y + (h > total ? (h - total) / 2 : 0);
    if (cy < y) cy = y;
    int card_h = oobe_status_card(app, parent, x, cy, w, "游戏目录",
                                  value, sub);
    cy += card_h + 14;
    oobe_choice_rows(app, parent, x, cy, w,
                     "选择目录", sub0,
                     "下一步", "稍后也可以在文件页添加");
}

static void oobe_other(App *app, lv_obj_t *parent, int x, int w, int y, int h)
{
    int gap = 14;
    int block_w = ui_min(w, 780);
    int bx = x + (w - block_w) / 2;
    int lw = (block_w - gap) * 54 / 100;
    int rw = block_w - lw - gap;

    char recap[600];
    char theme_buf[80];
    const char *lang = app->config.language == 1 ? "English" : tr("中文");
    const char *tz = app_timezone_option_id(app, app->oobe_tz);
    const char *theme;
    if (app->config.theme_auto) theme = tr("自动");
    else {
        oobe_display_name(theme_preset_name(app->config.theme),
                          theme_buf, sizeof(theme_buf));
        theme = theme_buf;
    }
    const char *net = app->wifi.current_ssid[0] ? app->wifi.current_ssid :
                      tr("未连接");
    const char *games = app->oobe_rom[0] ? app->oobe_rom : tr("未选择");
    snprintf(recap, sizeof(recap), "%s / %s / %s / %s / %.120s",
             lang, tz, theme, net, games);

    int xs = ui_text_height(FONT_XS);
    int finish_h = ui_clamp(h * 9 / 100, 36, 54);
    const int other_rows = 5;
    int rh = ui_clamp((h - xs - 10 - finish_h - 18) / other_rows - 6, 30, 46);
    int block_h = xs + 10 + other_rows * (rh + 6) + 6 + finish_h;
    int block_y = y + (h > block_h ? (h - block_h) / 2 : 0);
    if (block_y < y) block_y = y;

    lv_obj_t *rl = ui_label(parent, recap, FONT_XS, oobe_fg(),
                            bx, block_y, block_w, xs);
    lv_label_set_long_mode(rl, LV_LABEL_LONG_DOT);
    oobe_halo(rl);

    int row_y = block_y + xs + 10;

    char v0[64], v1[64], v2[64], v3[16], v4[16];
    if (app->config.ui_scale_auto)
        snprintf(v0, sizeof(v0), "%s（%d%%）", tr("自动"),
                 app_ui_scale_setting(app));
    else
        snprintf(v0, sizeof(v0), "%d%%", app->config.ui_scale);
    if (app->config.refresh_hz == 0)
        snprintf(v1, sizeof(v1), "%s（%d Hz）", tr("自动"),
                 backend_display_refresh_hz(&app->backend));
    else
        snprintf(v1, sizeof(v1), "%d Hz", app->config.refresh_hz);
    if (i18n_language() == 1)
        snprintf(v2, sizeof(v2), "%d", app->config.max_paused_apps);
    else
        snprintf(v2, sizeof(v2), "%d %s", app->config.max_paused_apps, tr("个"));
    snprintf(v3, sizeof(v3), "%s", app->config.low_power ? tr("开启") : tr("关闭"));
    snprintf(v4, sizeof(v4), "%s", app->config.sound ? tr("开启") : tr("关闭"));

    const char *titles[5] = {
        "界面缩放", "刷新率", "最大暂停应用", "低内存模式", "界面音效"
    };
    const char *values[5] = { v0, v1, v2, v3, v4 };
    int sm = ui_text_height(FONT_SM);
    for (int i = 0; i < other_rows; i++) {
        bool sel = app->oobe_focus == i;
        lv_obj_t *row = ui_comp_row(parent, bx, row_y + i * (rh + 6), lw, rh, 10);
        if (sel) {
            ui_report_focus_widget(row);
            app->ui.oobe_focus_obj = row;
        }
        ui_label(row, titles[i], FONT_SM, oobe_fg(),
                 14, (rh - sm) / 2, lw * 52 / 100, sm);
        lv_obj_t *v = ui_label(row, values[i], FONT_SM, oobe_accent(),
                               lw * 48 / 100, (rh - sm) / 2,
                               lw * 48 / 100 - 12, sm);
        lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
        oobe_clickable(app, row, i);
    }

    int by = row_y + other_rows * (rh + 6) + 6;
    bool sel = app->oobe_focus == other_rows;
    lv_obj_t *btn = ui_obj(parent, bx, by, lw, finish_h, finish_h / 2,
                           oobe_cta_bg());
    lv_obj_set_style_shadow_width(btn, 18, 0);
    lv_obj_set_style_shadow_color(btn, lv_color_hex(PAL.accent), 0);
    lv_obj_set_style_shadow_opa(btn, 70, 0);
    lv_obj_set_style_shadow_offset_y(btn, 4, 0);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_USER_1);
    {
        int lh = ui_text_height(FONT_MD);
        ui_label_center(btn, tr("进入太极"), FONT_MD, 0xFFFFFFFFu,
                        0, (finish_h - lh) / 2, lw, lh);
    }
    if (sel) {
        ui_report_focus_widget(btn);
        app->ui.oobe_focus_obj = btn;
    }
    oobe_clickable(app, btn, other_rows);

    /* 右侧说明卡 */
    lv_obj_t *card = ui_comp_card(parent, bx + lw + gap, row_y, rw,
                               by + finish_h - row_y, 14);

    static const char *const desc_keys[5] = {
        "自动会按屏幕尺寸选择合适缩放；手动可固定 100% / 125% / 150% 等档位。",
        "限制帧率可以省电；自动会跟随屏幕刷新率。",
        "切到其他应用时最多保留几个在后台，超出后最早的会被关闭。",
        "低内存模式会减少界面缓存与后台保留；触屏设备建议开启。",
        "关闭界面音效后，导航与确认操作保持静音。",
    };
    const char *ttl = app->oobe_focus == other_rows ? tr("进入太极")
                                                    : tr(titles[app->oobe_focus]);
    const char *desc = app->oobe_focus == other_rows ?
        tr("完成后保存所有设置并进入太极。") : tr(desc_keys[app->oobe_focus]);
    const char *val = app->oobe_focus == other_rows ? NULL : values[app->oobe_focus];

    ui_label(card, tr("说明"), FONT_XS, oobe_fg(), 16, 14, rw - 32, xs);
    int lg = ui_text_height(FONT_LG);
    lv_obj_t *tl = ui_label(card, ttl, FONT_LG, oobe_fg(), 16, 14 + xs + 4,
                            rw - 32, lg);
    lv_label_set_long_mode(tl, LV_LABEL_LONG_DOT);
    lv_obj_t *dl = ui_label(card, desc, FONT_SM, oobe_fg(), 16,
                            14 + xs + lg + 14, rw - 32,
                            ui_text_height(FONT_SM) * 3);
    lv_label_set_long_mode(dl, LV_LABEL_LONG_WRAP);
    if (val) {
        ui_label(card, tr("当前值"), FONT_XS, oobe_fg(), 16,
                 14 + xs + lg + 14 + ui_text_height(FONT_SM) * 3 + 14,
                 rw - 32, xs);
        lv_obj_t *vl = ui_label(card, val, FONT_MD, oobe_accent(), 16,
                                14 + xs + lg + 14 + ui_text_height(FONT_SM) * 3 + 14 + xs + 4,
                                rw - 32, ui_text_height(FONT_MD));
        lv_label_set_long_mode(vl, LV_LABEL_LONG_DOT);
    }
}

void ui_build_oobe(App *app)
{
    UiLayout *L = &app->layout;
    /* Use the same page bootstrap as Game Desktop: the baked backdrop draws
     * the selected built-in wallpaper (OOBE is fixed to Deep Space while setup
     * runs, never the iiSU Wii U wallpaper). */
    ui_page_glass_backdrop(app);
    if (!app->oobe) return;

    app->ui.oobe_big_clock = NULL;
    app->ui.oobe_big_date = NULL;
    app->ui.oobe_big_zone[0] = '\0';
    app->ui.oobe_date_label = NULL;
    app->ui.oobe_clock_count = 0;
    app->ui.oobe_tz_list = NULL;
    app->ui.oobe_content = NULL;
    app->ui.oobe_focus_obj = NULL;

    if (app->oobe_last_step != app->oobe_step) {
        app->oobe_content_scroll = 0;
        app->oobe_tz_scroll = 0;
        app->oobe_last_step = app->oobe_step;
    }

    int pad = ui_clamp(L->w * 4 / 100, 14, 32);
    int panel_w = ui_min(L->w - pad * 2, 860);
    int panel_x = (L->w - panel_w) / 2;
    int top = ui_clamp(L->h * 5 / 100, 12, 40);
    int bottom = L->h - ui_clamp(L->h * 5 / 100, 12, 40);

    int steps = OOBE_STEP_COUNT;
    int dot = ui_clamp(L->h / 100, 5, 9);
    int step_gap = dot + 7;
    int total = (steps - 1) * step_gap + dot;
    int dx = (L->w - total) / 2;
    for (int i = 0; i < steps; i++) {
        lv_obj_t *d = ui_rect(app->ui.root, dx + i * step_gap, top, dot, dot,
                              dot / 2, PAL.border);
        lv_obj_set_style_bg_opa(d, 100, 0);
        if (i == app->oobe_step) {
            lv_obj_set_style_bg_color(d, lv_color_hex(PAL.accent), 0);
            lv_obj_set_style_bg_opa(d, 240, 0);
            lv_obj_set_style_shadow_width(d, 8, 0);
            lv_obj_set_style_shadow_color(d, lv_color_hex(PAL.accent), 0);
            lv_obj_set_style_shadow_opa(d, 90, 0);
        }
    }
    static const char *titles[OOBE_STEP_COUNT] = {
        "初始设置", "选择语言", "设置时区", "选择主题", "选择布局",
        "选择用户头像", "连接网络", "添加游戏目录", "其他设置",
    };
    static const char *subs[OOBE_STEP_COUNT] = {
        "第一次启动需要完成几项设置",
        "界面和系统语言",
        "让时间和所在地区一致",
        "选择喜欢的配色，稍后也可以修改",
        "选择首页布局，稍后也可以在设置中修改",
        "锁屏与首页会使用同一头像，可稍后更换",
        "连接 Wi-Fi 与蓝牙，可稍后设置",
        "选择存放游戏 ROM 的目录",
        "最后确认显示与应用设置",
    };
    int title_y = top + dot + 10;
    int title_h = ui_text_height(FONT_XL);
    int sub_h = ui_text_height(FONT_XS);
    oobe_halo(ui_label_center(app->ui.root, titles[app->oobe_step], FONT_XL,
                    oobe_fg(), 0, title_y, L->w, title_h));
    oobe_halo(ui_label_center(app->ui.root, subs[app->oobe_step], FONT_XS,
                    oobe_fg(), 0, title_y + title_h + 2, L->w, sub_h));

    int content_y = title_y + title_h + sub_h + 16;
    int content_h = bottom - content_y - 26;
    if (content_h < 80) content_h = 80;

    /* 空间足够时直接画在 root 上，保持原有观感；小屏幕才套滚动容器。 */
    lv_obj_t *parent = app->ui.root;
    int cx = panel_x, cy = content_y, cw = panel_w, ch = content_h;
    if (content_h < 280) {
        lv_obj_t *content = lv_obj_create(app->ui.root);
        lv_obj_remove_style_all(content);
        lv_obj_set_pos(content, ui_scale_x(panel_x), ui_scale_y(content_y));
        lv_obj_set_size(content, ui_scale_x(panel_w), ui_scale_y(content_h));
        lv_obj_set_style_pad_all(content, 0, 0);
        lv_obj_set_scroll_dir(content, LV_DIR_VER);
        ui_scrollbar_style(content);
        lv_obj_add_flag(content, LV_OBJ_FLAG_SCROLLABLE);
        app->ui.oobe_content = content;
        parent = content;
        cx = 3;
        cy = 3;
        cw = panel_w - 6;
        ch = content_h - 6;
        if (cw < 120) cw = panel_w;
        if (ch < 40) ch = content_h;
    }
    switch (app->oobe_step) {
        case OOBE_STEP_WELCOME:
            oobe_welcome(app, parent, cx, cw, cy, ch);
            break;
        case OOBE_STEP_LANGUAGE:
            oobe_language(app, parent, cx, cw, cy, ch);
            break;
        case OOBE_STEP_TIMEZONE:
            oobe_timezone(app, parent, cx, cw, cy, ch);
            break;
        case OOBE_STEP_THEME:
            oobe_theme(app, parent, cx, cw, cy, ch);
            break;
        case OOBE_STEP_LAYOUT:
            oobe_layout(app, parent, cx, cw, cy, ch);
            break;
        case OOBE_STEP_AVATAR:
            oobe_avatar(app, parent, cx, cw, cy, ch);
            break;
        case OOBE_STEP_NETWORK:
            oobe_network(app, parent, cx, cw, cy, ch);
            break;
        case OOBE_STEP_GAMES:
            oobe_games(app, parent, cx, cw, cy, ch);
            break;
        case OOBE_STEP_OTHER:
            oobe_other(app, parent, cx, cw, cy, ch);
            break;
        default:
            break;
    }

    if (app->ui.oobe_content) {
        lv_obj_update_layout(app->ui.oobe_content);
        if (app->oobe_content_scroll > 0)
            lv_obj_scroll_to_y(app->ui.oobe_content,
                               app->oobe_content_scroll, LV_ANIM_OFF);
    }
    if (app->ui.oobe_focus_obj)
        ui_scroll_into_view(app->ui.oobe_focus_obj, false);

    /* Welcome already shows a large "press A" action in the centre; the
     * bottom duplicate just adds noise. */
    if (app->oobe_step != OOBE_STEP_WELCOME) {
        char hint[256];
        ui_button_hint(app, hint, sizeof(hint), tr(oobe_step_hint(app)));
        oobe_halo(ui_label_center(app->ui.root, hint, FONT_XS, oobe_fg(),
                        0, bottom - 18, L->w, ui_text_height(FONT_XS)));
    }
}

// SPDX-License-Identifier: GPL-3.0-or-later
/* Museum home / hall: transparent LVGL overlay above the taiji-mum 3D layer. */
#include "app.h"
#include "ui.h"
#include "theme.h"
#include "util.h"
#include "museum_sync.h"
#include "museum_series_layout.h"
#include "museum_genre_layout.h"
#include "museum_publisher_layout.h"
#include "taiji_mum.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <dirent.h>
#include <sys/stat.h>

static const char *const kPlatformNames[4] = {
    "Game Boy Advance", "Game Boy Color", "Game Boy", "卡带库"
};
static const char *const kPlatformMarks[4] = {
    "GAME BOY ADVANCE", "GAME BOY COLOR", "GAME BOY", "CARTRIDGE LIBRARY"
};
static const char *const kPlatformMeta[4] = {
    "2001 • 任天堂", "1998 • 任天堂", "1989 • 任天堂", "本地 • 已识别"
};
static const char *const kPlatformEdition[4] = {
    "Game Boy Advance • 橙色", "Game Boy Color • 紫色",
    "Game Boy • 灰色", "Cartridge Library"
};

typedef struct {
    App *app;
    int index;
} MuseumClickCtx;

static void museum_x_exec(void *var, int32_t v);

/* Soft radial white bloom used behind the selected menu row. */
static lv_image_dsc_t g_glow_dsc;
static uint32_t g_glow_px[64 * 64];

static void museum_glow_init(void)
{
    if (g_glow_dsc.data) return;
    const int n = 64;
    for (int y = 0; y < n; y++) {
        for (int x = 0; x < n; x++) {
            float dx = (x + 0.5f) / n * 2.0f - 1.0f;
            float dy = (y + 0.5f) / n * 2.0f - 1.0f;
            float r = sqrtf(dx * dx + dy * dy);
            if (r > 1.0f) r = 1.0f;
            float a = 1.0f - r;
            a = a * a * (3.0f - 2.0f * a);
            uint32_t alpha = (uint32_t)(a * 230.0f);
            g_glow_px[y * n + x] = (alpha << 24) | 0x00FFFFFFu;
        }
    }
    memset(&g_glow_dsc, 0, sizeof(g_glow_dsc));
    g_glow_dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    g_glow_dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
    g_glow_dsc.header.w = n;
    g_glow_dsc.header.h = n;
    g_glow_dsc.header.stride = n * 4;
    g_glow_dsc.data_size = n * n * 4;
    g_glow_dsc.data = (const uint8_t *)g_glow_px;
}

static lv_obj_t *museum_glow(lv_obj_t *parent, int x, int y, int w, int h,
                             uint32_t tint, lv_opa_t opa)
{
    museum_glow_init();
    lv_obj_t *img = lv_image_create(parent);
    lv_obj_remove_style_all(img);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
    lv_image_set_src(img, &g_glow_dsc);
    lv_image_set_inner_align(img, LV_IMAGE_ALIGN_STRETCH);
    lv_obj_set_pos(img, ui_scale_x(x), ui_scale_y(y));
    lv_obj_set_size(img, ui_scale_x(w), ui_scale_y(h));
    lv_obj_set_style_image_recolor(img, lv_color_hex(tint), 0);
    lv_obj_set_style_image_recolor_opa(img, LV_OPA_COVER, 0);
    lv_obj_set_style_image_opa(img, opa, 0);
    return img;
}

/* QUAD ease-in (t^2): the swap's out phase accelerates away. */
static int32_t museum_path_in_quad(const lv_anim_t *a)
{
    int32_t t = a->act_time < a->duration ? a->act_time : a->duration;
    if (a->duration <= 0) return a->end_value;
    int32_t span = a->end_value - a->start_value;
    int64_t q = (int64_t)t * t * (int64_t)span;
    return a->start_value + (int32_t)(q / ((int64_t)a->duration * a->duration));
}

static void museum_fade_exec(void *var, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

/* ── shelf page transitions ─────────────────────────────────────────────
 * The shelf page plays the reference's view swap: the outgoing overlay slides
 * out for SWAP_OUT (0.14 s) before the rebuild, and the new one slides in for
 * SWAP_IN (0.30 s).  These two entry points are called from app.c. */

bool ui_museum_shelf_out_start(struct App *app, int dir)
{
    if (!app || !app->ui.shelf_layer) return false;
    lv_obj_t *layer = app->ui.shelf_layer;
    if (lv_obj_get_child_count(layer) == 0) return false;
    /* The layer already holds exactly the overlay, so there is nothing to
     * reparent: slide and fade it where it is. */
    lv_anim_delete(layer, museum_x_exec);
    lv_anim_delete(layer, museum_fade_exec);
    lv_obj_set_x(layer, 0);
    lv_obj_set_style_opa(layer, LV_OPA_COVER, 0);

    int shift = ui_scale_x(dir >= 0 ? -24 : 24);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, layer);
    lv_anim_set_values(&a, 0, shift);
    lv_anim_set_duration(&a, 140);
    lv_anim_set_exec_cb(&a, museum_x_exec);
    lv_anim_set_path_cb(&a, museum_path_in_quad);
    lv_anim_start(&a);

    lv_anim_t o;
    lv_anim_init(&o);
    lv_anim_set_var(&o, layer);
    lv_anim_set_values(&o, 255, 0);
    lv_anim_set_duration(&o, 140);
    lv_anim_set_exec_cb(&o, museum_fade_exec);
    lv_anim_set_path_cb(&o, museum_path_in_quad);
    lv_anim_start(&o);
    return true;
}

void ui_museum_shelf_out_end(struct App *app)
{
    if (!app || !app->ui.shelf_layer) return;
    lv_anim_delete(app->ui.shelf_layer, museum_x_exec);
    lv_anim_delete(app->ui.shelf_layer, museum_fade_exec);
    lv_obj_set_x(app->ui.shelf_layer, 0);
    lv_obj_set_style_opa(app->ui.shelf_layer, LV_OPA_COVER, 0);
}

static void museum_opa_exec(void *var, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

static void museum_opa_stop(lv_event_t *e)
{
    lv_anim_delete(lv_event_get_target(e), museum_opa_exec);
}

static void museum_intro_fade(lv_obj_t *obj, int target, uint32_t delay, uint32_t dur)
{
    if (!obj) return;
    lv_obj_set_style_opa(obj, 0, 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    lv_anim_set_values(&a, 0, target);
    lv_anim_set_duration(&a, dur);
    lv_anim_set_delay(&a, delay);
    lv_anim_set_exec_cb(&a, museum_opa_exec);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
    lv_obj_add_event_cb(obj, museum_opa_stop, LV_EVENT_DELETE, NULL);
}

static void museum_intro_slide(lv_obj_t *obj, int to_x, uint32_t delay, uint32_t dur)
{
    if (!obj) return;
    int target = ui_scale_x(to_x);
    int cur = lv_obj_get_x(obj);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    lv_anim_set_values(&a, cur, target);
    lv_anim_set_duration(&a, dur);
    lv_anim_set_delay(&a, delay);
    lv_anim_set_exec_cb(&a, museum_x_exec);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

static void museum_glow_fade_exec(void *var, int32_t v)
{
    lv_obj_t *obj = var;
    if (obj) lv_obj_set_style_image_opa(obj, (lv_opa_t)v, 0);
}

static void museum_glow_fade_stop(lv_event_t *e)
{
    lv_anim_delete(lv_event_get_target(e), museum_glow_fade_exec);
}

static void museum_glow_fade(lv_obj_t *glow, lv_opa_t target)
{
    if (!glow) return;
    lv_obj_set_style_image_opa(glow, 0, 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, glow);
    lv_anim_set_values(&a, 0, target);
    lv_anim_set_duration(&a, 180);
    lv_anim_set_exec_cb(&a, museum_glow_fade_exec);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
    lv_obj_add_event_cb(glow, museum_glow_fade_stop, LV_EVENT_DELETE, NULL);
}

static void museum_select_scale_exec(void *var, int32_t v)
{
    lv_obj_t *obj = var;
    if (!obj) return;
    lv_obj_set_style_transform_scale_x(obj, v, 0);
    lv_obj_set_style_transform_scale_y(obj, v, 0);
}

static void museum_select_scale_stop(lv_event_t *e)
{
    lv_anim_delete(lv_event_get_target(e), museum_select_scale_exec);
}

static void museum_select_pop(lv_obj_t *row, int w, int h)
{
    if (!row) return;
    lv_obj_set_style_transform_pivot_x(row, w / 2, 0);
    lv_obj_set_style_transform_pivot_y(row, h / 2, 0);
    lv_obj_set_style_transform_scale_x(row, 256, 0);
    lv_obj_set_style_transform_scale_y(row, 256, 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, row);
    lv_anim_set_values(&a, 256, 264);
    lv_anim_set_duration(&a, 180);
    lv_anim_set_exec_cb(&a, museum_select_scale_exec);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
    lv_obj_add_event_cb(row, museum_select_scale_stop, LV_EVENT_DELETE, NULL);
}

/* Bottom-right hint row, matching the Pocket Museum reference. */
static lv_obj_t *museum_hints_right_at(App *app, const char *fmt, int y)
{
    UiLayout *L = &app->layout;
    char buf[256];
    ui_button_hint(app, buf, sizeof(buf), fmt);
    int h = ui_text_height(FONT_XS);
    int w = ui_min(L->w - L->pad * 2, 760);
    lv_obj_t *hint = ui_label(app->ui.shelf_layer, buf, FONT_XS, PAL.text2,
                              L->w - L->pad - w, y, w, h);
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_move_foreground(hint);
    return hint;
}

static lv_obj_t *museum_hints_right(App *app, const char *fmt)
{
    UiLayout *L = &app->layout;
    int h = ui_text_height(FONT_XS);
    return museum_hints_right_at(app, fmt, L->h - h - 8);
}

static void museum_continue(App *app)
{
    UiLayout *L = &app->layout;
    if (!app || app->museum_last_game < 0) return;
    int count = backend_museum_game_count(&app->backend);
    if (count <= 0) return;
    int idx = app->museum_last_game;
    if (idx >= count) idx = count - 1;
    char title[256] = "";
    int year = 0;
    char genre[64] = "";
    if (!backend_museum_game_info(&app->backend, idx, title, sizeof(title),
                                  &year, genre, sizeof(genre)))
        return;
    char text[320];
    snprintf(text, sizeof(text), "X 继续 • %s", title);
    int h = ui_text_height(FONT_SM);
    int w = ui_min(L->w - L->pad * 2, 760);
    lv_obj_t *l = ui_label(app->ui.shelf_layer, text, FONT_SM, PAL.text2,
                           L->w - L->pad - w, L->h - h - 32, w, h);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_move_foreground(l);
}

static void museum_card_free(lv_event_t *e)
{
    free(lv_event_get_user_data(e));
}

static void museum_card_clicked(lv_event_t *e)
{
    MuseumClickCtx *ctx = lv_event_get_user_data(e);
    if (!ctx || !ctx->app) return;
    ctx->app->home_focus = ctx->index;
    audio_play(SND_NAV);
    app_rebuild(ctx->app);
}

/* Every museum page paints its overlay on a transparent full-surface layer.
 * Only the shelf builder used to create it, so the home/hall/menu/settings/
 * sync pages were parenting their widgets to NULL: LVGL turns a NULL parent
 * into a brand-new screen, so the labels were invisible and, worse, survived
 * ui_build()'s lv_obj_clean() and kept pointer-sized references to fonts that
 * theme_set_scale() frees on a window resize (segfault).  Create the layer on
 * demand so all pages share the same lifecycle. */
static void museum_layer_init(App *app)
{
    if (app->ui.shelf_layer) return;
    UiLayout *L = &app->layout;
    lv_obj_t *layer = lv_obj_create(app->ui.root);
    lv_obj_remove_style_all(layer);
    lv_obj_set_pos(layer, 0, 0);
    lv_obj_set_size(layer, ui_scale_x(L->w), ui_scale_y(L->h));
    lv_obj_remove_flag(layer, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    app->ui.shelf_layer = layer;
}

void ui_build_museum_home(App *app)
{
    UiLayout *L = &app->layout;
    museum_layer_init(app);
    int idx = app->home_focus;
    if (idx < 0 || idx > 3) idx = 0;
    bool available = idx != 1 && idx != 2;

    /* Oversized platform watermark behind the 3D row, like the original. */
    int mark_y = L->top_y + L->top_h + ui_clamp(L->h * 4 / 100, 10, 28);
    lv_obj_t *mark = ui_label_center(app->ui.shelf_layer, kPlatformMarks[idx],
                                     FONT_HERO, PAL.text, 0, mark_y,
                                     L->w, ui_text_height(FONT_HERO));
    lv_obj_set_style_text_opa(mark, PAL.is_light ? 42 : 26, 0);

    /* Bottom-right product watermark. */
    lv_obj_t *brand = ui_label(app->ui.shelf_layer, "TAIJI MUSEUM", FONT_MD, PAL.text,
                               L->w - L->pad - 220, L->footer_y - 34, 220,
                               ui_text_height(FONT_MD));
    lv_obj_set_style_text_align(brand, LV_TEXT_ALIGN_RIGHT, 0);
    lv_obj_set_style_text_opa(brand, PAL.is_light ? 120 : 70, 0);

    /* Left information block: pager, name, meta, tag. */
    int pager_h = ui_text_height(FONT_XS);
    int title_h = ui_text_height(FONT_XL);
    int meta_h = ui_text_height(FONT_SM);
    int tag_h = ui_text_height(FONT_SM);
    int gap = ui_clamp(L->h / 100, 3, 8);
    int block_h = pager_h + gap + title_h + gap + meta_h + gap / 2 + tag_h;
    int ix = L->pad + 2;
    int hint_h = ui_text_height(FONT_XS);
    int iy = L->h - hint_h - ui_clamp(L->h * 5 / 100, 14, 30) - block_h;
    int iw = L->w - ix - L->pad;

    char pager[32];
    snprintf(pager, sizeof(pager), "%02d / 04", idx + 1);
    const uint32_t faint = PAL.is_light ? PAL.text2 : PAL.text3;
    ui_label(app->ui.shelf_layer, pager, FONT_XS, faint, ix, iy, iw, pager_h);
    lv_obj_t *title = ui_label(app->ui.shelf_layer, kPlatformNames[idx], FONT_XL,
                               PAL.text, ix, iy + pager_h + gap, iw, title_h);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    ui_label(app->ui.shelf_layer, kPlatformMeta[idx], FONT_SM, PAL.text2, ix,
             iy + pager_h + gap + title_h + gap, iw, meta_h);
    ui_label(app->ui.shelf_layer, kPlatformEdition[idx], FONT_SM,
             available ? faint : PAL.accent2, ix,
             iy + pager_h + gap + title_h + gap + meta_h + gap / 2, iw, tag_h);

    /* Invisible hit areas so touch still selects the neighbouring platform. */
    int hit_y = iy - 20;
    int hit_h = block_h + 40;
    for (int side = 0; side < 2; side++) {
        lv_obj_t *hit = ui_rect(app->ui.shelf_layer, side ? L->w * 3 / 4 : 0,
                                hit_y, L->w / 4, hit_h, 0, PAL.bg);
        lv_obj_set_style_bg_opa(hit, LV_OPA_TRANSP, 0);
        lv_obj_add_flag(hit, LV_OBJ_FLAG_CLICKABLE);
        MuseumClickCtx *ctx = xmalloc(sizeof(*ctx));
        ctx->app = app;
        ctx->index = (idx + (side ? 1 : 3)) % 4;
        lv_obj_add_event_cb(hit, museum_card_clicked, LV_EVENT_CLICKED, ctx);
        lv_obj_add_event_cb(hit, museum_card_free, LV_EVENT_DELETE, ctx);
    }

    museum_continue(app);
    museum_hints_right(app, "左右 选择    {A} 进入    {Y} 款式    "
                            "{L1}/{R1} 切换页面    {START} 菜单");
}

typedef struct {
    App *app;
    int index;
} HallRowCtx;

static void hall_row_free(lv_event_t *e)
{
    free(lv_event_get_user_data(e));
}

static void hall_row_clicked(lv_event_t *e)
{
    HallRowCtx *ctx = lv_event_get_user_data(e);
    if (!ctx || !ctx->app) return;
    ctx->app->museum_game = ctx->index;
    ctx->app->museum_last_game = ctx->index;
    backend_museum_select(&ctx->app->backend, ctx->index);
    audio_play(SND_NAV);
    app_rebuild(ctx->app);
}

static void hall_thumb_free(lv_event_t *e)
{
    lv_image_dsc_t *dsc = lv_event_get_user_data(e);
    if (!dsc) return;
    free((void *)dsc->data);
    free(dsc);
}

static void hall_settings_clicked(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (app) app_goto_screen(app, SCREEN_SETTINGS);
}

void ui_build_museum_hall(App *app)
{
    if (app->museum_detail) {
        ui_build_museum_detail(app);
        return;
    }
    UiLayout *L = &app->layout;
    museum_layer_init(app);
    int idx = app->museum_platform;
    if (idx < 0 || idx > 3) idx = 0;
    int count = backend_museum_game_count(&app->backend);

    if (idx == 1 || idx == 2 || count <= 0) {
        ui_label_center(app->ui.shelf_layer,
                        idx == 1 || idx == 2 ? "这个平台暂未收录" : "媒体包未导入或目录为空",
                        FONT_XL, PAL.text, 0, L->h * 36 / 100, L->w,
                        ui_text_height(FONT_XL));
        museum_hints_right(app, "{B} 返回博物馆    {L1}/{R1} 切换页面");
        return;
    }

    int hint_h = ui_text_height(FONT_XS);
    int top = L->top_y + L->top_h + ui_clamp(L->h * 2 / 100, 6, 16);
    int bottom = L->h - hint_h - ui_clamp(L->h * 2 / 100, 6, 14);
    int ch = bottom - top;
    int pad = ui_clamp(L->w / 90, 8, 16);
    int left_w = ui_clamp(L->w * 19 / 100, 96, 210);
    int right_w = ui_clamp(L->w * 29 / 100, 156, 300);
    int gap = ui_clamp(L->w / 100, 6, 14);
    int right_x = L->w - L->pad - right_w;
    int center_x = L->pad + left_w + gap;
    int center_w = right_x - gap - center_x;
    int n = app->museum_game;
    if (n < 0) n = 0;
    if (n >= count) n = count - 1;
    MuseumGameDetail hall_detail;
    const bool hall_has_detail = backend_museum_game_detail(&app->backend, n, &hall_detail);

    /* ── Left rail: second-level menu + collection stats ─────────────── */
    lv_obj_t *left = ui_rect(app->ui.shelf_layer, L->pad, top, left_w, ch, 14, PAL.surface);
    lv_obj_set_style_bg_opa(left, PAL.is_light ? 180 : 165, 0);
    lv_obj_set_style_border_width(left, 1, 0);
    lv_obj_set_style_border_color(left, lv_color_hex(PAL.border), 0);
    int lp = ui_clamp(left_w / 10, 8, 16);
    static const char *const menu[] = {"展厅", "游戏库", "系列", "设置"};
    int menu_y = lp;
    int menu_h = ui_clamp(ch / 11, 20, 34);
    for (int i = 0; i < 4; i++) {
        bool active = i == 0;
        lv_obj_t *row = ui_rect(left, lp, menu_y, left_w - lp * 2, menu_h - 2, 8,
                                active ? PAL.accent : PAL.surface);
        lv_obj_set_style_bg_opa(row, active ? 40 : 0, 0);
        if (i == 3) {
            lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(row, hall_settings_clicked, LV_EVENT_CLICKED, app);
        }
        ui_label(row, menu[i], FONT_SM,
                 active ? (PAL.is_light ? PAL.accent : PAL.accent2) : PAL.text2,
                 ui_clamp(lp / 2, 4, 8), (menu_h - ui_text_height(FONT_SM)) / 2,
                 left_w - lp * 2, ui_text_height(FONT_SM));
        menu_y += menu_h;
    }

    int games = 0, genres = 0, publishers = 0;
    backend_museum_game_stats(&app->backend, &games, &genres, &publishers);
    int sy = menu_y + ui_clamp(ch / 40, 6, 16);
    static const char *const stat_labels[] = {"款游戏", "类型", "家厂商"};
    int stat_vals[] = {games, genres, publishers};
    int stat_h = ui_text_height(FONT_XL) + ui_text_height(FONT_XS) + 8;
    for (int i = 0; i < 3; i++) {
        char val[24];
        snprintf(val, sizeof(val), "%d", stat_vals[i]);
        ui_label(left, val, FONT_XL, PAL.text, lp, sy, left_w - lp * 2,
                 ui_text_height(FONT_XL));
        ui_label(left, stat_labels[i], FONT_XS, PAL.text3, lp,
                 sy + ui_text_height(FONT_XL) - 2, left_w - lp * 2,
                 ui_text_height(FONT_XS));
        sy += stat_h;
        if (sy + stat_h > ch) break;
    }
    if (ch > 300) {
        int ly = top + ch - ui_clamp(ch / 12, 26, 44);
        lv_obj_t *lang = ui_rect(left, lp, ly, left_w - lp * 2,
                                 ui_clamp(ch / 16, 22, 34), 8, PAL.surface);
        lv_obj_set_style_bg_opa(lang, 100, 0);
        lv_obj_set_style_border_width(lang, 1, 0);
        lv_obj_set_style_border_color(lang, lv_color_hex(PAL.border), 0);
        ui_label_center(lang, "中文 / EN", FONT_XS, PAL.text2, 0, 2,
                        left_w - lp * 2, ui_text_height(FONT_XS));
    }

    /* ── Right rail: the platform's game library ──────────────────────── */
    lv_obj_t *right = ui_rect(app->ui.shelf_layer, right_x, top, right_w, ch, 14, PAL.surface);
    lv_obj_set_style_bg_opa(right, PAL.is_light ? 190 : 178, 0);
    lv_obj_set_style_border_width(right, 1, 0);
    lv_obj_set_style_border_color(right, lv_color_hex(PAL.border), 0);
    int rp = ui_clamp(right_w / 14, 6, 12);
    char head[64];
    snprintf(head, sizeof(head), "游戏库 • %d", count);
    ui_label(right, head, FONT_XS, PAL.text3, rp, rp, right_w - rp * 2,
             ui_text_height(FONT_XS));

    int list_y = rp + ui_text_height(FONT_XS) + 6;
    int list_h = ch - list_y - rp;
    int row_h = ui_clamp(ch * 7 / 100, 30, 50);
    int thumb_w = ui_clamp(right_w / 4, 34, 58);
    int thumb_h = thumb_w * 2 / 3;
    if (row_h < thumb_h + 10) row_h = thumb_h + 10;
    int rows = list_h / row_h;
    if (rows < 3) rows = 3;
    if (rows > 12) rows = 12;
    int start = n - rows / 2;
    if (start < 0) start = 0;
    if (start > count - rows) start = count - rows;
    if (start < 0) start = 0;

    int tx = rp;
    int tw = right_w - rp * 2;
    for (int i = 0; i < rows; i++) {
        int gi = start + i;
        if (gi >= count) break;
        bool sel = gi == n;
        int ry = list_y + i * row_h;
        lv_obj_t *row = ui_rect(right, tx, ry, tw, row_h - 3, 8,
                                sel ? PAL.accent : PAL.card);
        lv_obj_set_style_bg_opa(row, sel ? 55 : 70, 0);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);

        int bx = 4, by = (row_h - 3 - thumb_h) / 2;
        int iw = 0, ih = 0;
        unsigned char *buf = backend_museum_game_thumb(&app->backend, gi,
                                                       thumb_w, thumb_h, &iw, &ih);
        if (buf && iw > 0 && ih > 0) {
            lv_image_dsc_t *dsc = xmalloc(sizeof(*dsc));
            memset(dsc, 0, sizeof(*dsc));
            dsc->header.magic = LV_IMAGE_HEADER_MAGIC;
            dsc->header.cf = LV_COLOR_FORMAT_RGB888;
            dsc->header.w = (uint32_t)iw;
            dsc->header.h = (uint32_t)ih;
            dsc->header.stride = (uint32_t)(iw * 3);
            dsc->data_size = (uint32_t)(iw * ih * 3);
            dsc->data = buf;
            lv_obj_t *img = lv_image_create(row);
            lv_obj_remove_style_all(img);
            lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
            lv_image_set_src(img, dsc);
            lv_obj_set_pos(img, ui_scale_x(bx), ui_scale_y(by));
            lv_obj_add_event_cb(img, hall_thumb_free, LV_EVENT_DELETE, dsc);
        } else {
            free(buf);
            lv_obj_t *ph = ui_rect(row, bx, by, thumb_w, thumb_h, 4,
                                   PAL.elevated);
            lv_obj_set_style_bg_opa(ph, 150, 0);
        }

        int tx2 = bx + thumb_w + 8;
        char title[256] = "";
        char genre[64] = "";
        int year = 0;
        backend_museum_game_info(&app->backend, gi, title, sizeof(title), &year,
                                 genre, sizeof(genre));
        lv_obj_t *tl = ui_label(row, title, FONT_XS,
                                sel ? PAL.text : PAL.text2, tx2, 4,
                                tw - tx2 - 4, ui_text_height(FONT_XS));
        lv_label_set_long_mode(tl, LV_LABEL_LONG_DOT);
        char meta[128];
        if (year > 0 && genre[0]) snprintf(meta, sizeof(meta), "%d / %s", year, genre);
        else if (year > 0) snprintf(meta, sizeof(meta), "%d", year);
        else snprintf(meta, sizeof(meta), "%s", genre);
        lv_obj_t *ml = ui_label(row, meta, FONT_XS, PAL.text3, tx2,
                                4 + ui_text_height(FONT_XS) + 1,
                                tw - tx2 - 4, ui_text_height(FONT_XS));
        lv_label_set_long_mode(ml, LV_LABEL_LONG_DOT);

        HallRowCtx *ctx = xmalloc(sizeof(*ctx));
        ctx->app = app;
        ctx->index = gi;
        lv_obj_add_event_cb(row, hall_row_clicked, LV_EVENT_CLICKED, ctx);
        lv_obj_add_event_cb(row, hall_row_free, LV_EVENT_DELETE, ctx);
    }

    /* Scroll position indicator. */
    if (count > rows) {
        int track_x = right_w - 5;
        int track_y = list_y;
        int track_h = list_h - 4;
        lv_obj_t *track = ui_rect(right, track_x, track_y, 2, track_h, 1, PAL.border);
        lv_obj_set_style_bg_opa(track, 100, 0);
        int th = track_h * rows / count;
        if (th < 10) th = 10;
        int max_start = count - rows;
        int ty = track_y + (max_start > 0 ? (track_h - th) * start / max_start : 0);
        lv_obj_t *handle = ui_rect(right, track_x - 1, ty, 4, th, 2, PAL.accent);
        lv_obj_set_style_bg_opa(handle, 150, 0);
    }

    /* ── Bottom exhibit card, over the pedestal ──────────────────────── */
    char title[256] = "";
    char genre[64] = "";
    char publisher[128] = "";
    char series[128] = "";
    int year = 0;
    backend_museum_game_info(&app->backend, n, title, sizeof(title), &year,
                             genre, sizeof(genre));
    backend_museum_game_meta(&app->backend, n, publisher, sizeof(publisher),
                             series, sizeof(series));
    int ip = ui_clamp(center_w / 20, 8, 14);
    int pager_h = ui_text_height(FONT_XS);
    int title_h = ui_text_height(FONT_LG);
    int meta_h = ui_text_height(FONT_XS);
    int ih = ip * 2 + pager_h + 4 + title_h + 4 + meta_h;
    int iy = bottom - ih;
    lv_obj_t *info = ui_rect(app->ui.shelf_layer, center_x, iy, center_w, ih, 12, PAL.surface);
    lv_obj_set_style_bg_opa(info, PAL.is_light ? 210 : 185, 0);
    lv_obj_set_style_border_width(info, 1, 0);
    lv_obj_set_style_border_color(info, lv_color_hex(PAL.border), 0);
    char pager[64];
    snprintf(pager, sizeof(pager), "全息展柜 • No.%02d", n + 1);
    if (hall_has_detail && hall_detail.version_count >= 2) {
        size_t used = strlen(pager);
        snprintf(pager + used, sizeof(pager) - used, " • 版本 %d/%d",
                 hall_detail.version_index + 1, hall_detail.version_count);
    }
    ui_label(info, pager, FONT_XS, PAL.text3, ip, ip, center_w - ip * 2, pager_h);
    lv_obj_t *tl2 = ui_label(info, title, FONT_LG, PAL.text, ip,
                             ip + pager_h + 4, center_w - ip * 2, title_h);
    lv_label_set_long_mode(tl2, LV_LABEL_LONG_DOT);
    char meta[256];
    if (year > 0 && publisher[0] && genre[0])
        snprintf(meta, sizeof(meta), "%d • %s • %s", year, publisher, genre);
    else if (year > 0 && genre[0])
        snprintf(meta, sizeof(meta), "%d • %s", year, genre);
    else
        snprintf(meta, sizeof(meta), "%s%s%s", publisher, publisher[0] ? " • " : "", genre);
    ui_label(info, meta, FONT_XS, PAL.text2, ip,
             ip + pager_h + 4 + title_h + 4, center_w - ip * 2, meta_h);

    char hall_hints[256];
    snprintf(hall_hints, sizeof(hall_hints),
             "上下 选择    左右 翻页    {A} 详情    %s{Y} 款式    {B} 返回",
             hall_has_detail && hall_detail.version_count >= 2
                 ? "{L2}/{R2} 换版本    "
                 : "");
    museum_hints_right(app, hall_hints);
}

typedef struct {
    App *app;
    int index;
} MuseumMenuCtx;

static void museum_menu_row_free(lv_event_t *e)
{
    free(lv_event_get_user_data(e));
}

static void museum_menu_row_clicked(lv_event_t *e)
{
    MuseumMenuCtx *ctx = lv_event_get_user_data(e);
    if (!ctx || !ctx->app) return;
    ctx->app->museum_menu_focus = ctx->index;
    app_museum_menu_activate(ctx->app);
}

static void museum_saves_summary(char *out, size_t n)
{
    char dir[512];
    snprintf(dir, sizeof(dir), "%s/saves", taiji_config_dir());
    DIR *d = opendir(dir);
    if (!d) {
        snprintf(out, n, "暂无存档");
        return;
    }
    int count = 0;
    long long total = 0;
    struct dirent *e;
    while ((e = readdir(d)) != NULL) {
        if (e->d_name[0] == '.') continue;
        char path[768];
        snprintf(path, sizeof(path), "%s/%s", dir, e->d_name);
        struct stat st;
        if (stat(path, &st) == 0 && S_ISREG(st.st_mode)) {
            count++;
            total += (long long)st.st_size;
        }
    }
    closedir(d);
    if (count == 0)
        snprintf(out, n, "暂无存档");
    else if (total >= 1024 * 1024)
        snprintf(out, n, "%d 个 • %.1f MB", count, (double)total / (1024.0 * 1024.0));
    else
        snprintf(out, n, "%d 个 • %lld KB", count, total / 1024);
}

static void museum_settings_row_clicked(lv_event_t *e)
{
    MuseumMenuCtx *ctx = lv_event_get_user_data(e);
    if (!ctx || !ctx->app) return;
    App *app = ctx->app;
    /* Touch and the D-pad share one destination table, so a row never opens
     * a different page depending on how it was activated. */
    app->museum_settings_focus = ctx->index;
    app_museum_settings_activate(app);
}

static lv_obj_t *museum_dim(App *app, int opa)
{
    UiLayout *L = &app->layout;
    lv_obj_t *dim = ui_rect(app->ui.shelf_layer, 0, 0, L->w, L->h, 0, 0x000000);
    /* Very light veil only: the 3D scene stays readable behind the menus. */
    lv_obj_set_style_bg_opa(dim, opa, 0);
    return dim;
}

typedef struct {
    lv_obj_t *row;
    lv_obj_t *title;
    lv_obj_t *sub;
    lv_obj_t *value;
    int base_x;
    int text_x;
    int y;
    int w;
    int h;
} MuseumRowState;

static MuseumRowState g_mrows[8];
static int g_mrow_count;
static int g_mrow_kind; /* 1 = menu, 2 = settings */
static lv_obj_t *g_mbar;
static lv_obj_t *g_mglow;
static int g_mglow_w, g_mglow_h, g_mglow_x;
static lv_opa_t g_mglow_base;
static int g_mbar_x, g_mbar_h;

static void museum_x_exec(void *var, int32_t v)
{
    lv_obj_set_x((lv_obj_t *)var, v);
}

static void museum_y_exec(void *var, int32_t v)
{
    lv_obj_set_y((lv_obj_t *)var, v);
}

static void museum_scale_exec(void *var, int32_t v)
{
    lv_obj_t *obj = var;
    if (!obj) return;
    lv_obj_set_style_transform_scale_x(obj, v, 0);
    lv_obj_set_style_transform_scale_y(obj, v, 0);
}

static void museum_row_anim_stop(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    lv_anim_delete(obj, museum_x_exec);
    lv_anim_delete(obj, museum_scale_exec);
    lv_anim_delete(obj, museum_opa_exec);
}

static void museum_y_anim_stop(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    lv_anim_delete(obj, museum_y_exec);
    lv_anim_delete(obj, museum_glow_fade_exec);
    lv_anim_delete(obj, museum_opa_exec);
}

static void museum_set_x(lv_obj_t *row, int to, bool animate)
{
    if (!row) return;
    lv_anim_delete(row, museum_x_exec);
    int target = ui_scale_x(to);
    int cur = lv_obj_get_x(row);
    if (!animate || cur == target) {
        lv_obj_set_x(row, target);
        return;
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, row);
    lv_anim_set_values(&a, cur, target);
    lv_anim_set_duration(&a, 110);
    lv_anim_set_exec_cb(&a, museum_x_exec);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

static void museum_set_scale(lv_obj_t *row, int to, bool animate)
{
    if (!row) return;
    lv_anim_delete(row, museum_scale_exec);
    int cur = lv_obj_get_style_transform_scale_x(row, 0);
    if (!animate || cur == to) {
        lv_obj_set_style_transform_scale_x(row, to, 0);
        lv_obj_set_style_transform_scale_y(row, to, 0);
        return;
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, row);
    lv_anim_set_values(&a, cur, to);
    lv_anim_set_duration(&a, 150);
    lv_anim_set_delay(&a, 40);
    lv_anim_set_exec_cb(&a, museum_scale_exec);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

static void museum_set_y(lv_obj_t *obj, int to, bool animate)
{
    if (!obj) return;
    lv_anim_delete(obj, museum_y_exec);
    int target = ui_scale_y(to);
    int cur = lv_obj_get_y(obj);
    if (!animate || cur == target) {
        lv_obj_set_y(obj, target);
        return;
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    lv_anim_set_values(&a, cur, target);
    lv_anim_set_duration(&a, 160);
    lv_anim_set_exec_cb(&a, museum_y_exec);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

static void museum_apply_focus(App *app, bool animate)
{
    if (g_mrow_count <= 0) return;
    int focus = g_mrow_kind == 1 ? app->museum_menu_focus
                                 : app->museum_settings_focus;
    if (focus < 0) focus = 0;
    if (focus >= g_mrow_count) focus = g_mrow_count - 1;
    for (int i = 0; i < g_mrow_count; i++) {
        bool sel = i == focus;
        MuseumRowState *r = &g_mrows[i];
        if (r->title)
            lv_obj_set_style_text_color(r->title,
                lv_color_hex(sel ? PAL.text : PAL.text2), 0);
        if (r->sub) {
            if (g_mrow_kind == 1) {
                /* Menu column reads over the living scene + bloom, so keep
                 * subtitles brighter than the settings-page defaults. */
                lv_obj_set_style_text_color(r->sub,
                    lv_color_hex(sel ? PAL.text : PAL.text2), 0);
                lv_obj_set_style_text_opa(r->sub, sel ? 240 : 205, 0);
            } else {
                lv_obj_set_style_text_color(r->sub,
                    lv_color_hex(sel ? PAL.text2 : PAL.text3), 0);
                lv_obj_set_style_text_opa(r->sub, sel ? 255 : 150, 0);
            }
        }
        if (r->title) {
            museum_set_x(r->title, r->text_x + (sel ? 8 : 0), animate);
            museum_set_scale(r->title, sel ? 320 : 256, animate);
        }
        if (r->sub)
            museum_set_x(r->sub, r->text_x + (sel ? 8 : 0), animate);
    }
    MuseumRowState *sel = &g_mrows[focus];
    if (g_mbar)
        museum_set_y(g_mbar, sel->y + 4, animate);
    if (g_mglow) {
        museum_set_y(g_mglow, sel->y + (sel->h - 2) / 2 - g_mglow_h / 2, animate);
        if (animate) {
            lv_anim_delete(g_mglow, museum_glow_fade_exec);
            int cur = lv_obj_get_style_image_opa(g_mglow, 0);
            int bright = g_mglow_base +
                         (g_mrow_kind == 1 ? (PAL.is_light ? 8 : 10)
                                           : (PAL.is_light ? 22 : 30));
            if (bright > 255) bright = 255;
            lv_anim_t a;
            lv_anim_init(&a);
            lv_anim_set_var(&a, g_mglow);
            lv_anim_set_values(&a, cur, bright);
            lv_anim_set_duration(&a, 100);
            lv_anim_set_exec_cb(&a, museum_glow_fade_exec);
            lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
            lv_anim_set_playback_duration(&a, 190);
            lv_anim_set_playback_delay(&a, 30);
            lv_anim_start(&a);
        } else {
            lv_obj_set_style_image_opa(g_mglow, g_mglow_base, 0);
        }
    }
    /* The highlighted row must stay above the bloom, otherwise the moving
     * glow washes over its title and reads as a brightness flicker. */
    if (sel->row) lv_obj_move_foreground(sel->row);
}

void ui_update_museum_selection(App *app)
{
    museum_apply_focus(app, true);
}

void ui_build_museum_menu(App *app)
{
    UiLayout *L = &app->layout;
    museum_layer_init(app);
    /* The menu column sits on a slightly dimmed version of the live scene. */
    lv_obj_t *dim = museum_dim(app, 0);
    g_mrow_count = 0;
    memset(g_mrows, 0, sizeof(g_mrows));
    g_mrow_kind = 1;
    g_mbar = NULL;
    g_mglow = NULL;

    int title_h = ui_text_height(FONT_XXL);
    int gap_title = ui_clamp(L->h * 2 / 100, 8, 18);
    int gap_rows = ui_clamp(L->h * 4 / 100, 12, 30);
    int right = L->w - L->pad;
    const int row_text_x = L->w * 42 / 100;
    int bx = row_text_x - 18;
    int bw = right - bx;
    int title_line = ui_text_height(FONT_LG);
    int sub_line = ui_text_height(FONT_XS);
    int row_h = ui_clamp(L->h * 11 / 100, 48, 76);
    if (row_h < title_line + sub_line + 12) row_h = title_line + sub_line + 12;
    int hint_h = ui_text_height(FONT_XS);
    int block_h = 3 * row_h;
    int avail_top = L->top_y + L->top_h + ui_clamp(L->h * 1 / 100, 4, 12);
    int avail_bot = L->h - hint_h - 8 - ui_clamp(L->h * 2 / 100, 6, 20);
    int group_h = title_h + gap_title + 1 + gap_rows + block_h;
    int inner = (avail_bot - avail_top - group_h) / 2;
    if (inner < 0) inner = 0;
    int title_y = avail_top + inner;
    title_y = title_y / 4 * 4;
    int div_y = title_y + title_h + gap_title;
    int y0 = div_y + 1 + gap_rows;
    y0 = y0 / 4 * 4;

    lv_obj_t *title = ui_label(app->ui.shelf_layer, "菜单", FONT_XXL, PAL.text,
                               row_text_x, title_y, bw - 18, title_h);
    lv_obj_t *div = ui_rect(app->ui.shelf_layer, bx, div_y, bw, 1, 0, PAL.border);
    lv_obj_set_style_bg_opa(div, 180, 0);

    static const char *const titles[3] = {"设置", "设备同步", "旧展厅"};
    static const char *const subs[3] = {
        "模拟器、界面、ROM 目录、媒体包、存档与数据、关于与更新",
        "和另一台掌机同步存档、收藏与设置（同一个 Wi-Fi 或热点）",
        "打开经典展厅，浏览整个卡带库；返回键回到首页"
    };
    int focus = app->museum_menu_focus;
    if (focus < 0) focus = 0;
    if (focus > 2) focus = 2;
    int glow_spill = row_h * 4 / 5;

    for (int i = 0; i < 3; i++) {
        int y = y0 + i * row_h;
        lv_obj_t *row = ui_rect(app->ui.shelf_layer, bx, y, bw, row_h - 2,
                                10, PAL.surface);
        lv_obj_set_style_bg_opa(row, 0, 0);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, museum_row_anim_stop, LV_EVENT_DELETE, NULL);

        int inner_y = (row_h - 2 - title_line - 2 - sub_line) / 2;
        if (inner_y < 2) inner_y = 2;
        lv_obj_t *t = ui_label(row, titles[i], FONT_LG, PAL.text2, 18, inner_y,
                               bw - 26, title_line);
        lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
        lv_obj_set_style_transform_pivot_x(t, 0, 0);
        lv_obj_set_style_transform_pivot_y(t, title_line / 2, 0);
        lv_obj_add_event_cb(t, museum_row_anim_stop, LV_EVENT_DELETE, NULL);
        lv_obj_t *sub = ui_label(row, subs[i], FONT_XS, PAL.text, 18,
                                 inner_y + title_line + 2, bw - 26, sub_line);
        lv_obj_set_style_text_opa(sub, 210, 0);
        lv_label_set_long_mode(sub, LV_LABEL_LONG_DOT);
        lv_obj_add_event_cb(sub, museum_row_anim_stop, LV_EVENT_DELETE, NULL);

        MuseumMenuCtx *ctx = xmalloc(sizeof(*ctx));
        ctx->app = app;
        ctx->index = i;
        lv_obj_add_event_cb(row, museum_menu_row_clicked, LV_EVENT_CLICKED, ctx);
        lv_obj_add_event_cb(row, museum_menu_row_free, LV_EVENT_DELETE, ctx);

        MuseumRowState *r = &g_mrows[g_mrow_count++];
        r->row = row;
        r->title = t;
        r->sub = sub;
        r->value = NULL;
        r->base_x = bx;
        r->text_x = 18;
        r->y = y;
        r->w = bw;
        r->h = row_h;
    }

    g_mglow_w = bw + 240;
    g_mglow_h = row_h - 2 + glow_spill * 2;
    g_mglow_x = bx - 120;
    g_mglow_base = (lv_opa_t)(PAL.is_light ? 32 : 42);
    g_mglow = museum_glow(app->ui.shelf_layer, g_mglow_x,
                          g_mrows[focus].y - glow_spill, g_mglow_w,
                          g_mglow_h, PAL.is_light ? PAL.accent : 0xFFFFFF,
                          g_mglow_base);
    lv_obj_add_event_cb(g_mglow, museum_y_anim_stop, LV_EVENT_DELETE, NULL);

    g_mbar_x = bx;
    g_mbar_h = row_h - 10;
    g_mbar = ui_rect(app->ui.shelf_layer, g_mbar_x, g_mrows[focus].y + 4, 3,
                     g_mbar_h, 2, PAL.is_light ? PAL.accent : 0xFFFFFF);
    lv_obj_set_style_bg_opa(g_mbar, 255, 0);
    lv_obj_set_style_shadow_width(g_mbar, 12, 0);
    lv_obj_set_style_shadow_spread(g_mbar, 1, 0);
    lv_obj_set_style_shadow_color(g_mbar,
        lv_color_hex(PAL.is_light ? PAL.accent : 0xFFFFFF), 0);
    lv_obj_set_style_shadow_opa(g_mbar, 210, 0);
    lv_obj_add_event_cb(g_mbar, museum_y_anim_stop, LV_EVENT_DELETE, NULL);

    /* The bloom is a background effect: keep every row above it so its
     * subtitle text never gets washed out, then re-raise the focused row. */
    for (int i = 0; i < g_mrow_count; ++i)
        if (g_mrows[i].row) lv_obj_move_foreground(g_mrows[i].row);
    lv_obj_move_foreground(g_mrows[focus].row);
    museum_apply_focus(app, false);
    lv_obj_t *hints = museum_hints_right(app, "上下 选择    {A} 进入    {B} 关闭");

    int dx = (bx + bw / 2 > L->w / 2) ? 36 : -36;
    (void)dim;
    museum_intro_fade(title, 255, 30, 200);
    museum_intro_fade(div, 180, 60, 180);
    for (int i = 0; i < 3; i++) {
        lv_obj_set_x(g_mrows[i].row, ui_scale_x(g_mrows[i].base_x + dx));
        museum_intro_slide(g_mrows[i].row, g_mrows[i].base_x, 90 + i * 55, 240);
        museum_intro_fade(g_mrows[i].row, 255, 90 + i * 55, 240);
    }
    museum_intro_fade(g_mbar, 255, 130, 220);
    museum_intro_fade(g_mglow, 255, 130, 220);
    museum_intro_fade(hints, 255, 300, 200);
}

void ui_build_museum_settings(App *app)
{
    UiLayout *L = &app->layout;
    museum_layer_init(app);
    lv_obj_t *dim = museum_dim(app, 0);
    g_mrow_count = 0;
    memset(g_mrows, 0, sizeof(g_mrows));
    g_mrow_kind = 2;
    g_mbar = NULL;
    g_mglow = NULL;

    /* No solid panel behind the list: the 3D scene slides left underneath,
     * so the page stays as transparent as the menu. */

    int x = L->w * 42 / 100;
    int right = L->w - L->pad;
    int w = right - x;
    int eye_h = ui_text_height(FONT_XS);
    int big_h = ui_text_height(FONT_XXL);
    int ver_h = ui_text_height(FONT_SM);
    int row_h_calc = ui_clamp(L->h * 6 / 100, 28, 40);
    row_h_calc = (row_h_calc + 1) / 2 * 2;
    int header_h = eye_h + 4 + big_h + 2 + ver_h + 2 + eye_h + 8 + 1 + 12;
    int list_h = 7 * row_h_calc;
    int help_h = ui_text_height(FONT_XS) * 2 + 10;
    int page_top = L->top_y + L->top_h + ui_clamp(L->h * 1 / 100, 4, 12);
    int page_bot = L->h - ui_text_height(FONT_XS) - 16;
    int group_all = header_h + list_h + help_h;
    int gap = (page_bot - page_top - group_all) / 2;
    if (gap < 0) gap = 0;
    int y = page_top + gap;
    y = (y + 3) / 4 * 4;
    lv_obj_t *eye = ui_label(app->ui.shelf_layer, "POCKET ADVANCE", FONT_XS, PAL.text3,
                             x, y, w, eye_h);
    y += eye_h + 4;
    lv_obj_t *big = ui_label(app->ui.shelf_layer, "设置", FONT_XXL, PAL.text, x, y, w, big_h);
    y += big_h + 2;
    lv_obj_t *ver = ui_label(app->ui.shelf_layer, "AYASPACE 2 - POCKET MUSEUM 0.3.3",
                             FONT_SM, PAL.accent, x, y, w, ver_h);
    y += ver_h + 2;
    lv_obj_t *desc = ui_label(app->ui.shelf_layer, "改了立刻生效，没有“保存”这一步",
                              FONT_XS, PAL.text2, x, y, w, eye_h);
    lv_obj_t *page = ui_label(app->ui.shelf_layer, "1/7", FONT_XS, PAL.text3,
                              right - 72, y, 60, eye_h);
    lv_obj_set_style_text_align(page, LV_TEXT_ALIGN_RIGHT, 0);
    y += eye_h + 8;
    lv_obj_t *div = ui_rect(app->ui.shelf_layer, x, y, w, 1, 0, PAL.border);
    lv_obj_set_style_bg_opa(div, 150, 0);
    y += 12;

    static const char *const names[7] = {
        "模拟器设置", "掌机外观", "界面", "ROM 目录", "媒体包", "存档与数据", "关于与更新"
    };
    char values[7][160];
    static const char *const plat_ids[4] = {"gba", "gbc", "gb", "gba"};
    static const char *const plat_names[4] = {"GBA", "GBC", "GB", "GBA 卡带"};
    int hf = app->home_focus;
    if (hf < 0 || hf > 3) hf = 0;
    char core[96];
    app_platform_core_summary(app, plat_ids[hf], core, sizeof(core));
    snprintf(values[0], sizeof(values[0]), "%s • %s", plat_names[hf], core);
    snprintf(values[1], sizeof(values[1]), "%s",
             app->config.theme_auto ? "自动（深色/浅色）" :
             theme_preset_name(app->config.theme));
    snprintf(values[2], sizeof(values[2]), "%s • 音效%s",
             app->config.language == 1 ? "English" : "中文",
             app->config.sound ? "开" : "关");
    snprintf(values[3], sizeof(values[3]), "%d 目录 • %d 文件",
             app->config.root_count, app->library.game_count);
    snprintf(values[4], sizeof(values[4]), "%s",
             app->media_files > 0 ? "已导入" : "未导入");
    {
        char saves[96];
        museum_saves_summary(saves, sizeof(saves));
        snprintf(values[5], sizeof(values[5]), "%s", saves);
    }
    snprintf(values[6], sizeof(values[6]), "%s", TAIJI_VERSION);

    int row_h = ui_clamp(L->h * 6 / 100, 28, 40);
    row_h = (row_h + 1) / 2 * 2;
    int row_x = x - 16;
    int row_w = w + 16;
    int title_w = row_w * 44 / 100;
    int value_x = 16 + title_w + 10;
    int value_w = row_w - value_x - 12;
    int title_line = ui_text_height(FONT_MD);
    int value_line = ui_text_height(FONT_XS);
    int focus = app->museum_settings_focus;
    if (focus < 0) focus = 0;
    if (focus > 6) focus = 6;
    int glow_spill = row_h * 4 / 5;

    for (int i = 0; i < 7; i++) {
        int ry = y + i * row_h;
        lv_obj_t *row = ui_rect(app->ui.shelf_layer, row_x, ry, row_w, row_h - 2,
                                8, PAL.surface);
        lv_obj_set_style_bg_opa(row, 0, 0);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, museum_row_anim_stop, LV_EVENT_DELETE, NULL);

        int ty = (row_h - 2 - title_line) / 2;
        int vy = (row_h - 2 - value_line) / 2;
        if (ty < 1) ty = 1;
        if (vy < 1) vy = 1;
        lv_obj_t *tl = ui_label(row, names[i], FONT_MD, PAL.text2, 16, ty,
                                title_w, title_line);
        lv_label_set_long_mode(tl, LV_LABEL_LONG_DOT);
        lv_obj_set_style_transform_pivot_x(tl, 0, 0);
        lv_obj_set_style_transform_pivot_y(tl, title_line / 2, 0);
        lv_obj_add_event_cb(tl, museum_row_anim_stop, LV_EVENT_DELETE, NULL);
        lv_obj_t *vl = ui_label(row, values[i], FONT_XS, PAL.text3,
                                value_x, vy, value_w, value_line);
        lv_obj_set_style_text_align(vl, LV_TEXT_ALIGN_RIGHT, 0);
        lv_label_set_long_mode(vl, LV_LABEL_LONG_DOT);

        MuseumMenuCtx *ctx = xmalloc(sizeof(*ctx));
        ctx->app = app;
        ctx->index = i;
        lv_obj_add_event_cb(row, museum_settings_row_clicked, LV_EVENT_CLICKED, ctx);
        lv_obj_add_event_cb(row, museum_menu_row_free, LV_EVENT_DELETE, ctx);

        MuseumRowState *r = &g_mrows[g_mrow_count++];
        r->row = row;
        r->title = tl;
        r->sub = NULL;
        r->value = vl;
        r->base_x = row_x;
        r->text_x = 16;
        r->y = ry;
        r->w = row_w;
        r->h = row_h;
    }

    g_mglow_w = row_w + 240;
    g_mglow_h = row_h - 2 + glow_spill * 2;
    g_mglow_x = row_x - 120;
    g_mglow_base = (lv_opa_t)(PAL.is_light ? 58 : 88);
    g_mglow = museum_glow(app->ui.shelf_layer, g_mglow_x,
                          g_mrows[focus].y - glow_spill, g_mglow_w,
                          g_mglow_h, PAL.is_light ? PAL.accent : 0xFFFFFF,
                          g_mglow_base);
    lv_obj_add_event_cb(g_mglow, museum_y_anim_stop, LV_EVENT_DELETE, NULL);

    g_mbar_x = row_x;
    g_mbar_h = row_h - 10;
    g_mbar = ui_rect(app->ui.shelf_layer, g_mbar_x, g_mrows[focus].y + 4, 3,
                     g_mbar_h, 2, PAL.is_light ? PAL.accent : 0xFFFFFF);
    lv_obj_set_style_bg_opa(g_mbar, 255, 0);
    lv_obj_set_style_shadow_width(g_mbar, 10, 0);
    lv_obj_set_style_shadow_spread(g_mbar, 1, 0);
    lv_obj_set_style_shadow_color(g_mbar,
        lv_color_hex(PAL.is_light ? PAL.accent : 0xFFFFFF), 0);
    lv_obj_set_style_shadow_opa(g_mbar, 200, 0);
    lv_obj_add_event_cb(g_mbar, museum_y_anim_stop, LV_EVENT_DELETE, NULL);

    lv_obj_move_foreground(g_mrows[focus].row);
    museum_apply_focus(app, false);

    int hint_y = L->h - ui_text_height(FONT_XS) - 8;
    int desc_y = y + 7 * row_h + 10;
    lv_obj_t *help = NULL;
    if (desc_y + ui_text_height(FONT_XS) * 2 < hint_y - 6) {
        static const char *const help_rows[7] = {
            "每个平台的模拟核心、启动命令与按键映射。",
            "主题配色、界面缩放、动效与网格列数等显示选项。",
            "语言、界面音效与音量。",
            "游戏目录、扫描范围与平台识别。",
            "从 zip 导入博物馆媒体包（盒绘、标签、截图）。",
            "存档目录、ROM 目录与媒体包的当前使用情况。",
            "版本、开源许可与 3D 模型署名。"
        };
        char help_text[512];
        snprintf(help_text, sizeof(help_text), "%s\n改动立即生效，没有“保存”这一步。",
                 help_rows[focus >= 0 && focus < 7 ? focus : 0]);
        help = ui_label(app->ui.shelf_layer, help_text, FONT_XS, PAL.text3, x, desc_y,
                        w, ui_text_height(FONT_XS) * 2);
        lv_label_set_long_mode(help, LV_LABEL_LONG_WRAP);
    }

    lv_obj_t *hints = museum_hints_right(app, "{A} 进入    {B} 返回");

    int dx = (x + w / 2 > L->w / 2) ? 36 : -36;
    (void)dim;
    museum_intro_fade(eye, 255, 50, 180);
    museum_intro_fade(big, 255, 70, 200);
    museum_intro_fade(ver, 255, 90, 180);
    museum_intro_fade(desc, 255, 110, 180);
    museum_intro_fade(page, 255, 130, 180);
    museum_intro_fade(div, 150, 150, 180);
    for (int i = 0; i < 7; i++) {
        lv_obj_set_x(g_mrows[i].row, ui_scale_x(g_mrows[i].base_x + dx));
        museum_intro_slide(g_mrows[i].row, g_mrows[i].base_x, 120 + i * 45, 240);
        museum_intro_fade(g_mrows[i].row, 255, 120 + i * 45, 240);
    }
    museum_intro_fade(g_mbar, 255, 160, 220);
    museum_intro_fade(g_mglow, 255, 160, 220);
    if (help) museum_intro_fade(help, 255, 400, 200);
    museum_intro_fade(hints, 255, 460, 200);

}



/* ── device sync page ─────────────────────────────────────────────────── */

static unsigned g_sync_sig;

static unsigned sync_signature(const MuseumSyncSnapshot *s)
{
    unsigned h = 2166136261u;
    const char *txt = s->status;
    for (; *txt; ++txt) h = (h ^ (unsigned char)*txt) * 16777619u;
    h = h * 31u + (unsigned)s->phase;
    h = h * 31u + (unsigned)s->peer_count;
    h = h * 31u + (unsigned)s->peer_sel;
    h = h * 31u + (unsigned)(s->total > 0 ? s->done * 100 / s->total : 0);
    h = h * 31u + (unsigned)atoi(s->code);
    return h;
}

static void museum_sync_peer_clicked(lv_event_t *e)
{
    MuseumMenuCtx *ctx = lv_event_get_user_data(e);
    if (!ctx || !ctx->app) return;
    museum_sync_pick(ctx->index);
    app_input(ctx->app, IN_A, NULL);
}

static void museum_sync_primary_clicked(lv_event_t *e)
{
    MuseumMenuCtx *ctx = lv_event_get_user_data(e);
    if (!ctx || !ctx->app) return;
    MuseumSyncSnapshot s;
    museum_sync_snapshot(&s);
    InputAction act = IN_A;
    if (s.phase == MUSEUM_SYNC_SEARCHING && s.peer_count == 0) act = IN_Y;
    else if (s.phase == MUSEUM_SYNC_DONE || s.phase == MUSEUM_SYNC_ERROR) act = IN_B;
    else if (s.phase == MUSEUM_SYNC_TRANSFER) return;
    app_input(ctx->app, act, NULL);
}

static void museum_sync_secondary_clicked(lv_event_t *e)
{
    MuseumMenuCtx *ctx = lv_event_get_user_data(e);
    if (ctx && ctx->app) app_input(ctx->app, IN_B, NULL);
}

void ui_build_museum_sync(App *app)
{
    UiLayout *L = &app->layout;
    museum_layer_init(app);
    MuseumSyncSnapshot s;
    museum_sync_snapshot(&s);
    g_sync_sig = sync_signature(&s);

    int x = L->w * 42 / 100;
    int right = L->w - L->pad;
    int w = right - x;
    int eye_h = ui_text_height(FONT_XS);
    int big_h = ui_text_height(FONT_XXL);
    int ver_h = ui_text_height(FONT_SM);

    int header_h = eye_h + 4 + big_h + 2 + ver_h + 8 + 1 + 12;
    int body_h = ui_clamp(L->h * 40 / 100, 240, 360);
    int page_top = L->top_y + L->top_h + ui_clamp(L->h * 1 / 100, 4, 12);
    int page_bot = L->h - ui_text_height(FONT_XS) - 16;
    int group = header_h + body_h + 30;
    int gap = (page_bot - page_top - group) / 2;
    if (gap < 0) gap = 0;
    int y = page_top + gap;
    y = (y + 3) / 4 * 4;

    lv_obj_t *eye = ui_label(app->ui.shelf_layer, "POCKET ADVANCE", FONT_XS, PAL.text3,
                             x, y, w, eye_h);
    y += eye_h + 4;
    lv_obj_t *big = ui_label(app->ui.shelf_layer, "设备同步", FONT_XXL, PAL.text, x, y, w, big_h);
    y += big_h + 2;
    lv_obj_t *ver = ui_label(app->ui.shelf_layer, "同一 Wi-Fi 或热点 • 较新的版本覆盖旧版本",
                             FONT_SM, PAL.accent, x, y, w, ver_h);
    y += ver_h + 8;
    lv_obj_t *div = ui_rect(app->ui.shelf_layer, x, y, w, 1, 0, PAL.border);
    lv_obj_set_style_bg_opa(div, 150, 0);
    y += 12;

    int body_y = y;
    int line = ui_text_height(FONT_MD);
    int small = ui_text_height(FONT_XS);
    int content_end = body_y;

    if (s.phase == MUSEUM_SYNC_SEARCHING) {
        int row_h = 54;
        int shown = s.peer_count > 4 ? 4 : s.peer_count;
        for (int i = 0; i < shown; ++i) {
            int ry = body_y + i * (row_h + 6);
            bool sel = i == s.peer_sel;
            lv_obj_t *row = ui_rect(app->ui.shelf_layer, x - 16, ry, w + 16, row_h, 9,
                                    PAL.surface);
            lv_obj_set_style_bg_opa(row, sel ? (PAL.is_light ? 40 : 60) : 0, 0);
            lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_t *bar = ui_rect(row, 0, 8, 3, row_h - 16, 2,
                                    PAL.is_light ? PAL.accent : 0xFFFFFF);
            lv_obj_set_style_bg_opa(bar, sel ? 255 : 0, 0);
            lv_obj_t *nm = ui_label(row, s.peer_names[i], FONT_MD,
                                    sel ? PAL.text : PAL.text2, 18, 8, w - 30, line);
            lv_label_set_long_mode(nm, LV_LABEL_LONG_DOT);
            lv_obj_t *ad = ui_label(row, s.peer_addrs[i], FONT_XS, PAL.text3,
                                    18, 8 + line + 2, w - 30, small);
            lv_label_set_long_mode(ad, LV_LABEL_LONG_DOT);
            MuseumMenuCtx *ctx = xmalloc(sizeof(*ctx));
            ctx->app = app;
            ctx->index = i;
            lv_obj_add_event_cb(row, museum_sync_peer_clicked, LV_EVENT_CLICKED, ctx);
            lv_obj_add_event_cb(row, museum_menu_row_free, LV_EVENT_DELETE, ctx);
        }
        int list_bottom = body_y + (shown > 0 ? shown * (row_h + 6) : 0);
        lv_obj_t *status = ui_label(app->ui.shelf_layer, s.status, FONT_XS, PAL.text3,
                                    x, list_bottom + 6, w, small * 2);
        lv_label_set_long_mode(status, LV_LABEL_LONG_WRAP);
        content_end = list_bottom + 6 + small * 2;
    } else if (s.phase == MUSEUM_SYNC_PAIRING) {
        ui_label(app->ui.shelf_layer, "配对码", FONT_XS, PAL.text3, x, body_y, w, small);
        lv_obj_t *code = ui_label(app->ui.shelf_layer, s.code, FONT_XXL, PAL.text,
                                  x, body_y + small + 6, w, big_h);
        lv_obj_set_style_text_letter_space(code, 10, 0);
        ui_label(app->ui.shelf_layer, s.status, FONT_XS, PAL.text2,
                 x, body_y + small + 6 + big_h + 10, w, small * 2);
        content_end = body_y + small + 6 + big_h + 10 + small * 2;
    } else if (s.phase == MUSEUM_SYNC_REVIEW) {
        char buf[96];
        snprintf(buf, sizeof(buf), "存档    接收 %d 项    发送 %d 项",
                 s.recv_saves, s.send_saves);
        ui_label(app->ui.shelf_layer, buf, FONT_MD, PAL.text, x, body_y, w, line);
        snprintf(buf, sizeof(buf), "收藏    接收 %d 项    发送 %d 项",
                 s.recv_fav, s.send_fav);
        ui_label(app->ui.shelf_layer, buf, FONT_MD, PAL.text, x, body_y + line + 10, w, line);
        snprintf(buf, sizeof(buf), "设置    接收 %d 项    发送 %d 项",
                 s.recv_settings, s.send_settings);
        ui_label(app->ui.shelf_layer, buf, FONT_MD, PAL.text, x, body_y + (line + 10) * 2, w, line);
        lv_obj_t *note = ui_label(app->ui.shelf_layer,
                                  "较新的版本覆盖旧版本，相同时间保留本机",
                                  FONT_XS, PAL.text3,
                                  x, body_y + (line + 10) * 3 + 4, w, small * 2);
        lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);
        content_end = body_y + (line + 10) * 3 + 4 + small * 2;
    } else if (s.phase == MUSEUM_SYNC_TRANSFER) {
        int pct = s.total > 0 ? s.done * 100 / s.total : 0;
        ui_label(app->ui.shelf_layer, "正在同步…", FONT_MD, PAL.text, x, body_y, w, line);
        lv_obj_t *track = ui_rect(app->ui.shelf_layer, x, body_y + line + 12, w, 6, 3,
                                  PAL.border);
        lv_obj_set_style_bg_opa(track, 90, 0);
        lv_obj_t *fill = ui_rect(track, 0, 0, w * pct / 100, 6, 3,
                                 PAL.is_light ? PAL.accent : 0xFFFFFF);
        lv_obj_set_style_bg_opa(fill, 230, 0);
        char buf[64];
        snprintf(buf, sizeof(buf), "%d / %d 项", s.done, s.total);
        ui_label(app->ui.shelf_layer, buf, FONT_XS, PAL.text2, x, body_y + line + 26, w, small);
        content_end = body_y + line + 26 + small;
    } else {
        lv_obj_t *msg = ui_label(app->ui.shelf_layer, s.status, FONT_MD, PAL.text,
                                 x, body_y, w, line * 2);
        lv_label_set_long_mode(msg, LV_LABEL_LONG_WRAP);
        content_end = body_y + line * 2;
    }

    /* Touch action at the bottom of the panel. */
    const char *primary = "连接所选设备";
    if (s.phase == MUSEUM_SYNC_PAIRING) primary = "配对码一致，确认";
    else if (s.phase == MUSEUM_SYNC_REVIEW) primary = "开始同步";
    else if (s.phase == MUSEUM_SYNC_TRANSFER) primary = "同步中…";
    else if (s.phase == MUSEUM_SYNC_DONE || s.phase == MUSEUM_SYNC_ERROR) primary = "返回";
    else if (s.phase == MUSEUM_SYNC_SEARCHING && s.peer_count == 0) primary = "重新搜索";
    int btn_y = content_end + 20;
    int btn_w = ui_clamp(w * 32 / 100, 220, 360);
    lv_obj_t *btn = ui_rect(app->ui.shelf_layer, x, btn_y, btn_w, 40, 20,
                            PAL.is_light ? 0xFFFFFF : 0x2A2A38);
    lv_obj_set_style_bg_opa(btn, s.phase == MUSEUM_SYNC_TRANSFER ? 70 : 200, 0);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *bl = ui_label(btn, primary, FONT_MD, PAL.text, 0, 10, btn_w, line);
    lv_obj_set_style_text_align(bl, LV_TEXT_ALIGN_CENTER, 0);
    MuseumMenuCtx *bctx = xmalloc(sizeof(*bctx));
    bctx->app = app;
    bctx->index = 0;
    lv_obj_add_event_cb(btn, museum_sync_primary_clicked, LV_EVENT_CLICKED, bctx);
    lv_obj_add_event_cb(btn, museum_menu_row_free, LV_EVENT_DELETE, bctx);

    if (s.phase != MUSEUM_SYNC_TRANSFER &&
        s.phase != MUSEUM_SYNC_DONE && s.phase != MUSEUM_SYNC_ERROR) {
        lv_obj_t *back = ui_label(app->ui.shelf_layer, "返回", FONT_XS, PAL.text3,
                                  x + btn_w + 18, btn_y + 12, 80, small);
        lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
        MuseumMenuCtx *c2 = xmalloc(sizeof(*c2));
        c2->app = app;
        c2->index = 0;
        lv_obj_add_event_cb(back, museum_sync_secondary_clicked, LV_EVENT_CLICKED, c2);
        lv_obj_add_event_cb(back, museum_menu_row_free, LV_EVENT_DELETE, c2);
    }

    const char *hint = "{A} 连接    {B} 返回";
    if (s.phase == MUSEUM_SYNC_SEARCHING)
        hint = "上下 选择    {A} 连接    {Y} 重新搜索    {B} 返回";
    else if (s.phase == MUSEUM_SYNC_PAIRING)
        hint = "{A} 确认    {B} 取消";
    else if (s.phase == MUSEUM_SYNC_REVIEW)
        hint = "{A} 开始同步    {B} 取消";
    else if (s.phase == MUSEUM_SYNC_TRANSFER)
        hint = "同步中，请稍候";
    else if (s.phase == MUSEUM_SYNC_DONE || s.phase == MUSEUM_SYNC_ERROR)
        hint = "{A} 返回";
    museum_hints_right(app, hint);

    (void)eye; (void)big; (void)ver; (void)div;
}

void ui_update_museum_sync(App *app)
{
    if (!app || app->screen != SCREEN_MUSEUM_SYNC) return;
    MuseumSyncSnapshot s;
    museum_sync_snapshot(&s);
    unsigned sig = sync_signature(&s);
    if (sig == g_sync_sig) return;
    g_sync_sig = sig;
    app_rebuild(app);
}

/* ── shelf hall (new layout, reference-inspired) ─────────────────────── */

/* The pixel font has no U+00B7 middle dot, which appears in several catalog
 * series/title names (e.g. 哈利·波特).  Swap it for the bullet the font does
 * carry so names never render as tofu boxes. */
static void museum_display_dot(const char *src, char *dst, size_t dst_size)
{
    if (!dst || dst_size == 0) return;
    size_t o = 0;
    const unsigned char *p = (const unsigned char *)(src ? src : "");
    while (*p && o + 4 < dst_size) {
        if (p[0] == 0xC2 && p[1] == 0xB7) { /* UTF-8 «·» */
            dst[o++] = (char)0xE2;
            dst[o++] = (char)0x80;
            dst[o++] = (char)0xA2; /* «•» */
            p += 2;
        } else {
            dst[o++] = (char)*p++;
        }
    }
    dst[o] = '\0';
}

/* Decode the last UTF-8 codepoint of [s, s+len) and return its byte offset.
 * Malformed tails are treated as one byte so trimming always terminates. */
static size_t museum_utf8_last(const char *s, size_t len, uint32_t *cp)
{
    if (!s || len == 0) {
        if (cp) *cp = 0;
        return 0;
    }
    size_t i = len - 1;
    while (i > 0 && ((unsigned char)s[i] & 0xC0) == 0x80) --i;
    const unsigned char c = (unsigned char)s[i];
    size_t n = 1;
    if ((c & 0xE0) == 0xC0) n = 2;
    else if ((c & 0xF0) == 0xE0) n = 3;
    else if ((c & 0xF8) == 0xF0) n = 4;
    if (i + n > len) n = 1;
    uint32_t v = 0;
    if (n == 1) {
        v = c;
    } else {
        v = c & (uint32_t)(0x7F >> n);
        for (size_t k = 1; k < n; ++k)
            v = (v << 6) | ((unsigned char)s[i + k] & 0x3F);
    }
    if (cp) *cp = v;
    return i;
}

static bool museum_trim_tail(uint32_t cp)
{
    switch (cp) {
        case 0x0020: case 0x0009: case 0x000A: case 0x000D:
        case 0x3000: /* ideographic space */
        case 0x00A0: /* no-break space */
        case 0x00B7: /* middle dot */
        case 0x2022: /* bullet */
        case 0x2026: /* horizontal ellipsis */
        case 0x200B: case 0x200C: case 0x200D: /* zero-width */
        case 0xFEFF: /* BOM / zero-width no-break */
            return true;
        default:
            return false;
    }
}

/* Body-text sanitiser for the detail page.  Catalog strings occasionally end
 * in an invisible separator or carry a middle dot the pixel font cannot draw:
 * U+00B7 becomes a space (names read naturally) and trailing whitespace /
 * bullet-family / zero-width characters are trimmed so LVGL never paints a
 * placeholder box after the final punctuation. */
static void museum_detail_text(const char *src, char *dst, size_t dst_size)
{
    if (!dst || dst_size == 0) return;
    size_t o = 0;
    const unsigned char *p = (const unsigned char *)(src ? src : "");
    while (*p && o + 1 < dst_size) {
        if (p[0] == 0xC2 && p[1] == 0xB7) {
            dst[o++] = ' ';
            p += 2;
        } else if (p[0] == 0xE3 && p[1] == 0x80 && p[2] == 0x82) {
            /* The pixel body font has no U+3002 ideographic full stop. */
            dst[o++] = '.';
            p += 3;
        } else {
            dst[o++] = (char)*p++;
        }
    }
    dst[o] = '\0';
    while (o > 0) {
        uint32_t cp = 0;
        const size_t at = museum_utf8_last(dst, o, &cp);
        if (!museum_trim_tail(cp)) break;
        o = at;
    }
    dst[o] = '\0';
}

static void museum_shelf_tab_clicked(lv_event_t *e)
{
    MuseumClickCtx *ctx = lv_event_get_user_data(e);
    if (!ctx || !ctx->app) return;
    audio_play(SND_NAV);
    app_museum_shelf_select_tab(ctx->app, ctx->index);
}

/* Hand one RGB thumbnail to the 3D layer as an RGBA cover. */
static void museum_upload_cover(App *app, unsigned char *rgb, int tw, int th,
                                int slot, bool series)
{
    if (!rgb || tw <= 0 || th <= 0) {
        free(rgb);
        if (series)
            backend_museum_set_series_slot(&app->backend, slot, NULL, 0, 0);
        else
            backend_museum_set_shelf_slot(&app->backend, slot, NULL, 0, 0);
        return;
    }
    const size_t px = (size_t)tw * (size_t)th;
    unsigned char *rgba = xmalloc(px * 4);
    for (size_t k = 0; k < px; ++k) {
        rgba[k * 4 + 0] = rgb[k * 3 + 0];
        rgba[k * 4 + 1] = rgb[k * 3 + 1];
        rgba[k * 4 + 2] = rgb[k * 3 + 2];
        rgba[k * 4 + 3] = 255;
    }
    free(rgb);
    if (series)
        backend_museum_set_series_slot(&app->backend, slot, rgba, tw, th);
    else
        backend_museum_set_shelf_slot(&app->backend, slot, rgba, tw, th);
    free(rgba);
}

/* Same hand-off for the genre hall's flanking cases. */
static void museum_upload_genre_cover(App *app, unsigned char *rgb, int tw, int th,
                                      int slot)
{
    if (!rgb || tw <= 0 || th <= 0) {
        free(rgb);
        backend_museum_set_genre_slot(&app->backend, slot, NULL, 0, 0);
        return;
    }
    const size_t px = (size_t)tw * (size_t)th;
    unsigned char *rgba = xmalloc(px * 4);
    for (size_t k = 0; k < px; ++k) {
        rgba[k * 4 + 0] = rgb[k * 3 + 0];
        rgba[k * 4 + 1] = rgb[k * 3 + 1];
        rgba[k * 4 + 2] = rgb[k * 3 + 2];
        rgba[k * 4 + 3] = 255;
    }
    free(rgb);
    backend_museum_set_genre_slot(&app->backend, slot, rgba, tw, th);
    free(rgba);
}

/* Upload the 「系列」 row: the selected series' cases plus the previous and
 * next series peeking in from the frame edges. */
static void museum_shelf_upload_series(App *app, const char *series, int count)
{
    static const int kThumb = 320;
    const int visible = museum_series_visible(count);

    for (int i = 0; i < MUSEUM_SERIES_MAX_VISIBLE; ++i) {
        if (i < visible) {
            int w = 0, h = 0;
            /* Index the series member list, the same list the year/title
             * plaques read, so slot `i` is always the same game in both. */
            unsigned char *rgb = series && *series
                                     ? backend_museum_series_thumb(&app->backend, series, i,
                                                                   kThumb, kThumb, &w, &h)
                                     : backend_museum_game_thumb(&app->backend, i, kThumb,
                                                                 kThumb, &w, &h);
            museum_upload_cover(app, rgb, w, h, i, true);
        } else {
            backend_museum_set_series_slot(&app->backend, i, NULL, 0, 0);
        }
    }
    for (int i = 0; i < MUSEUM_SERIES_MAX_PEEK * 2; ++i)
        backend_museum_set_series_slot(&app->backend,
                                       MUSEUM_SERIES_MAX_VISIBLE + i, NULL, 0, 0);

    /* Only draw the frame-edge peeks when the row leaves room for them. */
    const float aspect = app->layout.h > 0
                             ? (float)app->layout.w / (float)app->layout.h
                             : 1.6f;
    if (!museum_series_peeks_fit(visible, aspect)) return;

    /* Locate the selected series in the facet list so the edges can show its
     * neighbours. */
    int total = backend_museum_filter_value_count(&app->backend,
                                                  TAIJI_MUM_FILTER_SERIES);
    int at = -1;
    char value[96] = "";
    for (int i = 0; i < total; ++i) {
        if (!backend_museum_filter_value_at(&app->backend, TAIJI_MUM_FILTER_SERIES,
                                            i, value, sizeof(value), NULL))
            continue;
        if (strcmp(value, app->museum_shelf_series) == 0) {
            at = i;
            break;
        }
    }
    if (at < 0 || total < 2) return;

    for (int side = 0; side < 2; ++side) {
        int idx = side == 0 ? at - 1 : at + 1;
        if (idx < 0) idx += total;
        if (idx >= total) idx -= total;
        if (idx == at) continue;
        char name[96] = "";
        if (!backend_museum_filter_value_at(&app->backend, TAIJI_MUM_FILTER_SERIES,
                                            idx, name, sizeof(name), NULL))
            continue;
        int pc = backend_museum_series_count(&app->backend, name);
        int take = pc < MUSEUM_SERIES_MAX_PEEK ? pc : MUSEUM_SERIES_MAX_PEEK;
        int first = side == 0 ? pc - take : 0;
        for (int i = 0; i < take; ++i) {
            int w = 0, h = 0;
            unsigned char *rgb = backend_museum_series_thumb(&app->backend, name,
                                                             first + i, kThumb, kThumb,
                                                             &w, &h);
            museum_upload_cover(app, rgb, w, h,
                                MUSEUM_SERIES_MAX_VISIBLE + side * MUSEUM_SERIES_MAX_PEEK + i,
                                true);
        }
    }
}

/* Upload the genre hall's four flanking cases. The test media pack only
 * carries covers for a handful of titles, so the picks come from the genre's
 * games that actually have artwork (earliest first); `picks` is shared with
 * the LVGL title strips so the labels always match the covers. */
static void museum_shelf_upload_genre(App *app, int count, const int picks[4])
{
    static const int kThumb = 320;
    for (int i = 0; i < MUSEUM_GENRE_CASE_SLOTS; ++i) {
        if (picks[i] < 0) {
            backend_museum_set_genre_slot(&app->backend, i, NULL, 0, 0);
            continue;
        }
        int w = 0, h = 0;
        unsigned char *rgb = backend_museum_game_thumb(&app->backend, picks[i], kThumb,
                                                       kThumb, &w, &h);
        museum_upload_genre_cover(app, rgb, w, h, i);
    }
}

/* Pick up to four games of the current genre that have box art, earliest
 * first, in the slot order inner-left / outer-left / inner-right / outer-right. */
static void museum_genre_picks(App *app, int count, int picks[4])
{
    for (int i = 0; i < MUSEUM_GENRE_CASE_SLOTS; ++i) picks[i] = -1;
    if (!app || count <= 0) return;
    int cand[64];
    int cand_n = 0;
    for (int i = 0; i < count && cand_n < 64; ++i) {
        int w = 0, h = 0;
        unsigned char *rgb = backend_museum_game_thumb(&app->backend, i, 96, 96, &w, &h);
        if (!rgb) continue;
        free(rgb);
        cand[cand_n++] = i;
    }
    int next = 0;
    for (int slot = 0; slot < MUSEUM_GENRE_CASE_SLOTS; ++slot) {
        if (!museum_genre_case_used(slot, count)) continue;
        if (cand_n <= 0) break;
        picks[slot] = cand[next % cand_n];
        next++;
    }
}

/* ── publisher rack atlas ─────────────────────────────────────────────── *
 * One 4x5 RGBA atlas per rack: every cell is the 1.6:1 cartridge label the
 * board displays. Cover art is cover-cropped into the cell (the test pack's
 * fronts are mostly 1.5-1.7:1, so almost nothing is trimmed) and the side
 * racks bake their dim into the pixels instead of paying for blending. */
#define MUSEUM_PUB_CELL_W 144
#define MUSEUM_PUB_CELL_H 90

static unsigned char *museum_publisher_atlas(App *app, const char *publisher,
                                             bool from_display, float dim,
                                             int *out_w, int *out_h)
{
    if (!app || !publisher || !*publisher) return NULL;
    const int cw = MUSEUM_PUB_CELL_W, ch = MUSEUM_PUB_CELL_H;
    const int cols = MUSEUM_PUBLISHER_COLS, rows = MUSEUM_PUBLISHER_ROWS;
    const int aw = cols * cw, ah = rows * ch;
    const int count = from_display ? backend_museum_game_count(&app->backend)
                                   : backend_museum_publisher_count(&app->backend, publisher);
    if (count <= 0) return NULL;

    unsigned char *atlas = xmalloc((size_t)aw * ah * 4);
    for (size_t k = 0; k < (size_t)aw * ah; ++k) {
        atlas[k * 4 + 0] = 9;
        atlas[k * 4 + 1] = 10;
        atlas[k * 4 + 2] = 14;
        atlas[k * 4 + 3] = 255;
    }

    const int shown = count < MUSEUM_PUBLISHER_CELLS ? count : MUSEUM_PUBLISHER_CELLS;
    for (int i = 0; i < MUSEUM_PUBLISHER_CELLS; ++i) {
        const int cx = (i % cols) * cw;
        const int cy = (i / cols) * ch;
        unsigned char *dst = atlas + ((size_t)cy * aw + cx) * 4;

        unsigned char *rgb = NULL;
        int sw = 0, sh = 0;
        if (i < shown) {
            if (from_display)
                rgb = backend_museum_game_thumb(&app->backend, i, cw * 2, ch * 2,
                                                &sw, &sh);
            else
                rgb = backend_museum_publisher_thumb(&app->backend, publisher, i,
                                                     cw * 2, ch * 2, &sw, &sh);
        }
        if (rgb && sw > 0 && sh > 0) {
            /* Cover-crop the source to 2:1 before sampling. */
            int crop_x = 0, crop_y = 0, crop_w = sw, crop_h = sh;
            if (sw * ch > sh * cw) {
                crop_w = sh * cw / ch;
                crop_x = (sw - crop_w) / 2;
            } else {
                crop_h = sw * ch / cw;
                crop_y = (sh - crop_h) / 2;
            }
            if (crop_w < 1) crop_w = 1;
            if (crop_h < 1) crop_h = 1;
            for (int y = 0; y < ch; ++y) {
                const int sy = crop_y + y * crop_h / ch;
                for (int x = 0; x < cw; ++x) {
                    const int sx = crop_x + x * crop_w / cw;
                    const unsigned char *s = rgb + ((size_t)sy * sw + sx) * 3;
                    unsigned char *d = dst + ((size_t)y * aw + x) * 4;
                    d[0] = (unsigned char)(s[0] * dim);
                    d[1] = (unsigned char)(s[1] * dim);
                    d[2] = (unsigned char)(s[2] * dim);
                    d[3] = 255;
                }
            }
            free(rgb);
        } else {
            free(rgb);
            /* Empty slot: dark card stock, visibly present but blank. */
            const int ix = cw / 16, iy = ch / 16;
            for (int y = 0; y < ch; ++y) {
                for (int x = 0; x < cw; ++x) {
                    unsigned char *d = dst + ((size_t)y * aw + x) * 4;
                    const bool inner = x >= ix && x < cw - ix && y >= iy && y < ch - iy;
                    d[0] = (unsigned char)((inner ? 0x1B : 0x10) * dim);
                    d[1] = (unsigned char)((inner ? 0x1D : 0x11) * dim);
                    d[2] = (unsigned char)((inner ? 0x25 : 0x16) * dim);
                    d[3] = 255;
                }
            }
        }

        /* 1px cell border so adjacent labels read as separate carts even
         * where a row rail is too thin at 4:3. */
        for (int x = 0; x < cw; ++x) {
            for (int edge = 0; edge < 2; ++edge) {
                unsigned char *d = dst + ((size_t)(edge ? ch - 1 : 0) * aw + x) * 4;
                d[0] = (unsigned char)(0x09 * dim);
                d[1] = (unsigned char)(0x0A * dim);
                d[2] = (unsigned char)(0x0E * dim);
                d[3] = 255;
            }
        }
        for (int y = 0; y < ch; ++y) {
            for (int edge = 0; edge < 2; ++edge) {
                unsigned char *d = dst + ((size_t)y * aw + (edge ? cw - 1 : 0)) * 4;
                d[0] = (unsigned char)(0x09 * dim);
                d[1] = (unsigned char)(0x0A * dim);
                d[2] = (unsigned char)(0x0E * dim);
                d[3] = 255;
            }
        }
    }

    if (out_w) *out_w = aw;
    if (out_h) *out_h = ah;
    return atlas;
}

/* Upload the 「厂商」 racks: the selected publisher plus the previous and
 * next publishers peeking in at the frame edges. */
static void museum_shelf_upload_publisher(App *app)
{
    Backend *b = &app->backend;
    int w = 0, h = 0;
    unsigned char *rgba = museum_publisher_atlas(app, app->museum_shelf_publisher,
                                                 true, 0.82f, &w, &h);
    if (rgba) backend_museum_set_publisher_rack(b, 0, rgba, w, h);
    else backend_museum_set_publisher_rack(b, 0, NULL, 0, 0);
    free(rgba);

    int total = backend_museum_filter_value_count(b, TAIJI_MUM_FILTER_PUBLISHER);
    int at = -1;
    char value[96] = "";
    for (int i = 0; i < total; ++i) {
        if (!backend_museum_filter_value_at(b, TAIJI_MUM_FILTER_PUBLISHER, i, value,
                                            sizeof(value), NULL))
            continue;
        if (strcmp(value, app->museum_shelf_publisher) == 0) {
            at = i;
            break;
        }
    }
    for (int side = 0; side < 2; ++side) {
        int idx = -1;
        if (at >= 0 && total > 1) {
            idx = at + (side == 0 ? -1 : 1);
            if (idx < 0) idx += total;
            if (idx >= total) idx -= total;
            if (idx == at) idx = -1;
        }
        char name[96] = "";
        if (idx >= 0 &&
            backend_museum_filter_value_at(b, TAIJI_MUM_FILTER_PUBLISHER, idx, name,
                                           sizeof(name), NULL)) {
            w = h = 0;
            rgba = museum_publisher_atlas(app, name, false, 0.25f, &w, &h);
            if (rgba) backend_museum_set_publisher_rack(b, 1 + side, rgba, w, h);
            else backend_museum_set_publisher_rack(b, 1 + side, NULL, 0, 0);
            free(rgba);
        } else {
            backend_museum_set_publisher_rack(b, 1 + side, NULL, 0, 0);
        }
    }
}

/* Upload the neighbour covers for the 「全部」 shelf. Slots 0..2 are the cases
 * to the left of the selected game, 3..5 the ones to the right. Indices wrap
 * around the catalogue so the first/last game still gets a full row of
 * neighbours on both sides, as on the reference shelf. When a wrapped index
 * has no cover in the imported media pack (the test pack only carries a few
 * games), the nearest index that does have one is used instead, so the row
 * never collapses to an empty side. 收藏 / 最近 share this row: once those
 * tabs carry data the same box + cartridge scene is reused verbatim. */
static void museum_shelf_upload_slots(App *app, int n, int count)
{
    static const int kOff[6] = {-1, -2, -3, 1, 2, 3};
    /* Right-hand slots first: they own the true +1..+3 games, so the left
     * fallback can then pick covers the right side is not already using. */
    static const int kOrder[6] = {3, 4, 5, 0, 1, 2};
    static const int kThumb = 320;

    const int tab = app->museum_shelf_tab;
    const bool shares_all_row = tab == 3 || tab == 4 || tab == 5;
    if (!shares_all_row || count <= 0) {
        /* The 全部 tab owns this six-slot neighbour row; the series tab draws
         * its own row through the separate series-slot path.  An empty
         * 收藏 / 最近 hall clears the row so no stale covers survive a tab
         * switch. */
        for (int i = 0; i < 6; ++i)
            backend_museum_set_shelf_slot(&app->backend, i, NULL, 0, 0);
        return;
    }

    int used[6];
    int used_cnt[6];
    int used_n = 0;
    for (int oi = 0; oi < 6; ++oi) {
        const int i = kOrder[oi];
        const int want = ((n + kOff[i]) % count + count) % count;

        int pick = -1, tw = 0, th = 0;
        unsigned char *rgb = NULL;
        for (int pass = 0; pass < 2 && !rgb; ++pass) {
            /* Pass 0 keeps the six covers distinct; pass 1 allows a cover to
             * repeat when the media pack does not hold six different games,
             * but never more than twice, so adjacent cases stay readable. */
            for (int t = 0; t <= 16 && !rgb; ++t) {
                static const int kFallback[17] = {
                    0, 1, -1, 2, -2, 3, -3, 4, -4, 5, -5, 6, -6, 7, -7, 8, -8
                };
                const int d = t == 0 ? 0 : kFallback[t];
                int idx = t == 0 ? want
                                 : ((n + d) % count + count) % count;
                if (idx == n) continue; /* never reuse the hero as a neighbour */
                int cnt = 0;
                for (int u = 0; u < used_n; ++u)
                    if (used[u] == idx) cnt = used_cnt[u];
                if (pass == 0 ? cnt > 0 : cnt >= 2) continue;
                int w = 0, h = 0;
                rgb = backend_museum_game_thumb(&app->backend, idx, kThumb,
                                                kThumb, &w, &h);
                if (rgb && w > 0 && h > 0) {
                    pick = idx;
                    tw = w;
                    th = h;
                } else {
                    free(rgb);
                    rgb = NULL;
                }
            }
        }

        if (!rgb || pick < 0) {
            backend_museum_set_shelf_slot(&app->backend, i, NULL, 0, 0);
            continue;
        }
        museum_upload_cover(app, rgb, tw, th, i, false);
        int slot = -1;
        for (int u = 0; u < used_n; ++u)
            if (used[u] == pick) slot = u;
        if (slot >= 0) {
            used_cnt[slot]++;
        } else if (used_n < 6) {
            used[used_n] = pick;
            used_cnt[used_n] = 1;
            used_n++;
        }
    }
}

/* ── empty-state dashed frame ────────────────────────────────────────── *
 * LVGL has no dashed border style, so the 收藏 / 最近 empty card is one
 * transparent object whose perimeter is drawn as four dashed edges plus
 * four solid rounded corners.  All measurements are layout units and are
 * converted to physical pixels inside the draw callback, so the frame
 * follows the live UiLayout on 16:9, 3:2, 4:3 and scaled UIs. */
typedef struct {
    uint32_t color;
    lv_opa_t opa;
    int radius, dash, gap, width;
} MuseumDashFrame;

static void museum_dash_frame_draw(lv_event_t *e)
{
    MuseumDashFrame *f = lv_event_get_user_data(e);
    if (!f) return;
    lv_obj_t *obj = lv_event_get_target_obj(e);
    lv_layer_t *layer = lv_event_get_layer(e);
    if (!obj || !layer) return;

    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    const int32_t w = lv_area_get_width(&a);
    const int32_t h = lv_area_get_height(&a);
    if (w <= 0 || h <= 0) return;

    int32_t lw = ui_scale_x(f->width);
    if (lw < 1) lw = 1;
    int32_t radius = ui_scale_x(f->radius);
    if (radius < lw) radius = lw;
    if (radius * 2 > w) radius = w / 2;
    if (radius * 2 > h) radius = h / 2;

    const int32_t x1 = a.x1, y1 = a.y1;
    const int32_t x2 = a.x1 + w - 1, y2 = a.y1 + h - 1;
    const int32_t inset = lw / 2;

    lv_draw_line_dsc_t line;
    lv_draw_line_dsc_init(&line);
    line.base.layer = layer;
    line.color = lv_color_hex(f->color);
    line.opa = f->opa;
    line.width = lw;
    line.dash_width = ui_scale_x(f->dash);
    line.dash_gap = ui_scale_x(f->gap);
    line.round_start = 1;
    line.round_end = 1;

    /* Top / bottom / left / right, stopped short of the corners. */
    line.p1.x = x1 + radius; line.p1.y = y1 + inset;
    line.p2.x = x2 - radius; line.p2.y = y1 + inset;
    lv_draw_line(layer, &line);
    line.p1.x = x1 + radius; line.p1.y = y2 - inset;
    line.p2.x = x2 - radius; line.p2.y = y2 - inset;
    lv_draw_line(layer, &line);
    line.p1.x = x1 + inset; line.p1.y = y1 + radius;
    line.p2.x = x1 + inset; line.p2.y = y2 - radius;
    lv_draw_line(layer, &line);
    line.p1.x = x2 - inset; line.p1.y = y1 + radius;
    line.p2.x = x2 - inset; line.p2.y = y2 - radius;
    lv_draw_line(layer, &line);

    /* Solid quarter arcs: one dash long at this radius, so the corners read
     * as part of the same dashed outline instead of a gap. */
    lv_draw_arc_dsc_t arc;
    lv_draw_arc_dsc_init(&arc);
    arc.base.layer = layer;
    arc.color = line.color;
    arc.opa = f->opa;
    arc.width = lw;
    arc.radius = (uint16_t)(radius > 0xFFFF ? 0xFFFF : radius);
    arc.rounded = 1;

    arc.center.x = x1 + radius; arc.center.y = y1 + radius;
    arc.start_angle = 180; arc.end_angle = 270;
    lv_draw_arc(layer, &arc);
    arc.center.x = x2 - radius; arc.center.y = y1 + radius;
    arc.start_angle = 270; arc.end_angle = 360;
    lv_draw_arc(layer, &arc);
    arc.center.x = x2 - radius; arc.center.y = y2 - radius;
    arc.start_angle = 0; arc.end_angle = 90;
    lv_draw_arc(layer, &arc);
    arc.center.x = x1 + radius; arc.center.y = y2 - radius;
    arc.start_angle = 90; arc.end_angle = 180;
    lv_draw_arc(layer, &arc);
}

static lv_obj_t *museum_dash_frame(lv_obj_t *parent, int x, int y, int w, int h,
                                   int radius, uint32_t color, lv_opa_t opa,
                                   int dash, int gap, int width)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(o, ui_scale_x(x), ui_scale_y(y));
    lv_obj_set_size(o, ui_scale_x(w), ui_scale_y(h));
    MuseumDashFrame *f = xmalloc(sizeof(*f));
    f->color = color;
    f->opa = opa;
    f->radius = radius;
    f->dash = dash;
    f->gap = gap;
    f->width = width;
    lv_obj_add_event_cb(o, museum_dash_frame_draw, LV_EVENT_DRAW_MAIN, f);
    lv_obj_add_event_cb(o, museum_card_free, LV_EVENT_DELETE, f);
    return o;
}

/* ASCII title watermark: the reference upper-cases the original name. */
static void museum_footer_pills(App *app, const char *const *labels, int n);
static void museum_upper_ascii(char *s)
{
    if (!s) return;
    for (char *p = s; *p; ++p)
        if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 'a' + 'A');
}

/* ── Cartridge detail overlay ─────────────────────────────────────────────
 * Fraction-based two-column page drawn over the live exhibit: box art on the
 * left, text on the right.  Only rows with real catalog data are drawn, and
 * the footer only advertises keys that work here (B, Start, LT/RT when the
 * game actually has more than one version). */
void ui_build_museum_detail(App *app)
{
    UiLayout *L = &app->layout;
    museum_layer_init(app);
    if (app->museum_media) {
        ui_build_museum_media(app);
        return;
    }
    /* Full-screen veil: the detail page must dominate the live exhibit (box,
     * ring, pedestal) and the classic hall's rails.  Same 0..255 scale as the
     * modal dim; the cover art and text panel sit on top of it. */
    museum_dim(app, PAL.is_light ? 130 : 200);

    int count = backend_museum_game_count(&app->backend);
    int n = app->museum_game;
    if (n < 0) n = 0;
    if (count > 0 && n >= count) n = count - 1;

    MuseumGameDetail d;
    if (count <= 0 || !backend_museum_game_detail(&app->backend, n, &d)) {
        ui_label_center(app->ui.shelf_layer, "没有可显示的卡带", FONT_XL, PAL.text,
                        0, L->h * 42 / 100, L->w, ui_text_height(FONT_XL));
        museum_footer_pills(app, (const char *const[]){"{B} 返回"}, 1);
        return;
    }

    const float aspect = L->h > 0 ? (float)L->w / (float)L->h : 1.6f;
    const bool wide = aspect >= 1.6f;
    const int pad = L->pad;
    const int small = ui_text_height(FONT_XS);
    const int mid = ui_text_height(FONT_SM);

    const int hint_h = small + pad / 4;
    const int content_top = L->top_y + L->top_h + ui_clamp(L->h * 1 / 100, 4, 12);
    const int content_bot = L->h - pad - hint_h - pad / 2;
    const int panel_x = wide ? L->w * 40 / 100 : L->w * 34 / 100;
    const int panel_w = L->w - pad - panel_x;
    const int panel_y = content_top;
    const int panel_h = content_bot - panel_y;

    lv_obj_t *panel = ui_rect(app->ui.shelf_layer, panel_x, panel_y, panel_w,
                              panel_h, ui_clamp(L->h / 80, 8, 20), PAL.surface);
    lv_obj_set_style_bg_opa(panel, 238, 0);
    lv_obj_set_style_border_width(panel, 1, 0);
    lv_obj_set_style_border_color(panel, lv_color_hex(PAL.border), 0);

    /* ── Left: box art, fitted into the art column ─────────────────────── */
    const int art_x = pad;
    const int art_w = L->w * 30 / 100;
    const int art_h = panel_h;
    /* The art decoder works in physical pixels while the layout metrics are
     * virtual units (they differ when the UI scale is not 100%).  Convert
     * once so the cover really spans ~28% of the window on every scale. */
    const int art_px_x = ui_scale_x(art_x);
    const int art_px_y = ui_scale_y(panel_y);
    const int art_px_w = ui_scale_x(art_w);
    const int art_px_h = ui_scale_y(art_h);
    int iw = 0, ih = 0;
    unsigned char *buf = backend_museum_game_thumb(&app->backend, n,
                                                   art_px_w * 95 / 100,
                                                   art_px_h * 90 / 100, &iw, &ih);
    if (buf && iw > 0 && ih > 0) {
        lv_image_dsc_t *dsc = xmalloc(sizeof(*dsc));
        memset(dsc, 0, sizeof(*dsc));
        dsc->header.magic = LV_IMAGE_HEADER_MAGIC;
        dsc->header.cf = LV_COLOR_FORMAT_RGB888;
        dsc->header.w = (uint32_t)iw;
        dsc->header.h = (uint32_t)ih;
        dsc->header.stride = (uint32_t)(iw * 3);
        dsc->data_size = (uint32_t)(iw * ih * 3);
        dsc->data = buf;
        lv_obj_t *img = lv_image_create(app->ui.shelf_layer);
        lv_obj_remove_style_all(img);
        lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
        lv_image_set_src(img, dsc);
        lv_obj_set_pos(img, art_px_x + (art_px_w - iw) / 2,
                       art_px_y + (art_px_h - ih) / 2);
        lv_obj_add_event_cb(img, hall_thumb_free, LV_EVENT_DELETE, dsc);
    } else {
        free(buf);
        const int fw = art_w * 62 / 100;
        const int fh = fw * 140 / 100;
        if (fh > art_h * 88 / 100) {
            const int shrunk = art_h * 88 / 100;
            const int w2 = shrunk * 100 / 140;
            museum_dash_frame(app->ui.shelf_layer,
                              art_x + (art_w - w2) / 2,
                              panel_y + (art_h - shrunk) / 2, w2, shrunk,
                              ui_clamp(L->h / 58, 8, 30), 0xA38B5D, 220,
                              ui_clamp(L->h / 64, 6, 24),
                              ui_clamp(L->h / 112, 4, 16),
                              ui_clamp(L->h / 260, 1, 5));
        } else {
            museum_dash_frame(app->ui.shelf_layer,
                              art_x + (art_w - fw) / 2,
                              panel_y + (art_h - fh) / 2, fw, fh,
                              ui_clamp(L->h / 58, 8, 30), 0xA38B5D, 220,
                              ui_clamp(L->h / 64, 6, 24),
                              ui_clamp(L->h / 112, 4, 16),
                              ui_clamp(L->h / 260, 1, 5));
        }
    }

    /* ── Right: eyebrow, title, series, summary, version block ─────────── */
    const int tx = panel_x + pad;
    const int tw = panel_w - pad * 2;
    int y = panel_y + pad;

    char genre_print[160];
    char publisher_print[160];
    museum_detail_text(d.genres, genre_print, sizeof(genre_print));
    museum_detail_text(d.publisher, publisher_print, sizeof(publisher_print));
    char eyebrow[448] = "";
    if (d.year > 0 && genre_print[0] && publisher_print[0])
        snprintf(eyebrow, sizeof(eyebrow), "%d / %s / %s", d.year, genre_print,
                 publisher_print);
    else if (d.year > 0 && genre_print[0])
        snprintf(eyebrow, sizeof(eyebrow), "%d / %s", d.year, genre_print);
    else if (d.year > 0)
        snprintf(eyebrow, sizeof(eyebrow), "%d", d.year);
    else
        snprintf(eyebrow, sizeof(eyebrow), "%s%s%s", genre_print,
                 genre_print[0] && publisher_print[0] ? " / " : "", publisher_print);
    if (eyebrow[0]) {
        lv_obj_t *l = ui_label(app->ui.shelf_layer, eyebrow, FONT_XS, PAL.text3,
                               tx, y, tw, small);
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        y += small + pad / 4;
    }

    char orig[288] = "";
    if (d.original_name[0])
        museum_detail_text(d.original_name, orig, sizeof(orig));
    else if (d.title_en[0] && strcmp(d.title_en, d.title) != 0)
        museum_detail_text(d.title_en, orig, sizeof(orig));
    if (orig[0]) {
        museum_upper_ascii(orig);
        lv_obj_t *l = ui_label(app->ui.shelf_layer, orig, FONT_XS,
                               PAL.text2, tx, y, tw, small);
        lv_obj_set_style_text_letter_space(l, ui_scale_x(1), 0);
        lv_obj_set_style_text_opa(l, 160, 0);
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        y += small + pad / 6;
    }

    const char *title = d.title[0] ? d.title : "—";
    char title_print[288];
    museum_detail_text(title, title_print, sizeof(title_print));
    if (!title_print[0]) snprintf(title_print, sizeof(title_print), "%s", "—");
    lv_font_t *title_font = FONT_XXL;
    int title_h = ui_text_height(title_font);
    if (!wide && ui_text_width(title_print, strlen(title_print), title_font, 0) >
                     tw * 80 / 100) {
        title_font = FONT_XL;
        title_h = ui_text_height(title_font);
    }
    {
        lv_obj_t *l = ui_label(app->ui.shelf_layer, title_print, title_font,
                               PAL.text, tx, y, tw, title_h);
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        y += title_h + pad / 2;
    }

    if (d.series[0]) {
        char series_print[160];
        museum_detail_text(d.series, series_print, sizeof(series_print));
        lv_obj_t *l = ui_label(app->ui.shelf_layer, series_print, FONT_XS,
                               PAL.text2, tx, y, tw, small);
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
        y += small + pad / 3;
    }

    /* Version block sits at the foot of the text column, above the footer. */
    char version[128] = "";
    snprintf(version, sizeof(version), "版本 %d/%d",
             d.version_index + 1, d.version_count);
    if (d.version_label[0]) {
        size_t used = strlen(version);
        snprintf(version + used, sizeof(version) - used, " • %s", d.version_label);
    }
    const int chip_h = mid + pad / 2;
    const int chip_y = panel_y + panel_h - pad - chip_h;
    int chip_w = ui_text_width(version, strlen(version), FONT_SM, 0) + pad;
    if (chip_w > tw) chip_w = tw;
    {
        lv_obj_t *chip = ui_rect(app->ui.shelf_layer, tx, chip_y, chip_w, chip_h,
                                 chip_h / 2, PAL.elevated);
        lv_obj_set_style_bg_opa(chip, 190, 0);
        lv_obj_set_style_border_width(chip, 1, 0);
        lv_obj_set_style_border_color(chip, lv_color_hex(PAL.border), 0);
        lv_obj_t *l = ui_label(chip, version, FONT_SM, PAL.text, pad / 3,
                               (chip_h - mid) / 2, chip_w - pad / 3, mid);
        lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    }

    /* Summary fills the room between the series line and the version block.
     * Wrap, never dot-truncate prose; cap to 3 lines on 16:9 and 2 on 4:3. */
    if (d.summary[0]) {
        const int sum_y = y;
        const int sum_max = chip_y - pad / 2 - sum_y;
        const int line_h = ui_text_height(FONT_SM);
        const int lines = wide ? 3 : 2;
        int sum_h = line_h * lines;
        if (sum_h > sum_max) sum_h = sum_max;
        if (sum_h > line_h) {
            char summary_print[2048];
            museum_detail_text(d.summary, summary_print, sizeof(summary_print));
            lv_obj_t *l = ui_label(app->ui.shelf_layer, summary_print, FONT_SM,
                                   PAL.text2, tx, sum_y, tw, sum_h);
            lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
        }
    }

    const char *labels[8];
    int label_count = 0;
    const int rom_state = app_museum_detail_rom_state(app);
    /* Always expose the A action; without a matching ROM the launcher path
     * reports the miss instead of hiding the key. */
    labels[label_count++] = rom_state == 2 ? "{A} 继续" : "{A} 开始";
    labels[label_count++] = d.favorite ? "{X} 已收藏" : "{X} 收藏";
    if (count > 1) labels[label_count++] = "{L1}/{R1} 翻页";
    if (d.version_count >= 2) labels[label_count++] = "{L2}/{R2} 换版本";
    if (d.media_mask & MUSEUM_MEDIA_SCREENSHOT) labels[label_count++] = "{Y} 媒体";
    labels[label_count++] = "{START} 菜单";
    labels[label_count++] = "{B} 返回";
    museum_footer_pills(app, labels, label_count);
}
/* ── Media viewer (inside the detail overlay) ─────────────────────────────
 * Pages are real pack assets in a fixed order: screenshot, cart label, box
 * front.  Y is only advertised when a screenshot exists; this viewer never
 * invents an image. */
static int museum_media_page_count(int mask)
{
    return ((mask & MUSEUM_MEDIA_SCREENSHOT) ? 1 : 0) +
           ((mask & MUSEUM_MEDIA_LABEL) ? 1 : 0) +
           ((mask & MUSEUM_MEDIA_BOX_FRONT) ? 1 : 0);
}

static int museum_media_kind_at(int mask, int page)
{
    if ((mask & MUSEUM_MEDIA_SCREENSHOT) && page-- == 0) return TAIJI_MUM_ART_SCREENSHOT;
    if ((mask & MUSEUM_MEDIA_LABEL) && page-- == 0) return TAIJI_MUM_ART_LABEL;
    if ((mask & MUSEUM_MEDIA_BOX_FRONT) && page-- == 0) return TAIJI_MUM_ART_BOX_FRONT;
    return -1;
}

static const char *museum_media_kind_label(int kind)
{
    switch (kind) {
        case TAIJI_MUM_ART_SCREENSHOT: return "游戏截图";
        case TAIJI_MUM_ART_LABEL: return "卡带贴纸";
        case TAIJI_MUM_ART_BOX_FRONT: return "包装盒封面";
        default: return "媒体";
    }
}

void ui_build_museum_media(App *app)
{
    UiLayout *L = &app->layout;
    museum_layer_init(app);
    museum_dim(app, PAL.is_light ? 170 : 225);

    int count = backend_museum_game_count(&app->backend);
    int n = app->museum_game;
    if (n < 0) n = 0;
    if (count > 0 && n >= count) n = count - 1;

    MuseumGameDetail d;
    if (count <= 0 || !backend_museum_game_detail(&app->backend, n, &d)) {
        museum_footer_pills(app, (const char *const[]){"{B} 返回"}, 1);
        return;
    }
    const int pages = museum_media_page_count(d.media_mask);
    if (pages <= 0) {
        museum_footer_pills(app, (const char *const[]){"{B} 返回"}, 1);
        return;
    }
    int page = app->museum_media_page;
    if (page < 0) page = 0;
    if (page >= pages) page = pages - 1;
    const int kind = museum_media_kind_at(d.media_mask, page);

    const int pad = L->pad;
    const int small = ui_text_height(FONT_XS);
    const int hint_h = small + pad / 4;
    const int content_top = L->top_y + L->top_h + ui_clamp(L->h * 1 / 100, 4, 12);
    const int content_bot = L->h - pad - hint_h - pad / 2;

    char title[288];
    museum_detail_text(d.title[0] ? d.title : "—", title, sizeof(title));
    if (!title[0]) snprintf(title, sizeof(title), "%s", "—");
    char head[384];
    snprintf(head, sizeof(head), "媒体 / %s", title);
    lv_obj_t *hl = ui_label(app->ui.shelf_layer, head, FONT_LG, PAL.text, pad,
                            content_top, L->w - pad * 2,
                            ui_text_height(FONT_LG));
    lv_label_set_long_mode(hl, LV_LABEL_LONG_DOT);

    char counter[128];
    snprintf(counter, sizeof(counter), "%d/%d  %s", page + 1, pages,
             museum_media_kind_label(kind));
    lv_obj_t *cl = ui_label(app->ui.shelf_layer, counter, FONT_XS, PAL.text2, pad,
                            content_top + ui_text_height(FONT_LG) + pad / 4,
                            L->w - pad * 2, small);
    lv_label_set_long_mode(cl, LV_LABEL_LONG_DOT);

    const int image_top = content_top + ui_text_height(FONT_LG) + small + pad;
    const int image_bot = content_bot - small - pad;
    const int max_w = ui_scale_x(L->w * 82 / 100);
    const int max_h = ui_scale_y((image_bot - image_top) * 92 / 100);
    int iw = 0, ih = 0;
    unsigned char *buf = backend_museum_game_art(&app->backend, n, kind, max_w, max_h,
                                                 &iw, &ih);
    if (buf && iw > 0 && ih > 0) {
        lv_image_dsc_t *dsc = xmalloc(sizeof(*dsc));
        memset(dsc, 0, sizeof(*dsc));
        dsc->header.magic = LV_IMAGE_HEADER_MAGIC;
        dsc->header.cf = LV_COLOR_FORMAT_RGB888;
        dsc->header.w = (uint32_t)iw;
        dsc->header.h = (uint32_t)ih;
        dsc->header.stride = (uint32_t)(iw * 3);
        dsc->data_size = (uint32_t)(iw * ih * 3);
        dsc->data = buf;
        lv_obj_t *img = lv_image_create(app->ui.shelf_layer);
        lv_obj_remove_style_all(img);
        lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
        lv_image_set_src(img, dsc);
        const int cx = ui_scale_x(L->w) / 2;
        const int cy = (ui_scale_y(image_top) + ui_scale_y(image_bot)) / 2;
        lv_obj_set_pos(img, cx - iw / 2, cy - ih / 2);
        lv_obj_add_event_cb(img, hall_thumb_free, LV_EVENT_DELETE, dsc);
    } else {
        free(buf);
        ui_label_center(app->ui.shelf_layer, "媒体包缺少这张图片", FONT_SM, PAL.text2,
                        0, (image_top + image_bot) / 2 - small / 2, L->w, small);
    }

    const char *labels[3];
    int label_count = 0;
    if (pages > 1) labels[label_count++] = "左右 {L1}/{R1} 翻页";
    labels[label_count++] = "{B} 返回";
    museum_footer_pills(app, labels, label_count);
}

/* Centred footer pills.  Only labels for keys that actually do something on
 * the current page are passed in; callers build the list. */
static void museum_footer_pills(App *app, const char *const *labels, int n)
{
    UiLayout *L = &app->layout;
    const int small = ui_text_height(FONT_XS);
    const int pad = L->pad;
    const int pill_h = small + pad / 4;
    const int pill_y = L->h - pad - pill_h;
    const int pill_gap = pad / 3;
    int widths[8] = {0};
    if (n > 8) n = 8;
    int total = 0;
    for (int i = 0; i < n; ++i) {
        char buf[64];
        ui_button_hint(app, buf, sizeof(buf), labels[i]);
        widths[i] = ui_text_width(buf, strlen(buf), FONT_XS, 0) + pad / 2;
        total += widths[i] + (i ? pill_gap : 0);
    }
    int px = (L->w - total) / 2;
    for (int i = 0; i < n; ++i) {
        lv_obj_t *pill = ui_rect(app->ui.shelf_layer, px, pill_y, widths[i], pill_h,
                                 pill_h / 2, PAL.surface);
        lv_obj_set_style_bg_opa(pill, 150, 0);
        char buf[64];
        ui_button_hint(app, buf, sizeof(buf), labels[i]);
        lv_obj_t *l = ui_label(pill, buf, FONT_XS, PAL.text2, 0, pad / 8,
                               widths[i], small);
        lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        px += widths[i] + pill_gap;
    }
}

void ui_build_museum_shelf(App *app)
{
    if (app->museum_detail) {
        ui_build_museum_detail(app);
        return;
    }
    UiLayout *L = &app->layout;
    int tab = app->museum_shelf_tab;
    if (tab < 0 || tab > 5) tab = 3;
    /* This build supersedes any overlay that was sliding out. */
    app->museum_shelf_out_playing = false;
    /* Every shelf widget goes into a transparent layer over the whole surface,
     * so a tab swap slides the overlay only: the scene, top bar and footer
     * stay put.  ui_build() has already wiped app->ui. */
    {
        lv_obj_t *layer = lv_obj_create(app->ui.root);
        lv_obj_remove_style_all(layer);
        lv_obj_set_pos(layer, 0, 0);
        lv_obj_set_size(layer, ui_scale_x(L->w), ui_scale_y(L->h));
        lv_obj_remove_flag(layer, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        app->ui.shelf_layer = layer;
    }
    int count = backend_museum_game_count(&app->backend);
    int n = app->museum_game;
    if (n < 0) n = 0;
    if (count > 0 && n >= count) n = count - 1;

    const bool series_tab = tab == 0;
    const bool genre_tab = tab == 1;
    const bool publisher_tab = tab == 2;
    /* 收藏 lists the persisted catalog favourites (empty until the user
     * presses X on 全部); 最近 still has no play-history source and uses the
     * empty state.  The accent is the page's only theme switch: the reference
     * gives 收藏 a purple room, 最近 keeps the usual accent. */
    const bool empty_tab = (tab == 4 || tab == 5) && count <= 0;
    const uint32_t tab_accent = tab == 4 ? 0x8A6BFFu : PAL.accent;
    int genre_picks[MUSEUM_GENRE_CASE_SLOTS] = {-1, -1, -1, -1};
    if (genre_tab) museum_genre_picks(app, count, genre_picks);
    /* Set the row mode before uploading covers: the stage derives the case
     * face aspect from the visible count when it builds each slot mesh. */
    backend_museum_set_series_row(&app->backend, series_tab && count > 0,
                                  series_tab ? count : 0);
    /* The 系列 row is a filtered list of the selected series' members.  Resolve
     * the series name here and drive both the case art and the year/title
     * plaques from that member list: the shelf must never index the full
     * catalog (or a stale display filter) or a plaque would describe another
     * game than the case above it. */
    char series_key[128] = "";
    if (series_tab) {
        snprintf(series_key, sizeof(series_key), "%s", app->museum_shelf_series);
        if (!series_key[0] && count > 0) {
            char sel_series[128] = "";
            backend_museum_game_meta(&app->backend, n, NULL, 0, sel_series,
                                     sizeof(sel_series));
            snprintf(series_key, sizeof(series_key), "%s", sel_series);
        }
    }
    museum_shelf_upload_slots(app, n, count);
    if (series_tab) museum_shelf_upload_series(app, series_key, count);
    if (genre_tab) museum_shelf_upload_genre(app, count, genre_picks);
    if (publisher_tab) museum_shelf_upload_publisher(app);

    char title[256] = "";
    char genre[64] = "";
    char publisher[128] = "";
    char series[128] = "";
    int year = 0;
    if (count > 0)
        backend_museum_game_info(&app->backend, n, title, sizeof(title), &year,
                                 genre, sizeof(genre));
    if (count > 0)
        backend_museum_game_meta(&app->backend, n, publisher, sizeof(publisher),
                                 series, sizeof(series));
    MuseumGameDetail gdetail;
    const bool have_detail = count > 0 &&
                             backend_museum_game_detail(&app->backend, n, &gdetail);

    /* Series shelf metadata: facet position and the year span of the games. */
    int series_total = 0, series_index = -1;
    int year_min = 0, year_max = 0;
    const char *series_name = app->museum_shelf_series;
    if (series_tab) {
        series_total = backend_museum_filter_value_count(&app->backend,
                                                         TAIJI_MUM_FILTER_SERIES);
        char value[96] = "";
        for (int i = 0; i < series_total; ++i) {
            if (!backend_museum_filter_value_at(&app->backend, TAIJI_MUM_FILTER_SERIES,
                                                i, value, sizeof(value), NULL))
                continue;
            if (strcmp(value, series_name) == 0) {
                series_index = i;
                break;
            }
        }
        for (int i = 0; i < count; ++i) {
            int y = 0;
            if (!backend_museum_game_info(&app->backend, i, NULL, 0, &y, NULL, 0))
                continue;
            if (y <= 0) continue;
            if (!year_min || y < year_min) year_min = y;
            if (y > year_max) year_max = y;
        }
        if (!series_name[0]) series_name = series;
    }

    /* English locale prefers the catalog's Latin series name and shows the
     * one-line summary from series.summary_* when the database has one. */
    char series_local[160] = "";
    char series_summary[320] = "";
    if (series_tab) {
        backend_museum_series_meta(&app->backend, series_key,
                                   app->config.language == 1 ? 1 : 0,
                                   series_local, sizeof(series_local),
                                   series_summary, sizeof(series_summary));
        if (series_local[0]) series_name = series_local;
    }

    /* Genre hall metadata: facet position and the year span of the genre. */
    int genre_total = 0, genre_index = -1;
    const char *genre_name = app->museum_shelf_genre;
    if (genre_tab) {
        if (!genre_name[0]) genre_name = genre;
        genre_total = backend_museum_filter_value_count(&app->backend,
                                                        TAIJI_MUM_FILTER_GENRE);
        char value[96] = "";
        int rank = 0;
        for (int i = 0; i < genre_total; ++i) {
            if (!backend_museum_filter_value_at(&app->backend, TAIJI_MUM_FILTER_GENRE,
                                                i, value, sizeof(value), NULL))
                continue;
            if (museum_genre_before(value, genre_name)) rank++;
        }
        genre_index = rank;
        for (int i = 0; i < count; ++i) {
            int y = 0;
            if (!backend_museum_game_info(&app->backend, i, NULL, 0, &y, NULL, 0))
                continue;
            if (y <= 0) continue;
            if (!year_min || y < year_min) year_min = y;
            if (y > year_max) year_max = y;
        }
    }

    /* Publisher hall metadata: facet position and the year span. */
    int publisher_total = 0, publisher_index = -1;
    const char *publisher_name = app->museum_shelf_publisher;
    if (publisher_tab) {
        if (!publisher_name[0]) publisher_name = publisher;
        publisher_total = backend_museum_filter_value_count(&app->backend,
                                                            TAIJI_MUM_FILTER_PUBLISHER);
        char value[96] = "";
        for (int i = 0; i < publisher_total; ++i) {
            if (!backend_museum_filter_value_at(&app->backend,
                                                TAIJI_MUM_FILTER_PUBLISHER, i, value,
                                                sizeof(value), NULL))
                continue;
            if (strcmp(value, publisher_name) == 0) {
                publisher_index = i;
                break;
            }
        }
        for (int i = 0; i < count; ++i) {
            int y = 0;
            if (!backend_museum_game_info(&app->backend, i, NULL, 0, &y, NULL, 0))
                continue;
            if (y <= 0) continue;
            if (!year_min || y < year_min) year_min = y;
            if (y > year_max) year_max = y;
        }
    }

    char title_print[288];
    char series_print[160];
    char genre_print[160];
    char publisher_print[160];
    char publisher_latin[160] = "";
    char title_latin[288] = "";
    museum_display_dot(title, title_print, sizeof(title_print));
    if (!series_tab && !genre_tab && !publisher_tab && count > 0) {
        /* 全部 / 最近: the reference marquee is the Latin/original title in
         * caps, falling back to the Chinese title when the catalog has none. */
        backend_museum_game_title_latin(&app->backend, n, title_latin,
                                        sizeof(title_latin));
        for (char *p = title_latin; *p; ++p)
            if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 'a' + 'A');
    }
    /* Each hall prints its own facet; 全部 prints the selected game's
     * metadata.  The remembered series/genre/publisher values survive tab
     * switches, so they are only allowed to speak on their own tab. */
    if (series_tab) museum_display_dot(series_name, series_print, sizeof(series_print));
    else museum_display_dot(series, series_print, sizeof(series_print));
    if (genre_tab) museum_display_dot(genre_name, genre_print, sizeof(genre_print));
    else museum_display_dot(genre, genre_print, sizeof(genre_print));
    if (publisher_tab) museum_display_dot(publisher_name, publisher_print, sizeof(publisher_print));
    else museum_display_dot(publisher, publisher_print, sizeof(publisher_print));
    if (publisher_tab) {
        /* The reference watermark is the publisher's Latin/original name in
         * caps; fall back to the Chinese name when the catalog has none. */
        backend_museum_publisher_latin(&app->backend, publisher_name, publisher_latin,
                                       sizeof(publisher_latin));
        for (char *p = publisher_latin; *p; ++p)
            if (*p >= 'a' && *p <= 'z') *p = (char)(*p - 'a' + 'A');
    }
    const char *title_disp = title_print;
    const char *series_disp = series_print;
    const char *genre_disp = genre_print;
    const char *publisher_disp = publisher_print;

    /* Everything below derives from the live UiLayout.  Coordinates are
     * virtual layout units (the ui_label/ui_rect helpers scale them to the
     * physical surface), so the shelf follows the same top-bar slot, safe
     * margins and footer slot as every other Taiji page on 16:9, 3:2, 4:3 and
     * other screens.  The 960x600 reference only guides proportions. */
    const int pad = L->pad;
    const int small = ui_text_height(FONT_XS);
    const int mid = ui_text_height(FONT_SM);
    const int big = ui_text_height(FONT_XXL);
    const int hero_h = ui_text_height(FONT_HERO);
    const int row_cy = L->top_y + L->top_h / 2;

    /* The reference has no Taiji top bar; draw the clock in its place. */
    {
        char clock[32];
        time_t now = time(NULL);
        struct tm tm;
        localtime_r(&now, &tm);
        strftime(clock, sizeof(clock), "%H:%M", &tm);
        int ch = ui_text_height(FONT_MD);
        int cw = ui_text_width(clock, strlen(clock), FONT_MD, 0);
        ui_label(app->ui.shelf_layer, clock, FONT_MD, PAL.text, L->w - pad - cw,
                 row_cy - ch / 2, cw, ch);
    }

    /* Watermark first: the tabs and models must sit on top of it. */
    static const char *const shelf_tabs[6] = {"系列", "类型", "厂商", "全部", "收藏", "最近"};
    const char *mark = title_latin[0] ? title_latin : title_disp;
    if (!mark[0]) mark = kPlatformNames[
        app->museum_platform >= 0 && app->museum_platform < 4 ? app->museum_platform : 0];
    if (series_tab && series_disp[0]) mark = series_disp;
    if (genre_tab && genre_disp[0]) mark = genre_disp;
    if (publisher_tab) mark = publisher_latin[0] ? publisher_latin : publisher_disp;
    if (empty_tab) mark = shelf_tabs[tab];
    {
        /* Every hall floats its name behind the exhibit as a giant centred
         * watermark.  Fit it to a fraction of the live surface instead of a
         * fixed canvas; 全部/最近 use the selected game's Latin title. */
        int target_h, target_w, scale_cap, wm_cy, opa;
        uint32_t color;
        if (empty_tab) {
            target_h = L->h * 22 / 100;
            target_w = L->w * 26 / 100;
            scale_cap = 640;
            wm_cy = L->h * 16 / 100;
            opa = 62;
            color = tab_accent;
        } else if (genre_tab) {
            target_h = L->h * 18 / 100;
            target_w = L->w * 72 / 100;
            scale_cap = 512;
            wm_cy = (int)(MUSEUM_GENRE_WATERMARK_CY_FRAC * (float)L->h);
            opa = 96;
            color = 0x4ADB7C;
        } else if (publisher_tab) {
            target_h = L->h * 9 / 100;
            target_w = L->w * 48 / 100;
            scale_cap = 512;
            wm_cy = (int)(MUSEUM_PUBLISHER_WATERMARK_CY_FRAC * (float)L->h);
            opa = 88;
            color = 0x4ADB7C;
        } else if (series_tab) {
            target_h = L->h * 11 / 100;
            target_w = L->w * 84 / 100;
            scale_cap = 512;
            wm_cy = L->h * 20 / 100;
            opa = 78;
            color = 0x4ADB7C;
        } else {
            target_h = L->h * 12 / 100;
            target_w = L->w * 88 / 100;
            scale_cap = 512;
            wm_cy = L->h * 20 / 100;
            opa = 26;
            color = PAL.text;
        }
        int text_w = ui_text_width(mark, strlen(mark), FONT_HERO, 0);
        int scale = scale_cap;
        if (hero_h > 0) {
            int sh = 256 * target_h / hero_h;
            if (sh < scale) scale = sh;
        }
        if (text_w > 0) {
            int sw = 256 * target_w / text_w;
            if (sw < scale) scale = sw;
        }
        if (scale < 200) scale = 200;
        if (scale > scale_cap) scale = scale_cap;
        int wm_y = wm_cy - hero_h / 2;
        lv_obj_t *wm = ui_label(app->ui.shelf_layer, mark, FONT_HERO, color, 0,
                                wm_y, L->w, hero_h);
        lv_obj_set_style_text_align(wm, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_opa(wm, opa, 0);
        lv_obj_set_style_text_letter_space(wm, ui_scale_x(3), 0);
        lv_obj_set_style_transform_pivot_x(wm, ui_scale_x(L->w) / 2, 0);
        lv_obj_set_style_transform_pivot_y(wm, ui_scale_y(hero_h) / 2, 0);
        lv_obj_set_style_transform_scale_x(wm, scale, 0);
        lv_obj_set_style_transform_scale_y(wm, scale, 0);
        lv_label_set_long_mode(wm, LV_LABEL_LONG_CLIP);
    }

    /* Top tabs: start after the LB badge and spread across the left half of
     * the surface, with RB following the last label. */
    lv_font_t *tf = FONT_MD;
    int tf_h = ui_text_height(tf);
    int badge_h = small + pad / 4;
    int lb_w = ui_text_width("LB", 2, FONT_XS, 0) + pad / 3;
    int lb_x = pad;
    int lb_y = row_cy - badge_h / 2;
    {
        lv_obj_t *lb = ui_rect(app->ui.shelf_layer, lb_x, lb_y, lb_w, badge_h,
                               badge_h / 3, PAL.surface);
        lv_obj_set_style_bg_opa(lb, 150, 0);
        lv_obj_t *lbl = ui_label(lb, "LB", FONT_XS, PAL.text2, 0, (badge_h - small) / 2,
                                 lb_w, small);
        lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
    }

    int tab_widths[6];
    int tab_sum = 0;
    for (int i = 0; i < 6; ++i) {
        tab_widths[i] = ui_text_width(shelf_tabs[i], strlen(shelf_tabs[i]), tf, 0);
        tab_sum += tab_widths[i];
    }
    int tab_x = lb_x + lb_w + pad / 2;
    int tab_end = L->w * 46 / 100;
    int tab_gap = (tab_end - tab_x - tab_sum) / 5;
    if (tab_gap < pad / 3) tab_gap = pad / 3;
    if (tab_gap > pad * 2) tab_gap = pad * 2;
    for (int i = 0; i < 6; ++i) {
        bool active = i == tab;
        int tw = tab_widths[i];
        lv_obj_t *l = ui_label(app->ui.shelf_layer, shelf_tabs[i], tf,
                               active ? PAL.text : PAL.text3, tab_x,
                               row_cy - tf_h / 2, tw + pad / 6, tf_h);
        lv_obj_add_flag(l, LV_OBJ_FLAG_CLICKABLE);
        MuseumClickCtx *ctx = xmalloc(sizeof(*ctx));
        ctx->app = app;
        ctx->index = i;
        lv_obj_add_event_cb(l, museum_shelf_tab_clicked, LV_EVENT_CLICKED, ctx);
        lv_obj_add_event_cb(l, museum_card_free, LV_EVENT_DELETE, ctx);
        if (active) {
            int uh = L->h / 400;
            if (uh < 1) uh = 1;
            lv_obj_t *u = ui_rect(app->ui.shelf_layer, tab_x,
                                  row_cy + tf_h / 2 + pad / 8, tw, uh, uh,
                                  PAL.is_light ? PAL.accent : 0xFFFFFF);
            lv_obj_set_style_bg_opa(u, 230, 0);
        }
        tab_x += tw + tab_gap;
    }
    {
        int rb_w = ui_text_width("RB", 2, FONT_XS, 0) + pad / 3;
        int rb_x = tab_x + pad / 4;
        lv_obj_t *rb = ui_rect(app->ui.shelf_layer, rb_x, lb_y, rb_w, badge_h,
                               badge_h / 3, PAL.surface);
        lv_obj_set_style_bg_opa(rb, 150, 0);
        lv_obj_t *rbl = ui_label(rb, "RB", FONT_XS, PAL.text2, 0,
                                 (badge_h - small) / 2, rb_w, small);
        lv_obj_set_style_text_align(rbl, LV_TEXT_ALIGN_CENTER, 0);
    }

    /* 收藏 / 最近 empty state: one dashed card in the middle of the open
     * floor, its title and subtitle under it, and only the platform + tab
     * caption bottom-left.  The 3D room, dust and floor ring stay visible
     * underneath and take the tab accent (purple for 收藏). */
    if (empty_tab) {
        const bool fav = tab == 4;
        const uint32_t accent = tab_accent;
        const uint32_t faint_accent = color_blend(accent, 0xFFFFFF, 120);
        const uint32_t frame_color = 0xA38B5D; /* warm dashes, as in fav_1 */

        const int frame_w = L->w * 24 / 100;
        const int frame_h = frame_w * 60 / 100;
        const int frame_x = (L->w - frame_w) / 2;
        const int frame_cy = (int)(L->h * 0.438f);
        const int frame_y = frame_cy - frame_h / 2;
        const int frame_r = ui_clamp(L->h / 58, 8, 30);
        const int dash = ui_clamp(L->h / 64, 6, 24);
        const int dash_gap = ui_clamp(L->h / 112, 4, 16);
        const int line_w = ui_clamp(L->h / 260, 1, 5);
        museum_dash_frame(app->ui.shelf_layer, frame_x, frame_y, frame_w, frame_h,
                          frame_r, frame_color, 232, dash, dash_gap, line_w);

        const int inner_w = frame_w * 70 / 100;
        const int inner_h = frame_h * 41 / 100;
        const int inner_x = (L->w - inner_w) / 2;
        const int inner_y = frame_y + (frame_h - inner_h) / 2;
        museum_dash_frame(app->ui.shelf_layer, inner_x, inner_y, inner_w, inner_h,
                          frame_r * 2 / 3, frame_color, 208, dash * 3 / 4,
                          dash_gap, line_w);

        /* Small accent chip + 空, centred in the inner frame. */
        const int glyph_h = ui_text_height(FONT_XL);
        const int glyph_w = ui_text_width("空", strlen("空"), FONT_XL, 0);
        const int chip = ui_clamp(L->h / 72, 6, 20);
        const int chip_gap = ui_clamp(L->h / 140, 4, 12);
        const int group_w = chip + chip_gap + glyph_w;
        const int group_x = (L->w - group_w) / 2;
        const int group_y = inner_y + (inner_h - glyph_h) / 2;
        ui_rect(app->ui.shelf_layer, group_x, group_y + (glyph_h - chip) / 2, chip, chip,
                chip / 4, accent);
        lv_obj_t *kong = ui_label(app->ui.shelf_layer, "空", FONT_XL, faint_accent,
                                  group_x + chip + chip_gap, group_y,
                                  glyph_w + pad / 4, glyph_h);
        lv_obj_set_style_text_align(kong, LV_TEXT_ALIGN_CENTER, 0);

        const int title_cy = (int)(L->h * 0.617f);
        lv_obj_t *title = ui_label_center(app->ui.shelf_layer,
                                          fav ? "还没有收藏的卡带"
                                              : "还没有最近游玩的卡带",
                                          FONT_XXL, PAL.text, 0,
                                          title_cy - big / 2, L->w, big);
        lv_label_set_long_mode(title, LV_LABEL_LONG_CLIP);

        const int sub_cy = (int)(L->h * 0.665f);
        char sub[160];
        ui_button_hint(app, sub, sizeof(sub),
                       fav ? "在卡带上按 {X} 收藏，它会出现在这里"
                           : "玩过的游戏会出现在这里");
        lv_obj_t *subtitle = ui_label_center(app->ui.shelf_layer, sub, FONT_SM,
                                             color_blend(PAL.text2, 0xFFFFFF, 70),
                                             0, sub_cy - mid / 2,
                                             L->w, mid);
        lv_label_set_long_mode(subtitle, LV_LABEL_LONG_CLIP);

        /* Bottom-left caption: platform + tab only, no count. */
        const char *plat_name = kPlatformNames[
            app->museum_platform >= 0 && app->museum_platform < 4
                ? app->museum_platform : 0];
        char caption[160];
        snprintf(caption, sizeof(caption), "%s  •  %s", plat_name, shelf_tabs[tab]);
        const int caption_cy = (int)(L->h * 0.755f);
        lv_obj_t *cap = ui_label(app->ui.shelf_layer, caption, FONT_XS, PAL.text3, pad,
                                 caption_cy - small / 2, L->w - pad * 2, small);
        lv_label_set_long_mode(cap, LV_LABEL_LONG_DOT);

        museum_hints_right_at(app, "{START} 菜单    {B} 返回",
                              L->footer_y);
    }

    /* Bottom-left caption: the shelf page's own title block, painted over the
     * dark floor under the exhibit.  全部 prints the selected game (platform •
     * publisher  N/M, the title in the hero face, year • genre • publisher);
     * the three facet halls print the hall instead (platform • 系列/类型/厂商展馆
     * N/M, the facet name, N 款卡带 • year-year).  收藏 / 最近 keep the metadata
     * line they draw in their empty state above. */
    if (!empty_tab) {
        const char *plat_name = kPlatformNames[
            app->museum_platform >= 0 && app->museum_platform < 4
                ? app->museum_platform : 0];
        char head[256] = "";
        char main_disp[288] = "";
        char meta[256] = "";
        int main_h = ui_text_height(FONT_XXL);

        if (series_tab || genre_tab || publisher_tab) {
            const char *hall = series_tab ? "系列展馆" : genre_tab ? "类型展馆" : "厂商展馆";
            const int total = publisher_tab ? publisher_total
                                            : genre_tab ? genre_total : series_total;
            const int index = series_tab ? series_index
                                         : genre_tab ? genre_index : publisher_index;
            const char *name = series_tab ? series_disp
                                          : genre_tab ? genre_disp : publisher_disp;
            if (index >= 0 && total > 0)
                snprintf(head, sizeof(head), "%s • %s %d/%d", plat_name, hall,
                         index + 1, total);
            else
                snprintf(head, sizeof(head), "%s • %s", plat_name, hall);
            snprintf(main_disp, sizeof(main_disp), "%s", name[0] ? name : "—");
            main_h = ui_text_height(FONT_XXL);
            if (year_min > 0 && year_max > 0)
                snprintf(meta, sizeof(meta), "%d 款卡带 • %d-%d", count, year_min,
                         year_max);
            else
                snprintf(meta, sizeof(meta), "%d 款卡带", count);
        } else {
            char index[48] = "";
            if (count > 0)
                snprintf(index, sizeof(index), "%d/%d", n + 1, count);
            if (index[0])
                snprintf(head, sizeof(head), "%s • %s %s", plat_name,
                         tab == 3 ? "全部" : shelf_tabs[tab], index);
            else
                snprintf(head, sizeof(head), "%s • %s", plat_name,
                         tab == 3 ? "全部" : shelf_tabs[tab]);
            /* Version mark: long form only when there is something to cycle.
             * A single-version cart is the norm and must not show noise. */
            if (have_detail && gdetail.version_count >= 2) {
                size_t used = strlen(head);
                snprintf(head + used, sizeof(head) - used, " • 版本 %d/%d",
                         gdetail.version_index + 1, gdetail.version_count);
                if (gdetail.version_label[0]) {
                    used = strlen(head);
                    snprintf(head + used, sizeof(head) - used, " • %s",
                             gdetail.version_label);
                }
            }
            snprintf(main_disp, sizeof(main_disp), "%s", title_disp[0] ? title_disp : "—");
            if (year > 0 && genre_disp[0] && publisher_disp[0])
                snprintf(meta, sizeof(meta), "%d • %s • %s", year, genre_disp,
                         publisher_disp);
            else if (year > 0 && genre_disp[0])
                snprintf(meta, sizeof(meta), "%d • %s", year, genre_disp);
            else if (year > 0)
                snprintf(meta, sizeof(meta), "%d", year);
            else
                snprintf(meta, sizeof(meta), "%s%s%s", genre_disp,
                         genre_disp[0] && publisher_disp[0] ? " • " : "",
                         publisher_disp);
        }

        /* Fractions of the live surface, measured from the accepted 1080p
         * captures (tab0/tab3/pub_v3_nt share the same block): 79.0% / 83.7% /
         * 89.1% for the head, title and metadata baselines. */
        const int cap_x = pad;
        const int cap_w = L->w * 60 / 100;
        const int head_cy = (int)(L->h * 0.790f);
        const int main_cy = (int)(L->h * 0.837f);
        const int meta_cy = (int)(L->h * 0.891f);

        lv_obj_t *hl = ui_label(app->ui.shelf_layer, head, FONT_XS, PAL.text3, cap_x,
                                head_cy - small / 2, cap_w, small);
        lv_label_set_long_mode(hl, LV_LABEL_LONG_DOT);
        lv_obj_t *ml = ui_label(app->ui.shelf_layer, main_disp, FONT_XXL, PAL.text, cap_x,
                                main_cy - main_h / 2, cap_w, main_h);
        lv_label_set_long_mode(ml, LV_LABEL_LONG_DOT);
        lv_obj_t *sl = ui_label(app->ui.shelf_layer, meta, FONT_XS, PAL.text2, cap_x,
                                meta_cy - small / 2, cap_w, small);
        lv_label_set_long_mode(sl, LV_LABEL_LONG_DOT);
        if (series_tab && series_summary[0]) {
            char summary_print[320];
            museum_display_dot(series_summary, summary_print, sizeof(summary_print));
            lv_obj_t *sum = ui_label(app->ui.shelf_layer, summary_print, FONT_XS,
                                     PAL.text3, cap_x, meta_cy + small * 3 / 2,
                                     cap_w, small);
            lv_label_set_long_mode(sum, LV_LABEL_LONG_DOT);
        }
    }

    /* Series row plaques: a title strip at each case's foot and a gold year
     * plaque on the stand's face, pinned to the same x fractions the 3D stage
     * used to place the cases. */
    if (series_tab && count > 0) {
        const int visible = museum_series_visible(count);
        const float aspect = L->h > 0 ? (float)L->w / (float)L->h : 1.6f;
        const int row_bottom = (int)(MUSEUM_SERIES_ROW_BOTTOM_FRAC * (float)L->h);
        const int box_w = (int)(museum_series_width_frac(visible, aspect) * (float)L->w);
        const int band_h = small + pad / 7;
        const int year_h = small + pad / 10;
        const int rail_plaque_y = row_bottom + L->h * 45 / 1000;
        const int yr_w_min = pad * 3 / 2;
        for (int i = 0; i < visible; ++i) {
            char gtitle[256] = "";
            char ybuf[16] = "—";
            int gy = 0;
            /* Read the same series member as the case art above (slot i of the
             * filtered series list), never a full-catalog index.  Fall back to
             * the display entry only if the series name is unavailable. */
            bool got_info = series_key[0] &&
                            backend_museum_series_info(&app->backend, series_key, i,
                                                       gtitle, sizeof(gtitle), &gy,
                                                       NULL, 0);
            if (!got_info)
                backend_museum_game_info(&app->backend, i, gtitle, sizeof(gtitle), &gy,
                                         NULL, 0);
            if (gy > 0) snprintf(ybuf, sizeof(ybuf), "%d", gy);
            const int cx = (int)(museum_series_center_frac(visible, i, aspect) *
                                 (float)L->w);
            const int tw = (int)((float)box_w * 0.94f);
            int band_r = L->h / 400;
            if (band_r < 1) band_r = 1;
            lv_obj_t *band = ui_rect(app->ui.shelf_layer, cx - tw / 2,
                                     row_bottom - band_h, tw, band_h, band_r, 0x0A0D0B);
            lv_obj_set_style_bg_opa(band, 215, 0);
            char gtitle_print[288];
            museum_display_dot(gtitle, gtitle_print, sizeof(gtitle_print));
            lv_obj_t *tl = ui_label(band, gtitle_print[0] ? gtitle_print : "—",
                                    FONT_XS, 0xF1F5EC, pad / 18, pad / 24,
                                    tw - pad / 9, small);
            lv_obj_set_style_text_align(tl, LV_TEXT_ALIGN_CENTER, 0);
            lv_label_set_long_mode(tl, LV_LABEL_LONG_DOT);

            int pw = (int)((float)box_w * 0.34f);
            int need = ui_text_width(ybuf, strlen(ybuf), FONT_XS, 0) + pad / 2;
            if (pw < need) pw = need;
            if (pw < yr_w_min) pw = yr_w_min;
            if (pw > (int)((float)box_w * 0.72f)) pw = (int)((float)box_w * 0.72f);
            int plate_r = L->h / 320;
            if (plate_r < 1) plate_r = 1;
            lv_obj_t *plate = ui_rect(app->ui.shelf_layer, cx - pw / 2,
                                      rail_plaque_y, pw, year_h, plate_r,
                                      0xD3AE63);
            lv_obj_t *yl = ui_label(plate, ybuf, FONT_XS, 0x241C0B, 0, pad / 30,
                                    pw, small);
            lv_obj_set_style_text_align(yl, LV_TEXT_ALIGN_CENTER, 0);
        }
        const int extra = museum_series_extra(count);
        if (extra > 0) {
            char more[24];
            snprintf(more, sizeof(more), "+%d", extra);
            const int cx = (int)(museum_series_center_frac(visible, visible - 1,
                                                           aspect) * (float)L->w) +
                           (int)((float)box_w * 0.62f);
            int mx = cx;
            if (mx > L->w - pad * 2) mx = L->w - pad * 2;
            lv_obj_t *ml = ui_label(app->ui.shelf_layer, more, FONT_XS, PAL.text3, mx,
                                    row_bottom - band_h, pad * 2, small);
            lv_obj_set_style_text_align(ml, LV_TEXT_ALIGN_LEFT, 0);
        }
    }

    /* Genre hall plaques: a title strip under each flanking case and the
     * gold name / count plate on the dais front.  Both use the shared
     * fractions from museum_genre_layout.h, the same ones the 3D stage
     * projects its props with. */
    if (genre_tab && count > 0) {
        const float aspect = L->h > 0 ? (float)L->w / (float)L->h : 1.6f;
        const int band_h = small + pad / 7;
        const int band_r = L->h / 400 > 0 ? L->h / 400 : 1;
        for (int i = 0; i < MUSEUM_GENRE_CASE_SLOTS; ++i) {
            if (genre_picks[i] < 0) continue;
            char gtitle[256] = "";
            backend_museum_game_info(&app->backend, genre_picks[i], gtitle,
                                     sizeof(gtitle), NULL, NULL, 0);
            char gtitle_print[288];
            museum_display_dot(gtitle, gtitle_print, sizeof(gtitle_print));
            const int cx = (int)(museum_genre_case_x_frac(i, aspect) * (float)L->w);
            const int bw = (int)(museum_genre_case_w_frac(i, aspect) * (float)L->w);
            const int by = (int)(museum_genre_case_bottom_frac(i) * (float)L->h) -
                           band_h;
            lv_obj_t *band = ui_rect(app->ui.shelf_layer, cx - bw / 2, by, bw, band_h,
                                     band_r, 0x0A0D0B);
            lv_obj_set_style_bg_opa(band, 214, 0);
            lv_obj_t *tl = ui_label(band, gtitle_print[0] ? gtitle_print : "—",
                                    FONT_XS, 0xF1F5EC, pad / 18, pad / 24,
                                    bw - pad / 9, small);
            lv_obj_set_style_text_align(tl, LV_TEXT_ALIGN_CENTER, 0);
            lv_label_set_long_mode(tl, LV_LABEL_LONG_DOT);
        }

        /* Dais nameplate: `动作 +74`, on the drum front like the reference. */
        const int pw = (int)(MUSEUM_GENRE_PLAQUE_W_FRAC * (float)L->w);
        const int ph = (int)(MUSEUM_GENRE_PLAQUE_H_FRAC * (float)L->h);
        const int px = (L->w - pw) / 2;
        const int py = (int)(MUSEUM_GENRE_PLAQUE_CY_FRAC * (float)L->h) - ph / 2;
        lv_obj_t *plate = ui_rect(app->ui.shelf_layer, px, py, pw, ph, ph / 5, 0xAE9469);
        lv_obj_set_style_bg_opa(plate, 232, 0);
        lv_obj_set_style_border_width(plate, 1, 0);
        lv_obj_set_style_border_color(plate, lv_color_hex(0xCDB98F), 0);
        char plaque[192];
        int visible = 0;
        for (int i = 0; i < MUSEUM_GENRE_CASE_SLOTS; ++i)
            if (museum_genre_case_used(i, count)) visible++;
        int extra = count - visible;
        if (extra < 0) extra = 0;
        snprintf(plaque, sizeof(plaque), "%s +%d",
                 genre_disp[0] ? genre_disp : "—", extra);
        lv_obj_t *pl = ui_label(plate, plaque, FONT_SM, 0x120C05, 0, 0, pw, ph);
        lv_obj_set_style_text_align(pl, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_letter_space(pl, ui_scale_x(1), 0);
        lv_obj_set_style_pad_top(pl, (ph - mid) / 2 > 0 ? (ph - mid) / 2 : 0, 0);
    }

    /* Publisher hall nameplate: name on the left, `+N` on the right, on a
     * small muted tan plate centred under the rack. */
    if (publisher_tab && count > 0) {
        const int pw = (int)(MUSEUM_PUBLISHER_PLAQUE_W_FRAC * (float)L->w);
        const int ph = (int)(MUSEUM_PUBLISHER_PLAQUE_H_FRAC * (float)L->h);
        const int px = (L->w - pw) / 2;
        const int py = (int)(MUSEUM_PUBLISHER_PLAQUE_CY_FRAC * (float)L->h) - ph / 2;
        lv_obj_t *plate = ui_rect(app->ui.shelf_layer, px, py, pw, ph, ph / 4, 0x8F7A55);
        lv_obj_set_style_bg_opa(plate, 220, 0);
        lv_obj_set_style_border_width(plate, 1, 0);
        lv_obj_set_style_border_color(plate, lv_color_hex(0xA99672), 0);
        int extra = count - MUSEUM_PUBLISHER_CELLS;
        if (extra < 0) extra = 0;
        char plus[32] = "";
        if (extra > 0) snprintf(plus, sizeof(plus), "+%d", extra);
        const int tpad = pad / 4;
        int plus_w = plus[0] ? ui_text_width(plus, strlen(plus), FONT_XS, 0) + pad / 6 : 0;
        int name_w = pw - tpad * 2 - plus_w;
        if (name_w < small) name_w = small;
        lv_obj_t *nl = ui_label(plate,
                                publisher_disp[0] ? publisher_disp : "—",
                                FONT_SM, 0x120C05, tpad,
                                (ph - mid) / 2 > 0 ? (ph - mid) / 2 : 0,
                                name_w, mid);
        lv_obj_set_style_text_align(nl, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_set_style_text_letter_space(nl, ui_scale_x(1), 0);
        lv_label_set_long_mode(nl, LV_LABEL_LONG_DOT);
        if (plus[0]) {
            lv_obj_t *pl = ui_label(plate, plus, FONT_XS, 0x120C05,
                                    pw - tpad - plus_w,
                                    (ph - small) / 2 > 0 ? (ph - small) / 2 : 0,
                                    plus_w, small);
            lv_obj_set_style_text_align(pl, LV_TEXT_ALIGN_RIGHT, 0);
        }
    }

    /* Footer legend: centred pills sitting on the bottom safe margin.  The
     * 收藏 / 最近 empty halls use the reference's right-aligned hint row
     * instead, drawn together with the empty card above.  Every pill here is
     * a key that works on this page: the classic hall moved into the Start
     * menu, so R2 is free for version cycling. */
    if (!empty_tab) {
        const char *labels[5];
        int label_count = 0;
        if (series_tab) {
            labels[label_count++] = "{A} 选择系列";
            labels[label_count++] = "{START} 菜单";
            labels[label_count++] = "{B} 返回";
        } else if (genre_tab) {
            labels[label_count++] = "{A} 选择类型";
            labels[label_count++] = "{START} 菜单";
            labels[label_count++] = "{B} 返回";
        } else if (publisher_tab) {
            labels[label_count++] = "{A} 选择厂商";
            labels[label_count++] = "{START} 菜单";
            labels[label_count++] = "{B} 返回";
        } else {
            labels[label_count++] = "{A} 详情";
            if (tab == 3) labels[label_count++] = "{X} 收藏";
            else if (tab == 4) labels[label_count++] = "{X} 取消收藏";
            if (have_detail && gdetail.version_count >= 2)
                labels[label_count++] = "{L2}/{R2} 换版本";
            labels[label_count++] = "{START} 菜单";
            labels[label_count++] = "{B} 返回";
        }
        museum_footer_pills(app, labels, label_count);
    }
}

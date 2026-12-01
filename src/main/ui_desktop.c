// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Game desktop home: left sidebar + search header + cover grid + action bar.
 * This replaces the old collection-card home (and the 3D museum entry).
 */
#include "app.h"
#include "theme.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct {
    App *app;
    int index;
} DeskClickCtx;

typedef struct {
    App *app;
    int index;
    int kind; /* 0 = sidebar, 1 = card, 2 = platform chip, 3 = launch */
} DeskSideCtx;

enum { DESK_ITEM_LIB = 0, DESK_ITEM_FAV, DESK_ITEM_SHOT, DESK_ITEM_STORE,
       DESK_ITEM_FILES, DESK_ITEM_SETTINGS, DESK_ITEM_COUNT };

static const char *desk_item_label(int i)
{
    switch (i) {
        case DESK_ITEM_LIB: return "游戏库";
        case DESK_ITEM_FAV: return "收藏";
        case DESK_ITEM_SHOT: return "截图";
        case DESK_ITEM_STORE: return "应用商店";
        case DESK_ITEM_FILES: return "文件管理";
        case DESK_ITEM_SETTINGS: return "设置";
        default: return "";
    }
}

static GameList desk_current_list(App *app);
static void desk_play_clicked(lv_event_t *e);

static void desk_widget_free(lv_event_t *e)
{
    free(lv_event_get_user_data(e));
}

/* Translucent "frosted glass" panel: the light theme relies on this look. */
static lv_obj_t *desk_glass(lv_obj_t *parent, int x, int y, int w, int h,
                            int radius, int opa)
{
    lv_obj_t *p = ui_rect(parent, x, y, w, h, radius, PAL.surface);
    lv_obj_set_style_bg_opa(p, (lv_opa_t)opa, 0);
    lv_obj_set_style_border_width(p, 1, 0);
    lv_obj_set_style_border_color(p, lv_color_hex(PAL.border), 0);
    lv_obj_set_style_border_opa(p, 170, 0);
    return p;
}

static void desk_open_item(App *app, int item)
{
    switch (item) {
        case DESK_ITEM_LIB:
            if (app->screen != SCREEN_HOME) app_goto_screen(app, SCREEN_HOME);
            break;
        case DESK_ITEM_FAV:
            app_goto_screen(app, SCREEN_FAVORITES);
            break;
        case DESK_ITEM_SHOT:
            ui_toast(app, "截图功能尚未启用");
            break;
        case DESK_ITEM_STORE:
            app_launch_store(app);
            break;
        case DESK_ITEM_FILES:
            app_goto_screen(app, SCREEN_FILES);
            break;
        case DESK_ITEM_SETTINGS:
            app_goto_screen(app, SCREEN_SETTINGS);
            break;
        default:
            break;
    }
}

static void desk_side_clicked(lv_event_t *e)
{
    DeskSideCtx *ctx = lv_event_get_user_data(e);
    if (!ctx) return;
    App *app = ctx->app;
    app->desk_side = ctx->index;
    app->desk_on_side = true;
    audio_play(SND_NAV);
    if (ctx->kind == 0) {
        if (app->screen != SCREEN_HOME) {
            app_goto_screen(app, SCREEN_HOME);
            app->desk_side = ctx->index;
            app->desk_on_side = true;
            return;
        }
        app_rebuild(app);
        return;
    }
    desk_open_item(app, ctx->index);
}

static void desk_chip_clicked(lv_event_t *e)
{
    DeskClickCtx *ctx = lv_event_get_user_data(e);
    if (!ctx) return;
    App *app = ctx->app;
    if (app->desk_platform != ctx->index) {
        app->desk_platform = ctx->index;
        app->home_focus = 0;
        audio_play(SND_NAV);
        app_rebuild(app);
    }
}

static void desk_card_clicked(lv_event_t *e)
{
    DeskClickCtx *ctx = lv_event_get_user_data(e);
    if (!ctx) return;
    App *app = ctx->app;
    if (app->home_focus != ctx->index) {
        app->home_focus = ctx->index;
        audio_play(SND_NAV);
        app_rebuild(app);
        return;
    }
    GameList list = desk_current_list(app);
    if (ctx->index >= 0 && ctx->index < list.count)
        app_launch_game(app, list.items[ctx->index]);
    game_list_free(&list);
}

static GameList desk_current_list(App *app)
{
    const char *pid = NULL;
    if (app->desk_platform > 0 &&
        app->desk_platform <= app->library.platform_count)
        pid = app->library.platforms[app->desk_platform - 1].id;
    return library_query(&app->library, pid, SORT_NAME, FILTER_ALL, NULL);
}

static void desk_side_apply(lv_obj_t *btn, bool active)
{
    lv_obj_set_style_bg_opa(btn, active ? 235 : 150, 0);
    lv_obj_set_style_border_width(btn, active ? 2 : 1, 0);
    lv_obj_set_style_border_color(btn,
        lv_color_hex(active ? PAL.border_focus : PAL.border), 0);
    lv_obj_set_style_border_opa(btn, active ? 255 : 160, 0);
    lv_obj_set_style_shadow_width(btn, active ? 26 : 0, 0);
    lv_obj_set_style_shadow_opa(btn, active ? 90 : 0, 0);
    lv_obj_set_style_shadow_color(btn, lv_color_hex(PAL.accent), 0);
    lv_obj_set_style_shadow_spread(btn, active ? 1 : 0, 0);
}

static void desk_side_btn(App *app, int index, int x, int y, int w, int h)
{
    bool active = (index == app->desk_side);
    lv_obj_t *btn = ui_rect(app->ui.root, x, y, w, h, h / 2, PAL.surface);
    desk_side_apply(btn, active);
    lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);

    int dot = ui_clamp(h * 42 / 100, 12, 26);
    lv_obj_t *icon = ui_rect(btn, ui_clamp(h * 22 / 100, 8, 18),
                             (h - dot) / 2, dot, dot, dot / 2,
                             active ? PAL.accent : PAL.text3);
    lv_obj_set_style_bg_opa(icon, active ? 255 : 90, 0);

    int tx = ui_clamp(h * 22 / 100, 8, 18) + dot + ui_clamp(h * 18 / 100, 8, 16);
    ui_label(btn, desk_item_label(index), FONT_MD,
             active ? PAL.accent : PAL.text2, tx, 0, w - tx - 8, h);

    DeskSideCtx *ctx = xmalloc(sizeof(*ctx));
    ctx->app = app;
    ctx->index = index;
    ctx->kind = 0;
    lv_obj_add_event_cb(btn, desk_side_clicked, LV_EVENT_CLICKED, ctx);
    lv_obj_add_event_cb(btn, desk_widget_free, LV_EVENT_DELETE, ctx);
    if (app->ui.desk_side_count < 8) app->ui.desk_side[app->ui.desk_side_count++] = btn;
}

int ui_desktop_total(App *app)
{
    GameList list = desk_current_list(app);
    int n = list.count;
    game_list_free(&list);
    return n;
}

int ui_desktop_side_count(void) { return DESK_ITEM_COUNT; }

void ui_desktop_side_activate(App *app, int index)
{
    if (!app || index < 0 || index >= DESK_ITEM_COUNT) return;
    app->desk_side = index;
    desk_open_item(app, index);
}

static void desk_play_clicked(lv_event_t *e)
{
    DeskClickCtx *ctx = lv_event_get_user_data(e);
    if (!ctx) return;
    App *app = ctx->app;
    GameList list = desk_current_list(app);
    int idx = app->home_focus;
    if (idx >= 0 && idx < list.count) app_launch_game(app, list.items[idx]);
    game_list_free(&list);
}

void ui_build_desktop(App *app)
{
    UiLayout *L = &app->layout;
    app->ui.desk_side_count = 0;
    app->ui.desk_chip_count = 0;
    app->ui.desk_title = NULL;
    app->ui.desk_platform_label = NULL;
    app->ui.desk_badge_label = NULL;
    app->ui.desk_play = NULL;
    app->ui.desk_play_label = NULL;
    const int w = L->w, h = L->h, pad = L->pad;
    const int gap = ui_clamp(w * 14 / 1000, 6, 20);

    /* Background: soft vertical gradient; the glass panels sit on top. */
    ui_rect(app->ui.root, 0, 0, w, h, 0, PAL.bg);
    ui_gradient(app->ui.root, 0, 0, w, h, 0, PAL.bg, PAL.bg_bottom);

    /* ── Sidebar ─────────────────────────────────────────────────────── */
    int side_w = ui_clamp(w * 17 / 100, 132, 230);
    int side_x = pad;
    int side_y = pad;
    int side_h = h - pad * 2;
    desk_glass(app->ui.root, side_x, side_y, side_w, side_h,
               ui_clamp(side_w * 16 / 100, 14, 34), 120);

    int item_h = ui_clamp(side_h * 11 / 100, 34, 64);
    int item_gap = ui_clamp(side_h * 2 / 100, 4, 12);
    int item_y = side_y + ui_clamp(side_h * 6 / 100, 12, 34);
    for (int i = 0; i < DESK_ITEM_COUNT; ++i) {
        desk_side_btn(app, i, side_x + ui_clamp(side_w * 8 / 100, 8, 18),
                      item_y, side_w - ui_clamp(side_w * 16 / 100, 16, 36),
                      item_h);
        item_y += item_h + item_gap;
    }

    /* ── Header ──────────────────────────────────────────────────────── */
    int main_x = side_x + side_w + gap;
    int main_w = w - main_x - pad;
    int top_h = ui_clamp(h * 8 / 100, 44, 84);
    ui_label(app->ui.root, "TAIJI GAME DESKTOP", FONT_LG, PAL.text,
             main_x, pad, main_w * 42 / 100, top_h);

    /* Search pill */
    int sw = ui_clamp(main_w * 30 / 100, 180, 460);
    int sh = ui_clamp(top_h * 66 / 100, 30, 54);
    lv_obj_t *search = ui_rect(app->ui.root, main_x + main_w * 40 / 100,
                               pad + (top_h - sh) / 2, sw, sh, sh / 2,
                               PAL.surface);
    lv_obj_set_style_bg_opa(search, 150, 0);
    lv_obj_set_style_border_width(search, 1, 0);
    lv_obj_set_style_border_color(search, lv_color_hex(PAL.border), 0);
    lv_obj_add_flag(search, LV_OBJ_FLAG_CLICKABLE);
    ui_label(search, "搜索游戏", FONT_SM, PAL.text3, sh / 2, 0, sw - sh, sh);
    {
        DeskSideCtx *ctx = xmalloc(sizeof(*ctx));
        ctx->app = app;
        ctx->index = 0;
        ctx->kind = 2;
        lv_obj_add_event_cb(search, desk_chip_clicked, LV_EVENT_CLICKED, ctx);
        lv_obj_add_event_cb(search, desk_widget_free, LV_EVENT_DELETE, ctx);
    }

    /* Status: clock + battery + wifi, right aligned. */
    {
        char clock_s[16] = "--:--";
        time_t t = time(NULL);
        struct tm tmv;
        if (localtime_r(&t, &tmv)) strftime(clock_s, sizeof(clock_s), "%H:%M", &tmv);
        char status[96];
        const char *wifi = app->sys.wifi == 1 ? "Wi-Fi 已连接" : "Wi-Fi";
        if (app->sys.battery >= 0)
            snprintf(status, sizeof(status), "%s   %s   %d%%", clock_s, wifi,
                     app->sys.battery);
        else
            snprintf(status, sizeof(status), "%s   %s", clock_s, wifi);
        lv_obj_t *st = ui_label(app->ui.root, status, FONT_SM, PAL.text2,
                                main_x + main_w * 62 / 100, pad,
                                main_w * 38 / 100, top_h);
        lv_obj_set_style_text_align(st, LV_TEXT_ALIGN_RIGHT, 0);
    }

    /* ── Platform chips ──────────────────────────────────────────────── */
    int bar_h = ui_clamp(h * 8 / 100, 46, 86);
    int bar_y = h - pad - bar_h;
    int chip_h = ui_clamp(h * 4 / 100, 22, 38);
    int chip_y = bar_y - chip_h - gap;
    int chip_x = main_x;
    int chip_max = main_x + main_w;

    int all_w = ui_clamp(w * 5 / 100, 48, 88);
    lv_obj_t *all = ui_rect(app->ui.root, chip_x, chip_y, all_w,
                            chip_h, chip_h / 2, PAL.surface);
    bool all_on = app->desk_platform == 0;
    lv_obj_set_style_bg_opa(all, all_on ? 235 : 130, 0);
    lv_obj_set_style_border_width(all, all_on ? 2 : 1, 0);
    lv_obj_set_style_border_color(all,
        lv_color_hex(all_on ? PAL.border_focus : PAL.border), 0);
    lv_obj_add_flag(all, LV_OBJ_FLAG_CLICKABLE);
    ui_label_center(all, "全部", FONT_XS, all_on ? PAL.accent : PAL.text2, 0, 0,
                    all_w, chip_h);
    {
        DeskClickCtx *ctx = xmalloc(sizeof(*ctx));
        ctx->app = app;
        ctx->index = 0;
        lv_obj_add_event_cb(all, desk_chip_clicked, LV_EVENT_CLICKED, ctx);
        lv_obj_add_event_cb(all, desk_widget_free, LV_EVENT_DELETE, ctx);
    }
    chip_x += all_w + gap;
    for (int i = 0; i < app->library.platform_count && chip_x < chip_max; ++i) {
        Platform *pf = &app->library.platforms[i];
        const char *txt = pf->short_name && pf->short_name[0] ? pf->short_name
                                                             : pf->name;
        int cw = ui_clamp(w * 6 / 100, 54, 104);
        bool on = app->desk_platform == i + 1;
        lv_obj_t *chip = ui_rect(app->ui.root, chip_x, chip_y, cw, chip_h,
                                 chip_h / 2, PAL.surface);
        lv_obj_set_style_bg_opa(chip, on ? 235 : 130, 0);
        lv_obj_set_style_border_width(chip, on ? 2 : 1, 0);
        lv_obj_set_style_border_color(chip,
            lv_color_hex(on ? PAL.border_focus : PAL.border), 0);
        lv_obj_add_flag(chip, LV_OBJ_FLAG_CLICKABLE);
        ui_label_center(chip, txt, FONT_XS, on ? PAL.accent : PAL.text2, 0, 0,
                        cw, chip_h);
        DeskClickCtx *ctx = xmalloc(sizeof(*ctx));
        ctx->app = app;
        ctx->index = i + 1;
        lv_obj_add_event_cb(chip, desk_chip_clicked, LV_EVENT_CLICKED, ctx);
        lv_obj_add_event_cb(chip, desk_widget_free, LV_EVENT_DELETE, ctx);
        chip_x += cw + gap;
    }

    /* ── Cover grid ──────────────────────────────────────────────────── */
    GameList list = desk_current_list(app);
    int grid_y = pad + top_h + gap;
    int grid_h = chip_y - grid_y - gap;
    const int cols = 4;
    int card_gap = gap;
    int card_w = (main_w - card_gap * (cols - 1)) / cols;
    int cap_h = ui_text_height(FONT_XS) + 8;
    int card_h = card_w * 76 / 100; /* cover aspect; caption is separate */
    int row_h = card_h + cap_h + card_gap;
    int rows = grid_h / row_h;
    if (rows < 1) rows = 1;

    int per_page = cols * rows;
    if (per_page < 1) per_page = 1;
    if (app->home_focus < 0) app->home_focus = 0;
    if (app->home_focus >= list.count) app->home_focus = list.count > 0 ? list.count - 1 : 0;
    int page = app->home_focus / per_page;
    int start = page * per_page;
    app->home_page = page;

    if (list.count == 0) {
        desk_glass(app->ui.root, main_x, grid_y, main_w, grid_h,
                   ui_clamp(w * 12 / 1000, 12, 28), 150);
        ui_label_center(app->ui.root, "还没有游戏",
                        FONT_XL, PAL.text, main_x, grid_y + grid_h / 4,
                        main_w, h / 8);
        ui_label_center(app->ui.root, "在设置 > 游戏目录里添加 ROM 根目录",
                        FONT_SM, PAL.text2, main_x, grid_y + grid_h / 2,
                        main_w, h / 12);
    }

    app->ui.home_card_count = 0;
    app->ui.home_page_start = start;
    for (int i = 0; i < per_page && start + i < list.count; ++i) {
        Game *g = list.items[start + i];
        int col = i % cols, row = i / cols;
        int cx = main_x + col * (card_w + card_gap);
        int cy = grid_y + row * row_h;
        bool sel = (start + i) == app->home_focus;

        lv_obj_t *card = ui_rect(app->ui.root, cx, cy, card_w, card_h,
                                 ui_clamp(card_w * 6 / 100, 8, 22), PAL.card);
        lv_obj_set_style_clip_corner(card, true, 0);
        lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
        bool has_cover = g->cover_path && g->cover_path[0];
        if (has_cover && !app->config.low_power) {
            lv_obj_t *img = ui_image(card, g->cover_path, 0, 0, card_w, card_h,
                                     ui_clamp(card_w * 6 / 100, 8, 22), true);
            lv_obj_set_style_bg_opa(img, LV_OPA_TRANSP, 0);
            lv_obj_t *shade = ui_gradient(card, 0, card_h * 55 / 100, card_w,
                                          card_h * 45 / 100,
                                          ui_clamp(card_w * 6 / 100, 8, 22),
                                          0x00101828, 0x99101828);
            lv_obj_set_style_bg_opa(shade, 255, 0);
        } else {
            ui_gradient(card, 0, 0, card_w, card_h, 0, PAL.elevated,
                        PAL.card_soft);
            /* No cover art: show the platform instead of duplicating the name
             * (the caption under the card already carries it). */
            const char *pf = "";
            if (g->platform_id) {
                Platform *pp = library_find_platform(&app->library, g->platform_id);
                if (pp) pf = pp->short_name && pp->short_name[0] ? pp->short_name
                                                                 : pp->name;
            }
            int gy = card_h * 38 / 100;
            ui_label_center(card, pf, FONT_XL, PAL.text3, 0, gy, card_w,
                            card_h * 24 / 100);
            ui_label_center(card, g->name ? g->name : "", FONT_XS, PAL.text3,
                            10, gy + card_h * 18 / 100, card_w - 20,
                            card_h * 12 / 100);
        }

        if (sel) {
            lv_obj_set_style_border_width(card, 3, 0);
            lv_obj_set_style_border_color(card, lv_color_hex(PAL.border_focus), 0);
            lv_obj_set_style_border_opa(card, 255, 0);
            lv_obj_set_style_shadow_width(card, 30, 0);
            lv_obj_set_style_shadow_opa(card, 110, 0);
            lv_obj_set_style_shadow_color(card, lv_color_hex(PAL.accent), 0);
            lv_obj_set_style_shadow_spread(card, 2, 0);
        }

        if (sel && has_cover) {
            lv_obj_t *big = ui_label(card, g->name ? g->name : "", FONT_XL,
                                     0xFFFFFFFF, card_w * 8 / 100,
                                     card_h - card_h * 26 / 100,
                                     card_w - card_w * 16 / 100,
                                     card_h * 20 / 100);
            lv_label_set_long_mode(big, LV_LABEL_LONG_DOT);
        }

        /* Caption under the cover. */
        app->ui.desk_caps[i] = ui_label_center(app->ui.root,
                        g->name ? g->name : "", FONT_XS,
                        sel ? PAL.accent : PAL.text2, cx, cy + card_h + 2,
                        card_w, cap_h);

        DeskClickCtx *ctx = xmalloc(sizeof(*ctx));
        ctx->app = app;
        ctx->index = start + i;
        lv_obj_add_event_cb(card, desk_card_clicked, LV_EVENT_CLICKED, ctx);
        lv_obj_add_event_cb(card, desk_widget_free, LV_EVENT_DELETE, ctx);
        app->ui.home_cards[app->ui.home_card_count++] = card;
    }

    /* ── Action bar ──────────────────────────────────────────────────── */
    desk_glass(app->ui.root, main_x, bar_y, main_w, bar_h,
               ui_clamp(bar_h * 30 / 100, 14, 34), 140);
    Game *sel_game = (list.count > 0 && app->home_focus < list.count)
                         ? list.items[app->home_focus] : NULL;
    if (!sel_game) {
        char info[96];
        snprintf(info, sizeof(info), "游戏库 - %d 款", list.count);
        ui_label(app->ui.root, info, FONT_MD, PAL.text2,
                 main_x + gap * 2, bar_y, main_w / 3, bar_h);
        ui_label_center(app->ui.root,
                        "A 启动    X 搜索    上下选择    LB/RB 切换平台",
                        FONT_SM, PAL.text3, main_x + main_w / 3, bar_y,
                        main_w * 2 / 3 - gap * 2, bar_h);
    }
    if (sel_game) {
        const char *pf = "";
        if (sel_game->platform_id) {
            Platform *p = library_find_platform(&app->library, sel_game->platform_id);
            if (p) pf = p->short_name && p->short_name[0] ? p->short_name : p->name;
        }
        if (pf && pf[0]) {
            int bs = ui_clamp(bar_h * 60 / 100, 24, 52);
            lv_obj_t *badge = ui_rect(app->ui.root, main_x + gap,
                                      bar_y + (bar_h - bs) / 2, bs, bs,
                                      bs / 2, PAL.accent);
            app->ui.desk_badge_label = ui_label_center(badge, pf, FONT_XS,
                                                       0xFFFFFFFF, 0, 0, bs, bs);
            app->ui.desk_platform_label = ui_label(app->ui.root, pf, FONT_SM,
                                                   PAL.text2,
                                                   main_x + gap * 2 + bs, bar_y,
                                                   main_w / 4, bar_h);
        }
        lv_obj_t *t = ui_label_center(app->ui.root, sel_game->name, FONT_LG,
                                      PAL.text, main_x + main_w * 30 / 100,
                                      bar_y, main_w * 40 / 100, bar_h);
        lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
        app->ui.desk_title = t;

        int pw = ui_clamp(main_w * 16 / 100, 120, 240);
        int ph = ui_clamp(bar_h * 62 / 100, 30, 56);
        lv_obj_t *play = ui_rect(app->ui.root, main_x + main_w - pw - gap,
                                 bar_y + (bar_h - ph) / 2, pw, ph, ph / 2,
                                 PAL.accent);
        lv_obj_set_style_bg_opa(play, 240, 0);
        lv_obj_add_flag(play, LV_OBJ_FLAG_CLICKABLE);
        int ks = ui_clamp(ph - 14, 16, 26);
        lv_obj_t *key = ui_rect(play, 8, (ph - ks) / 2, ks, ks, ks / 2,
                                0xFFFFFFFF);
        ui_label_center(key, backend_button_confirm_label(&app->backend),
                        FONT_XS, PAL.accent, 0, 0, ks, ks);
        ui_label(play, "启动", FONT_SM, 0xFFFFFFFF, ks + 16, 0,
                 pw - ks - 24, ph);
        DeskClickCtx *pctx = xmalloc(sizeof(*pctx));
        pctx->app = app;
        pctx->index = app->home_focus;
        lv_obj_add_event_cb(play, desk_play_clicked, LV_EVENT_CLICKED, pctx);
        lv_obj_add_event_cb(play, desk_widget_free, LV_EVENT_DELETE, pctx);
    }

    game_list_free(&list);
}

int ui_desktop_focus_info(App *app, char *name, size_t name_size,
                          char *pf, size_t pf_size, int *count)
{
    GameList list = desk_current_list(app);
    int ok = 0;
    if (count) *count = list.count;
    if (app->home_focus >= 0 && app->home_focus < list.count) {
        Game *g = list.items[app->home_focus];
        if (name && name_size)
            snprintf(name, name_size, "%s", g->name ? g->name : "");
        if (pf && pf_size) {
            const char *p = "";
            if (g->platform_id) {
                Platform *pp = library_find_platform(&app->library, g->platform_id);
                if (pp) p = pp->short_name && pp->short_name[0] ? pp->short_name
                                                                : pp->name;
            }
            snprintf(pf, pf_size, "%s", p);
        }
        ok = 1;
    } else {
        if (name && name_size) name[0] = '\0';
        if (pf && pf_size) pf[0] = '\0';
    }
    game_list_free(&list);
    return ok;
}

void ui_update_desktop(App *app)
{
    for (int i = 0; i < app->ui.desk_side_count; ++i)
        desk_side_apply(app->ui.desk_side[i], i == app->desk_side);

    int start = app->ui.home_page_start;
    for (int i = 0; i < app->ui.home_card_count; ++i) {
        bool sel = (start + i) == app->home_focus;
        lv_obj_t *card = app->ui.home_cards[i];
        lv_obj_set_style_border_width(card, sel ? 3 : 0, 0);
        lv_obj_set_style_border_color(card, lv_color_hex(PAL.border_focus), 0);
        lv_obj_set_style_border_opa(card, sel ? 255 : 0, 0);
        lv_obj_set_style_shadow_width(card, sel ? 30 : 0, 0);
        lv_obj_set_style_shadow_opa(card, sel ? 110 : 0, 0);
        lv_obj_set_style_shadow_color(card, lv_color_hex(PAL.accent), 0);
        lv_obj_set_style_shadow_spread(card, sel ? 2 : 0, 0);
        if (app->ui.desk_caps[i])
            lv_obj_set_style_text_color(app->ui.desk_caps[i],
                lv_color_hex(sel ? PAL.accent : PAL.text2), 0);
    }

    char name[128];
    char pf[32];
    int count = 0;
    bool has = ui_desktop_focus_info(app, name, sizeof(name), pf, sizeof(pf),
                                     &count);
    if (app->ui.desk_title) {
        lv_label_set_text(app->ui.desk_title, has ? name : "");
    }
    if (app->ui.desk_platform_label) {
        lv_label_set_text(app->ui.desk_platform_label, has ? pf : "");
    }
    if (app->ui.desk_badge_label) {
        lv_label_set_text(app->ui.desk_badge_label, has ? pf : "");
    }
}

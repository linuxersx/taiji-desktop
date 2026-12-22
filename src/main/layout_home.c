// SPDX-License-Identifier: GPL-3.0-or-later
/* Generic, configuration-driven home layout engine.
 *
 * The layout preset .ini chooses the home profile via [layout] home_engine
 * (switch / iisu / desktop) plus all geometry, behaviour and dialog tokens.
 * Individual layout_*.c plugins are no longer required. */
#include "layout.h"
#include "layout_home_util.h"
#include "../present/present_page.h"
#include "app.h"
#include "ui.h"
#include "ui_glass_art.h"
#include "ui_glass_components.h"
#include "ui_settings_layout.h"
#include "theme.h"
#include "i18n.h"
#include "audio.h"

#include <limits.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "util.h"
#include "../../third_party/lvgl/src/core/lv_obj_private.h"

#define SW_MAX_COLS 8

static int sw_cfg_max(void)
{
    int v = theme_style()->layout_ui.home_max_games;
    if (v < 1) v = 1;
    if (v > 64) v = 64;
    return v;
}

static int sw_cfg_cols(void)
{
    int v = theme_style()->layout_ui.home_cols;
    if (v < 1) v = 1;
    if (v > SW_MAX_COLS) v = SW_MAX_COLS;
    return v;
}

enum { SW_ZONE_GAMES = 0, SW_ZONE_DOCK, SW_ZONE_TOP };

enum {
    SW_MODE_ALL = 0,
    SW_MODE_RECENT,
    SW_MODE_FAVORITES,
    SW_MODE_PLATFORM,
};

/* Same order / meaning as the game_desktop left sidebar. */
enum {
    DOCK_LIBRARY = 0,
    DOCK_APPS,
    DOCK_FAVORITES,
    DOCK_GALLERY,
    DOCK_STORE,
    DOCK_FILES,
    DOCK_SETTINGS,
    DOCK_COUNT
};

static const char *const DOCK_LABELS[DOCK_COUNT] = {
    "游戏库", "应用库", "收藏", "截图", "应用商店", "文件管理", "设置",
};

static const int DOCK_ICONS[DOCK_COUNT] = {
    ICON_HOME, ICON_BAG, ICON_HEART, ICON_CAMERA, ICON_BAG, ICON_FOLDER,
    ICON_GEAR,
};

typedef struct {
    int zone;
    int dock_index;
    int selected;
    int view_start;
    int mode;
    char platform_id[128];
    bool picker_open;
    int picker_index;

    lv_obj_t *dock_objs[DOCK_COUNT];
    lv_obj_t *top_tabs[64];
    lv_obj_t *top_strip;
    int top_count;
    int top_index;
    int top_platform[64];
    lv_obj_t *clock;
    lv_obj_t *batt_label;
    lv_obj_t *batt_icon;
    lv_obj_t *batt_fill;
    lv_obj_t *batt_bolt;
    lv_obj_t *wifi_img;
    lv_obj_t *bt_img;
    int batt_fill_maxw;
    char last_clock[16];
    int last_batt;
    int last_charging;
    int last_wifi;
    int last_bt;
} SwState;

static SwState S = {
    .zone = SW_ZONE_GAMES,
    .dock_index = 0,
    .selected = 0,
    .mode = SW_MODE_ALL,
};

static void sw_collect(App *app, GameList *out)
{
    memset(out, 0, sizeof(*out));
    if (!app) return;
    if (S.mode == SW_MODE_RECENT)
        *out = library_query(&app->library, "recent", SORT_RECENT, FILTER_ALL, NULL);
    else if (S.mode == SW_MODE_FAVORITES)
        *out = library_query(&app->library, "favorites", SORT_RECENT, FILTER_ALL, NULL);
    else if (S.mode == SW_MODE_PLATFORM && S.platform_id[0])
        *out = library_query(&app->library, S.platform_id, SORT_RECENT, FILTER_ALL, NULL);
    else
        *out = library_query(&app->library, "all", SORT_RECENT, FILTER_ALL, NULL);
    /* Display logic: pinned games first, then most-recently-played order.
     * 主页 includes pinned games from every platform; a platform tab only
     * shows that platform's pinned games (the query already filtered them). */
    game_list_fixed_first(out);
}

/* Each platform view lists its 12 most recent games, plus a 13th
 * "显示所有游戏" tile when the platform has more titles. */
static int sw_display_count(const GameList *list)
{
    if (!list || list->count <= 0) return 0;
    int max = sw_cfg_max();
    if (list->count > max) return max + 1;
    return list->count;
}

static bool sw_is_all_tile(const GameList *list, int idx)
{
    int max = sw_cfg_max();
    return list && list->count > max && idx == max;
}

/* Keep the visible cover window following the selection one cover at a time
 * instead of jumping a whole page when crossing a row boundary. */
static void sw_window_follow(int n)
{
    int cols = sw_cfg_cols();
    if (n <= 0) { S.view_start = 0; return; }
    int max_start = n > cols ? n - cols : 0;
    if (S.view_start > max_start) S.view_start = max_start;
    if (S.view_start < 0) S.view_start = 0;
    if (S.selected < S.view_start) S.view_start = S.selected;
    else if (S.selected >= S.view_start + cols)
        S.view_start = S.selected - cols + 1;
    if (S.view_start > max_start) S.view_start = max_start;
    if (S.view_start < 0) S.view_start = 0;
}

static float sw_cover_aspect(Game *g)
{
    if (g && g->cover_aspect > 0.01f)
        return lh_clamp_f(g->cover_aspect, 0.55f, 1.85f);
    return 1.0f;
}

static void sw_open_all_games(App *app)
{
    audio_play(SND_ENTER);
    const char *cid = "all";
    if (S.mode == SW_MODE_PLATFORM && S.platform_id[0]) cid = S.platform_id;
    else if (S.mode == SW_MODE_FAVORITES) cid = "favorites";
    else if (S.mode == SW_MODE_RECENT) cid = "recent";
    app_enter_collection(app, cid);
}

static Game *sw_focused_game(App *app)
{
    GameList list;
    sw_collect(app, &list);
    Game *g = NULL;
    int disp = sw_display_count(&list);
    if (disp > 0) {
        if (S.selected < 0) S.selected = 0;
        if (S.selected >= disp) S.selected = disp - 1;
        if (!sw_is_all_tile(&list, S.selected) && S.selected < list.count)
            g = list.items[S.selected];
    }
    game_list_free(&list);
    return g;
}

static void sw_open_search(App *app)
{
    app->modal = MODAL_SEARCH;
    app->search_buf[0] = '\0';
    app->search_focus = 0;
    ui_set_input_active(true);
    ui_build_modal(app);
}

static void sw_update_status(App *app)
{
    if (!app || !S.clock || !lv_obj_is_valid(S.clock)) return;
    time_t t = time(NULL);
    struct tm tmv;
    char clock_s[16] = "--:--";
    if (localtime_r(&t, &tmv)) strftime(clock_s, sizeof(clock_s), "%H:%M", &tmv);
    if (strcmp(clock_s, S.last_clock) != 0) {
        snprintf(S.last_clock, sizeof(S.last_clock), "%s", clock_s);
        lv_label_set_text(S.clock, clock_s);
    }
    int batt = app->sys.battery;
    bool full = app->sys.full || batt >= 100;
    bool charging = (app->sys.plugged || app->sys.charging) && !full;
    int charging_i = charging ? 1 : 0;
    if (batt != S.last_batt || charging_i != S.last_charging) {
        S.last_batt = batt;
        S.last_charging = charging_i;
        HomeColors c;
        lh_colors(&c);
        char bs[16] = "--";
        if (batt >= 0 && batt <= 100) snprintf(bs, sizeof(bs), "%d%%", batt);
        if (S.batt_label && lv_obj_is_valid(S.batt_label))
            lv_label_set_text(S.batt_label, bs);
        uint32_t bc = full ? 0xFF2FBF71 : (batt >= 0 && batt <= 20 ? 0xFFE53935 : c.text);
        lv_opa_t bopa = batt < 0 ? 140 : 255;
        if (S.batt_icon && lv_obj_is_valid(S.batt_icon)) {
            lv_obj_set_style_image_recolor(S.batt_icon, lv_color_hex(bc), 0);
            lv_obj_set_style_image_opa(S.batt_icon, bopa, 0);
        }
        if (S.batt_fill && lv_obj_is_valid(S.batt_fill)) {
            int pct = batt < 0 ? 0 : batt;
            if (pct > 100) pct = 100;
            int fw = (S.batt_fill_maxw * pct + 50) / 100;
            if (pct > 0 && fw < 2) fw = 2;
            if (fw <= 0) {
                lv_obj_add_flag(S.batt_fill, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_remove_flag(S.batt_fill, LV_OBJ_FLAG_HIDDEN);
                lv_obj_set_width(S.batt_fill, fw);
            }
            lv_obj_set_style_bg_color(S.batt_fill, lv_color_hex(bc), 0);
            lv_obj_set_style_bg_opa(S.batt_fill, bopa, 0);
        }
        if (S.batt_bolt && lv_obj_is_valid(S.batt_bolt)) {
            if (charging) {
                lv_obj_remove_flag(S.batt_bolt, LV_OBJ_FLAG_HIDDEN);
                lv_obj_set_style_image_recolor(S.batt_bolt, lv_color_hex(0xFF2FBF71), 0);
                lv_obj_set_style_image_opa(S.batt_bolt, bopa, 0);
            } else {
                lv_obj_add_flag(S.batt_bolt, LV_OBJ_FLAG_HIDDEN);
            }
        }
    }
    int wifi = app->sys.wifi;
    if (wifi != S.last_wifi) {
        S.last_wifi = wifi;
        if (S.wifi_img && lv_obj_is_valid(S.wifi_img)) {
            HomeColors c;
            lh_colors(&c);
            lv_obj_set_style_image_recolor(S.wifi_img,
                                           lv_color_hex(wifi == 1 ? c.text : c.muted), 0);
            lv_obj_set_style_image_opa(S.wifi_img, wifi == 1 ? 200 : 110, 0);
        }
    }
    bool bt_on = false;
    for (int i = 0; i < app->bt.count; i++) {
        if (app->bt.items[i].connected) { bt_on = true; break; }
    }
    int bt = bt_on ? 1 : 0;
    if (bt != S.last_bt) {
        S.last_bt = bt;
        if (S.bt_img && lv_obj_is_valid(S.bt_img)) {
            HomeColors c;
            lh_colors(&c);
            lv_obj_set_style_image_recolor(S.bt_img,
                                           lv_color_hex(bt_on ? 0xFF3B9CFF : c.muted), 0);
            lv_obj_set_style_image_opa(S.bt_img, bt_on ? 255 : 110, 0);
        }
    }
}

static void sw_card_clicked(lv_event_t *e)
{
    App *app = (App *)lv_event_get_user_data(e);
    if (!app) return;
    int idx = (int)(intptr_t)lv_obj_get_user_data((lv_obj_t *)lv_event_get_target(e));
    GameList list;
    sw_collect(app, &list);
    int disp = sw_display_count(&list);
    if (idx < 0 || idx >= disp) { game_list_free(&list); return; }
    if (sw_is_all_tile(&list, idx)) {
        game_list_free(&list);
        sw_open_all_games(app);
        return;
    }
    if (idx == S.selected) {
        Game *g = list.items[idx];
        game_list_free(&list);
        audio_play(SND_ENTER);
        app_launch_game(app, g);
        return;
    }
    S.selected = idx;
    S.zone = SW_ZONE_GAMES;
    game_list_free(&list);
    audio_play(SND_NAV);
    app_rebuild(app);
}

static void sw_activate_dock(App *app, int idx)
{
    if (!app || idx < 0 || idx >= DOCK_COUNT) return;
    S.dock_index = idx;
    switch (idx) {
        case DOCK_LIBRARY:
            S.mode = SW_MODE_ALL;
            S.platform_id[0] = '\0';
            S.selected = 0;
            S.view_start = 0;
            S.zone = SW_ZONE_GAMES;
            audio_play(SND_NAV);
            app_rebuild(app);
            break;
        case DOCK_APPS:
            audio_play(SND_ENTER);
            app_goto_screen(app, SCREEN_APPS);
            break;
        case DOCK_FAVORITES:
            audio_play(SND_ENTER);
            app_goto_screen(app, SCREEN_FAVORITES);
            break;
        case DOCK_GALLERY:
            audio_play(SND_ENTER);
            app_goto_screen(app, SCREEN_GALLERY);
            break;
        case DOCK_STORE:
            audio_play(SND_ENTER);
            app_goto_screen(app, SCREEN_STORE);
            break;
        case DOCK_FILES:
            audio_play(SND_ENTER);
            app_goto_screen(app, SCREEN_FILES);
            break;
        case DOCK_SETTINGS:
            audio_play(SND_ENTER);
            app_goto_screen(app, SCREEN_SETTINGS);
            break;
        default:
            break;
    }
}

static void sw_dock_clicked(lv_event_t *e)
{
    App *app = (App *)lv_event_get_user_data(e);
    if (!app) return;
    int idx = (int)(intptr_t)lv_obj_get_user_data((lv_obj_t *)lv_event_get_target(e));
    S.zone = SW_ZONE_DOCK;
    sw_activate_dock(app, idx);
}

static void sw_picker_activate(App *app, int idx)
{
    int total = app->library.platform_count + 1;
    if (idx < 0) idx = 0;
    if (idx >= total) idx = total - 1;
    if (idx == 0) {
        S.mode = SW_MODE_ALL;
        S.platform_id[0] = '\0';
    } else {
        const char *pid = app->library.platforms[idx - 1].id;
        S.mode = SW_MODE_PLATFORM;
        snprintf(S.platform_id, sizeof(S.platform_id), "%s", pid ? pid : "");
    }
    S.selected = 0;
    S.view_start = 0;
    S.zone = SW_ZONE_GAMES;
    S.picker_open = false;
    audio_play(SND_ENTER);
    app_rebuild(app);
}

static void sw_picker_clicked(lv_event_t *e)
{
    App *app = (App *)lv_event_get_user_data(e);
    if (!app) return;
    int idx = (int)(intptr_t)lv_obj_get_user_data((lv_obj_t *)lv_event_get_target(e));
    S.picker_index = idx;
    sw_picker_activate(app, idx);
}

static void sw_picker_dismiss(lv_event_t *e)
{
    App *app = (App *)lv_event_get_user_data(e);
    if (!app || !S.picker_open) return;
    S.picker_open = false;
    audio_play(SND_BACK);
    app_rebuild(app);
}

static void sw_draw_picker(App *app, lv_obj_t *root, int W, int H, float U,
                           const HomeColors *c)
{
    int n = app->library.platform_count + 1;
    if (S.picker_index < 0) S.picker_index = 0;
    if (S.picker_index >= n) S.picker_index = n - 1;

    lv_obj_t *dim = lh_box(root, 0, 0, W, H, 0, 0x000000, 115);
    lv_obj_add_flag(dim, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(dim, sw_picker_dismiss, LV_EVENT_CLICKED, app);

    int header_h = lh_px(82 * U);
    int row_h = lh_px(68 * U);
    int panel_w = lh_px(920 * U);
    if (panel_w > W - lh_px(120 * U)) panel_w = W - lh_px(120 * U);
    if (panel_w < lh_px(360 * U)) panel_w = W - 40;
    int max_rows = 8;
    int rows = n < max_rows ? n : max_rows;
    int panel_h = header_h + rows * row_h + lh_px(18 * U);
    if (panel_h > H - lh_px(70 * U)) panel_h = H - lh_px(70 * U);
    int px0 = (W - panel_w) / 2;
    int py0 = (H - panel_h) / 2;
    lv_obj_t *panel = lh_box(root, px0, py0, panel_w, panel_h, lh_px(26 * U),
                             c->card, LV_OPA_COVER);
    lv_obj_set_style_shadow_width(panel, lh_px(36 * U), 0);
    lv_obj_set_style_shadow_color(panel, lv_color_hex(0x000000), 0);
    lv_obj_set_style_shadow_opa(panel, 90, 0);
    lv_obj_set_style_border_width(panel, 1, 0);
    lv_obj_set_style_border_color(panel, lv_color_hex(c->line), 0);
    lv_obj_set_style_border_opa(panel, 120, 0);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);

    lh_label(panel, "选择平台", FONT_MD, c->text, 255, lh_px(30 * U),
             lh_px(16 * U), panel_w - lh_px(60 * U), header_h - lh_px(10 * U),
             LV_TEXT_ALIGN_LEFT);
    lh_box(panel, 0, header_h - lh_px(4 * U), panel_w, 1, 0, c->line, 150);

    int start = S.picker_index - rows / 2;
    if (start < 0) start = 0;
    if (start + rows > n) start = n - rows;
    if (start < 0) start = 0;
    for (int r = 0; r < rows; r++) {
        int idx = start + r;
        if (idx >= n) break;
        bool sel = idx == S.picker_index;
        const char *label = idx == 0 ? "主页"
                                     : app->library.platforms[idx - 1].name;
        int ry = header_h + r * row_h;
        lv_obj_t *row = lh_box(panel, lh_px(12 * U), ry, panel_w - lh_px(24 * U),
                               row_h - lh_px(6 * U), lh_px(14 * U),
                               c->card, LV_OPA_TRANSP);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, sw_picker_clicked, LV_EVENT_CLICKED, app);
        lv_obj_set_user_data(row, (void *)(intptr_t)idx);
        lv_obj_t *l = lh_label(row, label ? label : "", FONT_SM,
                               sel ? c->accent : c->text, 255,
                               lh_px(26 * U), 0,
                               panel_w - lh_px(76 * U), row_h - lh_px(6 * U),
                               LV_TEXT_ALIGN_LEFT);
        (void)l;
        if (sel) ui_report_focus_widget(row);
    }
}

static bool sw_platform_has_games(App *app, const char *pid)
{
    if (!app || !pid || !*pid) return false;
    for (int i = 0; i < app->library.game_count; i++) {
        Game *g = &app->library.games[i];
        if (!g->hidden && g->platform_id && strcmp(g->platform_id, pid) == 0)
            return true;
    }
    return false;
}

static int sw_top_current(const App *app)
{
    (void)app;
    if (S.mode != SW_MODE_PLATFORM || !S.platform_id[0]) return 0;
    for (int i = 0; i < S.top_count; i++)
        if (S.top_platform[i] >= 0) {
            const char *pid = app->library.platforms[S.top_platform[i]].id;
            if (pid && strcmp(pid, S.platform_id) == 0) return i;
        }
    return 0;
}

static void sw_top_activate(App *app, int idx, bool leave_top)
{
    if (!app || idx < 0 || idx >= S.top_count) return;
    S.top_index = idx;
    int pi = S.top_platform[idx];
    if (pi < 0) {
        S.mode = SW_MODE_ALL;
        S.platform_id[0] = '\0';
    } else if (pi < app->library.platform_count) {
        const char *pid = app->library.platforms[pi].id;
        S.mode = SW_MODE_PLATFORM;
        snprintf(S.platform_id, sizeof(S.platform_id), "%s", pid ? pid : "");
    }
    S.selected = 0;
    S.view_start = 0;
    if (leave_top) S.zone = SW_ZONE_GAMES;
    app_rebuild(app);
}

static void sw_build_tabs(App *app, lv_obj_t *root, int W, float U,
                          const HomeColors *c, int top_h, int pad_x)
{
    S.top_count = 0;
    S.top_strip = NULL;
    memset(S.top_tabs, 0, sizeof(S.top_tabs));
    S.top_platform[S.top_count] = -1;
    S.top_count++;
    for (int i = 0; i < app->library.platform_count && S.top_count < 64; i++) {
        Platform *p = &app->library.platforms[i];
        if (!p->id || !p->id[0]) continue;
        if (!sw_platform_has_games(app, p->id)) continue;
        S.top_platform[S.top_count] = i;
        S.top_count++;
    }
    S.top_index = sw_top_current(app);

    int gap = lh_px(8 * U);
    int text_pad = lh_px(20 * U);
    int widths[64];
    for (int i = 0; i < S.top_count; i++) {
        char raw[256];
        if (S.top_platform[i] < 0) snprintf(raw, sizeof(raw), "主页");
        else {
            Platform *p = &app->library.platforms[S.top_platform[i]];
            snprintf(raw, sizeof(raw), "%s",
                     p->name && p->name[0] ? p->name : (p->id ? p->id : ""));
        }
        char label[256];
        snprintf(label, sizeof(label), "%s", tr(raw));
        int tw = ui_text_width(label, (int)strlen(label), FONT_MD, 0) +
                 text_pad * 2;
        if (tw < lh_px(84 * U)) tw = lh_px(84 * U);
        widths[i] = tw;
    }

    /* Show at most four tabs at once; the rest are reachable by horizontal
     * scrolling (or the left/right hints / platform switching keys). */
    int max_avail = W - pad_x * 2 - lh_px(450 * U);
    if (max_avail < lh_px(280 * U)) max_avail = W - pad_x * 2;
    int visible = S.top_count < 4 ? S.top_count : 4;
    int view_w = 0;
    for (int i = 0; i < visible; i++)
        view_w += widths[i] + (i > 0 ? gap : 0);
    bool need_arrows = S.top_count > 1;
    int arrow_w = lh_px(34 * U);
    if (need_arrows && view_w > max_avail - arrow_w * 2)
        view_w = max_avail - arrow_w * 2;
    if (view_w > max_avail - (need_arrows ? arrow_w * 2 : 0))
        view_w = max_avail - (need_arrows ? arrow_w * 2 : 0);
    if (view_w < lh_px(120 * U)) view_w = lh_px(120 * U);

    int cfg_tabh = theme_style()->layout_ui.home_tab_h;
    if (cfg_tabh < 30) cfg_tabh = 68;
    int cfg_dot = theme_style()->layout_ui.home_tab_dot;
    if (cfg_dot < 6) cfg_dot = 16;
    int tab_h = lh_px((float)cfg_tabh * U);
    if (tab_h > top_h - lh_px(14 * U)) tab_h = top_h - lh_px(14 * U);
    if (tab_h < 34) tab_h = 34;
    int strip_x = pad_x + (need_arrows ? arrow_w : 0);
    int strip_y = (top_h - tab_h) / 2;
    int dot = lh_px((float)cfg_dot * U);
    if (dot < 10) dot = 10;
    int label_h = tab_h - dot - lh_px(4 * U);
    int md_line = lv_font_get_line_height(FONT_MD);
    if (label_h < md_line) label_h = md_line;

    if (need_arrows) {
        bool can_left = S.top_index > 0;
        bool can_right = S.top_index + 1 < S.top_count;
        /* Align the arrow hints to the same vertical band and font height as
         * the tab labels so they share one centred baseline. */
        lv_obj_t *la = lh_label(root, LV_SYMBOL_LEFT, FONT_MD,
                                c->muted, can_left ? 230 : 80,
                                pad_x, strip_y, arrow_w, label_h,
                                LV_TEXT_ALIGN_CENTER);
        lv_obj_t *ra = lh_label(root, LV_SYMBOL_RIGHT, FONT_MD,
                                c->muted, can_right ? 230 : 80,
                                strip_x + view_w + gap, strip_y, arrow_w,
                                label_h, LV_TEXT_ALIGN_CENTER);
        (void)la; (void)ra;
    }

    lv_obj_t *strip = lv_obj_create(root);
    lv_obj_remove_style_all(strip);
    lv_obj_set_pos(strip, strip_x, strip_y);
    lv_obj_set_size(strip, view_w, tab_h);
    lv_obj_set_style_bg_opa(strip, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(strip, 0, 0);
    lv_obj_set_scroll_dir(strip, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(strip, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(strip, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_clip_corner(strip, false, 0);
    S.top_strip = strip;

    int tx = 0;
    lv_obj_t *focus_tab = NULL;
    for (int i = 0; i < S.top_count; i++) {
        char raw[256];
        if (S.top_platform[i] < 0) snprintf(raw, sizeof(raw), "主页");
        else {
            Platform *p = &app->library.platforms[S.top_platform[i]];
            snprintf(raw, sizeof(raw), "%s",
                     p->name && p->name[0] ? p->name : (p->id ? p->id : ""));
        }
        bool sel = i == S.top_index;
        int tw = widths[i];
        lv_obj_t *tab = lh_box(strip, tx, 0, tw, tab_h, tab_h / 2,
                               c->card, LV_OPA_TRANSP);
        lv_obj_remove_flag(tab, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *l = lh_label(tab, raw, FONT_MD,
                               sel ? c->text : c->muted, sel ? 255 : 210,
                               0, 0, tw, label_h, LV_TEXT_ALIGN_CENTER);
        (void)l;
        if (sel) {
            lv_obj_t *d = lh_box(tab, (tw - dot) / 2, tab_h - dot,
                                 dot, dot, dot / 2, c->accent, LV_OPA_COVER);
            lv_obj_set_style_shadow_width(d, lh_px(8 * U), 0);
            lv_obj_set_style_shadow_color(d, lv_color_hex(c->accent), 0);
            lv_obj_set_style_shadow_opa(d, 120, 0);
            focus_tab = tab;
        }
        S.top_tabs[i] = tab;
        tx += tw + gap;
    }
    lv_obj_update_layout(strip);
    if (focus_tab) ui_scroll_into_view(focus_tab, false);
}

static void sw_build(App *app, lv_obj_t *root_unused)
{
    (void)root_unused;
    if (!app) return;
    lv_obj_t *root;
    int W, H;
    lh_home_prepare(app, &root, &W, &H);
    float U = lh_layout_scale(app, H);
    HomeColors c;
    lh_colors(&c);

    memset(S.dock_objs, 0, sizeof(S.dock_objs));
    S.clock = S.batt_label = S.batt_icon = S.batt_fill = NULL;
    S.batt_bolt = S.wifi_img = S.bt_img = NULL;
    S.batt_fill_maxw = 0;
    S.last_clock[0] = '\0';
    S.last_batt = -999;
    S.last_charging = -1;
    S.last_wifi = -999;
    S.last_bt = -999;

    if (!lh_draw_wallpaper(app, root, W, H, app->config.bg_dim, false)) {
        lv_obj_t *bg = lh_box(root, 0, 0, W, H, 0, c.bg, LV_OPA_COVER);
        lv_obj_remove_flag(bg, LV_OBJ_FLAG_CLICKABLE);
    }

    /* ── Top bar ─────────────────────────────────────────────── */
    int top_h = lh_px(lh_clamp_f(112.0f * U, 44.0f * (float)H / 1080.0f * 2.0f, H * 0.12f));
    if (top_h < 46) top_h = 46;
    int cfg_inset = theme_style()->layout_ui.page_inset;
    if (cfg_inset < 12) cfg_inset = 42;
    int pad_x = lh_px(cfg_inset * U);
    /* Top-left: horizontally arranged platform tabs for quick multi-platform
     * switching; 主页 (all games) is the default selected tab. */
    if (theme_style()->layout_ui.home_show_tabs) {
        sw_build_tabs(app, root, W, U, &c, top_h, pad_x);
    } else {
        S.top_count = 0;
        S.top_index = 0;
    }

    /* Right status cluster: clock  wifi  bluetooth  battery  100% */
    int stat_h = top_h;
    int sy = 0;
    char clock_s[16] = "--:--";
    time_t t = time(NULL);
    struct tm tmv;
    if (localtime_r(&t, &tmv)) strftime(clock_s, sizeof(clock_s), "%H:%M", &tmv);
    int clk_w = ui_text_width(clock_s, strlen(clock_s), FONT_LG, 0) +
                lh_px(28 * U);
    if (clk_w < lh_px(136 * U)) clk_w = lh_px(136 * U);
    char batt_s[16] = "--";
    if (app->sys.battery >= 0 && app->sys.battery <= 100)
        snprintf(batt_s, sizeof(batt_s), "%d%%", app->sys.battery);
    int bat_pct_w = ui_text_width("100%", 4, FONT_SM, 0) + lh_px(8 * U);
    int bat_sz = lh_px(68 * U);
    if (bat_sz < 38) bat_sz = 38;
    int wifi_sz = lh_px(46 * U);
    int bt_sz = lh_px(46 * U);
    int rx = W - pad_x - bat_pct_w;
    S.batt_label = lh_label(root, batt_s, FONT_SM, c.muted, 225,
                            rx, sy, bat_pct_w, stat_h, LV_TEXT_ALIGN_RIGHT);
    rx -= lh_px(12 * U) + bat_sz;
    /* Battery: same outline icon + live charge bar as the desktop status
     * cluster so the charge always sits exactly inside the battery body. */
    lv_obj_t *bw = lh_box(root, rx, sy, bat_sz, stat_h, 0, 0x000000, LV_OPA_TRANSP);
    int b_y = (stat_h - bat_sz) / 2;
    S.batt_icon = lh_icon(bw, 0, b_y, bat_sz, ICON_BATTERY, c.text, 255);
    int fx = lh_px((float)bat_sz * 4.8f / 24.0f);
    int fy = b_y + lh_px((float)bat_sz * 10.4f / 24.0f);
    int fmax = lh_px((float)bat_sz * 11.2f / 24.0f);
    int fh = lh_px((float)bat_sz * 4.2f / 24.0f);
    if (fmax < 4) fmax = 4;
    if (fh < 2) fh = 2;
    S.batt_fill_maxw = fmax;
    S.batt_fill = lh_box(bw, fx, fy, fmax, fh, fh / 3, c.text, 255);
    S.batt_bolt = lh_icon(bw, 0, b_y, bat_sz, ICON_BOLT, 0xFF2FBF71, 255);
    if (S.batt_bolt) lv_obj_add_flag(S.batt_bolt, LV_OBJ_FLAG_HIDDEN);
    rx -= lh_px(8 * U) + bt_sz;
    S.bt_img = lh_icon(root, rx, sy + (stat_h - bt_sz) / 2, bt_sz,
                       ICON_BLUETOOTH, c.muted, 150);
    rx -= lh_px(6 * U) + wifi_sz;
    S.wifi_img = lh_icon(root, rx, sy + (stat_h - wifi_sz) / 2, wifi_sz,
                         ICON_WIFI, c.text, 230);
    rx -= lh_px(14 * U) + clk_w;
    S.clock = lh_label(root, clock_s, FONT_LG, c.text, 255, rx, sy, clk_w,
                       stat_h, LV_TEXT_ALIGN_RIGHT);

    /* ── Bottom dock + hint strip ─────────────────────────────── */
    int hint_h = lh_px(62 * U);
    int hint_line = lv_font_get_line_height(FONT_SM);
    if (hint_h < hint_line + lh_px(14 * U))
        hint_h = hint_line + lh_px(14 * U);
    int cfg_circle = theme_style()->layout_ui.home_dock_circle;
    if (cfg_circle < 60) cfg_circle = 126;
    int cfg_dock_gap = theme_style()->layout_ui.home_dock_gap;
    if (cfg_dock_gap < 4) cfg_dock_gap = 22;
    int circle_norm = lh_px((float)cfg_circle * U);
    int dock_gap = lh_px((float)cfg_dock_gap * U);
    int dock_pad_y = lh_px(14 * U);
    int dock_h = circle_norm + dock_pad_y * 2;
    int sep_y = H - hint_h;
    int dock_top = sep_y - dock_h - lh_px(10 * U);

    /* No separator line above the hint strip; larger hint typography. */
    lh_box(root, 0, sep_y, W, hint_h, 0, c.bg, LV_OPA_COVER);
    char sw_hint_fmt[192];
    snprintf(sw_hint_fmt, sizeof(sw_hint_fmt), "%s",
             tr("{A} 启动  {X} 选项  {Y} 搜索  {B} 返回"));
    char sw_hint[224];
    ui_button_hint(app, sw_hint, sizeof(sw_hint), sw_hint_fmt);
    lh_label(root, sw_hint, FONT_SM, c.muted,
             225, pad_x, sep_y, W - pad_x * 2, hint_h,
             LV_TEXT_ALIGN_LEFT);
    const char *right_hint = "Switch 首页";
    if (S.zone == SW_ZONE_DOCK && S.dock_index >= 0 &&
        S.dock_index < DOCK_COUNT)
        right_hint = DOCK_LABELS[S.dock_index];
    lh_label(root, right_hint, FONT_SM, c.muted, 185, pad_x,
             sep_y, W - pad_x * 2, hint_h, LV_TEXT_ALIGN_RIGHT);

    int total_dock_w = DOCK_COUNT * circle_norm +
                       (DOCK_COUNT - 1) * dock_gap;
    int side_pad = lh_px(30 * U);
    if (total_dock_w + side_pad * 2 > W - pad_x * 2)
        side_pad = lh_px(12 * U);
    int panel_w = total_dock_w + side_pad * 2;
    if (panel_w > W - lh_px(16 * U)) panel_w = W - lh_px(16 * U);
    int panel_x = (W - panel_w) / 2;
    int dx = panel_x + side_pad;
    if (dx + total_dock_w > W - lh_px(8 * U))
        dx = (W - total_dock_w) / 2;
    /* Rounded dock panel wraps the circles with a small even gap; the circle
     * row is centred both horizontally and vertically inside it. */
    if (theme_style()->layout_ui.home_dock_panel) {
        /* Semicircular pill ends on the dock panel. */
        int radius = dock_h / 2;
        lv_obj_t *dock_bar = lh_box(root, panel_x, dock_top, panel_w,
                                    dock_h, radius, PAL.surface,
                                    LV_OPA_COVER);
        lv_obj_set_style_border_width(dock_bar, 1, 0);
        lv_obj_set_style_border_color(dock_bar, lv_color_hex(c.line), 0);
        lv_obj_set_style_border_opa(dock_bar, 130, 0);
        lv_obj_set_style_shadow_width(dock_bar, lh_px(18 * U), 0);
        lv_obj_set_style_shadow_color(dock_bar, lv_color_hex(0x000000), 0);
        lv_obj_set_style_shadow_opa(dock_bar, 70, 0);
        lv_obj_set_style_shadow_offset_y(dock_bar, lh_px(6 * U), 0);
        lv_obj_remove_flag(dock_bar, LV_OBJ_FLAG_CLICKABLE);
    }
    int row_cy = dock_top + dock_h / 2;
    for (int i = 0; i < DOCK_COUNT; i++) {
        int sz = circle_norm;
        int cx = dx + sz / 2;
        int cy = row_cy;
        bool focused = (S.zone == SW_ZONE_DOCK && S.dock_index == i);
        lv_obj_t *circle = lh_box(root, cx - sz / 2, cy - sz / 2, sz, sz,
                                  sz / 2, c.card, LV_OPA_COVER);
        lv_obj_set_style_shadow_width(circle, lh_px(12 * U), 0);
        lv_obj_set_style_shadow_color(circle, lv_color_hex(0x000000), 0);
        lv_obj_set_style_shadow_opa(circle, focused ? 105 : 70, 0);
        lv_obj_set_style_shadow_offset_y(circle, lh_px(4 * U), 0);
        lv_obj_add_flag(circle, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(circle, sw_dock_clicked, LV_EVENT_CLICKED, app);
        lv_obj_set_user_data(circle, (void *)(intptr_t)i);
        S.dock_objs[i] = circle;

        uint32_t ic_col = focused ? c.accent : c.muted;
        if (i == DOCK_FAVORITES && !focused) ic_col = 0xFFE8272A;
        int isz = sz * 47 / 100;
        lv_obj_t *im = lh_icon(circle, (sz - isz) / 2, (sz - isz) / 2,
                               isz, DOCK_ICONS[i], ic_col, 255);
        (void)im;
        dx += sz + dock_gap;
    }

    /* ── Game carousel ────────────────────────────────────────── */
    GameList list;
    sw_collect(app, &list);
    int n = sw_display_count(&list);
    if (S.selected < 0) S.selected = 0;
    if (S.selected >= n) S.selected = n - 1;
    if (n <= 0) S.selected = 0;
    sw_window_follow(n);

    int area_top = top_h;
    int area_bottom = dock_top;
    int area_h = area_bottom - area_top;
    if (area_h < 140) area_h = 140;
    /* Match the Switch HOME layout: four square covers per page, left-aligned
     * and a little larger, instead of a three-item centred carousel. */
    const int cover_cols = sw_cfg_cols();
    int cfg_gap = theme_style()->layout_ui.home_cover_gap;
    if (cfg_gap < 0) cfg_gap = 12;
    int cover_gap = lh_px((float)cfg_gap * U);
    int icon_sz = (W - pad_x * 2 - cover_gap * (cover_cols - 1)) / cover_cols;
    if (icon_sz > (int)(area_h * 0.86f)) icon_sz = (int)(area_h * 0.86f);
    if (icon_sz < 64) icon_sz = 64;
    int cy = area_top + area_h / 2;
    int radius = lh_px(30 * U);
    if (radius > icon_sz / 6) radius = icon_sz / 6;
    if (radius < 8) radius = 8;

    if (n <= 0) {
        lh_label(root, "还没有游戏", FONT_XL, c.muted, 255, 0, area_top,
                 W, area_h, LV_TEXT_ALIGN_CENTER);
    } else {
        int page_start = S.view_start;
        int page_end = page_start + cover_cols;
        if (page_end > n) page_end = n;
        int vis_n = page_end - page_start;
        if (vis_n < 1) vis_n = 1;
        int item_w[SW_MAX_COLS];
        int item_x[SW_MAX_COLS];
        int item_h = icon_sz;
        int avail = W - pad_x * 2;
        int total_w = 0;
        for (int j = 0; j < vis_n; j++) {
            int i = page_start + j;
            float ar = sw_is_all_tile(&list, i) ? 1.0f
                                                 : sw_cover_aspect(list.items[i]);
            int w = lh_px((float)icon_sz * ar);
            if (w < lh_px(48 * U)) w = lh_px(48 * U);
            item_w[j] = w;
            total_w += w + (j > 0 ? cover_gap : 0);
        }
        if (total_w > avail && total_w > 0) {
            float fit = (float)avail / (float)total_w;
            item_h = lh_px((float)icon_sz * fit);
            total_w = 0;
            for (int j = 0; j < vis_n; j++) {
                item_w[j] = lh_px((float)item_w[j] * fit);
                total_w += item_w[j] + (j > 0 ? cover_gap : 0);
            }
        }
        /* Four visible covers spread evenly across the row: when some covers
         * are narrower (portrait aspect), grow the gaps instead of leaving
         * them huddled on the left. */
        int gap_use = cover_gap;
        if (vis_n == cover_cols) {
            int sum_w = 0;
            for (int j = 0; j < vis_n; j++) sum_w += item_w[j];
            int spare = avail - sum_w;
            if (spare > 0) {
                int g = spare / (vis_n - 1);
                if (g > gap_use) gap_use = g;
            }
        }
        int xcur = pad_x;
        for (int j = 0; j < vis_n; j++) {
            item_x[j] = xcur;
            xcur += item_w[j] + gap_use;
        }
        int y0 = cy - item_h / 2;
        /* Draw the selected cover last so its ring/shadow stays on top. */
        for (int pass = 0; pass < 2; pass++) {
            for (int j = 0; j < vis_n; j++) {
                int i = page_start + j;
                bool sel = i == S.selected;
                if ((pass == 0) == sel) continue;
                int x = item_x[j];
                int w = item_w[j];
                bool all_tile = sw_is_all_tile(&list, i);
                lv_obj_t *card;
                if (all_tile) {
                    card = lh_box(root, x, y0, w, item_h, radius,
                                  c.card, LV_OPA_COVER);
                    lv_obj_set_style_border_width(card, 1, 0);
                    lv_obj_set_style_border_color(card, lv_color_hex(c.line), 0);
                    lv_obj_set_style_border_opa(card, 170, 0);
                    lh_label(card, "显示所有游戏", FONT_LG, c.text, 255,
                             0, 0, w, item_h, LV_TEXT_ALIGN_CENTER);
                } else {
                    Game *g = list.items[i];
                    card = lh_cover(root, g, x, y0, w, item_h,
                                    radius, true, true, FONT_XXL,
                                    0xFFFFFFFF);
                }
                lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_add_event_cb(card, sw_card_clicked, LV_EVENT_CLICKED, app);
                lv_obj_set_user_data(card, (void *)(intptr_t)i);
                if (sel) {
                    lv_obj_set_style_shadow_width(card, lh_px(34 * U), 0);
                    lv_obj_set_style_shadow_offset_y(card, lh_px(12 * U), 0);
                    lv_obj_set_style_shadow_color(card, lv_color_hex(0x000000), 0);
                    lv_obj_set_style_shadow_opa(card, 120, 0);
                    ui_report_focus_widget(card);
                }
            }
        }
        /* Show the selected game's title above its cover. */
        Game *sel_game = (!sw_is_all_tile(&list, S.selected) &&
                          S.selected >= 0 && S.selected < list.count)
                             ? list.items[S.selected] : NULL;
        int sel_j = S.selected - page_start;
        if (sel_game && theme_style()->layout_ui.home_show_names &&
            sel_j >= 0 && sel_j < vis_n) {
            int name_h = lv_font_get_line_height(FONT_LG) + lh_px(6 * U);
            int name_y = y0 - name_h - lh_px(10 * U);
            if (name_y < top_h + lh_px(4 * U)) name_y = top_h + lh_px(4 * U);
            lh_title_with_lock(root, sel_game, lh_game_name(sel_game),
                               FONT_LG, c.text, 255,
                               item_x[sel_j], name_y, item_w[sel_j], name_h,
                               LV_TEXT_ALIGN_CENTER);
        }
    }
    game_list_free(&list);

    if (S.zone == SW_ZONE_DOCK && S.dock_index >= 0 &&
        S.dock_index < DOCK_COUNT && S.dock_objs[S.dock_index])
        ui_report_focus_widget(S.dock_objs[S.dock_index]);

    if (S.picker_open) sw_draw_picker(app, root, W, H, U, &c);
    sw_update_status(app);
}

static bool sw_input(App *app, InputAction action)
{
    if (!app) return false;
    if (action == IN_NONE) return false;

    if (S.picker_open) {
        int total = app->library.platform_count + 1;
        if (total < 1) total = 1;
        if (action == IN_UP || action == IN_LEFT) {
            S.picker_index = (S.picker_index - 1 + total) % total;
            audio_play(SND_NAV);
            app_rebuild(app);
        } else if (action == IN_DOWN || action == IN_RIGHT) {
            S.picker_index = (S.picker_index + 1) % total;
            audio_play(SND_NAV);
            app_rebuild(app);
        } else if (action == IN_CONFIRM || action == IN_A) {
            sw_picker_activate(app, S.picker_index);
        } else if (action == IN_CANCEL || action == IN_B ||
                   action == IN_PAD_BACK) {
            S.picker_open = false;
            audio_play(SND_BACK);
            app_rebuild(app);
        }
        return true;
    }

    /* L/R shoulder buttons switch between platform tabs. */
    if (action == IN_LB || action == IN_RB) {
        if (S.top_count > 1) {
            int cur = S.top_index;
            if (cur < 0 || cur >= S.top_count) cur = sw_top_current(app);
            int next = (cur + (action == IN_LB ? -1 : 1) + S.top_count) %
                       S.top_count;
            audio_play(SND_NAV);
            sw_top_activate(app, next, false);
            return true;
        }
    }

    GameList list;
    sw_collect(app, &list);
    int n = sw_display_count(&list);
    if (S.selected < 0) S.selected = 0;
    if (S.selected >= n) S.selected = n - 1;
    if (n <= 0) S.selected = 0;
    sw_window_follow(n);

    if (S.zone == SW_ZONE_DOCK) {
        if (action == IN_LEFT || action == IN_RIGHT) {
            int dir = action == IN_LEFT ? -1 : 1;
            S.dock_index = (S.dock_index + dir + DOCK_COUNT) % DOCK_COUNT;
            audio_play(SND_NAV);
            game_list_free(&list);
            app_rebuild(app);
            return true;
        }
        if (action == IN_UP) {
            S.zone = SW_ZONE_GAMES;
            audio_play(SND_NAV);
            game_list_free(&list);
            app_rebuild(app);
            return true;
        }
        if (action == IN_CONFIRM || action == IN_A) {
            int idx = S.dock_index;
            game_list_free(&list);
            sw_activate_dock(app, idx);
            return true;
        }
        if (action == IN_CANCEL || action == IN_B) {
            S.zone = SW_ZONE_GAMES;
            audio_play(SND_BACK);
            game_list_free(&list);
            app_rebuild(app);
            return true;
        }
        if (action == IN_Y || action == IN_START) {
            game_list_free(&list);
            app_open_tool_menu(app);
            return true;
        }
        game_list_free(&list);
        return true;
    }

    /* games zone: platform switching is LB/RB only; LEFT/RIGHT stay on the
     * game carousel and UP never moves focus into the platform tab strip. */
    if (action == IN_LEFT) {
        if (n > 0 && S.selected > 0) {
            S.selected--;
            audio_play(SND_NAV);
            game_list_free(&list);
            app_rebuild(app);
            return true;
        }
        game_list_free(&list);
        return true;
    } else if (action == IN_RIGHT) {
        if (n > 0 && S.selected + 1 < n) {
            S.selected++;
            audio_play(SND_NAV);
            game_list_free(&list);
            app_rebuild(app);
            return true;
        }
    } else if (action == IN_DOWN) {
        S.zone = SW_ZONE_DOCK;
        audio_play(SND_NAV);
        game_list_free(&list);
        app_rebuild(app);
        return true;
    } else if (action == IN_UP) {
        /* No focusable tier above the game row; platforms switch with LB/RB. */
        game_list_free(&list);
        return true;
    } else if (action == IN_CONFIRM || action == IN_A) {
        if (n > 0) {
            if (sw_is_all_tile(&list, S.selected)) {
                game_list_free(&list);
                sw_open_all_games(app);
                return true;
            }
            Game *g = list.items[S.selected];
            game_list_free(&list);
            audio_play(SND_ENTER);
            app_launch_game(app, g);
            return true;
        }
    } else if (action == IN_X) {
        if (n > 0 && !sw_is_all_tile(&list, S.selected)) {
            Game *g = list.items[S.selected];
            game_list_free(&list);
            app_open_game_menu(app, g);
            return true;
        }
    } else if (action == IN_Y) {
        game_list_free(&list);
        sw_open_search(app);
        return true;
    } else if (action == IN_START) {
        game_list_free(&list);
        app_open_tool_menu(app);
        return true;
    } else if (action == IN_SELECT) {
        game_list_free(&list);
        app->modal = MODAL_HELP;
        ui_build_modal(app);
        return true;
    } else if (action == IN_CANCEL || action == IN_B ||
               action == IN_PAD_BACK) {
        /* Home has no parent page; B does not leave the Switch home. */
        game_list_free(&list);
        return true;
    }
    game_list_free(&list);
    return true;
}

static void sw_clamp(App *app)
{
    if (!app) return;
    if (S.zone != SW_ZONE_GAMES && S.zone != SW_ZONE_DOCK)
        S.zone = SW_ZONE_GAMES;
    if (S.dock_index < 0) S.dock_index = 0;
    if (S.dock_index >= DOCK_COUNT) S.dock_index = DOCK_COUNT - 1;
    if (S.mode == SW_MODE_PLATFORM && S.platform_id[0]) {
        bool found = false;
        for (int i = 0; i < app->library.platform_count; i++) {
            if (app->library.platforms[i].id &&
                strcmp(app->library.platforms[i].id, S.platform_id) == 0) {
                found = true;
                break;
            }
        }
        if (!found) {
            S.mode = SW_MODE_ALL;
            S.platform_id[0] = '\0';
        }
    }
    GameList list;
    sw_collect(app, &list);
    int disp = sw_display_count(&list);
    if (S.selected < 0) S.selected = 0;
    if (S.selected >= disp) S.selected = disp > 0 ? disp - 1 : 0;
    sw_window_follow(disp);
    game_list_free(&list);
    if (S.picker_index < 0) S.picker_index = 0;
    if (S.picker_index > app->library.platform_count)
        S.picker_index = app->library.platform_count;
}

static Game *sw_focused(App *app) { return sw_focused_game(app); }

static bool sw_at_top_edge(App *app)
{
    (void)app;
    return false;
}

static void sw_resume(App *app)
{
    sw_update_status(app);
}

static void sw_update(App *app)
{
    sw_update_status(app);
}

static void sw_destroy(App *app)
{
    (void)app;
    memset(S.dock_objs, 0, sizeof(S.dock_objs));
    S.clock = S.batt_label = S.batt_icon = S.batt_fill = NULL;
    S.batt_bolt = S.wifi_img = S.bt_img = NULL;
}


/* ── iiSU-style home: blurred game art backdrop, floating glass HUD pills,
 * rounded cover grid with the recent-game hero card, and a colourful icon
 * dock.  Geometry and colours follow iiSU 0.0.7.5 (single-screen mode). ── */
#define II_MAX_COLS 10
#define II_MAX_ROWS 4
#define II_MAX_PLATFORMS 64
/* Number of pages cached on each side of the current page. */
#define II_CACHE_DEPTH 4
#define II_CACHE_SLOTS (II_CACHE_DEPTH * 2)

enum { II_ZONE_GRID = 0, II_ZONE_DOCK };
enum { II_MODE_ALL = 0, II_MODE_PLATFORM };

enum {
    II_DOCK_HOME = 0,
    II_DOCK_GAMES,
    II_DOCK_FAVORITES,
    II_DOCK_APPS,
    II_DOCK_GALLERY,
    II_DOCK_STORE,
    II_DOCK_FILES,
    II_DOCK_SETTINGS,
    II_DOCK_COUNT
};

static const char *const II_DOCK_LABELS[II_DOCK_COUNT] = {
    "主页", "游戏库", "收藏", "应用库", "截图", "应用商店", "文件管理", "设置",
};

static const int II_DOCK_ICONS[II_DOCK_COUNT] = {
    ICON_HOME, ICON_GAMEPAD, ICON_HEART, ICON_GRID,
    ICON_CAMERA, ICON_BAG, ICON_FOLDER, ICON_GEAR,
};

static const uint32_t II_DOCK_COLORS[II_DOCK_COUNT] = {
    0xFF7FE3FF, 0xFF79E8C8, 0xFFFF86B7, 0xFF93E88B,
    0xFFFFC26E, 0xFFB795FF, 0xFFFFE079, 0xFF8EC5FF,
};

/* Saturated, brighter variants for the light theme so the dock icons keep
 * their colour instead of reading as washed-out pastels on white glass. */
static const uint32_t II_DOCK_COLORS_LIGHT[II_DOCK_COUNT] = {
    0xFF179FD4, 0xFF12AD8C, 0xFFE34784, 0xFF3CB84A,
    0xFFE9841C, 0xFF7A5AEA, 0xFFCF9A0B, 0xFF3F86E8,
};

typedef struct {
    bool light;
    uint32_t bg;
    uint32_t panel;
    lv_opa_t panel_opa;
    uint32_t tile_bg;
    uint32_t text;
    uint32_t muted;
    uint32_t accent;
    uint32_t accent2;
    uint32_t border;
    lv_opa_t border_opa;
} IiSkin;

/* Cached adjacent grid page: its LVGL layer, tile widget pointers and the
 * page-level pagination targets used when the page becomes current. */
typedef struct {
    lv_obj_t *layer;
    lv_obj_t *tiles[II_MAX_COLS * II_MAX_ROWS];
    int items[II_MAX_COLS * II_MAX_ROWS];
    Game *games[II_MAX_COLS * II_MAX_ROWS];
    int count;
    bool ready;
    int target;
    int prev_item, next_item;
} IiSidePage;

typedef struct {
    int cols, rows;
    int total, pages;
    int page, count;
    int sel;
    int prev_item, next_item; /* page-wrap targets */
    int item_idx[II_MAX_COLS * II_MAX_ROWS]; /* global game index per local slot */
    int cell[II_MAX_COLS * II_MAX_ROWS];
    int item_r[II_MAX_COLS * II_MAX_ROWS];
    int item_c[II_MAX_COLS * II_MAX_ROWS];
    int item_sc[II_MAX_COLS * II_MAX_ROWS];
    int item_sr[II_MAX_COLS * II_MAX_ROWS];
} IiGrid;

#define II_TILE_CACHE_MAX 160
#define II_COVER_CACHE_MAX 160

typedef struct {
    Game *game;
    int item_idx;
    int x, y, w, h, radius; /* tile object rect relative to grid panel */
    bool hero;
} IiTileSpec;

typedef struct {
    int id;
    Game *game;
    int w, h;
    uint64_t stamp;
} IiCoverTex;

typedef struct {
    bool valid;
    bool covers_queued;
    int target, prev_item, next_item, page;
    int count;
    IiGrid grid;
    IiTileSpec tiles[II_MAX_COLS * II_MAX_ROWS];
} IiPageLayout;

typedef struct {
    int id;
    Game *game;
    int w, h;
    bool hero;
    int tex_w, tex_h;
    int off_x, off_y; /* snapshot draw rect offset relative to tile object */
    uint64_t stamp;
} IiTileTex;


typedef struct {
    int zone;
    int dock_index;
    int selected;
    int mode;
    char platform_id[128];
    int cols;
    int rows;
    int top_platform[II_MAX_PLATFORMS];
    int top_count;
    int top_index;
    lv_obj_t *dock_objs[II_DOCK_COUNT];
    /* Current grid page widgets for in-place focus updates (no full rebuild) */
    lv_obj_t *tile_objs[II_MAX_COLS * II_MAX_ROWS];
    int tile_items[II_MAX_COLS * II_MAX_ROWS];
    Game *tile_games[II_MAX_COLS * II_MAX_ROWS];
    int tile_count;
    float tile_U;
    /* Centre title pill and its cached geometry */
    lv_obj_t *title_pill;
    lv_obj_t *title_label;
    lv_obj_t *grid_clip;
    lv_obj_t *grid_layer;
    IiSidePage side_cache[II_CACHE_SLOTS];
    /* GPU tile-composited page state (iiSU profile, GLES presenter). */
    IiPageLayout cur_layout;
    IiPageLayout layouts[II_CACHE_SLOTS];
    IiTileTex tile_cache[II_TILE_CACHE_MAX];
    int tile_cache_count;
    IiCoverTex cover_tex[II_COVER_CACHE_MAX];
    int cover_tex_count;
    int next_tile_id;
    uint64_t tile_stamp;
    bool lv_page_dirty;
    bool pages_dirty;
    lv_obj_t *tile_scratch;
    lv_obj_t *focus_proxy;
    bool tap_valid;
    bool title_is_dock;
    int page_slide_dir; /* +1 next page slides in from right, -1 from left */
    int grid_panel_x, grid_panel_y, grid_panel_w, grid_panel_h;
    int grid_clip_radius;
    int grid_inner_x, grid_inner_y, grid_tile_w, grid_tgap, grid_gy0;
    int grid_radius_cap;
    int grid_prev_item, grid_next_item;
    int page_index, page_total;
    lv_obj_t *dots_layer;
    int page_dots_y, page_dots_h, screen_w;
    /* Interactive horizontal page drag (touch / pointer) */
    bool drag_tracking, drag_locked, drag_animating;
    bool drag_shadows_off;
    bool gpu_drag;
    bool grid_override;
    bool snap_bg_ok;
    bool snap_prep_pending;
    uint32_t snap_prep_at;
    int drag_start_x, drag_start_y, drag_last_x;
    int drag_last_tick, drag_offset, drag_commit;
    uint32_t drag_anim_until;
    float drag_velocity;
    int title_w;
    int title_h;
    int title_pad;
    lv_obj_t *clock;
    lv_obj_t *date_label;
    lv_obj_t *batt_label;
    lv_obj_t *batt_icon;
    lv_obj_t *batt_fill;
    int batt_fill_maxw;
    char last_clock[16];
    char last_date[16];
    int last_batt;
    int last_charging;
} IiState;

static IiState I = {
    .zone = II_ZONE_GRID,
    .dock_index = 0,
    .selected = 0,
    .mode = II_MODE_ALL,
    .cols = 8,
    .rows = 3,
    .last_batt = -999,
    .last_charging = -1,
};

static int ii_iabs(int v) { return v < 0 ? -v : v; }

static uint64_t ii_now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000ull;
}

static void ii_skin(IiSkin *k, const App *app)
{
    memset(k, 0, sizeof(*k));
    bool light = PAL.is_light;
    int opacity = app ? app->config.glass_opacity : 70;
    int tint = app ? app->config.glass_tint : 0;
    bool outline = app ? app->config.glass_outline : true;
    lv_opa_t panel_opa = (lv_opa_t)lh_glass_alpha(opacity);
    k->light = light;
    if (light) {
        k->bg = 0xFFE9F1FE;
        k->panel = lh_glass_tint_panel(0xFFFFFFFF, tint, true);
        k->panel_opa = panel_opa;
        k->tile_bg = lh_glass_tint_panel(0xFFFFFFFF, tint, true);
        k->text = 0xFF172033;
        k->muted = 0xFF586780;
        k->accent = 0xFF2E9BFF;
        k->accent2 = 0xFF8A6BFF;
        k->border = 0xFFFFFFFF;
        k->border_opa = outline ? 235 : 0;
    } else {
        k->bg = 0xFF070C1A;
        k->panel = lh_glass_tint_panel(0xFF111A31, tint, false);
        k->panel_opa = panel_opa;
        k->tile_bg = lh_glass_tint_panel(0xFF17203A, tint, false);
        k->text = 0xFFFFFFFF;
        k->muted = 0xFFAEBBD6;
        k->accent = 0xFF63D8FF;
        k->accent2 = 0xFFB27BFF;
        k->border = 0xFFFFFFFF;
        k->border_opa = outline ? 48 : 0;
    }
}

static lv_obj_t *ii_panel(lv_obj_t *parent, int x, int y, int w, int h, int r,
                          uint32_t bg, lv_opa_t bg_opa, uint32_t border,
                          lv_opa_t border_opa, int border_w, int shadow_w,
                          lv_opa_t shadow_opa)
{
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    lv_obj_t *o = lh_box(parent, x, y, w, h, r, bg, bg_opa);
    if (border_w > 0) {
        lv_obj_set_style_border_width(o, border_w, 0);
        lv_obj_set_style_border_color(o, lv_color_hex(border), 0);
        lv_obj_set_style_border_opa(o, border_opa, 0);
    }
    if (shadow_w > 0) {
        lv_obj_set_style_shadow_width(o, shadow_w, 0);
        lv_obj_set_style_shadow_color(o, lv_color_hex(0x000000), 0);
        lv_obj_set_style_shadow_opa(o, shadow_opa, 0);
        lv_obj_set_style_shadow_offset_y(o, shadow_w / 3, 0);
    }
    return o;
}

/* Cache the sorted home list: library_query() sorts with locale collation
 * and is surprisingly expensive (~10 ms for a few hundred games); it was
 * being repeated for every snap/prep step and page commit. */
static GameList g_ii_collect_cache;
static char g_ii_collect_key[160];
static bool g_ii_collect_valid;

static void ii_grid_cache_invalidate(void);

static void ii_collect_invalidate(void)
{
    game_list_free(&g_ii_collect_cache);
    g_ii_collect_valid = false;
    g_ii_collect_key[0] = '\0';
    ii_grid_cache_invalidate();
}

static GameList *ii_collect_cached(App *app)
{
    if (!app) return NULL;
    char key[160];
    if (I.mode == II_MODE_PLATFORM && I.platform_id[0])
        snprintf(key, sizeof(key), "p:%s", I.platform_id);
    else
        snprintf(key, sizeof(key), "all");
    if (!g_ii_collect_valid || strcmp(key, g_ii_collect_key) != 0) {
        game_list_free(&g_ii_collect_cache);
        if (I.mode == II_MODE_PLATFORM && I.platform_id[0])
            g_ii_collect_cache = library_query(&app->library, I.platform_id,
                                               SORT_RECENT, FILTER_ALL, NULL);
        else
            g_ii_collect_cache = library_query(&app->library, "all",
                                               SORT_RECENT, FILTER_ALL, NULL);
        game_list_fixed_first(&g_ii_collect_cache);
        snprintf(g_ii_collect_key, sizeof(g_ii_collect_key), "%s", key);
        g_ii_collect_valid = true;
        ii_grid_cache_invalidate();
    }
    return &g_ii_collect_cache;
}

static void ii_collect(App *app, GameList *out)
{
    memset(out, 0, sizeof(*out));
    if (!app) return;
    GameList *src = ii_collect_cached(app);
    if (!src || src->count <= 0) return;
    int n = src->count;
    out->items = (Game **)malloc((size_t)n * sizeof(Game *));
    if (!out->items) return;
    memcpy(out->items, src->items, (size_t)n * sizeof(Game *));
    out->count = n;
}

static Game *ii_recent_game(const GameList *list)
{
    Game *best = NULL;
    if (!list) return NULL;
    for (int i = 0; i < list->count; i++) {
        Game *g = list->items[i];
        if (!g || g->last_played <= 0) continue;
        if (!best || g->last_played > best->last_played) best = g;
    }
    return best;
}

static Game *ii_item_game(const GameList *list, Game *hero, int idx)
{
    if (!list || idx < 0) return NULL;
    if (hero) {
        if (idx == 0) return hero;
        int need = idx - 1;
        for (int i = 0; i < list->count; i++) {
            if (list->items[i] == hero) continue;
            if (need == 0) return list->items[i];
            need--;
        }
        return NULL;
    }
    return idx < list->count ? list->items[idx] : NULL;
}

/* Per-game icon_size picks a 1x1 / 2x2 / 3x3 square; icon_size 0 uses the
 * default (recent-game hero is a 2x2 feature tile, everything else 1x1). */
static void ii_tile_span_for(const Game *game, bool default_hero, int cols,
                             int rows, int *out_sc, int *out_sr)
{
    int sc = 1, sr = 1;
    int isz = game ? game->icon_size : 0;
    if (isz >= 1 && isz <= 3) {
        sc = isz;
        sr = isz;
    } else if (default_hero) {
        sc = 2;
        sr = 2;
    }
    if (sc > cols) sc = cols;
    if (sr > rows) sr = rows;
    if (sc < 1) sc = 1;
    if (sr < 1) sr = 1;
    *out_sc = sc;
    *out_sr = sr;
}

static int ii_tile_priority(const Game *game, bool default_hero, int cols,
                            int rows)
{
    int sc = 1, sr = 1;
    ii_tile_span_for(game, default_hero, cols, rows, &sc, &sr);
    int area = sc * sr;
    int isz = game ? game->icon_size : 0;
    if (default_hero && !(isz >= 1 && isz <= 3)) return 1000 + area;
    return area;
}

/* Try to place a concrete set of global item indices on one page.  Larger
 * tiles are placed first (first-fit decreasing) while equal-sized tiles keep
 * their sequential order.  Returns false when the set cannot fit. */
static bool ii_grid_pack_try(IiGrid *out, const int *ids, int count,
                             Game *const *all, const bool *hero_flags,
                             int cols, int rows)
{
    for (int i = 0; i < II_MAX_COLS * II_MAX_ROWS; i++) out->cell[i] = -1;
    memset(out->item_idx, 0, sizeof(out->item_idx));
    memset(out->item_r, 0, sizeof(out->item_r));
    memset(out->item_c, 0, sizeof(out->item_c));
    memset(out->item_sc, 0, sizeof(out->item_sc));
    memset(out->item_sr, 0, sizeof(out->item_sr));
    if (count < 0 || count > II_MAX_COLS * II_MAX_ROWS) return false;
    int order[II_MAX_COLS * II_MAX_ROWS];
    int prio[II_MAX_COLS * II_MAX_ROWS];
    for (int local = 0; local < count; local++) {
        int gi = ids[local];
        order[local] = local;
        prio[local] = ii_tile_priority(all[gi], hero_flags[gi], cols, rows);
    }
    for (int i = 1; i < count; i++) {
        int key = order[i];
        int key_prio = prio[key];
        int j = i - 1;
        while (j >= 0 && prio[order[j]] < key_prio) {
            order[j + 1] = order[j];
            j--;
        }
        order[j + 1] = key;
    }
    for (int k = 0; k < count; k++) {
        int local = order[k];
        int gi = ids[local];
        int sc = 1, sr = 1;
        ii_tile_span_for(all[gi], hero_flags[gi], cols, rows, &sc, &sr);
        int ar = -1, ac = -1;
        for (int r = 0; r + sr <= rows && ar < 0; r++) {
            for (int c = 0; c + sc <= cols; c++) {
                bool free = true;
                for (int rr = 0; rr < sr && free; rr++) {
                    for (int cc = 0; cc < sc; cc++) {
                        if (out->cell[(r + rr) * cols + c + cc] >= 0) {
                            free = false;
                            break;
                        }
                    }
                }
                if (free) {
                    ar = r;
                    ac = c;
                    break;
                }
            }
        }
        if (ar < 0) return false;
        out->item_idx[local] = gi;
        out->item_r[local] = ar;
        out->item_c[local] = ac;
        out->item_sc[local] = sc;
        out->item_sr[local] = sr;
        for (int rr = 0; rr < sr; rr++) {
            for (int cc = 0; cc < sc; cc++) {
                out->cell[(ar + rr) * cols + ac + cc] = local;
            }
        }
    }
    out->cols = cols;
    out->rows = rows;
    out->count = count;
    return true;
}

/* Build one dense page.  Items are taken in list order; when a large tile
 * (2x2/3x3) does not fit, small accepted tiles are backtracked to the next
 * page until it fits, so a 3x3 tile is never stranded beneath a full row of
 * 1x1 tiles and the page does not end with a half-empty grid. */
static void ii_grid_copy_layout(IiGrid *dst, const IiGrid *src)
{
    memcpy(dst->cell, src->cell, sizeof(dst->cell));
    memcpy(dst->item_idx, src->item_idx, sizeof(dst->item_idx));
    memcpy(dst->item_r, src->item_r, sizeof(dst->item_r));
    memcpy(dst->item_c, src->item_c, sizeof(dst->item_c));
    memcpy(dst->item_sc, src->item_sc, sizeof(dst->item_sc));
    memcpy(dst->item_sr, src->item_sr, sizeof(dst->item_sr));
}

/* Build one dense page.  Items are taken in list order; when a large tile
 * (2x2/3x3) does not fit, small accepted tiles are backtracked to the next
 * page until it fits, so a 3x3 tile is never stranded beneath a full row of
 * 1x1 tiles and the page does not end with a half-empty grid.
 *
 * Fast path: almost every tile is 1x1 and has the lowest packing priority, so
 * appending one never moves existing tiles — place it into the first free cell
 * directly instead of re-packing the whole page.  Only 2x2/3x3 candidates run
 * the sorted first-fit packer (three or four of them at most per page). */
static int ii_grid_build_page(IiGrid *out, Game *const *all,
                              const bool *hero_flags, int total, bool *placed,
                              int cols, int rows)
{
    int accepted[II_MAX_COLS * II_MAX_ROWS];
    int n = 0;
    int max_slots = cols * rows;
    if (max_slots > II_MAX_COLS * II_MAX_ROWS)
        max_slots = II_MAX_COLS * II_MAX_ROWS;
    IiGrid work;
    memset(&work, 0, sizeof(work));
    work.cols = cols;
    work.rows = rows;
    work.total = total;
    for (int i = 0; i < II_MAX_COLS * II_MAX_ROWS; i++) work.cell[i] = -1;

    for (int i = 0; i < total; i++) {
        if (placed[i]) continue;
        if (n >= max_slots) break; /* every cell already occupied */
        int sc = 1, sr = 1;
        ii_tile_span_for(all[i], hero_flags[i], cols, rows, &sc, &sr);
        if (sc == 1 && sr == 1) {
            int ar = -1, ac = -1;
            for (int r = 0; r < rows && ar < 0; r++) {
                for (int c = 0; c < cols; c++) {
                    if (work.cell[r * cols + c] < 0) {
                        ar = r;
                        ac = c;
                        break;
                    }
                }
            }
            if (ar < 0) break;
            int li = n++;
            accepted[li] = i;
            work.item_idx[li] = i;
            work.item_r[li] = ar;
            work.item_c[li] = ac;
            work.item_sc[li] = 1;
            work.item_sr[li] = 1;
            work.cell[ar * cols + ac] = li;
            work.count = n;
            placed[i] = true;
            continue;
        }

        int work_ids[II_MAX_COLS * II_MAX_ROWS];
        for (int j = 0; j < n; j++) work_ids[j] = accepted[j];
        work_ids[n] = i;
        IiGrid scratch;
        memset(&scratch, 0, sizeof(scratch));
        if (ii_grid_pack_try(&scratch, work_ids, n + 1, all, hero_flags,
                             cols, rows)) {
            accepted[n++] = i;
            placed[i] = true;
            work = scratch;
            work.cols = cols;
            work.rows = rows;
            work.total = total;
            work.count = n;
            continue;
        }

        /* Large tile: slide trailing 1x1 tiles to the next page until it
         * fits, keeping the page densely packed.  Work on a copy so a failed
         * attempt leaves the accepted page untouched. */
        int temp[II_MAX_COLS * II_MAX_ROWS];
        for (int j = 0; j < n; j++) temp[j] = accepted[j];
        int keep = n;
        int removed[II_MAX_COLS * II_MAX_ROWS];
        int removed_n = 0;
        bool fit = false;
        while (keep > 0) {
            int pos = -1;
            for (int j = keep - 1; j >= 0; j--) {
                int gi = temp[j];
                int isc = 1, isr = 1;
                ii_tile_span_for(all[gi], hero_flags[gi], cols, rows,
                                 &isc, &isr);
                if (isc == 1 && isr == 1) { pos = j; break; }
            }
            if (pos < 0) break;
            removed[removed_n++] = temp[pos];
            for (int j = pos; j < keep - 1; j++) temp[j] = temp[j + 1];
            keep--;
            int test[II_MAX_COLS * II_MAX_ROWS];
            for (int j = 0; j < keep; j++) test[j] = temp[j];
            test[keep] = i;
            memset(&scratch, 0, sizeof(scratch));
            if (ii_grid_pack_try(&scratch, test, keep + 1, all, hero_flags,
                                 cols, rows)) {
                for (int r = 0; r < removed_n; r++)
                    placed[removed[r]] = false;
                for (int j = 0; j < keep; j++) accepted[j] = temp[j];
                accepted[keep] = i;
                n = keep + 1;
                placed[i] = true;
                ii_grid_copy_layout(&work, &scratch);
                work.cols = cols;
                work.rows = rows;
                work.total = total;
                work.count = n;
                fit = true;
                break;
            }
        }
        if (!fit) break;
    }

    if (n == 0) {
        for (int i = 0; i < total; i++) {
            if (!placed[i]) {
                accepted[0] = i;
                n = 1;
                placed[i] = true;
                break;
            }
        }
    }
    memset(out, 0, sizeof(*out));
    out->cols = cols;
    out->rows = rows;
    out->total = total;
    if (n == 0) {
        out->count = 0;
        return 0;
    }
    if (work.count != n || work.item_idx[n - 1] < 0) {
        /* Safety: rebuild from the accepted list if the incremental layout
         * was not initialised (e.g. the fallback branch above). */
        if (!ii_grid_pack_try(out, accepted, n, all, hero_flags, cols, rows)) {
            for (int i = 0; i < n; i++) placed[accepted[i]] = false;
            int first = accepted[0];
            placed[first] = true;
            accepted[0] = first;
            n = 1;
            memset(out, 0, sizeof(*out));
            out->cols = cols;
            out->rows = rows;
            out->total = total;
            ii_grid_pack_try(out, accepted, 1, all, hero_flags, cols, rows);
        }
        out->count = n;
        return n;
    }
    /* The incremental work grid already holds the exact sorted first-fit
     * layout for the accepted items (1x1 appends never disturb larger tiles). */
    ii_grid_copy_layout(out, &work);
    out->cols = cols;
    out->rows = rows;
    out->total = total;
    out->count = n;
    return n;
}

static void ii_grid_init_slow(IiGrid *g, const GameList *list, Game *hero,
                              int selected, int cols, int rows)
{
    memset(g, 0, sizeof(*g));
    if (cols < 1) cols = 1;
    if (cols > II_MAX_COLS) cols = II_MAX_COLS;
    if (rows < 1) rows = 1;
    if (rows > II_MAX_ROWS) rows = II_MAX_ROWS;
    g->cols = cols;
    g->rows = rows;
    g->total = list ? list->count : 0;
    g->prev_item = -1;
    g->next_item = -1;
    for (int i = 0; i < II_MAX_COLS * II_MAX_ROWS; i++) g->cell[i] = -1;
    if (g->total <= 0) {
        g->pages = 0;
        g->sel = 0;
        return;
    }
    if (selected < 0) selected = 0;
    if (selected >= g->total) selected = g->total - 1;
    g->sel = selected;
    int total = g->total;
    Game **all = xmalloc((size_t)total * sizeof(Game *));
    bool *hero_flags = xmalloc((size_t)total * sizeof(bool));
    bool *placed = xmalloc((size_t)total * sizeof(bool));
    int pos = 0;
    if (hero) all[pos++] = hero;
    for (int i = 0; i < list->count && pos < total; i++)
        if (list->items[i] != hero) all[pos++] = list->items[i];
    while (pos < total) all[pos++] = NULL;
    for (int i = 0; i < total; i++) {
        hero_flags[i] = (hero != NULL && i == 0);
        placed[i] = false;
    }
    int pages = 0, placed_count = 0;
    int selected_page = -1;
    int prev_last = -1;
    while (placed_count < total && pages < total) {
        IiGrid tmp;
        memset(&tmp, 0, sizeof(tmp));
        int n = ii_grid_build_page(&tmp, all, hero_flags, total, placed,
                                   cols, rows);
        if (n <= 0) break;
        int min_idx = tmp.item_idx[0];
        int max_idx = tmp.item_idx[n - 1];
        bool has_sel = false;
        for (int i = 0; i < n; i++)
            if (tmp.item_idx[i] == selected) { has_sel = true; break; }
        if (has_sel) {
            tmp.page = pages;
            tmp.sel = selected;
            tmp.prev_item = prev_last;
            tmp.next_item = -1;
            *g = tmp;
            selected_page = pages;
        }
        if (selected_page >= 0 && pages == selected_page + 1)
            g->next_item = min_idx;
        prev_last = max_idx;
        placed_count += n;
        pages++;
    }
    g->pages = pages;
    if (selected_page < 0) g->sel = selected;
    free(all);
    free(hero_flags);
    free(placed);
}

/* All page layouts for the current collection are built once and cached.
 * Navigating or flipping pages then only looks up the requested page instead
 * of repacking every page from the start of the library, which keeps the home
 * grid responsive with thousands of games per platform. */
typedef struct {
    bool valid;
    Game *hero;
    int list_count;
    int cols, rows;
    int total;
    Game **order;        /* global item index -> Game* */
    IiGrid *pages;
    int page_count;
    int *page_of_item;   /* global item index -> page index */
} IiGridCache;

static IiGridCache g_grid_cache;

static void ii_grid_cache_invalidate(void)
{
    free(g_grid_cache.order);
    free(g_grid_cache.pages);
    free(g_grid_cache.page_of_item);
    memset(&g_grid_cache, 0, sizeof(g_grid_cache));
}

static bool ii_grid_cache_ensure(const GameList *list, Game *hero,
                                 int cols, int rows)
{
    if (!list || list->count <= 0) return false;
    if (g_grid_cache.valid && g_grid_cache.list_count == list->count &&
        g_grid_cache.hero == hero && g_grid_cache.cols == cols &&
        g_grid_cache.rows == rows)
        return true;
    ii_grid_cache_invalidate();
    int total = list->count;
    Game **all = (Game **)malloc((size_t)total * sizeof(Game *));
    bool *hero_flags = (bool *)malloc((size_t)total * sizeof(bool));
    bool *placed = (bool *)calloc((size_t)total, sizeof(bool));
    int *page_of = (int *)malloc((size_t)total * sizeof(int));
    if (!all || !hero_flags || !placed || !page_of) {
        free(all); free(hero_flags); free(placed); free(page_of);
        return false;
    }
    int pos = 0;
    if (hero) all[pos++] = hero;
    for (int i = 0; i < list->count && pos < total; i++)
        if (list->items[i] != hero) all[pos++] = list->items[i];
    while (pos < total) all[pos++] = NULL;
    for (int i = 0; i < total; i++) {
        hero_flags[i] = (hero != NULL && i == 0);
        page_of[i] = -1;
    }
    IiGrid *pages = NULL;
    int page_count = 0, page_cap = 0;
    int placed_count = 0;
    while (placed_count < total && page_count < total) {
        IiGrid tmp;
        memset(&tmp, 0, sizeof(tmp));
        int n = ii_grid_build_page(&tmp, all, hero_flags, total, placed,
                                   cols, rows);
        if (n <= 0) break;
        if (page_count >= page_cap) {
            int ncap = page_cap ? page_cap * 2 : 32;
            IiGrid *np = (IiGrid *)realloc(pages, (size_t)ncap * sizeof(IiGrid));
            if (!np) break;
            pages = np;
            page_cap = ncap;
        }
        tmp.page = page_count;
        tmp.sel = tmp.item_idx[0];
        pages[page_count++] = tmp;
        for (int i = 0; i < n; i++) {
            int gi = tmp.item_idx[i];
            if (gi >= 0 && gi < total) page_of[gi] = page_count - 1;
        }
        placed_count += n;
    }
    free(placed);
    free(hero_flags);
    if (page_count <= 0 || placed_count < total) {
        free(all);
        free(page_of);
        free(pages);
        return false;
    }
    for (int p = 0; p < page_count; p++) {
        pages[p].pages = page_count;
        pages[p].prev_item = p > 0 ?
            pages[p - 1].item_idx[pages[p - 1].count - 1] : -1;
        pages[p].next_item = p + 1 < page_count ?
            pages[p + 1].item_idx[0] : -1;
    }
    g_grid_cache.valid = true;
    g_grid_cache.hero = hero;
    g_grid_cache.list_count = list->count;
    g_grid_cache.cols = cols;
    g_grid_cache.rows = rows;
    g_grid_cache.total = total;
    g_grid_cache.order = all;
    g_grid_cache.pages = pages;
    g_grid_cache.page_count = page_count;
    g_grid_cache.page_of_item = page_of;
    return true;
}

static void ii_grid_init(IiGrid *g, const GameList *list, Game *hero,
                         int selected, int cols, int rows)
{
    memset(g, 0, sizeof(*g));
    if (cols < 1) cols = 1;
    if (cols > II_MAX_COLS) cols = II_MAX_COLS;
    if (rows < 1) rows = 1;
    if (rows > II_MAX_ROWS) rows = II_MAX_ROWS;
    g->cols = cols;
    g->rows = rows;
    g->total = list ? list->count : 0;
    g->prev_item = -1;
    g->next_item = -1;
    for (int i = 0; i < II_MAX_COLS * II_MAX_ROWS; i++) g->cell[i] = -1;
    if (g->total <= 0) {
        g->pages = 0;
        g->sel = 0;
        return;
    }
    if (selected < 0) selected = 0;
    if (selected >= g->total) selected = g->total - 1;
    g->sel = selected;
    if (ii_grid_cache_ensure(list, hero, cols, rows)) {
        int pi = g_grid_cache.page_of_item[selected];
        if (pi >= 0 && pi < g_grid_cache.page_count) {
            *g = g_grid_cache.pages[pi];
            g->sel = selected;
            g->page = pi;
            g->pages = g_grid_cache.page_count;
            return;
        }
    }
    ii_grid_init_slow(g, list, hero, selected, cols, rows);
}

static int ii_grid_move(const IiGrid *g, InputAction action, bool *to_dock)
{
    if (to_dock) *to_dock = false;
    if (!g || g->count <= 0) return -1;
    int cur = -1;
    for (int i = 0; i < g->count; i++) {
        if (g->item_idx[i] == g->sel) { cur = i; break; }
    }
    if (cur < 0) return -1;
    int cr0 = g->item_r[cur], cc0 = g->item_c[cur];
    int cr1 = cr0 + g->item_sr[cur] - 1;
    int cc1 = cc0 + g->item_sc[cur] - 1;

    if (action == IN_LEFT || action == IN_RIGHT) {
        bool left = action == IN_LEFT;
        int best = -1, b1 = 9999, b2 = 9999;
        for (int i = 0; i < g->count; i++) {
            if (i == cur) continue;
            int r0 = g->item_r[i], c0 = g->item_c[i];
            int r1 = r0 + g->item_sr[i] - 1;
            int c1 = c0 + g->item_sc[i] - 1;
            if (r1 < cr0 || r0 > cr1) continue;
            if (left) {
                if (c1 >= cc0) continue;
                int d = cc0 - c1;
                int dy = ii_iabs((r0 + r1) - (cr0 + cr1));
                if (d < b1 || (d == b1 && dy < b2)) {
                    b1 = d; b2 = dy; best = i;
                }
            } else {
                if (c0 <= cc1) continue;
                int d = c0 - cc1;
                int dy = ii_iabs((r0 + r1) - (cr0 + cr1));
                if (d < b1 || (d == b1 && dy < b2)) {
                    b1 = d; b2 = dy; best = i;
                }
            }
        }
        if (best < 0) {
            /* No horizontal neighbour in the same row band: scroll to the
             * previous/next page instead of wrapping to another row. */
            if (left) {
                if (g->prev_item >= 0) return g->prev_item;
            } else if (g->next_item >= 0) {
                return g->next_item;
            }
            return g->sel;
        }
        return g->item_idx[best];
    }

    if (action == IN_UP || action == IN_DOWN) {
        bool up = action == IN_UP;
        int ccenter = cc0 + cc1;
        int best = -1, b1 = up ? -1 : 9999, b2 = 9999;
        for (int i = 0; i < g->count; i++) {
            if (i == cur) continue;
            int r0 = g->item_r[i], c0 = g->item_c[i];
            int r1 = r0 + g->item_sr[i] - 1;
            int c1 = c0 + g->item_sc[i] - 1;
            if (up) {
                if (r1 >= cr0) continue;
            } else {
                if (r0 <= cr1) continue;
            }
            if (c1 < cc0 || c0 > cc1) continue; /* prefer aligned column */
            int dx = ii_iabs((c0 + c1) - ccenter);
            int row_key = up ? r1 : r0;
            bool better = up ? (row_key > b1 || (row_key == b1 && dx < b2))
                             : (row_key < b1 || (row_key == b1 && dx < b2));
            if (better) { b1 = row_key; b2 = dx; best = i; }
        }
        if (best < 0) {
            for (int i = 0; i < g->count; i++) {
                if (i == cur) continue;
                int r0 = g->item_r[i], c0 = g->item_c[i];
                int r1 = r0 + g->item_sr[i] - 1;
                int c1 = c0 + g->item_sc[i] - 1;
                if (up) {
                    if (r1 >= cr0) continue;
                } else {
                    if (r0 <= cr1) continue;
                }
                int dx = ii_iabs((c0 + c1) - ccenter);
                int row_key = up ? r1 : r0;
                bool better = up ? (row_key > b1 || (row_key == b1 && dx < b2))
                                 : (row_key < b1 || (row_key == b1 && dx < b2));
                if (better) { b1 = row_key; b2 = dx; best = i; }
            }
        }
        if (best >= 0) return g->item_idx[best];
        if (!up && cr1 >= g->rows - 1 && to_dock) *to_dock = true;
        return g->sel;
    }
    return g->sel;
}

static bool ii_platform_has_games(App *app, const char *pid)
{
    if (!app || !pid || !*pid) return false;
    for (int i = 0; i < app->library.game_count; i++) {
        Game *g = &app->library.games[i];
        if (!g->hidden && g->platform_id && strcmp(g->platform_id, pid) == 0)
            return true;
    }
    return false;
}

static void ii_build_platforms(App *app)
{
    I.top_count = 0;
    I.top_platform[I.top_count++] = -1;
    if (!app) return;
    for (int i = 0; i < app->library.platform_count &&
                    I.top_count < II_MAX_PLATFORMS; i++) {
        Platform *p = &app->library.platforms[i];
        if (!p->id || !p->id[0]) continue;
        if (!ii_platform_has_games(app, p->id)) continue;
        I.top_platform[I.top_count++] = i;
    }
}

static int ii_top_current(const App *app)
{
    (void)app;
    if (I.mode != II_MODE_PLATFORM || !I.platform_id[0]) return 0;
    for (int i = 0; i < I.top_count; i++) {
        if (I.top_platform[i] >= 0 && app) {
            const char *pid = app->library.platforms[I.top_platform[i]].id;
            if (pid && strcmp(pid, I.platform_id) == 0) return i;
        }
    }
    return 0;
}

static void ii_cycle_platform(App *app, int dir)
{
    if (!app) return;
    ii_build_platforms(app);
    if (I.top_count <= 1) return;
    int cur = ii_top_current(app);
    int next = (cur + dir + I.top_count) % I.top_count;
    I.top_index = next;
    int pi = I.top_platform[next];
    if (pi < 0) {
        I.mode = II_MODE_ALL;
        I.platform_id[0] = '\0';
    } else if (pi < app->library.platform_count) {
        const char *pid = app->library.platforms[pi].id;
        I.mode = II_MODE_PLATFORM;
        snprintf(I.platform_id, sizeof(I.platform_id), "%s", pid ? pid : "");
    }
    I.selected = 0;
    I.zone = II_ZONE_GRID;
    audio_play(SND_NAV);
    app_rebuild(app);
}

static void ii_open_search(App *app)
{
    app->modal = MODAL_SEARCH;
    app->search_buf[0] = '\0';
    app->search_focus = 0;
    ui_set_input_active(true);
    ui_build_modal(app);
}

static void ii_update_status(App *app)
{
    if (!app || !I.clock || !lv_obj_is_valid(I.clock)) return;
    time_t t = time(NULL);
    struct tm tmv;
    if (localtime_r(&t, &tmv)) {
        char clock_s[16] = "--:--";
        char date_s[16] = "--/--";
        strftime(clock_s, sizeof(clock_s), "%H:%M", &tmv);
        strftime(date_s, sizeof(date_s), "%m/%d", &tmv);
        if (strcmp(clock_s, I.last_clock) != 0) {
            snprintf(I.last_clock, sizeof(I.last_clock), "%s", clock_s);
            lv_label_set_text(I.clock, clock_s);
        }
        if (I.date_label && lv_obj_is_valid(I.date_label) &&
            strcmp(date_s, I.last_date) != 0) {
            snprintf(I.last_date, sizeof(I.last_date), "%s", date_s);
            lv_label_set_text(I.date_label, date_s);
        }
    }
    int batt = app->sys.battery;
    bool full = app->sys.full || batt >= 100;
    bool charging = (app->sys.plugged || app->sys.charging) && !full;
    int charging_i = charging ? 1 : 0;
    if (batt != I.last_batt || charging_i != I.last_charging) {
        I.last_batt = batt;
        I.last_charging = charging_i;
        char bs[16] = "--";
        if (batt >= 0 && batt <= 100) snprintf(bs, sizeof(bs), "%d%%", batt);
        if (I.batt_label && lv_obj_is_valid(I.batt_label))
            lv_label_set_text(I.batt_label, bs);
        uint32_t bc = charging ? 0xFF32D583
                               : (full ? 0xFF4CD97B
                                       : (batt >= 0 && batt <= 20 ? 0xFFFF6B6B
                                        : (PAL.is_light ? 0xFF172033
                                                        : 0xFFFFFFFF)));
        lv_opa_t bopa = batt < 0 ? 130 : 255;
        if (I.batt_icon && lv_obj_is_valid(I.batt_icon)) {
            lv_obj_set_style_image_recolor(I.batt_icon, lv_color_hex(bc), 0);
            lv_obj_set_style_image_opa(I.batt_icon, bopa, 0);
        }
        if (I.batt_fill && lv_obj_is_valid(I.batt_fill)) {
            int pct = batt < 0 ? 0 : batt;
            if (pct > 100) pct = 100;
            int fw = (I.batt_fill_maxw * pct + 50) / 100;
            if (pct > 0 && fw < 2) fw = 2;
            if (fw <= 0) {
                lv_obj_add_flag(I.batt_fill, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_remove_flag(I.batt_fill, LV_OBJ_FLAG_HIDDEN);
                lv_obj_set_width(I.batt_fill, fw);
            }
            lv_obj_set_style_bg_color(I.batt_fill, lv_color_hex(bc), 0);
            lv_obj_set_style_bg_opa(I.batt_fill, bopa, 0);
        }
    }
}

static void ii_draw_backdrop(lv_obj_t *root, int W, int H, float U,
                             const App *app, const Game *g, const IiSkin *k)
{
    (void)U;
    (void)g;
    uint32_t top = k->light ? 0xFFE7F0FF : 0xFF070C1A;
    uint32_t bot = k->light ? 0xFFDBE8FF : 0xFF111B38;
    lv_obj_t *bg = lh_box(root, 0, 0, W, H, 0, top, LV_OPA_COVER);
    lv_obj_set_style_bg_grad_color(bg, lv_color_hex(bot), 0);
    lv_obj_set_style_bg_grad_dir(bg, LV_GRAD_DIR_VER, 0);
    lv_obj_remove_flag(bg, LV_OBJ_FLAG_CLICKABLE);
    lh_draw_wallpaper((App *)app, root, W, H,
                      app ? app->config.bg_dim : 40, true);
}

static void ii_activate_dock(App *app, int idx)
{
    if (!app || idx < 0 || idx >= II_DOCK_COUNT) return;
    I.dock_index = idx;
    switch (idx) {
        case II_DOCK_HOME:
            I.mode = II_MODE_ALL;
            I.platform_id[0] = '\0';
            I.selected = 0;
            I.zone = II_ZONE_GRID;
            audio_play(SND_NAV);
            app_rebuild(app);
            break;
        case II_DOCK_GAMES:
            audio_play(SND_ENTER);
            app_enter_collection(app, "all");
            break;
        case II_DOCK_FAVORITES:
            audio_play(SND_ENTER);
            app_goto_screen(app, SCREEN_FAVORITES);
            break;
        case II_DOCK_APPS:
            audio_play(SND_ENTER);
            app_goto_screen(app, SCREEN_APPS);
            break;
        case II_DOCK_GALLERY:
            audio_play(SND_ENTER);
            app_goto_screen(app, SCREEN_GALLERY);
            break;
        case II_DOCK_STORE:
            audio_play(SND_ENTER);
            app_goto_screen(app, SCREEN_STORE);
            break;
        case II_DOCK_FILES:
            audio_play(SND_ENTER);
            app_goto_screen(app, SCREEN_FILES);
            break;
        case II_DOCK_SETTINGS:
            audio_play(SND_ENTER);
            app_goto_screen(app, SCREEN_SETTINGS);
            break;
        default:
            break;
    }
}

static bool ii_focus_grid_inplace(App *app, GameList *list, Game *hero,
                                  const IiGrid *grid, int next);

static void ii_tile_clicked(lv_event_t *e)
{
    App *app = (App *)lv_event_get_user_data(e);
    if (!app) return;
    if (I.grid_override) return;
    if (I.drag_animating || I.drag_tracking || I.drag_locked) return;
    int idx = (int)(intptr_t)lv_obj_get_user_data((lv_obj_t *)lv_event_get_target(e));
    GameList list;
    ii_collect(app, &list);
    Game *hero = ii_recent_game(&list);
    if (!hero && list.count > 0) hero = list.items[0];
    Game *g = ii_item_game(&list, hero, idx);
    if (!g) { game_list_free(&list); return; }
    if (idx == I.selected) {
        game_list_free(&list);
        audio_play(SND_ENTER);
        app_launch_game(app, g);
        return;
    }
    I.zone = II_ZONE_GRID;
    IiGrid grid;
    ii_grid_init(&grid, &list, hero, I.selected, I.cols, I.rows);
    if (ii_focus_grid_inplace(app, &list, hero, &grid, idx)) {
        game_list_free(&list);
        audio_play(SND_NAV);
        return;
    }
    I.selected = idx;
    game_list_free(&list);
    audio_play(SND_NAV);
    app_rebuild(app);
}

static void ii_dock_clicked(lv_event_t *e)
{
    App *app = (App *)lv_event_get_user_data(e);
    if (!app) return;
    int idx = (int)(intptr_t)lv_obj_get_user_data((lv_obj_t *)lv_event_get_target(e));
    I.zone = II_ZONE_DOCK;
    ii_activate_dock(app, idx);
}

static void ii_platform_clicked(lv_event_t *e)
{
    App *app = (App *)lv_event_get_user_data(e);
    if (!app) return;
    ii_cycle_platform(app, 1);
}

static const char *ii_platform_label(App *app)
{
    if (I.mode == II_MODE_PLATFORM && I.platform_id[0]) {
        const char *name = lh_platform_name(app, I.platform_id);
        if (name && name[0]) return name;
    }
    return "全部游戏";
}

static lv_obj_t *ii_badge(lv_obj_t *parent, int x, int y, int w, int h,
                          float U, const char *text)
{
    lv_obj_t *b = lh_box(parent, x, y, w, h, lh_px(8 * U), 0xFFFFFFFF,
                         LV_OPA_COVER);
    lv_obj_set_style_shadow_width(b, lh_px(8 * U), 0);
    lv_obj_set_style_shadow_color(b, lv_color_hex(0x000000), 0);
    lv_obj_set_style_shadow_opa(b, 70, 0);
    lh_label(b, text, FONT_XS, 0xFF172033, 255, 0, 0, w, h,
             LV_TEXT_ALIGN_CENTER);
    return b;
}

static void ii_make_hint(App *app, char *out, size_t out_size,
                         const char *tok, const char *zh)
{
    char fmt[192];
    snprintf(fmt, sizeof(fmt), "%s %s", tok, zh ? tr(zh) : "");
    ui_button_hint(app, out, out_size, fmt);
}

/* Apply the selected/resting border and shadow to a cover tile.  Used both
 * when creating the page and when moving the grid focus in place. */
static void ii_apply_tile_focus_style(lv_obj_t *tile, int border_style,
                                      bool selected, const IiSkin *k, float U)
{
    if (!tile) return;
    if (border_style < 0 || border_style > 2) border_style = 0;
    int bw = selected ? lh_px(4 * U) : lh_px(2 * U);
    if (bw < 1) bw = 1;
    if (border_style == 0) {
        lv_obj_set_style_border_width(tile, bw, 0);
        lv_obj_set_style_border_color(
            tile, lv_color_hex(selected ? k->accent
                                        : (k->light ? 0xFFFFFFFF : 0x99FFFFFF)),
            0);
        lv_obj_set_style_border_opa(tile, selected ? 255
                                                   : (k->light ? 235 : 150), 0);
    } else {
        lv_obj_set_style_border_width(tile, 0, 0);
    }
    lv_obj_set_style_shadow_width(tile, lh_px((float)(selected ? 26 : 12) * U),
                                  0);
    lv_obj_set_style_shadow_offset_y(tile, lh_px(6 * U), 0);
    lv_obj_set_style_shadow_color(
        tile, lv_color_hex(selected ? k->accent : 0x000000), 0);
    lv_obj_set_style_shadow_opa(tile, selected ? 175
                                               : (k->light ? 45 : 85), 0);
}

static lv_obj_t *ii_draw_tile(App *app, lv_obj_t *parent, const Game *g,
                              int x, int y, int w, int h, int radius,
                              bool hero, bool selected, const IiSkin *k,
                              float U, int item_idx)
{
    int border_style = app ? app->config.icon_border : 0;
    if (border_style < 0 || border_style > 2) border_style = 0;
    if (border_style == 1) {
        int rp = selected ? lh_px(5 * U) : lh_px(3 * U);
        if (rp < 2) rp = 2;
        lv_obj_t *ring = lh_box(parent, x - rp, y - rp, w + rp * 2,
                                h + rp * 2, radius + rp, k->accent,
                                selected ? 255 : (k->light ? 200 : 150));
        lv_obj_set_style_bg_grad_color(ring, lv_color_hex(k->accent2), 0);
        lv_obj_set_style_bg_grad_dir(ring, LV_GRAD_DIR_HOR, 0);
        lv_obj_remove_flag(ring, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_t *tile = lh_cover_cached(parent, g, x, y, w, h, radius, false,
                                     false, FONT_XXL, 0xFFFFFFFF);
    lv_obj_set_style_clip_corner(tile, true, 0);
    lv_obj_set_style_bg_color(tile, lv_color_hex(k->tile_bg), 0);
    if (hero) {
        lv_obj_t *shade = lh_box(tile, 0, 0, w, h, radius, 0x000000,
                                 k->light ? 44 : 70);
        lv_obj_remove_flag(shade, LV_OBJ_FLAG_CLICKABLE);
        int pad = lh_px(16 * U);
        if (pad < 6) pad = 6;
        int minwh_h = w < h ? w : h;
        int thumb_s = (int)((float)minwh_h * 0.40f);
        if (thumb_s > h - pad * 2) thumb_s = h - pad * 2;
        if (thumb_s < 24) thumb_s = 24;
        int ty = h - pad - thumb_s;
        if (ty < pad) ty = pad;
        lv_obj_t *thumb = lh_cover_cached(tile, g, pad, ty, thumb_s, thumb_s,
                                          lh_px(14 * U), false, false, FONT_LG,
                                          0xFFFFFFFF);
        lv_obj_set_style_border_width(thumb, lh_px(2 * U) > 1 ?
                                              lh_px(2 * U) : 1, 0);
        lv_obj_set_style_border_color(thumb, lv_color_hex(0xCCFFFFFF), 0);
        lv_obj_set_style_border_opa(thumb, 230, 0);
        lv_obj_set_style_shadow_width(thumb, lh_px(12 * U), 0);
        lv_obj_set_style_shadow_color(thumb, lv_color_hex(0x000000), 0);
        lv_obj_set_style_shadow_opa(thumb, 120, 0);
        char hint[160];
        const char *verb = g && g->last_played > 0 ? "继续游玩" : "开始游戏";
        ii_make_hint(app, hint, sizeof(hint), "{A}", verb);
        int pill_h = lh_px(42 * U);
        if (pill_h < 24) pill_h = 24;
        int pill_w = ui_text_width(hint, (int)strlen(hint), FONT_SM, 0) +
                     lh_px(34 * U);
        int max_w = w - pad * 2 - thumb_s - lh_px(14 * U);
        if (max_w < lh_px(130 * U)) max_w = w - pad * 2;
        if (pill_w > max_w) pill_w = max_w;
        if (pill_w < lh_px(60 * U)) pill_w = lh_px(60 * U);
        int px = w - pad - pill_w;
        int min_px = pad + thumb_s + lh_px(10 * U);
        if (px < min_px) px = min_px;
        if (px + pill_w > w - pad) px = w - pad - pill_w;
        int py = h - pad - pill_h;
        lv_obj_t *pill = ii_panel(tile, px, py, pill_w, pill_h, pill_h / 2,
                                  0xCC0B1224, LV_OPA_COVER, 0xFFFFFFFF, 170,
                                  1, lh_px(10 * U), 80);
        lh_label(pill, hint, FONT_SM, 0xFFFFFFFF, 255, 0, 0, pill_w, pill_h,
                 LV_TEXT_ALIGN_CENTER);
    }
    ii_apply_tile_focus_style(tile, border_style, selected, k, U);
    lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(tile, ii_tile_clicked, LV_EVENT_CLICKED, app);
    lv_obj_set_user_data(tile, (void *)(intptr_t)item_idx);
    return tile;
}

static void ii_page_slide_exec(void *var, int32_t v)
{
    lv_obj_t *o = (lv_obj_t *)var;
    if (o && lv_obj_is_valid(o)) lv_obj_set_style_translate_x(o, v, 0);
}

/* Fill the centre title pill for the focused game or dock entry.  Children
 * live inside the pill with pill-relative coordinates so the same code can
 * refresh the title in place without rebuilding the page. */
static lv_obj_t *ii_title_label_create(lv_obj_t *parent, const char *text,
                                       uint32_t color, lv_opa_t opa,
                                       int x, int y, int w, int h)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_remove_style_all(l);
    lv_label_set_text(l, text ? text : "");
    lv_obj_set_style_text_font(l, FONT_XL, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_style_text_opa(l, opa, 0);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(l, x, y);
    lv_obj_set_size(l, w, h);
    return l;
}

static void ii_set_title_content(App *app, const IiSkin *k, Game *sel_game,
                                 bool dock_focus)
{
    (void)app;
    if (!I.title_pill || !lv_obj_is_valid(I.title_pill)) return;
    int w = I.title_w - I.title_pad * 2;
    int h = I.title_h;
    if (w < 1) w = 1;
    int lh = FONT_XL ? FONT_XL->line_height : h;
    if (lh < 1) lh = h;
    int ty = (h - lh) / 2;
    if (ty < 0) ty = 0;
    if (dock_focus) {
        const char *txt = II_DOCK_LABELS[I.dock_index];
        if (I.title_label && lv_obj_is_valid(I.title_label) &&
            lv_obj_get_parent(I.title_label) == I.title_pill) {
            const char *cur = lv_label_get_text(I.title_label);
            if (!cur || strcmp(cur, txt) != 0)
                lv_label_set_text(I.title_label, txt);
            lv_obj_set_style_text_color(I.title_label, lv_color_hex(k->text), 0);
            lv_obj_set_style_text_opa(I.title_label, 255, 0);
            lv_obj_set_pos(I.title_label, I.title_pad, ty);
            lv_obj_set_size(I.title_label, w, lh);
        } else {
            lv_obj_clean(I.title_pill);
            I.title_label = ii_title_label_create(I.title_pill, txt, k->text,
                                                  255, I.title_pad, ty,
                                                  w, lh);
        }
        I.title_is_dock = true;
        return;
    }
    if (sel_game && !sel_game->fixed) {
        const char *txt = tr(lh_game_name(sel_game));
        int tw = ui_text_width(txt, (int)strlen(txt), FONT_XL, 0);
        if (tw > w) tw = w;
        if (tw < 1) tw = 1;
        int tx = I.title_pad + (w - tw) / 2;
        if (I.title_label && lv_obj_is_valid(I.title_label) &&
            lv_obj_get_parent(I.title_label) == I.title_pill) {
            const char *cur = lv_label_get_text(I.title_label);
            if (!cur || strcmp(cur, txt) != 0)
                lv_label_set_text(I.title_label, txt);
            lv_obj_set_style_text_color(I.title_label, lv_color_hex(k->text), 0);
            lv_obj_set_style_text_opa(I.title_label, 255, 0);
            lv_obj_set_pos(I.title_label, tx, ty);
            lv_obj_set_size(I.title_label, tw, lh);
        } else {
            lv_obj_clean(I.title_pill);
            I.title_label = ii_title_label_create(I.title_pill, txt, k->text,
                                                  255, tx, ty, tw, lh);
        }
        I.title_is_dock = false;
        return;
    }
    lv_obj_clean(I.title_pill);
    if (sel_game) {
        lh_title_with_lock(I.title_pill, sel_game, lh_game_name(sel_game),
                           FONT_XL, k->text, 255, I.title_pad, 0, w, h,
                           LV_TEXT_ALIGN_CENTER);
        I.title_label = NULL;
    } else {
        I.title_label = ii_title_label_create(I.title_pill, "还没有游戏",
                                              k->muted, 230, I.title_pad, ty,
                                              w, lh);
    }
    I.title_is_dock = false;
}

/* Draw the tiles of one IiGrid page into a layer (coordinates relative to the
 * grid panel).  When record is true the widget pointers are cached for
 * in-place focus changes or layer swaps. */
static void ii_render_grid_tiles(App *app, lv_obj_t *layer, const GameList *list,
                                 Game *hero, const IiGrid *grid,
                                 const IiSkin *k, float U, bool record,
                                 bool allow_select,
                                 lv_obj_t **out_objs, int *out_items,
                                 Game **out_games, int *out_count)
{
    if (!layer || !grid || !list) return;
    if (record && out_objs && out_items) {
        memset(out_objs, 0, sizeof(lv_obj_t *) * (size_t)(II_MAX_COLS * II_MAX_ROWS));
        memset(out_items, 0, sizeof(int) * (size_t)(II_MAX_COLS * II_MAX_ROWS));
        if (out_games)
            memset(out_games, 0, sizeof(Game *) * (size_t)(II_MAX_COLS * II_MAX_ROWS));
    }
    for (int local = 0; local < grid->count; local++) {
        int r = grid->item_r[local];
        int c = grid->item_c[local];
        int sc = grid->item_sc[local];
        int sr = grid->item_sr[local];
        int item_idx = grid->item_idx[local];
        Game *g = ii_item_game(list, hero, item_idx);
        if (!g) continue;
        int x = I.grid_inner_x + c * (I.grid_tile_w + I.grid_tgap);
        int y = I.grid_gy0 + r * (I.grid_tile_w + I.grid_tgap);
        int w = sc * I.grid_tile_w + (sc - 1) * I.grid_tgap;
        int h = sr * I.grid_tile_w + (sr - 1) * I.grid_tgap;
        int minwh = w < h ? w : h;
        int radius = (int)((float)minwh * 0.14f);
        if (radius < 6) radius = 6;
        if (radius > I.grid_radius_cap) radius = I.grid_radius_cap;
        bool is_hero = (grid->page == 0 && hero && item_idx == 0 &&
                        g->icon_size <= 0 && sc == 2 && sr == 2);
        bool sel = allow_select && item_idx == I.selected &&
                   I.zone == II_ZONE_GRID;
        lv_obj_t *tile = ii_draw_tile(app, layer, g, x - I.grid_panel_x,
                                      y - I.grid_panel_y, w, h, radius,
                                      is_hero, sel, k, U, item_idx);
        if (record && out_objs && out_items) {
            out_objs[local] = tile;
            out_items[local] = item_idx;
            if (out_games) out_games[local] = g;
        }
    }
    if (record && out_count) *out_count = grid->count;
}

static lv_indev_t *ii_pointer_indev(void)
{
    for (lv_indev_t *i = lv_indev_get_next(NULL); i; i = lv_indev_get_next(i))
        if (lv_indev_get_type(i) == LV_INDEV_TYPE_POINTER) return i;
    return NULL;
}

/* Rebuild the page indicator dots inside their own container so a page swap
 * can update them without touching the rest of the home screen. */
static void ii_draw_dots(App *app, const IiSkin *k, int page, int pages)
{
    (void)app;
    if (!I.dots_layer || !lv_obj_is_valid(I.dots_layer)) return;
    lv_obj_clean(I.dots_layer);
    if (pages <= 1) return;
    int visible = pages < 7 ? pages : 7;
    int start = page - visible / 2;
    if (start < 0) start = 0;
    if (start + visible > pages) start = pages - visible;
    int dot = lh_px(10 * I.tile_U);
    if (dot < 5) dot = 5;
    int dgap = lh_px(14 * I.tile_U);
    if (dgap < 6) dgap = 6;
    int act_w = dot * 2 + lh_px(4 * I.tile_U);
    int total_w = 0;
    for (int i = 0; i < visible; i++)
        total_w += ((start + i) == page ? act_w : dot) + dgap;
    total_w -= dgap;
    int box_x = (I.screen_w - total_w) / 2;
    int dy = (I.page_dots_h - dot) / 2;
    lv_obj_set_pos(I.dots_layer, box_x, I.page_dots_y);
    lv_obj_set_size(I.dots_layer, total_w, I.page_dots_h);
    int dx = 0;
    for (int i = 0; i < visible; i++) {
        bool active = (start + i) == page;
        int w = active ? act_w : dot;
        lh_box(I.dots_layer, dx, dy, w, dot, dot / 2,
               active ? k->accent : (k->light ? 0x55607090 : 0x66FFFFFF),
               LV_OPA_COVER);
        dx += w + dgap;
    }
}

static int ii_cache_idx_off(int off)
{
    return off > 0 ? II_CACHE_DEPTH + off - 1 : II_CACHE_DEPTH + off;
}

static int ii_cache_off_idx(int idx)
{
    return idx >= II_CACHE_DEPTH ? idx - II_CACHE_DEPTH + 1
                                 : idx - II_CACHE_DEPTH;
}

static void ii_drag_apply_layers(int x)
{
    if (I.grid_layer && lv_obj_is_valid(I.grid_layer))
        lv_obj_set_style_translate_x(I.grid_layer, x, 0);
    IiSidePage *sp = &I.side_cache[ii_cache_idx_off(-1)];
    if (sp->ready && sp->layer && lv_obj_is_valid(sp->layer))
        lv_obj_set_style_translate_x(sp->layer, x - I.grid_panel_w, 0);
    IiSidePage *sn = &I.side_cache[ii_cache_idx_off(1)];
    if (sn->ready && sn->layer && lv_obj_is_valid(sn->layer))
        lv_obj_set_style_translate_x(sn->layer, x + I.grid_panel_w, 0);
}

static void ii_drag_anim_exec(void *var, int32_t v)
{
    (void)var;
    I.drag_offset = v;
    if (I.gpu_drag) present_page_slide_offset((float)v);
    else ii_drag_apply_layers(v);
}

/* Shadows are expensive in the software renderer; drop them from the moving
 * page layers during a fallback (non-GPU) drag and restore them later. */
static void ii_drag_shadows(App *app, bool enable)
{
    if (!app) return;
    int border_style = app->config.icon_border;
    if (border_style < 0 || border_style > 2) border_style = 0;
    IiSkin k;
    ii_skin(&k, app);
    lv_obj_t *layers[3] = {
        I.grid_layer,
        I.side_cache[ii_cache_idx_off(-1)].layer,
        I.side_cache[ii_cache_idx_off(1)].layer
    };
    for (int li = 0; li < 3; li++) {
        lv_obj_t *layer = layers[li];
        if (!layer || !lv_obj_is_valid(layer)) continue;
        if (li == 1 && !I.side_cache[ii_cache_idx_off(-1)].ready) continue;
        if (li == 2 && !I.side_cache[ii_cache_idx_off(1)].ready) continue;
        uint32_t n = lv_obj_get_child_count(layer);
        for (uint32_t i = 0; i < n; i++) {
            lv_obj_t *tile = lv_obj_get_child(layer, (int32_t)i);
            if (!tile || !lv_obj_is_valid(tile)) continue;
            if (!enable) {
                lv_obj_set_style_shadow_width(tile, 0, 0);
            } else {
                int item_idx = (int)(intptr_t)lv_obj_get_user_data(tile);
                bool selected = (li == 0 && item_idx == I.selected &&
                                 I.zone == II_ZONE_GRID);
                ii_apply_tile_focus_style(tile, border_style, selected, &k,
                                          I.tile_U);
            }
        }
    }
}

static void ii_page_reset_side(IiSidePage *s)
{
    if (!s) return;
    s->ready = false;
    s->count = 0;
    s->target = -1;
    s->prev_item = -1;
    s->next_item = -1;
    memset(s->tiles, 0, sizeof(s->tiles));
    memset(s->items, 0, sizeof(s->items));
    if (s->layer && lv_obj_is_valid(s->layer)) {
        lv_obj_clean(s->layer);
        lv_obj_add_flag(s->layer, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_style_translate_x(s->layer, 0, 0);
    }
}

static bool ii_inval_suppress(void)
{
    lv_display_t *disp = lv_display_get_default();
    if (!disp) return false;
    bool was = lv_display_is_invalidation_enabled(disp);
    if (was) lv_display_enable_invalidation(disp, false);
    return was;
}

static void ii_inval_restore(bool was)
{
    if (!was) return;
    lv_display_t *disp = lv_display_get_default();
    if (disp) lv_display_enable_invalidation(disp, true);
}

/* Build the widget layer for any page identified by its first selected item. */
static bool ii_prepare_page_struct(App *app, IiSidePage *s, int target)
{
    if (!app || !s || !s->layer || target < 0) return false;
    if (s->ready && s->target == target) return true;
    GameList list;
    ii_collect(app, &list);
    Game *hero = ii_recent_game(&list);
    if (!hero && list.count > 0) hero = list.items[0];
    IiGrid pg;
    ii_grid_init(&pg, &list, hero, target, I.cols, I.rows);
    IiSkin k;
    ii_skin(&k, app);
    lv_obj_clean(s->layer);
    memset(s->tiles, 0, sizeof(s->tiles));
    memset(s->items, 0, sizeof(s->items));
    memset(s->games, 0, sizeof(s->games));
    s->count = 0;
    ii_render_grid_tiles(app, s->layer, &list, hero, &pg, &k, I.tile_U,
                         true, false, s->tiles, s->items, s->games,
                         &s->count);
    game_list_free(&list);
    if (s->count <= 0) {
        s->ready = false;
        return false;
    }
    s->ready = true;
    s->target = target;
    s->prev_item = pg.prev_item;
    s->next_item = pg.next_item;
    lv_obj_set_style_translate_x(s->layer, 0, 0);
    lv_obj_add_flag(s->layer, LV_OBJ_FLAG_HIDDEN);
    return true;
}

/* Lazily build the widget layer for the adjacent page. */
static bool ii_prepare_side(App *app, int dir)
{
    IiSidePage *s = &I.side_cache[ii_cache_idx_off(dir > 0 ? 1 : -1)];
    int target = dir > 0 ? I.grid_next_item : I.grid_prev_item;
    return ii_prepare_page_struct(app, s, target);
}

/* Side cache index for relative page offset in [-D..-1] U [1..D]. */
static IiSidePage *ii_side_by_idx(int idx)
{
    if (idx < 0 || idx >= II_CACHE_SLOTS) return NULL;
    return &I.side_cache[idx];
}


/* Upload the current framebuffer's grid-panel region to a presenter texture
 * slot (-2 = clean panel background). */
/* ── GPU tile-composited iiSU grid ──────────────────────────────────────
 * Pages are lightweight layout lists; tiles are small cached textures drawn
 * directly by the presenter.  No full-page screenshots or page-texture
 * rotation are involved, so a flip only swaps lists and an uncached tile can
 * fall back to a placeholder instead of stalling the gesture. */

static IiPageLayout *ii_layout_side(int idx)
{
    if (idx < 0 || idx >= II_CACHE_SLOTS) return NULL;
    return &I.layouts[idx];
}

static IiPageLayout *ii_layout_by_off(int off)
{
    if (off == 0) return &I.cur_layout;
    return ii_layout_side(ii_cache_idx_off(off));
}

static void ii_tile_cache_clear_presenter(void)
{
    /* Presenter-side reset frees all tile GL textures; just drop our mirror. */
    memset(I.tile_cache, 0, sizeof(I.tile_cache));
    I.tile_cache_count = 0;
    memset(I.cover_tex, 0, sizeof(I.cover_tex));
    I.cover_tex_count = 0;
}

static void ii_layout_queue_covers(IiPageLayout *l)
{
    if (!l || !l->valid || l->covers_queued) return;
    for (int i = 0; i < l->count; i++) {
        IiTileSpec *ts = &l->tiles[i];
        const char *ap = lh_art_path(ts->game, false);
        if (ap && *ap && lh_cover_is_webp(ap))
            lh_cover_prefetch(ap, ts->w, ts->h);
    }
    l->covers_queued = true;
}

static bool ii_layout_build(App *app, int target, IiPageLayout *out)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    if (!app || target < 0) return false;
    GameList *list = ii_collect_cached(app);
    if (!list || target >= list->count || list->count <= 0) return false;
    Game *hero;
    if (!g_grid_cache.valid || g_grid_cache.list_count != list->count ||
        g_grid_cache.cols != I.cols || g_grid_cache.rows != I.rows ||
        g_grid_cache.hero == NULL) {
        hero = ii_recent_game(list);
        if (!hero && list->count > 0) hero = list->items[0];
    } else {
        hero = g_grid_cache.hero;
    }
    IiGrid grid;
    ii_grid_init(&grid, list, hero, target, I.cols, I.rows);
    if (grid.count <= 0 || grid.sel != target) return false;
    out->valid = true;
    out->grid = grid;
    out->target = target;
    out->prev_item = grid.prev_item;
    out->next_item = grid.next_item;
    out->page = grid.page;
    out->count = 0;
    for (int li = 0; li < grid.count && out->count < II_MAX_COLS * II_MAX_ROWS;
         li++) {
        int item_idx = grid.item_idx[li];
        Game *g = (g_grid_cache.order && item_idx >= 0 &&
                   item_idx < g_grid_cache.total) ?
                  g_grid_cache.order[item_idx] : NULL;
        if (!g) continue;
        int r = grid.item_r[li], c = grid.item_c[li];
        int sc = grid.item_sc[li], sr = grid.item_sr[li];
        int w = sc * I.grid_tile_w + (sc - 1) * I.grid_tgap;
        int h = sr * I.grid_tile_w + (sr - 1) * I.grid_tgap;
        int minwh = w < h ? w : h;
        int radius = (int)((float)minwh * 0.14f);
        if (radius < 6) radius = 6;
        if (radius > I.grid_radius_cap) radius = I.grid_radius_cap;
        IiTileSpec *ts = &out->tiles[out->count++];
        ts->game = g;
        ts->item_idx = item_idx;
        ts->x = I.grid_inner_x - I.grid_panel_x +
                c * (I.grid_tile_w + I.grid_tgap);
        ts->y = I.grid_gy0 - I.grid_panel_y +
                r * (I.grid_tile_w + I.grid_tgap);
        ts->w = w;
        ts->h = h;
        ts->radius = radius;
        ts->hero = (grid.page == 0 && hero && item_idx == 0 &&
                    g->icon_size <= 0 && sc == 2 && sr == 2);
    }
    if (out->count <= 0) {
        memset(out, 0, sizeof(*out));
        return false;
    }
    return true;
}

static bool ii_layout_ensure(App *app, int off)
{
    if (!app) return false;
    if (off == 0) {
        if (I.cur_layout.valid) return true;
        return ii_layout_build(app, I.selected, &I.cur_layout);
    }
    int dir = off > 0 ? 1 : -1;
    int dist = off > 0 ? off : -off;
    if (dist > II_CACHE_DEPTH) return false;
    for (int d = 1; d <= dist; d++) {
        int o = dir * d;
        IiPageLayout *l = ii_layout_by_off(o);
        if (!l) return false;
        if (l->valid) continue;
        IiPageLayout *closer = ii_layout_by_off(o - dir);
        if (!closer || !closer->valid) return false;
        int target = dir > 0 ? closer->next_item : closer->prev_item;
        if (target < 0) return false;
        if (!ii_layout_build(app, target, l)) return false;
    }
    IiPageLayout *res = ii_layout_by_off(off);
    return res && res->valid;
}

static bool ii_tile_find_entry(Game *g, int w, int h, bool hero,
                               IiTileTex **out)
{
    for (int i = 0; i < I.tile_cache_count; i++) {
        IiTileTex *t = &I.tile_cache[i];
        if (t->game == g && t->w == w && t->h == h && t->hero == hero) {
            if (out) *out = t;
            return true;
        }
    }
    return false;
}

static bool ii_tiles_page_ready(const IiPageLayout *l)
{
    if (!l || !l->valid) return false;
    for (int i = 0; i < l->count; i++) {
        const IiTileSpec *ts = &l->tiles[i];
        if (!ii_tile_find_entry(ts->game, ts->w, ts->h, ts->hero, NULL))
            return false;
    }
    return true;
}

/* Straight-alpha src-over blend used to combine the 1-2 child snapshots
 * (ring + tile) into a small per-tile texture. */
static void ii_snap_canvas_blend(uint32_t *dst, int dw, int dh,
                                 const uint32_t *src, int sw, int sh,
                                 int src_stride, int dx, int dy)
{
    if (!dst || !src || sw <= 0 || sh <= 0) return;
    for (int y = 0; y < sh; y++) {
        int ty = dy + y;
        if (ty < 0 || ty >= dh) continue;
        const uint32_t *srow = src + (size_t)y * (size_t)src_stride;
        uint32_t *drow = dst + (size_t)ty * (size_t)dw;
        int x0 = 0, x1 = sw;
        if (dx < 0) x0 = -dx;
        if (dx + x1 > dw) x1 = dw - dx;
        for (int x = x0; x < x1; x++) {
            uint32_t sp = srow[x];
            uint32_t sa = sp >> 24;
            if (!sa) continue;
            uint32_t *dp = &drow[dx + x];
            uint32_t d = *dp;
            uint32_t da = d >> 24;
            if (sa == 255 || da == 0) {
                *dp = sp;
                continue;
            }
            uint32_t ia = 255u - sa;
            uint32_t oa = sa + (da * ia + 127u) / 255u;
            if (!oa) continue;
            uint32_t dr = (d >> 16) & 0xFFu, dg = (d >> 8) & 0xFFu,
                     db = d & 0xFFu;
            uint32_t sr = (sp >> 16) & 0xFFu, sg = (sp >> 8) & 0xFFu,
                     sb = sp & 0xFFu;
            uint32_t wd = (da * ia) / 255u;
            uint32_t orr = (sr * sa + dr * wd) / oa;
            uint32_t og = (sg * sa + dg * wd) / oa;
            uint32_t ob = (sb * sa + db * wd) / oa;
            *dp = (oa << 24) | ((orr & 0xFFu) << 16) |
                  ((og & 0xFFu) << 8) | (ob & 0xFFu);
        }
    }
}

static bool ii_tile_key_protected(Game *g, int w, int h, bool hero)
{
    /* Never evict a tile that belongs to the current page or one of its
     * near neighbours: removing a visible texture makes the presenter fall
     * back to a placeholder for a frame (an icon flashes while background
     * prefetch keeps running). */
    for (int off = -1; off <= 1; off++) {
        IiPageLayout *l = ii_layout_by_off(off);
        if (!l || !l->valid) continue;
        for (int i = 0; i < l->count; i++) {
            const IiTileSpec *ts = &l->tiles[i];
            if (ts->game == g && ts->w == w && ts->h == h &&
                ts->hero == hero)
                return true;
        }
    }
    return false;
}

static bool ii_tile_evict_oldest(void)
{
    int ev = -1;
    uint64_t oldest = 0;
    for (int i = 0; i < I.tile_cache_count; i++) {
        IiTileTex *t = &I.tile_cache[i];
        if (ii_tile_key_protected(t->game, t->w, t->h, t->hero)) continue;
        if (ev < 0 || t->stamp < oldest) {
            ev = i;
            oldest = t->stamp;
        }
    }
    if (ev < 0) return false;
    if (present_page_slide_supported())
        present_page_tile_free(I.tile_cache[ev].id);
    I.tile_cache[ev] = I.tile_cache[I.tile_cache_count - 1];
    memset(&I.tile_cache[I.tile_cache_count - 1], 0, sizeof(I.tile_cache[0]));
    I.tile_cache_count--;
    I.pages_dirty = true;
    return true;
}

static IiCoverTex *ii_cover_find(Game *g, int w, int h)
{
    for (int i = 0; i < I.cover_tex_count; i++) {
        IiCoverTex *t = &I.cover_tex[i];
        if (t->game == g && t->w == w && t->h == h) return t;
    }
    return NULL;
}

static bool ii_cover_protected(Game *g, int w, int h)
{
    for (int off = -1; off <= 1; off++) {
        IiPageLayout *l = ii_layout_by_off(off);
        if (!l || !l->valid) continue;
        for (int i = 0; i < l->count; i++) {
            const IiTileSpec *ts = &l->tiles[i];
            if (ts->game == g && ts->w == w && ts->h == h) return true;
        }
    }
    return false;
}

static bool ii_cover_evict_oldest(void)
{
    int ev = -1;
    uint64_t oldest = 0;
    for (int i = 0; i < I.cover_tex_count; i++) {
        IiCoverTex *t = &I.cover_tex[i];
        if (ii_cover_protected(t->game, t->w, t->h)) continue;
        if (ev < 0 || t->stamp < oldest) {
            ev = i;
            oldest = t->stamp;
        }
    }
    if (ev < 0) return false;
    if (present_page_slide_supported())
        present_page_tile_free(I.cover_tex[ev].id);
    I.cover_tex[ev] = I.cover_tex[I.cover_tex_count - 1];
    memset(&I.cover_tex[I.cover_tex_count - 1], 0, sizeof(I.cover_tex[0]));
    I.cover_tex_count--;
    return true;
}

/* Upload ready pre-scaled cover bitmaps as lightweight fallback tiles while
 * the full LVGL-snapshotted tile textures are still being prepared.  This
 * keeps rapid page flips showing real cover art instead of an empty grid. */
static void ii_cover_prep_tick(App *app, int max_units, uint64_t budget_us)
{
    if (!app || max_units <= 0 || !present_page_slide_supported()) return;
    static const int order[5] = { 0, 1, -1, 2, -2 };
    uint64_t start = ii_now_us();
    int built = 0;
    bool stop = false;
    for (int oi = 0; oi < 5 && !stop; oi++) {
        int off = order[oi];
        IiPageLayout *pl = ii_layout_by_off(off);
        if (!pl || !pl->valid) continue;
        if (!pl->covers_queued) ii_layout_queue_covers(pl);
        for (int i = 0; i < pl->count; i++) {
            const IiTileSpec *ts = &pl->tiles[i];
            if (ii_tile_find_entry(ts->game, ts->w, ts->h, ts->hero, NULL))
                continue;
            if (ii_cover_find(ts->game, ts->w, ts->h)) continue;
            const char *ap = lh_art_path(ts->game, false);
            if (!ap || !*ap || !lh_cover_is_webp(ap)) continue;
            const uint32_t *px = lh_cover_ready_pixels(ap, ts->w, ts->h);
            if (!px) continue; /* already queued by ii_layout_queue_covers */
            if (I.cover_tex_count >= II_COVER_CACHE_MAX &&
                !ii_cover_evict_oldest())
                continue;
            int id = I.next_tile_id++;
            if (id <= 0) id = I.next_tile_id = 1;
            if (!present_page_tile_upload(id, px, ts->w, ts->h, ts->w))
                continue;
            IiCoverTex *t = &I.cover_tex[I.cover_tex_count++];
            memset(t, 0, sizeof(*t));
            t->id = id;
            t->game = ts->game;
            t->w = ts->w;
            t->h = ts->h;
            t->stamp = ++I.tile_stamp;
            if (off >= -1 && off <= 1) I.pages_dirty = true;
            built++;
            if (built >= max_units ||
                ii_now_us() - start >= budget_us) {
                stop = true;
                break;
            }
        }
    }
}

/* Build/snapshot one tile texture.  Returns 1 when built, 0 when its cover
 * is still decoding in the worker, and -1 on failure. */
static int ii_tile_build_one(App *app, const IiTileSpec *ts, bool visible)
{
    if (!app || !ts || !ts->game) return -1;
    if (ii_tile_find_entry(ts->game, ts->w, ts->h, ts->hero, NULL)) return 1;
    const char *ap = lh_art_path(ts->game, false);
    if (ap && *ap && lh_cover_is_webp(ap) &&
        !lh_cover_ready(ap, ts->w, ts->h)) {
        lh_cover_prefetch(ap, ts->w, ts->h);
        return 0;
    }
    if (!I.tile_scratch || !lv_obj_is_valid(I.tile_scratch)) return -1;
    if (I.tile_cache_count >= II_TILE_CACHE_MAX && !ii_tile_evict_oldest())
        return -1;
    IiSkin k;
    ii_skin(&k, app);
    uint32_t before = lv_obj_get_child_count(I.tile_scratch);
    bool inv = ii_inval_suppress();
    ii_draw_tile(app, I.tile_scratch, ts->game, ts->x, ts->y, ts->w, ts->h,
                 ts->radius, ts->hero, false, &k, I.tile_U, ts->item_idx);
    uint32_t after = lv_obj_get_child_count(I.tile_scratch);
    typedef struct {
        lv_draw_buf_t *db;
        lv_obj_t *obj;
        int sw, sh, stride, rx, ry;
    } SnapPart;
    SnapPart parts[8];
    int np = 0;
    int tx_abs = I.grid_panel_x + ts->x;
    int ty_abs = I.grid_panel_y + ts->y;
    int minx = 0, miny = 0, maxx = 0, maxy = 0;
    for (uint32_t ci = before; ci < after && np < 8; ci++) {
        lv_obj_t *ch = lv_obj_get_child(I.tile_scratch, (int32_t)ci);
        if (!ch || !lv_obj_is_valid(ch)) continue;
        lv_draw_buf_t *db = lv_snapshot_take(ch, LV_COLOR_FORMAT_ARGB8888);
        if (!db) continue;
        int sw = (int)db->header.w, sh = (int)db->header.h;
        int stride = (int)(db->header.stride / 4u);
        lv_area_t coords;
        lv_obj_get_coords(ch, &coords);
        int ow = (int)lv_obj_get_width(ch);
        int oh = (int)lv_obj_get_height(ch);
        int ex = sw > ow ? (sw - ow) / 2 : 0;
        int ey = sh > oh ? (sh - oh) / 2 : 0;
        int rx = (int)coords.x1 - ex - tx_abs;
        int ry = (int)coords.y1 - ey - ty_abs;
        parts[np].db = db;
        parts[np].sw = sw;
        parts[np].sh = sh;
        parts[np].stride = stride;
        parts[np].rx = rx;
        parts[np].ry = ry;
        if (np == 0) {
            minx = rx; miny = ry;
            maxx = rx + sw; maxy = ry + sh;
        } else {
            if (rx < minx) minx = rx;
            if (ry < miny) miny = ry;
            if (rx + sw > maxx) maxx = rx + sw;
            if (ry + sh > maxy) maxy = ry + sh;
        }
        np++;
    }
    ii_inval_restore(inv);
    int uw = maxx - minx, uh = maxy - miny;
    if (np <= 0 || uw <= 0 || uh <= 0) {
        for (int i = 0; i < np; i++) lv_draw_buf_destroy(parts[i].db);
        bool inv2 = ii_inval_suppress();
        for (int i = 0; i < np; i++) {
            if (parts[i].obj && lv_obj_is_valid(parts[i].obj))
                lv_obj_delete(parts[i].obj);
        }
        /* delete any leftover children we failed to snapshot */
        inv = ii_inval_suppress();
        while (lv_obj_get_child_count(I.tile_scratch) > before) {
            lv_obj_t *ch = lv_obj_get_child(I.tile_scratch,
                                            (int32_t)lv_obj_get_child_count(I.tile_scratch) - 1);
            if (!ch) break;
            lv_obj_delete(ch);
        }
        ii_inval_restore(inv2);
        return -1;
    }
    uint32_t *canvas = (uint32_t *)calloc((size_t)uw * (size_t)uh, 4u);
    if (!canvas) {
        for (int i = 0; i < np; i++) lv_draw_buf_destroy(parts[i].db);
        inv = ii_inval_suppress();
        while (lv_obj_get_child_count(I.tile_scratch) > before) {
            lv_obj_t *ch = lv_obj_get_child(I.tile_scratch,
                                            (int32_t)lv_obj_get_child_count(I.tile_scratch) - 1);
            if (!ch) break;
            lv_obj_delete(ch);
        }
        ii_inval_restore(inv);
        return -1;
    }
    for (int i = 0; i < np; i++) {
        if (parts[i].db->data)
            ii_snap_canvas_blend(canvas, uw, uh,
                                 (const uint32_t *)parts[i].db->data,
                                 parts[i].sw, parts[i].sh, parts[i].stride,
                                 parts[i].rx - minx, parts[i].ry - miny);
        lv_draw_buf_destroy(parts[i].db);
    }
    int id = I.next_tile_id++;
    if (id <= 0) id = I.next_tile_id = 1;
    bool ok = present_page_slide_supported() &&
              present_page_tile_upload(id, canvas, uw, uh, uw);
    free(canvas);
    inv = ii_inval_suppress();
    while (lv_obj_get_child_count(I.tile_scratch) > before) {
        lv_obj_t *ch = lv_obj_get_child(I.tile_scratch,
                                        (int32_t)lv_obj_get_child_count(I.tile_scratch) - 1);
        if (!ch) break;
        lv_obj_delete(ch);
    }
    ii_inval_restore(inv);
    if (!ok) return -1;
    IiTileTex *t = &I.tile_cache[I.tile_cache_count++];
    memset(t, 0, sizeof(*t));
    t->id = id;
    t->game = ts->game;
    t->w = ts->w;
    t->h = ts->h;
    t->hero = ts->hero;
    t->tex_w = uw;
    t->tex_h = uh;
    t->off_x = minx;
    t->off_y = miny;
    t->stamp = ++I.tile_stamp;
    if (visible) I.pages_dirty = true;
    return 1;
}

/* Push the current/adjacent page tile lists to the presenter. */
static void ii_publish_pages(App *app)
{
    if (!present_page_slide_supported()) {
        I.pages_dirty = false;
        return;
    }
    IiSkin k;
    ii_skin(&k, app);
    uint32_t ph_color = 0xFF000000u |
        (lh_color_mix(k.tile_bg, k.muted, k.light ? 0.22f : 0.16f) & 0xFFFFFFu);
    for (int off = -1; off <= 1; off++) {
        PresentGridTile arr[PRESENT_GRID_MAX_TILES];
        int n = 0;
        IiPageLayout *pl = ii_layout_by_off(off);
        if (pl && pl->valid) {
            for (int i = 0; i < pl->count && n < PRESENT_GRID_MAX_TILES; i++) {
                const IiTileSpec *ts = &pl->tiles[i];
                PresentGridTile *d = &arr[n++];
                IiTileTex *t = NULL;
                IiCoverTex *ct = NULL;
                if (ii_tile_find_entry(ts->game, ts->w, ts->h, ts->hero, &t)) {
                    d->id = t->id;
                    d->x = (float)(ts->x + t->off_x);
                    d->y = (float)(ts->y + t->off_y);
                    d->w = (float)t->tex_w;
                    d->h = (float)t->tex_h;
                    d->radius = 0.0f;
                    d->color = 0;
                } else if ((ct = ii_cover_find(ts->game, ts->w, ts->h))) {
                    d->id = ct->id;
                    d->x = (float)ts->x;
                    d->y = (float)ts->y;
                    d->w = (float)ts->w;
                    d->h = (float)ts->h;
                    d->radius = (float)ts->radius;
                    d->color = 0;
                } else {
                    d->id = 0;
                    d->x = (float)ts->x;
                    d->y = (float)ts->y;
                    d->w = (float)ts->w;
                    d->h = (float)ts->h;
                    d->radius = (float)ts->radius;
                    d->color = ph_color;
                }
            }
        }
        present_grid_page_set(off, n > 0 ? arr : NULL, n);
    }
    I.pages_dirty = false;
}

static void ii_gpu_prep_bg(App *app)
{
    if (I.snap_bg_ok) return;
    if (!app || !I.grid_clip || !lv_obj_is_valid(I.grid_clip)) return;
    if (I.grid_layer && lv_obj_is_valid(I.grid_layer))
        lv_obj_add_flag(I.grid_layer, LV_OBJ_FLAG_HIDDEN);
    for (int si = 0; si < II_CACHE_SLOTS; si++) {
        lv_obj_t *sl = I.side_cache[si].layer;
        if (sl && lv_obj_is_valid(sl))
            lv_obj_add_flag(sl, LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_invalidate(I.grid_clip);
    lv_refr_now(NULL);
    Backend *b = &app->backend;
    bool ok = b->framebuffer && b->width > 0 && b->height > 0 &&
              present_page_slide_supported() &&
              present_grid_bg_upload(b->framebuffer, b->width, b->height,
                                     b->width, I.grid_panel_x, I.grid_panel_y,
                                     I.grid_panel_w, I.grid_panel_h);
    if (I.grid_layer && lv_obj_is_valid(I.grid_layer))
        lv_obj_remove_flag(I.grid_layer, LV_OBJ_FLAG_HIDDEN);
    if (I.grid_clip && lv_obj_is_valid(I.grid_clip))
        lv_obj_invalidate(I.grid_clip);
    if (ok) {
        I.snap_bg_ok = true;
    }
}

static void ii_update_focus_proxy(App *app)
{
    (void)app;
    if (!I.focus_proxy || !lv_obj_is_valid(I.focus_proxy)) return;
    if (!I.cur_layout.valid) return;
    for (int i = 0; i < I.cur_layout.count; i++) {
        const IiTileSpec *ts = &I.cur_layout.tiles[i];
        if (ts->item_idx != I.selected) continue;
        lv_obj_set_pos(I.focus_proxy, I.grid_panel_x + ts->x,
                       I.grid_panel_y + ts->y);
        lv_obj_set_size(I.focus_proxy, ts->w, ts->h);
        lv_obj_set_style_radius(I.focus_proxy, ts->radius, 0);
        if (I.zone == II_ZONE_GRID)
            ui_report_focus_widget(I.focus_proxy);
        return;
    }
}

static void ii_ensure_lv_current_page(App *app)
{
    if (!I.lv_page_dirty) return;
    if (!app || !I.cur_layout.valid || !I.grid_layer ||
        !lv_obj_is_valid(I.grid_layer))
        return;
    GameList list;
    ii_collect(app, &list);
    Game *hero = ii_recent_game(&list);
    if (!hero && list.count > 0) hero = list.items[0];
    IiSkin k;
    ii_skin(&k, app);
    bool inv = ii_inval_suppress();
    lv_obj_clean(I.grid_layer);
    ii_inval_restore(inv);
    I.grid_prev_item = I.cur_layout.prev_item;
    I.grid_next_item = I.cur_layout.next_item;
    ii_render_grid_tiles(app, I.grid_layer, &list, hero, &I.cur_layout.grid,
                         &k, I.tile_U, true, true, I.tile_objs, I.tile_items,
                         I.tile_games, &I.tile_count);
    game_list_free(&list);
    I.lv_page_dirty = false;
}

static void ii_restyle_current_tiles(App *app)
{
    if (!app) return;
    IiSkin k;
    ii_skin(&k, app);
    int bs = app->config.icon_border;
    if (bs < 0 || bs > 2) bs = 0;
    for (int i = 0; i < I.tile_count; i++) {
        lv_obj_t *tile = I.tile_objs[i];
        if (!tile || !lv_obj_is_valid(tile)) continue;
        bool sel = (I.tile_items[i] == I.selected && I.zone == II_ZONE_GRID);
        ii_apply_tile_focus_style(tile, bs, sel, &k, I.tile_U);
    }
}

static bool ii_grid_override_enable(App *app, bool force)
{
    if (!app || I.grid_override || !present_page_slide_supported()) return false;
    if (app->screen != SCREEN_HOME || app->ui_suspended) return false;
    if (lock_screen_ui_visible(app)) return false;
    if (app->modal != MODAL_NONE || app->ui.modal != NULL) return false;
    if (!I.snap_bg_ok || !I.cur_layout.valid) return false;
    if (!I.grid_clip || !lv_obj_is_valid(I.grid_clip) ||
        !I.grid_layer || !lv_obj_is_valid(I.grid_layer))
        return false;
    if (!force && !ii_tiles_page_ready(&I.cur_layout)) return false;
    if (I.pages_dirty) ii_publish_pages(app);
    present_page_slide_geometry(I.grid_panel_x, I.grid_panel_y,
                                I.grid_panel_w, I.grid_panel_h,
                                I.grid_clip_radius);
    present_page_slide_offset(0.0f);
    present_page_slide_show(true);
    if (!present_page_slide_active()) {
        present_page_slide_show(false);
        return false;
    }
    I.grid_override = true;
    return true;
}

static void ii_grid_override_disable(App *app)
{
    if (!I.grid_override) return;
    ii_ensure_lv_current_page(app);
    ii_restyle_current_tiles(app);
    if (I.grid_clip && lv_obj_is_valid(I.grid_clip)) {
        lv_obj_invalidate(I.grid_clip);
        lv_refr_now(NULL);
    }
    present_page_slide_clear();
    present_page_slide_show(false);
    I.grid_override = false;
}

static void ii_gpu_restore_current(App *app)
{
    (void)app;
    I.gpu_drag = false;
    if (I.grid_override && present_page_slide_active()) {
        present_page_slide_offset(0.0f);
        present_page_slide_show(true);
    } else {
        present_page_slide_clear();
    }
}

static bool ii_gpu_start_drag(App *app, int dir)
{
    if (!app || !present_page_slide_supported() || dir == 0) return false;
    if (!I.grid_layer || !lv_obj_is_valid(I.grid_layer) ||
        !I.grid_clip || !lv_obj_is_valid(I.grid_clip) ||
        I.grid_panel_w <= 0 || I.grid_panel_h <= 0)
        return false;
    if (!I.cur_layout.valid && !ii_layout_ensure(app, 0)) return false;
    if (!I.snap_bg_ok) ii_gpu_prep_bg(app);
    if (!I.snap_bg_ok) return false;
    if (I.grid_next_item >= 0) ii_layout_ensure(app, 1);
    if (I.grid_prev_item >= 0) ii_layout_ensure(app, -1);
    if (dir > 0 && I.grid_next_item >= 0 && !ii_layout_ensure(app, 1))
        return false;
    if (dir < 0 && I.grid_prev_item >= 0 && !ii_layout_ensure(app, -1))
        return false;
    if (!I.grid_override) {
        ii_publish_pages(app);
        ii_grid_override_enable(app, true);
    }
    if (!I.grid_override) return false;
    if (!present_page_slide_active()) {
        I.grid_override = false;
        present_page_slide_clear();
        return false;
    }
    present_page_slide_geometry(I.grid_panel_x, I.grid_panel_y,
                                I.grid_panel_w, I.grid_panel_h,
                                I.grid_clip_radius);
    I.gpu_drag = true;
    return true;
}

/* Legacy LVGL layer translation used when the presenter has no GPU page
 * compositing (e.g. software renderer). */
static void ii_drag_prepare_layer(App *app, int dir)
{
    int target = dir > 0 ? I.grid_next_item : I.grid_prev_item;
    if (!app || target < 0) return;
    if (!ii_prepare_side(app, dir)) return;
    IiSidePage *s = &I.side_cache[ii_cache_idx_off(dir > 0 ? 1 : -1)];
    if (!s->layer || !lv_obj_is_valid(s->layer)) return;
    lv_obj_remove_flag(s->layer, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_style_translate_x(
        s->layer, I.drag_offset + (dir > 0 ? I.grid_panel_w : -I.grid_panel_w),
        0);
}

/* Commit a completed GPU page flip by rotating the lightweight page-layout
 * window.  Tile textures are shared/cached by game, so no page bitmap has to
 * be rotated or uploaded here. */
static bool ii_commit_page_inplace(App *app, int dir)
{
    if (!app || (dir != 1 && dir != -1)) return false;
    if (!ii_layout_ensure(app, dir)) {
        return false;
    }
    const int D = II_CACHE_DEPTH;
    IiPageLayout old_cur = I.cur_layout;
    IiPageLayout old_side[II_CACHE_SLOTS];
    for (int i = 0; i < II_CACHE_SLOTS; i++) old_side[i] = I.layouts[i];
    IiPageLayout new_cur = old_side[ii_cache_idx_off(dir)];
    for (int off = -D; off <= D; off++) {
        if (off == 0) continue;
        IiPageLayout *dst = ii_layout_side(ii_cache_idx_off(off));
        if (!dst) continue;
        if (off == -dir) {
            *dst = old_cur;
            dst->target = dir > 0 ? new_cur.prev_item : new_cur.next_item;
            dst->valid = dst->count > 0;
            dst->grid.prev_item = old_cur.prev_item;
            dst->grid.next_item = old_cur.next_item;
            dst->covers_queued = true;
        } else {
            int old_off = off + dir;
            if (old_off >= -D && old_off <= D && old_off != 0) {
                *dst = old_side[ii_cache_idx_off(old_off)];
            } else {
                memset(dst, 0, sizeof(*dst));
            }
        }
    }
    I.cur_layout = new_cur;
    I.selected = I.cur_layout.target;
    I.grid_prev_item = I.cur_layout.prev_item;
    I.grid_next_item = I.cur_layout.next_item;
    if (I.cur_layout.grid.pages > 0) I.page_total = I.cur_layout.grid.pages;
    I.page_index = I.cur_layout.page;
    if (I.page_total > 0) {
        if (I.page_index < 0) I.page_index = 0;
        if (I.page_index >= I.page_total) I.page_index = I.page_total - 1;
    }
    I.lv_page_dirty = true;
    IiSkin k;
    ii_skin(&k, app);
    Game *ng = NULL;
    for (int i = 0; i < I.cur_layout.count; i++) {
        if (I.cur_layout.tiles[i].item_idx == I.selected) {
            ng = I.cur_layout.tiles[i].game;
            break;
        }
    }
    if (!ng) {
        GameList list;
        ii_collect(app, &list);
        Game *hero = ii_recent_game(&list);
        if (!hero && list.count > 0) hero = list.items[0];
        ng = ii_item_game(&list, hero, I.selected);
        game_list_free(&list);
    }
    ii_draw_dots(app, &k, I.page_index, I.page_total);
    ii_set_title_content(app, &k, ng, false);
    I.pages_dirty = true;
    ii_publish_pages(app);
    present_page_slide_offset(0.0f);
    present_page_slide_show(true);
    I.gpu_drag = false;
    I.snap_prep_pending = true;
    I.snap_prep_at = lv_tick_get();
    ii_update_focus_proxy(app);
    return true;
}

static void ii_layout_prepare_tick(App *app)
{
    static const int order[4] = { 1, -1, 2, -2 };
    for (int oi = 0; oi < 4; oi++) {
        int off = order[oi];
        IiPageLayout *l = ii_layout_by_off(off);
        if (!l || l->valid) continue;
        int dir = off > 0 ? 1 : -1;
        IiPageLayout *closer = ii_layout_by_off(off - dir);
        if (!closer || !closer->valid) continue;
        int target = dir > 0 ? closer->next_item : closer->prev_item;
        if (target < 0) continue;
        if (!ii_layout_build(app, target, l)) continue;
        ii_layout_queue_covers(l);
        return; /* one layout per tick keeps idle frames smooth */
    }
}

static void ii_tile_prep_tick(App *app, int max_units, uint64_t budget_us)
{
    if (!app || max_units <= 0) return;
    static const int order[5] = { 0, 1, -1, 2, -2 };
    uint64_t start = ii_now_us();
    int built = 0;
    bool stop = false;
    for (int oi = 0; oi < 5 && !stop; oi++) {
        int off = order[oi];
        IiPageLayout *pl = ii_layout_by_off(off);
        if (!pl || !pl->valid) continue;
        if (!pl->covers_queued) ii_layout_queue_covers(pl);
        bool pending = false;
        for (int i = 0; i < pl->count; i++) {
            const IiTileSpec *ts = &pl->tiles[i];
            if (ii_tile_find_entry(ts->game, ts->w, ts->h, ts->hero, NULL))
                continue;
            bool visible = off >= -1 && off <= 1;
            int r = ii_tile_build_one(app, ts, visible);
            if (r > 0) {
                built++;
                if (built >= max_units ||
                    ii_now_us() - start >= budget_us) {
                    stop = true;
                    break;
                }
            } else if (r == 0) {
                pending = true;
            }
        }
        if (off == 0 && pending) stop = true;
    }
}

static void ii_slide_cache_tick(App *app)
{
    if (!present_page_slide_supported() || !app) return;
    if (lock_screen_ui_visible(app)) {
        lh_cover_set_prefetch_paused(true);
        return;
    }
    if (app->screen != SCREEN_HOME || app->ui_suspended) {
        lh_cover_set_prefetch_paused(true);
        return;
    }
    if (app->modal != MODAL_NONE || app->ui.modal != NULL) {
        lh_cover_set_prefetch_paused(true);
        return;
    }
    if (!I.grid_layer || !I.grid_clip || !lv_obj_is_valid(I.grid_layer) ||
        !lv_obj_is_valid(I.grid_clip) || I.tile_count <= 0) {
        lh_cover_set_prefetch_paused(true);
        return;
    }
    bool touch = I.drag_tracking || I.drag_locked || app->backend.mouse_down;
    bool animating = I.drag_animating || I.gpu_drag;
    bool moving = touch || animating;
    bool ui_anim = present_focus_animating();
    /* Cover decoding runs on a low-priority worker so the next pages' cover
     * fallbacks are ready even through a burst of rapid page flips.  Full
     * LVGL tile snapshots stay idle-only to protect the 120 Hz slide. */
    lh_cover_set_prefetch_paused(false);
    if (I.grid_override && !present_page_slide_active()) {
        I.grid_override = false;
        if (I.grid_clip && lv_obj_is_valid(I.grid_clip))
            lv_obj_invalidate(I.grid_clip);
    }
    uint32_t now = lv_tick_get();
    bool waiting_start = I.snap_prep_pending && !I.snap_bg_ok &&
                         (int32_t)(now - I.snap_prep_at) < 0;
    if (waiting_start) {
        if (I.pages_dirty) ii_publish_pages(app);
        return;
    }
    if (!I.snap_bg_ok && !touch) ii_gpu_prep_bg(app);
    /* Layout lookups are cheap with the page cache; one per frame keeps the
     * upcoming page layouts (and their cover prefetch queue) warm even while
     * the user is flinging through pages. */
    ii_layout_prepare_tick(app);
    /* Cover fallbacks upload on every tick with a tiny budget so a newly
     * visible page shows real art immediately rather than an empty grid. */
    ii_cover_prep_tick(app, moving ? 2 : 4, moving ? 700ull : 1200ull);
    if (I.pages_dirty) ii_publish_pages(app);
    if (!moving && !ui_anim) {
        ii_tile_prep_tick(app, 1, 1800ull);
        if (I.pages_dirty) ii_publish_pages(app);
    }
    if (!moving && !I.grid_override && I.snap_bg_ok &&
        I.cur_layout.valid && ii_tiles_page_ready(&I.cur_layout)) {
        ii_grid_override_enable(app, false);
    }
}

static void ii_handle_grid_tap(App *app, int px, int py)
{
    if (!app || !I.cur_layout.valid) return;
    int lx = px - I.grid_panel_x;
    int ly = py - I.grid_panel_y;
    if (lx < 0 || ly < 0 || lx >= I.grid_panel_w || ly >= I.grid_panel_h)
        return;
    for (int i = 0; i < I.cur_layout.count; i++) {
        const IiTileSpec *ts = &I.cur_layout.tiles[i];
        if (lx < ts->x || lx >= ts->x + ts->w ||
            ly < ts->y || ly >= ts->y + ts->h)
            continue;
        Game *g = ts->game;
        if (!g) return;
        int idx = ts->item_idx;
        if (idx == I.selected) {
            audio_play(SND_ENTER);
            app_launch_game(app, g);
            return;
        }
        I.zone = II_ZONE_GRID;
        I.selected = idx;
        IiSkin k;
        ii_skin(&k, app);
        ii_set_title_content(app, &k, g, false);
        I.lv_page_dirty = true;
        ii_update_focus_proxy(app);
        audio_play(SND_NAV);
        return;
    }
}

/* Interactive horizontal pager for touch/pointer: the grid follows the finger
 * in real time, reveals the adjacent page, honours screen edges with rubber
 * band resistance, and snaps to the nearest page with velocity.  On the GPU
 * path the page images are composited by the presenter and LVGL stays idle
 * while the finger moves. */
static void ii_drag_update(App *app)
{
    if (!app) return;
    /* Read the backend's latest pointer coordinates directly instead of the
     * 30 ms LVGL indev timer: dragging then tracks the finger every frame. */
    bool pressed = app->backend.mouse_down;
    int px = app->backend.mouse_x;
    int py = app->backend.mouse_y;
    uint32_t now = lv_tick_get();

    if (app->modal != MODAL_NONE || app->ui.modal != NULL) {
        bool was_gpu = I.gpu_drag;
        if (I.drag_tracking || I.drag_locked || I.drag_animating || I.gpu_drag) {
            lv_anim_delete(&I, ii_drag_anim_exec);
            I.drag_tracking = false;
            I.drag_locked = false;
            I.drag_animating = false;
            I.drag_commit = 0;
            I.drag_offset = 0;
            I.drag_velocity = 0.0f;
            I.gpu_drag = false;
            I.tap_valid = false;
            if (!was_gpu && !I.grid_override) {
                ii_drag_apply_layers(0);
                if (I.drag_shadows_off) {
                    ii_drag_shadows(app, true);
                    I.drag_shadows_off = false;
                }
                for (int si = 0; si < II_CACHE_SLOTS; si++) {
                    lv_obj_t *sl = I.side_cache[si].layer;
                    if (sl && lv_obj_is_valid(sl))
                        lv_obj_add_flag(sl, LV_OBJ_FLAG_HIDDEN);
                }
            }
        }
        if (I.grid_override) {
            ii_grid_override_disable(app);
        } else if (was_gpu) {
            present_page_slide_clear();
        }
        return;
    }

    if (I.drag_animating) {
        bool expired = (int32_t)(now - I.drag_anim_until) >= 0;
        bool inside_grid = px >= I.grid_panel_x &&
                           px < I.grid_panel_x + I.grid_panel_w &&
                           py >= I.grid_panel_y &&
                           py < I.grid_panel_y + I.grid_panel_h;
        bool interrupt = !expired && pressed && inside_grid;
        if (expired || interrupt) {
            if (interrupt) lv_anim_delete(&I, ii_drag_anim_exec);
            int commit = I.drag_commit;
            I.drag_commit = 0;
            I.drag_animating = false;
            if (I.gpu_drag) {
                bool done = false;
                if (commit != 0) {
                    int target = commit > 0 ? I.grid_next_item : I.grid_prev_item;
                    if (ii_commit_page_inplace(app, commit)) {
                        done = true;
                    } else {
                        present_page_slide_clear();
                        present_page_slide_show(false);
                        I.gpu_drag = false;
                        I.grid_override = false;
                        if (I.grid_layer && lv_obj_is_valid(I.grid_layer))
                            lv_obj_remove_flag(I.grid_layer, LV_OBJ_FLAG_HIDDEN);
                        if (target >= 0) {
                            I.selected = target;
                            I.zone = II_ZONE_GRID;
                            I.page_slide_dir = 0;
                            I.drag_locked = false;
                            I.drag_tracking = false;
                            I.drag_offset = 0;
                            app_rebuild(app);
                            return;
                        }
                    }
                }
                if (!done) {
                    I.drag_offset = 0;
                    ii_gpu_restore_current(app);
                }
                I.drag_locked = false;
                I.drag_tracking = false;
                I.drag_offset = 0;
                I.drag_velocity = 0.0f;
                I.tap_valid = false;
                if (interrupt && pressed && I.grid_layer &&
                    lv_obj_is_valid(I.grid_layer)) {
                    I.drag_tracking = true;
                    I.drag_locked = false;
                    I.drag_start_x = px;
                    I.drag_start_y = py;
                    I.drag_last_x = px;
                    I.drag_last_tick = (int)now;
                    I.drag_velocity = 0.0f;
                    I.drag_offset = 0;
                    I.drag_commit = 0;
                    if (I.grid_override) {
                        I.tap_valid = true;
                        lv_indev_t *ptr = ii_pointer_indev();
                        if (ptr) lv_indev_wait_release(ptr);
                    }
                }
                return;
            }
            if (commit > 0 && I.grid_next_item >= 0) {
                I.selected = I.grid_next_item;
                I.zone = II_ZONE_GRID;
                I.page_slide_dir = 0;
                I.drag_locked = false;
                I.drag_tracking = false;
                I.drag_shadows_off = false;
                app_rebuild(app);
                return;
            }
            if (commit < 0 && I.grid_prev_item >= 0) {
                I.selected = I.grid_prev_item;
                I.zone = II_ZONE_GRID;
                I.page_slide_dir = 0;
                I.drag_locked = false;
                I.drag_tracking = false;
                I.drag_shadows_off = false;
                app_rebuild(app);
                return;
            }
            I.drag_offset = 0;
            ii_drag_apply_layers(0);
            if (I.drag_shadows_off) {
                ii_drag_shadows(app, true);
                I.drag_shadows_off = false;
            }
            for (int si = 0; si < II_CACHE_SLOTS; si++) {
                lv_obj_t *sl = I.side_cache[si].layer;
                if (sl && lv_obj_is_valid(sl))
                    lv_obj_add_flag(sl, LV_OBJ_FLAG_HIDDEN);
            }
            I.drag_locked = false;
            I.drag_tracking = false;
            I.drag_velocity = 0.0f;
            if (interrupt && pressed) {
                I.drag_tracking = true;
                I.drag_locked = false;
                I.drag_start_x = px;
                I.drag_start_y = py;
                I.drag_last_x = px;
                I.drag_last_tick = (int)now;
                I.drag_velocity = 0.0f;
                I.drag_offset = 0;
                I.drag_commit = 0;
            }
        }
        return;
    }

    if (!pressed) {
        if (I.drag_tracking) {
            I.drag_tracking = false;
            if (!I.drag_locked && I.tap_valid && I.grid_override) {
                I.tap_valid = false;
                ii_handle_grid_tap(app, px, py);
            }
            I.tap_valid = false;
            if (I.drag_locked) {
                I.drag_locked = false;
                int w = I.grid_panel_w > 0 ? I.grid_panel_w : 1;
                int off = I.drag_offset;
                float vel = I.drag_velocity;
                int commit = 0;
                if (off < -(w * 12 / 100) ||
                    (vel < -0.25f && off < -(w * 4 / 100))) {
                    if (I.grid_next_item >= 0) commit = 1;
                } else if (off > (w * 12 / 100) ||
                           (vel > 0.25f && off > (w * 4 / 100))) {
                    if (I.grid_prev_item >= 0) commit = -1;
                }
                if (I.gpu_drag && commit != 0 && !ii_layout_ensure(app, commit))
                    commit = 0;
                I.drag_commit = commit;
                int final_x = commit > 0 ? -w : (commit < 0 ? w : 0);
                I.drag_animating = true;
                I.drag_anim_until = now + 230;
                lv_anim_t a;
                lv_anim_init(&a);
                lv_anim_set_var(&a, &I);
                lv_anim_set_values(&a, off, final_x);
                lv_anim_set_duration(&a, 220);
                lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
                lv_anim_set_exec_cb(&a, ii_drag_anim_exec);
                lv_anim_start(&a);
            }
        }
        return;
    }

    if (!I.drag_tracking) {
        if (!I.grid_clip || !lv_obj_is_valid(I.grid_clip) ||
            !I.grid_layer || !lv_obj_is_valid(I.grid_layer) ||
            I.grid_panel_w < 8 || I.grid_panel_h < 8)
            return;
        if (px < I.grid_panel_x ||
            px >= I.grid_panel_x + I.grid_panel_w ||
            py < I.grid_panel_y ||
            py >= I.grid_panel_y + I.grid_panel_h)
            return;
        if (I.grid_prev_item < 0 && I.grid_next_item < 0 &&
            !(present_page_slide_supported() && I.grid_override))
            return;
        I.drag_tracking = true;
        I.drag_locked = false;
        I.drag_start_x = px;
        I.drag_start_y = py;
        I.drag_last_x = px;
        I.drag_last_tick = (int)now;
        I.drag_velocity = 0.0f;
        I.drag_offset = 0;
        I.drag_commit = 0;
        I.tap_valid = (present_page_slide_supported() && I.grid_override);
        if (I.tap_valid) {
            lv_indev_t *ptr = ii_pointer_indev();
            if (ptr) lv_indev_wait_release(ptr);
        }
        return;
    }

    if (!I.drag_locked) {
        int dx = px - I.drag_start_x;
        int dy = py - I.drag_start_y;
        if (ii_iabs(dx) >= 14 && ii_iabs(dx) * 10 > ii_iabs(dy) * 12) {
            I.drag_locked = true;
            I.tap_valid = false;
            I.drag_last_x = px;
            I.drag_last_tick = (int)now;
            I.drag_velocity = 0.0f;
            /* Suppress the tile click once the drag is recognised. */
            lv_indev_t *ptr = ii_pointer_indev();
            if (ptr) lv_indev_wait_release(ptr);
        } else if (ii_iabs(dy) >= 18 &&
                   ii_iabs(dy) * 10 > ii_iabs(dx) * 12) {
            I.drag_tracking = false;
            I.tap_valid = false;
            return;
        } else {
            return;
        }
    }

    if (I.drag_locked) {
        int dx = px - I.drag_start_x;
        int w = I.grid_panel_w > 0 ? I.grid_panel_w : 1;
        int dir = dx < 0 ? 1 : -1;
        if (!I.gpu_drag && !I.drag_shadows_off && present_page_slide_supported() &&
            dx != 0) {
            if (!ii_gpu_start_drag(app, dir) && I.grid_override)
                ii_grid_override_disable(app);
        }
        if (I.gpu_drag) {
            int target = dir > 0 ? I.grid_next_item : I.grid_prev_item;
            int eff = dx;
            (void)target;
            bool at_edge = (dx > 0 && I.grid_prev_item < 0) ||
                           (dx < 0 && I.grid_next_item < 0);
            if (at_edge)
                eff = dx * 30 / 100; /* rubber-band at the ends */
            if (eff > w) eff = w;
            if (eff < -w) eff = -w;
            I.drag_offset = eff;
            present_page_slide_offset((float)eff);
            present_page_slide_show(true);
            int dt = (int)now - I.drag_last_tick;
            if (dt > 0) {
                float inst = (float)(px - I.drag_last_x) / (float)dt;
                I.drag_velocity = I.drag_velocity * 0.5f + inst * 0.5f;
                I.drag_last_x = px;
                I.drag_last_tick = (int)now;
            }
            return;
        }
        /* Software fallback. */
        if (!I.drag_shadows_off) {
            ii_drag_shadows(app, false);
            I.drag_shadows_off = true;
        }
        if (dx < 0) ii_drag_prepare_layer(app, 1);
        else if (dx > 0) ii_drag_prepare_layer(app, -1);
        int eff = dx;
        if ((dx > 0 && I.grid_prev_item < 0) ||
            (dx < 0 && I.grid_next_item < 0))
            eff = dx * 30 / 100; /* rubber-band at the ends */
        if (eff > w) eff = w;
        if (eff < -w) eff = -w;
        I.drag_offset = eff;
        ii_drag_apply_layers(eff);
        int dt = (int)now - I.drag_last_tick;
        if (dt > 0) {
            float inst = (float)(px - I.drag_last_x) / (float)dt;
            I.drag_velocity = I.drag_velocity * 0.5f + inst * 0.5f;
            I.drag_last_x = px;
            I.drag_last_tick = (int)now;
        }
    }
}

/* Animated GPU page flip for gamepad/D-pad page navigation.  Returns false
 * when the presenter cannot composite it and the caller should rebuild. */
static bool ii_gpu_page_flip(App *app, int dir)
{
    if (!app || !present_page_slide_supported()) return false;
    if (dir != 1 && dir != -1) return false;
    int target = dir > 0 ? I.grid_next_item : I.grid_prev_item;
    if (target < 0) return false;
    if (!ii_gpu_start_drag(app, dir)) {
        return false;
    }
    present_page_slide_show(true);
    present_page_slide_offset(0.0f);
    I.drag_tracking = false;
    I.drag_locked = false;
    I.drag_animating = true;
    I.drag_commit = dir;
    I.drag_offset = 0;
    I.drag_velocity = 0.0f;
    I.drag_anim_until = lv_tick_get() + 215;
    int32_t final_x = dir > 0 ? -I.grid_panel_w : I.grid_panel_w;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &I);
    lv_anim_set_values(&a, 0, final_x);
    lv_anim_set_duration(&a, 200);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&a, ii_drag_anim_exec);
    lv_anim_start(&a);
    return true;
}

static void ii_build(App *app, lv_obj_t *root_unused)
{
    (void)root_unused;
    if (!app) return;
    lv_obj_t *root;
    int W, H;
    lh_home_prepare(app, &root, &W, &H);
    float U = lh_layout_scale(app, H);
    IiSkin k;
    ii_skin(&k, app);

    memset(I.dock_objs, 0, sizeof(I.dock_objs));
    ii_collect_invalidate();
    if (I.drag_animating || I.drag_tracking || I.drag_locked || I.gpu_drag)
        lv_anim_delete(&I, ii_drag_anim_exec);
    if (present_page_slide_supported()) {
        present_page_slide_clear();
        present_page_slide_reset();
    }
    memset(&I.cur_layout, 0, sizeof(I.cur_layout));
    memset(I.layouts, 0, sizeof(I.layouts));
    ii_tile_cache_clear_presenter();
    I.next_tile_id = 1;
    I.tile_stamp = 0;
    I.lv_page_dirty = false;
    I.pages_dirty = false;
    I.tile_scratch = NULL;
    I.focus_proxy = NULL;
    I.tap_valid = false;
    memset(I.tile_objs, 0, sizeof(I.tile_objs));
    memset(I.tile_items, 0, sizeof(I.tile_items));
    memset(I.tile_games, 0, sizeof(I.tile_games));
    I.tile_count = 0;
    I.tile_U = U;
    I.title_pill = NULL;
    I.title_label = NULL;
    I.grid_clip = NULL;
    I.grid_layer = NULL;
    for (int si = 0; si < II_CACHE_SLOTS; si++) {
        I.side_cache[si].layer = NULL;
        ii_page_reset_side(&I.side_cache[si]);
    }
    I.grid_prev_item = -1;
    I.grid_next_item = -1;
    I.page_index = 0;
    I.page_total = 0;
    I.dots_layer = NULL;
    I.page_dots_y = 0;
    I.page_dots_h = 0;
    I.screen_w = W;
    I.drag_tracking = false;
    I.drag_locked = false;
    I.drag_animating = false;
    I.drag_shadows_off = false;
    I.gpu_drag = false;
    I.grid_override = false;
    I.snap_bg_ok = false;
    I.snap_prep_pending = false;
    I.snap_prep_at = 0;
    I.drag_commit = 0;
    I.drag_offset = 0;
    I.drag_velocity = 0.0f;
    I.title_is_dock = false;
    I.title_w = 0;
    I.title_h = 0;
    I.title_pad = 0;
    I.clock = I.date_label = I.batt_label = I.batt_icon = I.batt_fill = NULL;
    I.batt_fill_maxw = 0;
    I.last_clock[0] = '\0';
    I.last_date[0] = '\0';
    I.last_batt = -999;
    I.last_charging = -1;
    ii_build_platforms(app);
    I.top_index = ii_top_current(app);

    GameList list;
    ii_collect(app, &list);
    Game *hero = ii_recent_game(&list);
    if (!hero && list.count > 0) hero = list.items[0];
    int total = list.count;
    if (I.selected < 0) I.selected = 0;
    if (I.selected >= total) I.selected = total > 0 ? total - 1 : 0;
    Game *sel_game = ii_item_game(&list, hero, I.selected);

    ii_draw_backdrop(root, W, H, U, app, sel_game, &k);

    int pad = lh_px(40 * U);
    if (pad < 12) pad = 12;
    int top_y = lh_px(26 * U);
    if (top_y < 8) top_y = 8;
    int top_h = lh_px(78 * U);
    if (top_h < 38) top_h = 38;
    int gap = lh_px(18 * U);
    if (gap < 6) gap = 6;
    int avatar_d = top_h;
    int avatar_x = W - pad - avatar_d;

    char clock_s[16] = "--:--";
    char date_s[16] = "--/--";
    time_t now = time(NULL);
    struct tm tmv;
    if (localtime_r(&now, &tmv)) {
        strftime(clock_s, sizeof(clock_s), "%H:%M", &tmv);
        strftime(date_s, sizeof(date_s), "%m/%d", &tmv);
    }
    char batt_s[16] = "--";
    if (app->sys.battery >= 0 && app->sys.battery <= 100)
        snprintf(batt_s, sizeof(batt_s), "%d%%", app->sys.battery);
    int fclk = ui_text_width("88:88", 5, FONT_LG, 0) + lh_px(4 * U);
    int fdate = ui_text_width("88/88", 5, FONT_MD, 0) + lh_px(4 * U);
    int fpct = ui_text_width("100%", 4, FONT_MD, 0) + lh_px(4 * U);
    int c_clock = lh_px(32 * U);
    if (c_clock < 16) c_clock = 16;
    int c_bat = lh_px(44 * U);
    if (c_bat < 20) c_bat = 20;
    int right_pad = lh_px(18 * U);
    int sep_w = ui_text_width("|", 1, FONT_MD, 0) + lh_px(18 * U);
    /* Corner badges: L/R mark the platform pill's top corners, R2 marks
     * the clock pill's top-left corner (opens the control centre). */
    char lbtok[24], rbtok[24], r2tok[24];
    ui_button_hint(app, lbtok, sizeof(lbtok), "{L1}");
    ui_button_hint(app, rbtok, sizeof(rbtok), "{R1}");
    ui_button_hint(app, r2tok, sizeof(r2tok), "{R2}");
    int badge_h = lh_px(26 * U);
    if (badge_h < 16) badge_h = 16;
    int lb_w = ui_text_width(lbtok, (int)strlen(lbtok), FONT_XS, 0) +
               lh_px(22 * U);
    if (lb_w < lh_px(34 * U)) lb_w = lh_px(34 * U);
    int rb_w = ui_text_width(rbtok, (int)strlen(rbtok), FONT_XS, 0) +
               lh_px(22 * U);
    if (rb_w < lh_px(34 * U)) rb_w = lh_px(34 * U);
    int r2_w = ui_text_width(r2tok, (int)strlen(r2tok), FONT_XS, 0) +
               lh_px(22 * U);
    if (r2_w < lh_px(34 * U)) r2_w = lh_px(34 * U);
    int right_w = right_pad * 2 + c_clock + lh_px(8 * U) + fclk + sep_w +
                  fdate + lh_px(14 * U) + c_bat + lh_px(6 * U) + fpct;
    if (right_w > W / 3) right_w = W / 3;
    int right_x = avatar_x - gap - right_w;
    int left_x = pad;
    int left_w = lh_px(340 * U);
    if (left_w > W / 4) left_w = W / 4;
    if (left_w < lh_px(140 * U)) left_w = lh_px(140 * U);
    int center_x = left_x + left_w + gap;
    int center_w = right_x - gap - center_x;

    int bw_pill = lh_px(2 * U);
    if (bw_pill < 1) bw_pill = 1;

    /* ── Top-left glass pill: current platform + game count ─────────── */
    lv_obj_t *lp = ii_panel(root, left_x, top_y, left_w, top_h, top_h / 2,
                            k.panel, k.panel_opa, k.border, k.border_opa,
                            bw_pill, lh_px(18 * U), k.light ? 45 : 75);
    lv_obj_add_flag(lp, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(lp, ii_platform_clicked, LV_EVENT_CLICKED, app);
    int bd = lh_px(46 * U);
    if (bd < 22) bd = 22;
    int bx = left_x + lh_px(16 * U);
    int by = top_y + (top_h - bd) / 2;
    lv_obj_t *bc = lh_box(root, bx, by, bd, bd, bd / 2, k.accent,
                          LV_OPA_COVER);
    lv_obj_set_style_bg_grad_color(bc, lv_color_hex(k.accent2), 0);
    lv_obj_set_style_bg_grad_dir(bc, LV_GRAD_DIR_VER, 0);
    lv_obj_remove_flag(bc, LV_OBJ_FLAG_CLICKABLE);
    int bisz = bd * 56 / 100;
    lh_icon(bc, (bd - bisz) / 2, (bd - bisz) / 2, bisz, ICON_HOME,
            0xFFFFFFFF, 255);
    int tx = bx + bd + lh_px(12 * U);
    int tw = left_x + left_w - tx - lh_px(16 * U);
    if (tw < lh_px(40 * U)) tw = lh_px(40 * U);
    int lh_md = lv_font_get_line_height(FONT_MD);
    int lh_xs = lv_font_get_line_height(FONT_XS);
    int text_y = top_y + (top_h - lh_md - lh_xs - lh_px(4 * U)) / 2;
    lh_label(root, ii_platform_label(app), FONT_MD, k.text, 255, tx, text_y,
             tw, lh_md, LV_TEXT_ALIGN_LEFT);
    char cntbuf[96];
    snprintf(cntbuf, sizeof(cntbuf), "%d %s", total, tr("个游戏"));
    lh_label(root, cntbuf, FONT_XS, k.muted, 225, tx,
             text_y + lh_md + lh_px(4 * U), tw, lh_xs, LV_TEXT_ALIGN_LEFT);
    ii_badge(root, left_x - lh_px(10 * U), top_y - badge_h / 2,
             lb_w, badge_h, U, lbtok);
    ii_badge(root, left_x + left_w - rb_w + lh_px(10 * U),
             top_y - badge_h / 2, rb_w, badge_h, U, rbtok);

    /* ── Centre glass pill: focused game title ─────────────────────── */
    if (center_w > lh_px(120 * U)) {
        lv_obj_t *tp = ii_panel(root, center_x, top_y, center_w, top_h,
                                top_h / 2, k.panel, k.panel_opa, k.border,
                                k.border_opa, bw_pill, lh_px(24 * U),
                                k.light ? 55 : 85);
        I.title_pill = tp;
        I.title_w = center_w;
        I.title_h = top_h;
        I.title_pad = lh_px(28 * U);
        bool dock_focus = (I.zone == II_ZONE_DOCK && I.dock_index >= 0 &&
                           I.dock_index < II_DOCK_COUNT);
        /* While the bottom dock owns focus the top title slot previews
         * the focused dock item instead of the game selection. */
        ii_set_title_content(app, &k, sel_game, dock_focus);
    }

    /* ── Right glass pill: clock, date and battery ─────────────────── */
    ii_panel(root, right_x, top_y, right_w, top_h, top_h / 2, k.panel,
             k.panel_opa, k.border, k.border_opa, bw_pill, lh_px(18 * U),
             k.light ? 45 : 75);
    int cy = top_y + top_h / 2;
    int cx = right_x + right_pad;
    lh_icon(root, cx, cy - c_clock / 2, c_clock, ICON_CLOCK, k.text, 245);
    cx += c_clock + lh_px(8 * U);
    I.clock = lh_label(root, clock_s, FONT_LG, k.text, 255, cx, top_y, fclk,
                       top_h, LV_TEXT_ALIGN_LEFT);
    cx += fclk + lh_px(6 * U);
    int sepw = ui_text_width("|", 1, FONT_MD, 0);
    lh_label(root, "|", FONT_MD, k.muted, 150, cx, top_y, sepw + 2, top_h,
             LV_TEXT_ALIGN_CENTER);
    cx += sepw + lh_px(16 * U);
    I.date_label = lh_label(root, date_s, FONT_MD, k.text, 225, cx, top_y,
                            fdate, top_h, LV_TEXT_ALIGN_LEFT);
    cx += fdate + lh_px(14 * U);
    int bsz = c_bat;
    int byy = cy - bsz / 2;
    lv_obj_t *bw = lh_box(root, cx, byy, bsz, bsz, 0, 0, LV_OPA_TRANSP);
    lv_obj_remove_flag(bw, LV_OBJ_FLAG_CLICKABLE);
    I.batt_icon = lh_icon(bw, 0, 0, bsz, ICON_BATTERY, k.text, 245);
    int fx = lh_px((float)bsz * 4.8f / 24.0f);
    int fy = lh_px((float)bsz * 10.4f / 24.0f);
    int fmax = lh_px((float)bsz * 11.2f / 24.0f);
    int fh = lh_px((float)bsz * 4.2f / 24.0f);
    if (fmax < 4) fmax = 4;
    if (fh < 2) fh = 2;
    I.batt_fill_maxw = fmax;
    I.batt_fill = lh_box(bw, fx, fy, fmax, fh, fh / 3, k.text, 255);
    cx += bsz + lh_px(6 * U);
    I.batt_label = lh_label(root, batt_s, FONT_MD, k.text, 235, cx, top_y,
                            fpct, top_h, LV_TEXT_ALIGN_LEFT);
    ii_badge(root, right_x + lh_px(8 * U), top_y - badge_h / 2,
             r2_w, badge_h, U, r2tok);
    /* ── User avatar badge (same look as the lock-screen avatar) ───── */
    lv_obj_t *ring = lh_box(root, avatar_x, top_y, avatar_d, avatar_d,
                            avatar_d / 2, k.accent, LV_OPA_COVER);
    lv_obj_set_style_bg_grad_color(ring, lv_color_hex(k.accent2), 0);
    lv_obj_set_style_bg_grad_dir(ring, LV_GRAD_DIR_VER, 0);
    int av_bw = lh_px(3 * U);
    if (av_bw < 2) av_bw = 2;
    lv_obj_set_style_border_width(ring, av_bw, 0);
    lv_obj_set_style_border_color(ring, lv_color_hex(0xFFFFFFFF), 0);
    lv_obj_set_style_border_opa(ring, k.light ? 235 : 120, 0);
    lv_obj_remove_flag(ring, LV_OBJ_FLAG_CLICKABLE);
    int inset = lh_px(4 * U);
    if (inset < 2) inset = 2;
    int inner_d = avatar_d - inset * 2;
    lv_obj_t *inner = lh_box(root, avatar_x + inset, top_y + inset, inner_d,
                             inner_d, inner_d / 2, k.accent, LV_OPA_COVER);
    lv_obj_set_style_bg_grad_color(inner, lv_color_hex(k.accent2), 0);
    lv_obj_set_style_bg_grad_dir(inner, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_clip_corner(inner, true, 0);
    lv_obj_remove_flag(inner, LV_OBJ_FLAG_CLICKABLE);
    if (app->avatar_path[0] && file_exists(app->avatar_path)) {
        char *src = ui_img_src(app->avatar_path);
        if (src) {
            lv_obj_t *img = lv_image_create(inner);
            lv_obj_remove_style_all(img);
            lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_pos(img, 0, 0);
            lv_obj_set_size(img, inner_d, inner_d);
            lv_image_set_src(img, src);
            lv_image_set_inner_align(img, LV_IMAGE_ALIGN_COVER);
            free(src);
        }
    } else {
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

    /* ── Bottom dock / hint geometry ───────────────────────────────── */
    int dock_h = lh_px(102 * U);
    if (dock_h < 54) dock_h = 54;
    int bottom_m = lh_px(24 * U);
    if (bottom_m < 8) bottom_m = 8;
    int dock_y = H - bottom_m - dock_h;
    int dots_h = lh_px(18 * U);
    if (dots_h < 10) dots_h = 10;
    int dots_y = dock_y - lh_px(16 * U) - dots_h;
    int panel_x = pad;
    int panel_y = top_y + top_h + lh_px(16 * U);
    int panel_w = W - pad * 2;
    int panel_bottom = dots_y - lh_px(10 * U);
    int panel_h = panel_bottom - panel_y;
    if (panel_h < lh_px(140 * U)) panel_h = lh_px(140 * U);
    ii_panel(root, panel_x, panel_y, panel_w, panel_h, lh_px(44 * U),
             k.panel, k.panel_opa - 24, k.border, k.border_opa,
             lh_px(2 * U) > 1 ? lh_px(2 * U) : 1, lh_px(34 * U),
             k.light ? 45 : 95);
    /* Only the cover tiles live inside this static clip; current/adjacent
     * page layers slide horizontally beneath the finger while the top pills,
     * dock, hints and page background stay fixed. */
    lv_obj_t *grid_clip = lv_obj_create(root);
    lv_obj_remove_style_all(grid_clip);
    lv_obj_set_pos(grid_clip, panel_x, panel_y);
    lv_obj_set_size(grid_clip, panel_w, panel_h);
    lv_obj_set_style_bg_opa(grid_clip, LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(grid_clip, lh_px(44 * U), 0);
    lv_obj_set_style_clip_corner(grid_clip, true, 0);
    lv_obj_remove_flag(grid_clip, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(grid_clip, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_flag(grid_clip, LV_OBJ_FLAG_GESTURE_BUBBLE);
    I.grid_clip = grid_clip;
    I.grid_clip_radius = lh_px(44 * U);
    lv_obj_t *grid_layer = lv_obj_create(grid_clip);
    lv_obj_remove_style_all(grid_layer);
    lv_obj_set_pos(grid_layer, 0, 0);
    lv_obj_set_size(grid_layer, panel_w, panel_h);
    lv_obj_set_style_bg_opa(grid_layer, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(grid_layer, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(grid_layer, LV_OBJ_FLAG_CLICKABLE);
    I.grid_layer = grid_layer;
    if (!present_page_slide_supported()) {
        /* Software/non-GLES fallback keeps the old LVGL side-page layers. */
        for (int si = 0; si < II_CACHE_SLOTS; si++) {
            IiSidePage *sp = ii_side_by_idx(si);
            sp->layer = lv_obj_create(grid_clip);
            lv_obj_remove_style_all(sp->layer);
            lv_obj_set_pos(sp->layer, 0, 0);
            lv_obj_set_size(sp->layer, panel_w, panel_h);
            lv_obj_set_style_bg_opa(sp->layer, LV_OPA_TRANSP, 0);
            lv_obj_remove_flag(sp->layer, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_remove_flag(sp->layer, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_flag(sp->layer, LV_OBJ_FLAG_HIDDEN);
        }
    } else {
        /* Hidden scratch layer for snapshots of individual tiles. */
        lv_obj_t *sc = lv_obj_create(grid_clip);
        lv_obj_remove_style_all(sc);
        lv_obj_set_pos(sc, 0, 0);
        lv_obj_set_size(sc, panel_w, panel_h);
        lv_obj_set_style_bg_opa(sc, LV_OPA_TRANSP, 0);
        lv_obj_remove_flag(sc, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(sc, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(sc, LV_OBJ_FLAG_HIDDEN);
        I.tile_scratch = sc;
        /* Lightweight transparent focus target so the presenter ring tracks
         * the selected tile without needing a live LVGL tile widget tree. */
        lv_obj_t *fp = lv_obj_create(root);
        lv_obj_remove_style_all(fp);
        lv_obj_set_style_bg_opa(fp, LV_OPA_TRANSP, 0);
        lv_obj_set_style_radius(fp, 12, 0);
        lv_obj_remove_flag(fp, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(fp, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_pos(fp, panel_x, panel_y);
        lv_obj_set_size(fp, 10, 10);
        I.focus_proxy = fp;
    }

    /* ── Cover grid ────────────────────────────────────────────────── */
    int gp = lh_px(26 * U);
    if (gp < 8) gp = 8;
    int inner_x = panel_x + gp;
    int inner_y = panel_y + gp;
    int inner_w = panel_w - gp * 2;
    int inner_h = panel_h - gp * 2;
    int cols = theme_style()->layout_ui.home_cols;
    if (cols < 4 || cols > II_MAX_COLS) cols = 8;
    int min_tw = lh_px(110 * U);
    if (min_tw < 44) min_tw = 44;
    int fit_cols = inner_w / min_tw;
    if (fit_cols < cols) cols = fit_cols;
    if (cols < 3) cols = 3;
    if (cols > II_MAX_COLS) cols = II_MAX_COLS;
    int tgap = lh_px(18 * U);
    if (tgap < 4) tgap = 4;
    int tile_w = (inner_w - tgap * (cols - 1)) / cols;
    if (tile_w < 20) tile_w = 20;
    int rows = (inner_h + tgap) / (tile_w + tgap);
    if (rows < 1) rows = 1;
    if (rows > II_MAX_ROWS) rows = II_MAX_ROWS;
    I.cols = cols;
    I.rows = rows;

    IiGrid grid;
    ii_grid_init(&grid, &list, hero, I.selected, cols, rows);
    int gh = rows * tile_w + (rows - 1) * tgap;
    int gy0 = inner_y + (inner_h - gh) / 2;
    if (gy0 < inner_y) gy0 = inner_y;
    int base_radius = (int)((float)tile_w * 0.14f);
    if (base_radius < 6) base_radius = 6;
    int radius_cap = (int)((float)tile_w * 0.30f);
    if (radius_cap < base_radius) radius_cap = base_radius;
    I.grid_panel_x = panel_x;
    I.grid_panel_y = panel_y;
    I.grid_panel_w = panel_w;
    I.grid_panel_h = panel_h;
    I.grid_inner_x = inner_x;
    I.grid_inner_y = inner_y;
    I.grid_tile_w = tile_w;
    I.grid_tgap = tgap;
    I.grid_gy0 = gy0;
    I.grid_radius_cap = radius_cap;
    I.grid_prev_item = grid.prev_item;
    I.grid_next_item = grid.next_item;
    I.page_index = grid.page;
    I.page_total = grid.pages;
    I.tile_U = U;
    if (present_page_slide_supported()) {
        ii_layout_build(app, I.selected, &I.cur_layout);
        I.lv_page_dirty = false;
        ii_update_focus_proxy(app);
        I.pages_dirty = true;
    }
    lv_obj_t *focus_tile = NULL;

    if (grid.total <= 0) {
        lh_label(root, "还没有游戏", FONT_XL, k.muted, 230, panel_x, panel_y,
                 panel_w, panel_h, LV_TEXT_ALIGN_CENTER);
    } else {
        ii_render_grid_tiles(app, grid_layer, &list, hero, &grid, &k, U,
                             true, true, I.tile_objs, I.tile_items,
                             I.tile_games, &I.tile_count);
        for (int local = 0; local < I.tile_count; local++) {
            if (I.tile_items[local] == I.selected &&
                I.zone == II_ZONE_GRID) {
                focus_tile = I.tile_objs[local];
                break;
            }
        }
    }

    /* ── Page indicator dots ───────────────────────────────────────── */
    I.page_dots_y = dots_y;
    I.page_dots_h = dots_h;
    I.screen_w = W;
    {
        lv_obj_t *dl = lv_obj_create(root);
        lv_obj_remove_style_all(dl);
        lv_obj_set_pos(dl, 0, dots_y);
        lv_obj_set_size(dl, W, dots_h);
        lv_obj_add_flag(dl, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
        lv_obj_set_style_bg_opa(dl, LV_OPA_TRANSP, 0);
        lv_obj_remove_flag(dl, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(dl, LV_OBJ_FLAG_CLICKABLE);
        I.dots_layer = dl;
        ii_draw_dots(app, &k, grid.page, grid.pages);
    }

    /* ── Corner hint pills ─────────────────────────────────────────── */
    int hint_w = lh_px(250 * U);
    int hint_h = lh_px(88 * U);
    if (hint_h > dock_h) hint_h = dock_h;
    int hint_y = dock_y + (dock_h - hint_h) / 2;
    int dock_item = lh_px(64 * U);
    if (dock_item < 30) dock_item = 30;
    int dock_gap = lh_px(18 * U);
    if (dock_gap < 6) dock_gap = 6;
    int dock_pad = lh_px(28 * U);
    if (dock_pad < 10) dock_pad = 10;
    int dock_total = II_DOCK_COUNT * dock_item +
                     (II_DOCK_COUNT - 1) * dock_gap;
    int dock_w = dock_total + dock_pad * 2;
    if (dock_w > W - pad * 2) {
        dock_w = W - pad * 2;
        dock_item = (dock_w - dock_pad * 2 -
                     (II_DOCK_COUNT - 1) * dock_gap) / II_DOCK_COUNT;
        if (dock_item < 18) dock_item = 18;
        dock_total = II_DOCK_COUNT * dock_item +
                     (II_DOCK_COUNT - 1) * dock_gap;
        dock_w = dock_total + dock_pad * 2;
    }
    int dock_x = (W - dock_w) / 2;
    bool show_hints = (dock_x - pad >= hint_w + lh_px(16 * U)) &&
                      (W - pad - hint_w >= dock_x + dock_w + lh_px(16 * U));
    if (show_hints) {
        const char *toks[2] = {"{Y}", "{X}"};
        const char *zh[2] = {"搜索", "选项"};
        const char *rtoks[2] = {"{A}", "{START}"};
        const char *rzh[2] = {"启动", "菜单"};
        lv_obj_t *hl = ii_panel(root, pad, hint_y, hint_w, hint_h,
                                lh_px(24 * U), k.panel, k.panel_opa - 20,
                                k.border, k.border_opa, bw_pill,
                                lh_px(14 * U), k.light ? 35 : 65);
        lv_obj_t *hr = ii_panel(root, W - pad - hint_w, hint_y, hint_w,
                                hint_h, lh_px(24 * U), k.panel,
                                k.panel_opa - 20, k.border, k.border_opa,
                                bw_pill, lh_px(14 * U), k.light ? 35 : 65);
        int line_h = lv_font_get_line_height(FONT_SM);
        int lines_h = line_h * 2 + lh_px(4 * U);
        int ly = (hint_h - lines_h) / 2;
        int lpad = lh_px(24 * U);
        for (int i = 0; i < 2; i++) {
            char b1[160], b2[160];
            ii_make_hint(app, b1, sizeof(b1), toks[i], zh[i]);
            ii_make_hint(app, b2, sizeof(b2), rtoks[i], rzh[i]);
            lh_label(hl, b1, FONT_SM, k.text, 240, lpad,
                     ly + i * (line_h + lh_px(4 * U)), hint_w - lpad * 2,
                     line_h, LV_TEXT_ALIGN_LEFT);
            lh_label(hr, b2, FONT_SM, k.text, 240, lpad,
                     ly + i * (line_h + lh_px(4 * U)), hint_w - lpad * 2,
                     line_h, LV_TEXT_ALIGN_LEFT);
        }
    }

    /* ── Colourful icon dock pill ──────────────────────────────────── */
    ii_panel(root, dock_x, dock_y, dock_w, dock_h, dock_h / 2, k.panel,
             k.panel_opa, k.border, k.border_opa, bw_pill, lh_px(30 * U),
             k.light ? 55 : 105);
    int di_x = dock_x + (dock_w - dock_total) / 2;
    int di_y = dock_y + (dock_h - dock_item) / 2;
    int isz = dock_item * 76 / 100;
    if (isz < 14) isz = 14;
    for (int i = 0; i < II_DOCK_COUNT; i++) {
        int x = di_x + i * (dock_item + dock_gap);
        lv_obj_t *item = lh_box(root, x, di_y, dock_item, dock_item,
                                lh_px(18 * U), k.accent, LV_OPA_TRANSP);
        lv_obj_add_flag(item, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(item, ii_dock_clicked, LV_EVENT_CLICKED, app);
        lv_obj_set_user_data(item, (void *)(intptr_t)i);
        I.dock_objs[i] = item;
        uint32_t icon_col = k.light ? II_DOCK_COLORS_LIGHT[i]
                                    : II_DOCK_COLORS[i];
        lh_icon(item, (dock_item - isz) / 2, (dock_item - isz) / 2, isz,
                II_DOCK_ICONS[i], icon_col, 255);
    }

    /* ── Focus ring + live status ──────────────────────────────────── */
    if (I.zone == II_ZONE_DOCK && I.dock_index >= 0 &&
        I.dock_index < II_DOCK_COUNT && I.dock_objs[I.dock_index]) {
        ui_report_focus_widget(I.dock_objs[I.dock_index]);
    } else if (present_page_slide_supported() && I.focus_proxy) {
        ii_update_focus_proxy(app);
    } else if (focus_tile) {
        ui_report_focus_widget(focus_tile);
    }
    game_list_free(&list);
    if (I.page_slide_dir != 0) {
        int dir = I.page_slide_dir;
        I.page_slide_dir = 0;
        if (!app->config.reduce_motion && I.grid_layer &&
            lv_obj_is_valid(I.grid_layer)) {
            int from = dir > 0 ? panel_w : -panel_w;
            lv_obj_set_style_translate_x(I.grid_layer, from, 0);
            lv_anim_t a;
            lv_anim_init(&a);
            lv_anim_set_var(&a, I.grid_layer);
            lv_anim_set_values(&a, from, 0);
            lv_anim_set_duration(&a, 240);
            lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
            lv_anim_set_exec_cb(&a, ii_page_slide_exec);
            lv_anim_start(&a);
        }
    }
    if (present_page_slide_supported() && I.tile_count > 0) {
        I.snap_prep_pending = true;
        I.snap_prep_at = lv_tick_get() + 120;
        I.pages_dirty = true;
    }
    ii_update_status(app);
}

static bool ii_focus_grid_inplace(App *app, GameList *list, Game *hero,
                                  const IiGrid *grid, int next)
{
    if (!app || !list || !grid) return false;
    if (present_page_slide_supported() && I.grid_override &&
        I.cur_layout.valid) {
        bool has_cur = false, has_new = false;
        for (int i = 0; i < I.cur_layout.count; i++) {
            int idx = I.cur_layout.tiles[i].item_idx;
            if (idx == I.selected) has_cur = true;
            if (idx == next) has_new = true;
        }
        if (has_cur && has_new) {
            IiSkin k;
            ii_skin(&k, app);
            I.selected = next;
            I.zone = II_ZONE_GRID;
            Game *ng = ii_item_game(list, hero, next);
            ii_set_title_content(app, &k, ng, false);
            ii_update_focus_proxy(app);
            return true;
        }
    }
    int cur_local = -1, new_local = -1;
    for (int li = 0; li < grid->count; li++) {
        if (grid->item_idx[li] == I.selected) cur_local = li;
        if (grid->item_idx[li] == next) new_local = li;
    }
    bool can_inplace =
        new_local >= 0 && cur_local >= 0 &&
        I.tile_count == grid->count && I.tile_U > 0.0f &&
        app->config.icon_border == 0 &&
        I.tile_objs[cur_local] && I.tile_objs[new_local] &&
        lv_obj_is_valid(I.tile_objs[cur_local]) &&
        lv_obj_is_valid(I.tile_objs[new_local]) &&
        I.tile_items[cur_local] == I.selected &&
        I.tile_items[new_local] == next;
    if (!can_inplace) return false;
    IiSkin k;
    ii_skin(&k, app);
    if (!I.grid_override) {
        ii_apply_tile_focus_style(I.tile_objs[cur_local], 0, false, &k,
                                  I.tile_U);
        ii_apply_tile_focus_style(I.tile_objs[new_local], 0, true, &k,
                                  I.tile_U);
    }
    I.selected = next;
    Game *ng = ii_item_game(list, hero, next);
    ii_set_title_content(app, &k, ng, false);
    ui_report_focus_widget(I.tile_objs[new_local]);
    return true;
}

static Game *ii_focused(App *app);

/* Move keyboard focus between the grid and the bottom dock in place.  The
 * old path called app_rebuild(), recreating the whole home page (and its
 * tile cache/background) on every transition, which made the focus ring
 * visibly stall while sliding. */
static bool ii_switch_focus_zone(App *app, int zone)
{
    if (!app || (zone != II_ZONE_GRID && zone != II_ZONE_DOCK)) return false;
    if (I.drag_animating || I.drag_tracking || I.drag_locked) return false;
    if (I.zone == zone) return true;
    I.zone = zone;
    IiSkin k;
    ii_skin(&k, app);
    if (zone == II_ZONE_DOCK) {
        ii_set_title_content(app, &k, NULL, true);
        if (!I.grid_override) ii_restyle_current_tiles(app);
        if (I.dock_index >= 0 && I.dock_index < II_DOCK_COUNT &&
            I.dock_objs[I.dock_index])
            ui_report_focus_widget(I.dock_objs[I.dock_index]);
        return true;
    }
    Game *ng = NULL;
    if (I.cur_layout.valid) {
        for (int i = 0; i < I.cur_layout.count; i++) {
            if (I.cur_layout.tiles[i].item_idx == I.selected) {
                ng = I.cur_layout.tiles[i].game;
                break;
            }
        }
    }
    if (!ng) ng = ii_focused(app);
    if (!I.grid_override) ii_restyle_current_tiles(app);
    ii_set_title_content(app, &k, ng, false);
    if (present_page_slide_supported() && I.focus_proxy) {
        ii_update_focus_proxy(app);
    } else {
        lv_obj_t *ft = NULL;
        for (int i = 0; i < I.tile_count; i++) {
            if (I.tile_items[i] == I.selected) {
                ft = I.tile_objs[i];
                break;
            }
        }
        if (ft) ui_report_focus_widget(ft);
    }
    return true;
}

static bool ii_input(App *app, InputAction action)
{
    if (!app || action == IN_NONE) return false;
    if (I.drag_animating || I.drag_tracking || I.drag_locked) return true;

    if (action == IN_PAGE_PREV || action == IN_PAGE_NEXT) {
        GameList list;
        ii_collect(app, &list);
        Game *hero = ii_recent_game(&list);
        if (!hero && list.count > 0) hero = list.items[0];
        int total = list.count;
        if (total <= 0) {
            game_list_free(&list);
            return true;
        }
        if (I.selected < 0) I.selected = 0;
        if (I.selected >= total) I.selected = total - 1;
        IiGrid grid;
        ii_grid_init(&grid, &list, hero, I.selected, I.cols, I.rows);
        int dir = action == IN_PAGE_NEXT ? 1 : -1;
        int next = dir > 0 ? grid.next_item : grid.prev_item;
        if (next >= 0 && next < total && next != I.selected) {
            I.zone = II_ZONE_GRID;
            I.grid_prev_item = grid.prev_item;
            I.grid_next_item = grid.next_item;
            audio_play(SND_NAV);
            if (ii_gpu_page_flip(app, dir)) {
                game_list_free(&list);
                return true;
            }
            I.selected = next;
            I.page_slide_dir = dir;
            game_list_free(&list);
            app_rebuild(app);
            return true;
        }
        game_list_free(&list);
        return true;
    }

    if (action == IN_LB || action == IN_RB) {
        ii_cycle_platform(app, action == IN_LB ? -1 : 1);
        return true;
    }

    if (I.zone == II_ZONE_DOCK) {
        if (action == IN_LEFT || action == IN_RIGHT) {
            int dir = action == IN_LEFT ? -1 : 1;
            I.dock_index = (I.dock_index + dir + II_DOCK_COUNT) %
                           II_DOCK_COUNT;
            audio_play(SND_NAV);
            /* Only the dock focus and top title change: update them in
             * place instead of rebuilding the whole home page. */
            IiSkin k;
            ii_skin(&k, app);
            ii_set_title_content(app, &k, NULL, true);
            if (I.dock_objs[I.dock_index])
                ui_report_focus_widget(I.dock_objs[I.dock_index]);
            return true;
        }
        if (action == IN_UP || action == IN_CANCEL || action == IN_B ||
            action == IN_PAD_BACK) {
            audio_play(action == IN_UP ? SND_NAV : SND_BACK);
            if (!ii_switch_focus_zone(app, II_ZONE_GRID)) {
                I.zone = II_ZONE_GRID;
                app_rebuild(app);
            }
            return true;
        }
        if (action == IN_CONFIRM || action == IN_A) {
            ii_activate_dock(app, I.dock_index);
            return true;
        }
        if (action == IN_Y) {
            ii_open_search(app);
            return true;
        }
        if (action == IN_START) {
            app_open_tool_menu(app);
            return true;
        }
        if (action == IN_SELECT) {
            app->modal = MODAL_HELP;
            ui_build_modal(app);
            return true;
        }
        return true;
    }

    GameList list;
    ii_collect(app, &list);
    Game *hero = ii_recent_game(&list);
    if (!hero && list.count > 0) hero = list.items[0];
    int total = list.count;
    if (total <= 0) {
        if (action == IN_DOWN) {
            audio_play(SND_NAV);
            if (!ii_switch_focus_zone(app, II_ZONE_DOCK)) {
                I.zone = II_ZONE_DOCK;
                app_rebuild(app);
            }
            game_list_free(&list);
            return true;
        }
        if (action == IN_Y) {
            game_list_free(&list);
            ii_open_search(app);
            return true;
        }
        if (action == IN_START) {
            game_list_free(&list);
            app_open_tool_menu(app);
            return true;
        }
        if (action == IN_SELECT) {
            game_list_free(&list);
            app->modal = MODAL_HELP;
            ui_build_modal(app);
            return true;
        }
        game_list_free(&list);
        return true;
    }
    if (I.selected < 0) I.selected = 0;
    if (I.selected >= total) I.selected = total - 1;
    IiGrid grid;
    ii_grid_init(&grid, &list, hero, I.selected, I.cols, I.rows);

    if (action == IN_LEFT || action == IN_RIGHT || action == IN_UP ||
        action == IN_DOWN) {
        bool to_dock = false;
        int next = ii_grid_move(&grid, action, &to_dock);
        if (to_dock) {
            audio_play(SND_NAV);
            if (!ii_switch_focus_zone(app, II_ZONE_DOCK)) {
                I.zone = II_ZONE_DOCK;
                app_rebuild(app);
            }
            game_list_free(&list);
            return true;
        }
        if (next >= 0 && next < total && next != I.selected) {
            if (ii_focus_grid_inplace(app, &list, hero, &grid, next)) {
                audio_play(SND_NAV);
                game_list_free(&list);
                return true;
            }
            int dir = action == IN_RIGHT ? 1 : (action == IN_LEFT ? -1 : 0);
            if (dir != 0) {
                I.grid_prev_item = grid.prev_item;
                I.grid_next_item = grid.next_item;
                if (ii_gpu_page_flip(app, dir)) {
                    audio_play(SND_NAV);
                    game_list_free(&list);
                    return true;
                }
            }
            I.selected = next;
            if (dir != 0) I.page_slide_dir = dir;
            audio_play(SND_NAV);
            game_list_free(&list);
            app_rebuild(app);
            return true;
        }
        game_list_free(&list);
        return true;
    }
    if (action == IN_CONFIRM || action == IN_A) {
        Game *g = ii_item_game(&list, hero, I.selected);
        game_list_free(&list);
        if (g) {
            audio_play(SND_ENTER);
            app_launch_game(app, g);
        }
        return true;
    }
    if (action == IN_X) {
        Game *g = ii_item_game(&list, hero, I.selected);
        game_list_free(&list);
        if (g) app_open_game_menu(app, g);
        return true;
    }
    if (action == IN_Y) {
        game_list_free(&list);
        ii_open_search(app);
        return true;
    }
    if (action == IN_START) {
        game_list_free(&list);
        app_open_tool_menu(app);
        return true;
    }
    if (action == IN_SELECT) {
        game_list_free(&list);
        app->modal = MODAL_HELP;
        ui_build_modal(app);
        return true;
    }
    if (action == IN_CANCEL || action == IN_B || action == IN_PAD_BACK) {
        game_list_free(&list);
        return true;
    }
    game_list_free(&list);
    return true;
}

static void ii_clamp(App *app)
{
    if (!app) return;
    if (I.zone != II_ZONE_GRID && I.zone != II_ZONE_DOCK)
        I.zone = II_ZONE_GRID;
    if (I.dock_index < 0) I.dock_index = 0;
    if (I.dock_index >= II_DOCK_COUNT) I.dock_index = II_DOCK_COUNT - 1;
    if (I.mode == II_MODE_PLATFORM && I.platform_id[0]) {
        bool found = false;
        for (int i = 0; i < app->library.platform_count; i++) {
            if (app->library.platforms[i].id &&
                strcmp(app->library.platforms[i].id, I.platform_id) == 0) {
                found = true;
                break;
            }
        }
        if (!found) {
            I.mode = II_MODE_ALL;
            I.platform_id[0] = '\0';
        }
    }
    GameList list;
    ii_collect(app, &list);
    if (I.selected < 0) I.selected = 0;
    if (I.selected >= list.count)
        I.selected = list.count > 0 ? list.count - 1 : 0;
    game_list_free(&list);
    if (I.cols < 1) I.cols = 8;
    if (I.rows < 1) I.rows = 3;
}

static Game *ii_focused(App *app)
{
    GameList list;
    ii_collect(app, &list);
    Game *hero = ii_recent_game(&list);
    if (!hero && list.count > 0) hero = list.items[0];
    Game *g = ii_item_game(&list, hero, I.selected);
    game_list_free(&list);
    return g;
}

static bool ii_at_top_edge(App *app) { (void)app; return false; }
static void ii_resume(App *app)
{
    ii_collect_invalidate();
    ii_update_status(app);
    if (app && app->screen == SCREEN_HOME && I.grid_override) {
        if (!I.snap_bg_ok || !I.cur_layout.valid) {
            I.grid_override = false;
            present_page_slide_clear();
            return;
        }
        if (I.pages_dirty) ii_publish_pages(app);
        present_page_slide_geometry(I.grid_panel_x, I.grid_panel_y,
                                    I.grid_panel_w, I.grid_panel_h,
                                    I.grid_clip_radius);
        present_page_slide_offset(0.0f);
        present_page_slide_show(true);
        if (!present_page_slide_active()) {
            present_page_slide_show(false);
            I.grid_override = false;
        }
    }
}
static void ii_update(App *app)
{
    ii_update_status(app);
    if (app && app->screen == SCREEN_HOME) {
        ii_slide_cache_tick(app);
        ii_drag_update(app);
    }
}
static void ii_destroy(App *app)
{
    (void)app;
    ii_collect_invalidate();
    lh_cover_set_prefetch_paused(true);
    if (I.gpu_drag || I.drag_animating || I.drag_locked)
        lv_anim_delete(&I, ii_drag_anim_exec);
    if (present_page_slide_supported()) {
        present_page_slide_clear();
        present_page_slide_reset();
    }
    memset(&I.cur_layout, 0, sizeof(I.cur_layout));
    memset(I.layouts, 0, sizeof(I.layouts));
    ii_tile_cache_clear_presenter();
    I.lv_page_dirty = false;
    I.pages_dirty = false;
    I.tile_scratch = NULL;
    I.focus_proxy = NULL;
    I.tap_valid = false;
    memset(I.dock_objs, 0, sizeof(I.dock_objs));
    I.clock = I.date_label = I.batt_label = I.batt_icon = I.batt_fill = NULL;
    I.grid_clip = I.grid_layer = NULL;
    for (int si = 0; si < II_CACHE_SLOTS; si++)
        I.side_cache[si].layer = NULL;
    I.dots_layer = NULL;
    I.drag_tracking = I.drag_locked = I.drag_animating = false;
    I.drag_shadows_off = false;
    I.gpu_drag = false;
    I.grid_override = false;
    I.snap_bg_ok = false;
    I.snap_prep_pending = false;
    I.drag_commit = 0;
    I.drag_offset = 0;
}

enum { DK_FILTER_ALL = 0, DK_FILTER_FAV, DK_FILTER_MULTI };
enum { DK_SORT_NAME = 0, DK_SORT_RECENT, DK_SORT_MOST };

static const char *const DK_FILTER_LABELS[3] = {"全部", "收藏", "多人"};
static const char *const DK_SORT_LABELS[3] = {"名称", "最近游玩", "最多游玩"};

typedef struct {
    char id[128];
    char name[256];
    char short_name[64];
    bool is_platform;
} DkCollection;

typedef struct {
    int collection;
    int selected;
    int filter_mode;
    int sort_mode;
    bool panel_open;
    int cols;
} DkState;

static DkState K = {
    .collection = 0,
    .selected = 0,
    .filter_mode = DK_FILTER_ALL,
    .sort_mode = DK_SORT_RECENT,
    .panel_open = false,
    .cols = 5,
};

static int dk_build_collections(App *app, DkCollection *out, int max)
{
    int n = 0;
    if (!app || !out || max <= 0) return 0;
    snprintf(out[n].id, sizeof(out[n].id), "__all__");
    snprintf(out[n].name, sizeof(out[n].name), "%s", tr("全部游戏"));
    snprintf(out[n].short_name, sizeof(out[n].short_name), "%s", tr("全部"));
    out[n].is_platform = false;
    n++;
    for (int i = 0; i < app->library.platform_count && n < max; i++) {
        const Platform *p = &app->library.platforms[i];
        if (!p->id || !p->id[0]) continue;
        bool has = false;
        for (int j = 0; j < app->library.game_count; j++) {
            const Game *g = &app->library.games[j];
            if (!g->hidden && g->platform_id &&
                strcmp(g->platform_id, p->id) == 0) { has = true; break; }
        }
        if (!has) continue;
        snprintf(out[n].id, sizeof(out[n].id), "%s", p->id);
        snprintf(out[n].name, sizeof(out[n].name), "%s",
                 p->name && p->name[0] ? p->name : p->id);
        snprintf(out[n].short_name, sizeof(out[n].short_name), "%s",
                 p->short_name && p->short_name[0] ? p->short_name
                 : (p->name && p->name[0] ? p->name : p->id));
        out[n].is_platform = true;
        n++;
    }
    bool any_fav = false;
    for (int j = 0; j < app->library.game_count; j++) {
        if (!app->library.games[j].hidden && app->library.games[j].favorite) {
            any_fav = true;
            break;
        }
    }
    if (any_fav && n < max) {
        snprintf(out[n].id, sizeof(out[n].id), "__favorites__");
        snprintf(out[n].name, sizeof(out[n].name), "%s", tr("收藏夹"));
        snprintf(out[n].short_name, sizeof(out[n].short_name), "%s", tr("收藏"));
        out[n].is_platform = false;
        n++;
    }
    return n;
}

static void dk_collect(App *app, GameList *out)
{
    memset(out, 0, sizeof(*out));
    if (!app) return;
    DkCollection cols[128];
    int cn = dk_build_collections(app, cols, 128);
    if (cn <= 0) return;
    if (K.collection < 0) K.collection = 0;
    if (K.collection >= cn) K.collection = cn - 1;
    const char *cid = cols[K.collection].id;
    const char *qid = "all";
    if (strcmp(cid, "__favorites__") == 0) qid = "favorites";
    else if (strcmp(cid, "__all__") == 0) qid = "all";
    else qid = cid;
    SortMode sort = SORT_NAME;
    if (K.sort_mode == DK_SORT_RECENT) sort = SORT_RECENT;
    else if (K.sort_mode == DK_SORT_MOST) sort = SORT_MOST_PLAYED;
    FilterMode filter = FILTER_ALL;
    if (K.filter_mode == DK_FILTER_FAV) filter = FILTER_FAVORITES;
    else if (K.filter_mode == DK_FILTER_MULTI) filter = FILTER_MULTIPLAYER;
    *out = library_query(&app->library, qid, sort, filter, NULL);
    /* Same home ordering on every collection: pinned first, then recent. */
    game_list_fixed_first(out);
}

static void dk_open_search(App *app)
{
    app->modal = MODAL_SEARCH;
    app->search_buf[0] = '\0';
    app->search_focus = 0;
    ui_set_input_active(true);
    ui_build_modal(app);
}

static void dk_tile_clicked(lv_event_t *e)
{
    App *app = (App *)lv_event_get_user_data(e);
    if (!app) return;
    int idx = (int)(intptr_t)lv_obj_get_user_data((lv_obj_t *)lv_event_get_target(e));
    GameList list;
    dk_collect(app, &list);
    if (idx < 0 || idx >= list.count) { game_list_free(&list); return; }
    if (idx == K.selected) {
        Game *g = list.items[idx];
        game_list_free(&list);
        audio_play(SND_ENTER);
        app_launch_game(app, g);
        return;
    }
    K.selected = idx;
    K.panel_open = true;
    game_list_free(&list);
    audio_play(SND_NAV);
    app_rebuild(app);
}

static void dk_dot_clicked(lv_event_t *e)
{
    App *app = (App *)lv_event_get_user_data(e);
    if (!app) return;
    int idx = (int)(intptr_t)lv_obj_get_user_data((lv_obj_t *)lv_event_get_target(e));
    DkCollection cols[128];
    int n = dk_build_collections(app, cols, 128);
    if (idx < 0 || idx >= n) return;
    K.collection = idx;
    K.selected = 0;
    K.panel_open = false;
    audio_play(SND_NAV);
    app_rebuild(app);
}

static void dk_build(App *app, lv_obj_t *root_unused)
{
    (void)root_unused;
    if (!app) return;
    lv_obj_t *root;
    int W, H;
    lh_home_prepare(app, &root, &W, &H);
    float U = lh_layout_scale(app, H);

    const uint32_t bg = PAL.is_light ? 0xFF10141C : 0xFF080B12;
    const uint32_t surface = PAL.is_light ? 0xFF1B2230 : 0xFF0D1520;
    const uint32_t text = 0xFFF4F7FB;
    const uint32_t muted = 0xFFB8C2CF;
    const uint32_t accent = PAL.accent;

    DkCollection cols[128];
    int cn = dk_build_collections(app, cols, 128);
    if (cn <= 0) cn = 1;
    if (K.collection < 0) K.collection = 0;
    if (K.collection >= cn) K.collection = cn - 1;
    const char *col_name = cn > 0 ? cols[K.collection].name : tr("全部游戏");

    GameList list;
    dk_collect(app, &list);
    int n = list.count;
    if (K.selected < 0) K.selected = 0;
    if (K.selected >= n) K.selected = n - 1;
    if (n <= 0) K.selected = 0;
    Game *sel_game = n > 0 ? list.items[K.selected] : NULL;

    if (!lh_draw_wallpaper(app, root, W, H, app->config.bg_dim, false))
        lh_box(root, 0, 0, W, H, 0, bg, LV_OPA_COVER);

    int pad = lh_px(42 * U);
    int top_h = lh_px(104 * U);
    if (top_h < 54) top_h = 54;
    int strip_h = lh_px(68 * U);
    if (strip_h < 36) strip_h = 36;

    /* ── Status / title bar ───────────────────────────────────── */
    char count_s[64];
    snprintf(count_s, sizeof(count_s), "%d %s", n, tr("个游戏"));
    int clk_w = lh_px(120 * U);
    int sort_w = lh_px(210 * U);
    int filt_w = lh_px(190 * U);
    int cnt_w = lh_px(190 * U);
    int gap_h = lh_px(18 * U);
    int cluster_w = clk_w + gap_h + sort_w + gap_h + filt_w + gap_h + cnt_w;
    int title_w = W - pad * 2 - cluster_w - lh_px(16 * U);
    if (title_w < lh_px(120 * U)) title_w = lh_px(120 * U);
    if (title_w > W / 2) title_w = W / 2;
    lh_label(root, col_name, FONT_LG, text, 255, pad, 0, title_w,
             top_h, LV_TEXT_ALIGN_LEFT);
    int rx = W - pad;
    char clock_s[16] = "--:--";
    time_t tnow = time(NULL);
    struct tm tmv;
    if (localtime_r(&tnow, &tmv)) strftime(clock_s, sizeof(clock_s), "%H:%M", &tmv);
    lh_label(root, clock_s, FONT_SM, muted, 230, rx - clk_w, 0, clk_w, top_h,
             LV_TEXT_ALIGN_RIGHT);
    rx -= clk_w + gap_h;
    char sort_s[96];
    snprintf(sort_s, sizeof(sort_s), "%s: %s", tr("排序"),
             tr(DK_SORT_LABELS[K.sort_mode]));
    lh_label(root, sort_s, FONT_XS, muted, 220, rx - sort_w, 0, sort_w, top_h,
             LV_TEXT_ALIGN_RIGHT);
    rx -= sort_w + gap_h;
    char filt_s[96];
    snprintf(filt_s, sizeof(filt_s), "%s: %s", tr("筛选"),
             tr(DK_FILTER_LABELS[K.filter_mode]));
    lh_label(root, filt_s, FONT_XS,
             K.filter_mode == DK_FILTER_ALL ? muted : accent, 230,
             rx - filt_w, 0, filt_w, top_h, LV_TEXT_ALIGN_RIGHT);
    rx -= filt_w + gap_h;
    lh_label(root, count_s, FONT_XS, muted, 220, rx - cnt_w, 0, cnt_w, top_h,
             LV_TEXT_ALIGN_RIGHT);
    lh_box(root, pad, top_h - 1, W - pad * 2, 1, 0, 0x33FFFFFF, 255);

    /* ── Content geometry ─────────────────────────────────────── */
    int content_y = top_h + lh_px(6 * U);
    int content_h = H - content_y - strip_h;
    int content_w = W - pad * 2;
    bool show_panel = K.panel_open && W >= lh_px(1200 * U) && sel_game != NULL;
    int gap = lh_px(14 * U);
    int panel_w = show_panel ? (int)((float)W * 0.30f) : 0;
    int grid_w = content_w;
    if (show_panel) {
        grid_w = content_w - panel_w - gap;
        if (grid_w < lh_px(500 * U)) {
            show_panel = false;
            grid_w = content_w;
            panel_w = 0;
        }
    }
    int tile_min = lh_px(215 * U);
    if (tile_min < 90) tile_min = 90;
    int ncols = grid_w / tile_min;
    if (ncols < 2) ncols = 2;
    if (ncols > 8) ncols = 8;
    K.cols = ncols;
    int tile_w = (grid_w - gap * (ncols + 1)) / ncols;
    if (tile_w < 32) tile_w = 32;
    int cap_h = lv_font_get_line_height(FONT_XS) + lh_px(10 * U);
    int row_h = tile_w + cap_h + gap;

    if (n <= 0) {
        lh_label(root, "还没有游戏", FONT_MD, muted, 220, pad, content_y,
                 grid_w, content_h, LV_TEXT_ALIGN_CENTER);
    } else {
        int rows_vis = content_h / row_h;
        if (rows_vis < 1) rows_vis = 1;
        int total_rows = (n + ncols - 1) / ncols;
        int sel_row = K.selected / ncols;
        int start_row = sel_row - rows_vis / 2;
        if (start_row < 0) start_row = 0;
        if (start_row + rows_vis > total_rows) start_row = total_rows - rows_vis;
        if (start_row < 0) start_row = 0;
        int idx_start = start_row * ncols;
        int radius = lh_px(24 * U);
        for (int r = 0; r < rows_vis; r++) {
            for (int cidx = 0; cidx < ncols; cidx++) {
                int idx = idx_start + r * ncols + cidx;
                if (idx >= n) break;
                Game *g = list.items[idx];
                int tx = pad + gap + cidx * (tile_w + gap);
                int ty = content_y + lh_px(8 * U) + r * row_h;
                bool sel = idx == K.selected;
                lv_obj_t *card = lh_cover(root, g, tx, ty, tile_w, tile_w,
                                          radius, false, true, FONT_XL, 0xFFFFFFFF);
                lv_obj_set_style_bg_color(card, lv_color_hex(surface), 0);
                lv_obj_set_style_shadow_width(card, lh_px(sel ? 26 * U : 10 * U), 0);
                lv_obj_set_style_shadow_offset_y(card, lh_px(8 * U), 0);
                lv_obj_set_style_shadow_color(card, lv_color_hex(0x000000), 0);
                lv_obj_set_style_shadow_opa(card, sel ? 130 : 60, 0);

                lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_add_event_cb(card, dk_tile_clicked, LV_EVENT_CLICKED, app);
                lv_obj_set_user_data(card, (void *)(intptr_t)idx);
                if (sel) ui_report_focus_widget(card);
                lh_title_with_lock(root, g, lh_game_name(g), FONT_XS,
                                   sel ? accent : muted, sel ? 255 : 220,
                                   tx, ty + tile_w + lh_px(5 * U),
                                   tile_w, cap_h, LV_TEXT_ALIGN_CENTER);
            }
        }
    }

    /* ── Cover preview panel ──────────────────────────────────── */
    if (show_panel && sel_game) {
        int px0 = pad + grid_w + gap;
        lv_obj_t *panel = lh_box(root, px0, content_y, panel_w, content_h,
                                 lh_px(26 * U), surface, 235);
        lv_obj_set_style_border_width(panel, 1, 0);
        lv_obj_set_style_border_color(panel, lv_color_hex(0x33FFFFFF), 0);
        lv_obj_set_style_border_opa(panel, 255, 0);
        lv_obj_set_style_clip_corner(panel, true, 0);
        int info_h = lh_px(120 * U);
        if (info_h > content_h / 3) info_h = content_h / 3;
        int img_y = lh_px(18 * U);
        int img_h = content_h - info_h - lh_px(18 * U);
        if (img_h < 60) img_h = 60;
        lh_cover(panel, sel_game, lh_px(16 * U), img_y,
                 panel_w - lh_px(32 * U), img_h, lh_px(14 * U), true, false,
                 FONT_HERO, 0xCCFFFFFF);
        lv_obj_t *scrim = art_scrim(panel, 0, content_h - info_h, panel_w,
                                    info_h, 0x000000, 0, 220);
        (void)scrim;
        int ny = content_h - info_h + lh_px(14 * U);
        lh_title_with_lock(panel, sel_game, lh_game_name(sel_game),
                           FONT_MD, 0xFFFFFFFF, 255,
                           lh_px(18 * U), ny, panel_w - lh_px(36 * U),
                           lv_font_get_line_height(FONT_MD) + lh_px(6 * U),
                           LV_TEXT_ALIGN_LEFT);
        char stats[128] = "";
        const char *plat = lh_platform_name(app, sel_game->platform_id);
        if (sel_game->play_count > 0) {
            long long secs = sel_game->play_seconds;
            long long hrs = secs / 3600, mins = (secs % 3600) / 60;
            char time_s[40];
            if (hrs > 0) snprintf(time_s, sizeof(time_s), "%lldh %lldm", hrs, mins);
            else snprintf(time_s, sizeof(time_s), "%lldm", mins);
            snprintf(stats, sizeof(stats), "%s %d %s  %s", tr("已玩"),
                     sel_game->play_count, tr("局"), time_s);
        } else if (plat && plat[0]) {
            snprintf(stats, sizeof(stats), "%s", plat);
        }
        lh_label(panel, stats, FONT_XS, 0xCCFFFFFF, 210, lh_px(18 * U),
                 ny + lv_font_get_line_height(FONT_MD) + lh_px(6 * U),
                 panel_w - lh_px(36 * U), lv_font_get_line_height(FONT_XS),
                 LV_TEXT_ALIGN_LEFT);
    }

    /* ── Collection strip ─────────────────────────────────────── */
    int strip_y = H - strip_h;
    if (cn <= 12) {
        int dot_gap = lh_px(24 * U);
        int total_w = cn * dot_gap;
        int x0 = (W - total_w) / 2;
        int cy = strip_y + strip_h / 2;
        for (int i = 0; i < cn; i++) {
            bool active = i == K.collection;
            int d = active ? lh_px(16 * U) : lh_px(10 * U);
            if (d < 6) d = 6;
            lv_obj_t *dot = lh_box(root, x0 + i * dot_gap + dot_gap / 2 - d / 2,
                                   cy - d / 2, d, d, d / 2,
                                   active ? accent : 0x66FFFFFF, LV_OPA_COVER);
            lv_obj_add_flag(dot, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(dot, dk_dot_clicked, LV_EVENT_CLICKED, app);
            lv_obj_set_user_data(dot, (void *)(intptr_t)i);
        }
    } else {
        int start = K.collection - 2;
        if (start < 0) start = 0;
        if (start + 5 > cn) start = cn - 5;
        int x = lh_px(24 * U);
        for (int i = start; i < start + 5 && i < cn; i++) {
            bool active = i == K.collection;
            int cw = lh_px(200 * U);
            if (x + cw > W) break;
            lv_obj_t *chip = lh_box(root, x, strip_y + lh_px(10 * U), cw,
                                    strip_h - lh_px(20 * U), lh_px(18 * U),
                                    active ? accent : 0x33FFFFFF,
                                    active ? LV_OPA_COVER : LV_OPA_COVER);
            lv_obj_add_flag(chip, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(chip, dk_dot_clicked, LV_EVENT_CLICKED, app);
            lv_obj_set_user_data(chip, (void *)(intptr_t)i);
            lh_label(chip, cols[i].short_name, FONT_XS,
                     active ? 0xFF000000 : text, 230, 0, 0, cw,
                     strip_h - lh_px(20 * U), LV_TEXT_ALIGN_CENTER);
            x += cw + lh_px(10 * U);
        }
    }

    game_list_free(&list);
}

static bool dk_input(App *app, InputAction action)
{
    if (!app) return false;
    if (action == IN_NONE) return false;
    DkCollection cols[128];
    int cn = dk_build_collections(app, cols, 128);
    if (cn < 1) cn = 1;
    if (K.collection >= cn) K.collection = cn - 1;
    if (K.collection < 0) K.collection = 0;

    if (action == IN_LB || action == IN_RB) {
        int dir = action == IN_LB ? -1 : 1;
        K.collection = (K.collection + dir + cn) % cn;
        K.selected = 0;
        K.panel_open = false;
        audio_play(SND_NAV);
        app_rebuild(app);
        return true;
    }
    if (action == IN_LT) {
        K.filter_mode = (K.filter_mode + 1) % 3;
        K.selected = 0;
        audio_play(SND_NAV);
        app_rebuild(app);
        return true;
    }
    if (action == IN_SELECT) {
        K.sort_mode = (K.sort_mode + 1) % 3;
        K.selected = 0;
        audio_play(SND_NAV);
        app_rebuild(app);
        return true;
    }
    if (action == IN_Y) {
        dk_open_search(app);
        return true;
    }
    if (action == IN_START) {
        app_open_tool_menu(app);
        return true;
    }
    if (action == IN_X) {
        GameList list;
        dk_collect(app, &list);
        Game *g = list.count > 0 ? list.items[K.selected < list.count ? K.selected : 0] : NULL;
        game_list_free(&list);
        if (g) app_open_game_menu(app, g);
        return true;
    }
    if (action == IN_CANCEL || action == IN_B || action == IN_PAD_BACK) {
        if (K.panel_open) {
            K.panel_open = false;
            audio_play(SND_BACK);
            app_rebuild(app);
        } else {
            audio_play(SND_BACK);
            app_goto_screen(app, SCREEN_APPS);
        }
        return true;
    }

    GameList list;
    dk_collect(app, &list);
    int n = list.count;
    if (K.selected < 0) K.selected = 0;
    if (K.selected >= n) K.selected = n - 1;
    if (n <= 0) K.selected = 0;
    int cols_n = K.cols > 0 ? K.cols : 5;
    int next = K.selected;
    if (action == IN_LEFT) {
        if (next > 0) next--;
    } else if (action == IN_RIGHT) {
        if (next + 1 < n) next++;
    } else if (action == IN_UP) {
        if (next - cols_n >= 0) next -= cols_n;
    } else if (action == IN_DOWN) {
        if (next + cols_n < n) next += cols_n;
    } else if (action == IN_CONFIRM || action == IN_A) {
        if (n > 0) {
            Game *g = list.items[K.selected];
            game_list_free(&list);
            audio_play(SND_ENTER);
            app_launch_game(app, g);
            return true;
        }
    }
    if (next != K.selected) {
        K.selected = next;
        K.panel_open = true;
        audio_play(SND_NAV);
        game_list_free(&list);
        app_rebuild(app);
        return true;
    }
    game_list_free(&list);
    return true;
}

static void dk_clamp(App *app)
{
    if (!app) return;
    DkCollection cols[128];
    int cn = dk_build_collections(app, cols, 128);
    if (cn < 1) cn = 1;
    if (K.collection < 0) K.collection = 0;
    if (K.collection >= cn) K.collection = cn - 1;
    GameList list;
    dk_collect(app, &list);
    if (K.selected < 0) K.selected = 0;
    if (K.selected >= list.count) K.selected = list.count > 0 ? list.count - 1 : 0;
    game_list_free(&list);
    if (K.filter_mode < 0 || K.filter_mode > 2) K.filter_mode = 0;
    if (K.sort_mode < 0 || K.sort_mode > 2) K.sort_mode = 0;
}

static Game *dk_focused(App *app)
{
    GameList list;
    dk_collect(app, &list);
    Game *g = NULL;
    if (list.count > 0) {
        if (K.selected < 0) K.selected = 0;
        if (K.selected >= list.count) K.selected = list.count - 1;
        g = list.items[K.selected];
    }
    game_list_free(&list);
    return g;
}

static bool dk_at_top_edge(App *app) { (void)app; return false; }
static void dk_resume(App *app) { (void)app; }
static void dk_update(App *app) { (void)app; }
static void dk_destroy(App *app) { (void)app; }


/* ── Generic profile dispatcher ─────────────────────────────────────────── */
static const char *lh_profile(void)
{
    const char *e = theme_style()->layout_ui.home_engine;
    if (e && (!strcmp(e, "iisu") || !strcmp(e, "desktop") ||
              !strcmp(e, "switch")))
        return e;
    const char *id = theme_style()->layout;
    if (id && strcmp(id, "iisu_home") == 0) return "iisu";
    if (id && strcmp(id, "desktop_home") == 0) return "desktop";
    if (id && strcmp(id, "switch_home") == 0) return "switch";
    return "iisu";
}

static void lh_build(App *app, lv_obj_t *root)
{
    const char *p = lh_profile();
    if (strcmp(p, "iisu") == 0) ii_build(app, root);
    else if (strcmp(p, "desktop") == 0) dk_build(app, root);
    else sw_build(app, root);
}
static void lh_update(App *app)
{
    const char *p = lh_profile();
    if (strcmp(p, "iisu") == 0) ii_update(app);
    else if (strcmp(p, "desktop") == 0) dk_update(app);
    else sw_update(app);
}
static bool lh_input(App *app, InputAction action)
{
    const char *p = lh_profile();
    if (strcmp(p, "iisu") == 0) return ii_input(app, action);
    if (strcmp(p, "desktop") == 0) return dk_input(app, action);
    return sw_input(app, action);
}
static void lh_clamp(App *app)
{
    const char *p = lh_profile();
    if (strcmp(p, "iisu") == 0) ii_clamp(app);
    else if (strcmp(p, "desktop") == 0) dk_clamp(app);
    else sw_clamp(app);
}
static Game *lh_focused(App *app)
{
    const char *p = lh_profile();
    if (strcmp(p, "iisu") == 0) return ii_focused(app);
    if (strcmp(p, "desktop") == 0) return dk_focused(app);
    return sw_focused(app);
}
static bool lh_at_top_edge(App *app)
{
    const char *p = lh_profile();
    if (strcmp(p, "iisu") == 0) return ii_at_top_edge(app);
    if (strcmp(p, "desktop") == 0) return dk_at_top_edge(app);
    return sw_at_top_edge(app);
}
static void lh_resume(App *app)
{
    const char *p = lh_profile();
    if (strcmp(p, "iisu") == 0) ii_resume(app);
    else if (strcmp(p, "desktop") == 0) dk_resume(app);
    else sw_resume(app);
}
static void lh_destroy(App *app)
{
    const char *p = lh_profile();
    if (strcmp(p, "iisu") == 0) ii_destroy(app);
    else if (strcmp(p, "desktop") == 0) dk_destroy(app);
    else sw_destroy(app);
}
static void lh_settings(App *app, lv_obj_t *root)
{
    const char *p = lh_profile();
    int style = strcmp(p, "iisu") == 0 ? 1 : (strcmp(p, "desktop") == 0 ? 2 : 0);
    (void)root;
    ui_settings_layout_build(app, style);
}

const LayoutPlugin layout_home_engine = {
    "layout_home",
    lh_build,
    lh_update,
    lh_input,
    lh_clamp,
    lh_focused,
    lh_at_top_edge,
    lh_resume,
    lh_destroy,
    lh_settings,
};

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
#include <unistd.h>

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
    "主页", "应用库", "收藏", "截图", "应用商店", "文件管理", "设置",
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
    lv_obj_t *app_cards[64];
    lv_obj_t *app_titles[64];
    int app_item_count;
    lv_obj_t *top_tabs[64];
    lv_obj_t *top_strip;
    int top_count;
    int top_index;
    int top_platform[64];
    bool apps_on_dock;
    bool apps_on_cats;
    bool apps_all;
    int apps_view_start;
    int apps_cols;
    int apps_rows;
    int apps_tile;
    int apps_gap_x;
    int apps_pad_x;
    int scroll_mode; /* 1 = apps, 2 = home games */
    lv_obj_t *clock;
    lv_obj_t *batt_label;
    lv_obj_t *batt_icon;
    lv_obj_t *batt_fill;
    lv_obj_t *batt_bolt;
    lv_obj_t *wifi_img;
    lv_obj_t *wifi_slash;
    lv_obj_t *bt_img;
    lv_obj_t *bt_slash;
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

enum {
    LH_LINK_OFF = 0,
    LH_LINK_IDLE = 1,
    LH_LINK_ON = 2,
};

static int lh_wifi_link_state(const App *app)
{
    if (!app || !app->wifi.available || !app->wifi.enabled)
        return LH_LINK_OFF;
    bool connected = app->sys.wifi >= 0
                         ? app->sys.wifi == 1
                         : app->wifi.current_ssid[0] != '\0';
    return connected ? LH_LINK_ON : LH_LINK_IDLE;
}

static int lh_bt_link_state(const App *app)
{
    if (!app || !app->bt.available || !app->bt.enabled)
        return LH_LINK_OFF;
    for (int i = 0; i < app->bt.count; i++)
        if (app->bt.items[i].connected) return LH_LINK_ON;
    return LH_LINK_IDLE;
}

static void lh_link_icon_look(lv_obj_t *img, uint32_t color, lv_opa_t opa)
{
    if (!img || !lv_obj_is_valid(img)) return;
    lv_obj_set_style_image_recolor(img, lv_color_hex(color), 0);
    lv_obj_set_style_image_opa(img, opa, 0);
}

static void lh_link_slash_show(lv_obj_t *slash, bool off)
{
    if (!slash || !lv_obj_is_valid(slash)) return;
    if (off) lv_obj_remove_flag(slash, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(slash, LV_OBJ_FLAG_HIDDEN);
}

static void sw_apply_link_icons(App *app)
{
    int ws = lh_wifi_link_state(app);
    if (ws != S.last_wifi) {
        S.last_wifi = ws;
        HomeColors c;
        lh_colors(&c);
        uint32_t col = ws == LH_LINK_ON ? c.text : c.muted;
        lv_opa_t opa = ws == LH_LINK_ON ? 230
                                        : (ws == LH_LINK_IDLE ? 140 : 110);
        lh_link_icon_look(S.wifi_img, col, opa);
        lh_link_icon_look(S.wifi_slash, col, opa);
        lh_link_slash_show(S.wifi_slash, ws == LH_LINK_OFF);
    }
    int bs = lh_bt_link_state(app);
    if (bs != S.last_bt) {
        S.last_bt = bs;
        HomeColors c;
        lh_colors(&c);
        uint32_t col = bs == LH_LINK_ON ? 0xFF3B9CFF : c.muted;
        lv_opa_t opa = bs == LH_LINK_ON ? 255
                                        : (bs == LH_LINK_IDLE ? 140 : 110);
        lh_link_icon_look(S.bt_img, col, opa);
        lh_link_icon_look(S.bt_slash, col, opa);
        lh_link_slash_show(S.bt_slash, bs == LH_LINK_OFF);
    }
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
    sw_apply_link_icons(app);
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
    S.selected = idx;
    S.zone = SW_ZONE_GAMES;
    Game *g = list.items[idx];
    game_list_free(&list);
    audio_play(SND_ENTER);
    app_launch_game(app, g);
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
            S.apps_on_dock = false;
            S.apps_on_cats = false;
            S.apps_all = false;
            S.apps_view_start = 0;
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

static void sw_top_clicked(lv_event_t *e)
{
    App *app = (App *)lv_event_get_user_data(e);
    if (!app) return;
    int idx = (int)(intptr_t)lv_obj_get_user_data(
        (lv_obj_t *)lv_event_get_target(e));
    if (idx < 0 || idx >= S.top_count) return;
    audio_play(SND_NAV);
    sw_top_activate(app, idx, true);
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
    int max_avail = W - pad_x * 2 - lh_px(540 * U);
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
        lv_obj_add_flag(tab, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(tab, sw_top_clicked, LV_EVENT_CLICKED, app);
        lv_obj_set_user_data(tab, (void *)(intptr_t)i);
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

typedef struct {
    App *app;
    int start_x;
    int start_y;
    bool active;
    bool consumed;
} SwTouchState;

static SwTouchState g_sw_touch;

static void sw_touch_pressed(lv_event_t *e)
{
    App *app = (App *)lv_event_get_user_data(e);
    lv_indev_t *indev = lv_indev_active();
    if (!app || app->screen != SCREEN_APPS || !indev) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    g_sw_touch.app = app;
    g_sw_touch.start_x = p.x;
    g_sw_touch.start_y = p.y;
    g_sw_touch.active = true;
    g_sw_touch.consumed = false;
}

static void sw_touch_commit(App *app, lv_indev_t *indev, int dx, int dy)
{
    int adx = dx < 0 ? -dx : dx;
    int ady = dy < 0 ? -dy : dy;
    if (adx < lh_px(44.0f) && ady < lh_px(44.0f)) return;
    g_sw_touch.consumed = true;
    InputAction act = IN_NONE;
    if (S.apps_all) {
        if (adx >= ady) act = dx < 0 ? IN_RIGHT : IN_LEFT;
        else act = dy < 0 ? IN_DOWN : IN_UP;
    } else if (adx >= ady) {
        act = dx < 0 ? IN_RIGHT : IN_LEFT;
    }
    if (act != IN_NONE) app->pending_input_action = (int)act;
    if (indev) lv_indev_wait_release(indev);
}

static void sw_touch_pressing(lv_event_t *e)
{
    if (!g_sw_touch.active || g_sw_touch.consumed) return;
    App *app = (App *)lv_event_get_user_data(e);
    lv_indev_t *indev = lv_indev_active();
    if (!app || app->screen != SCREEN_APPS || !indev) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    sw_touch_commit(app, indev, p.x - g_sw_touch.start_x,
                    p.y - g_sw_touch.start_y);
}

static void sw_touch_released(lv_event_t *e)
{
    App *app = (App *)lv_event_get_user_data(e);
    lv_indev_t *indev = lv_indev_active();
    if (g_sw_touch.active && !g_sw_touch.consumed && app &&
        app->screen == SCREEN_APPS && indev) {
        lv_point_t p;
        lv_indev_get_point(indev, &p);
        sw_touch_commit(app, indev, p.x - g_sw_touch.start_x,
                        p.y - g_sw_touch.start_y);
    }
    g_sw_touch.active = false;
}

static void sw_touch_attach(lv_obj_t *obj, App *app)
{
    if (!obj || !app) return;
    lv_obj_add_event_cb(obj, sw_touch_pressed, LV_EVENT_PRESSED, app);
    lv_obj_add_event_cb(obj, sw_touch_pressing, LV_EVENT_PRESSING, app);
    lv_obj_add_event_cb(obj, sw_touch_released, LV_EVENT_RELEASED, app);
    lv_obj_add_event_cb(obj, sw_touch_released, LV_EVENT_PRESS_LOST, app);
}

static void sw_cat_clicked(lv_event_t *e)
{
    App *app = (App *)lv_event_get_user_data(e);
    lv_obj_t *target = (lv_obj_t *)lv_event_get_target(e);
    if (!app || !target) return;
    int cat = (int)(intptr_t)lv_obj_get_user_data(target);
    if (cat < 0 || cat >= apps_category_count()) return;
    S.apps_on_dock = false;
    S.apps_on_cats = false;
    S.apps_view_start = 0;
    app->app_focus = 0;
    app_set_app_category(app, apps_category_id(cat));
    audio_play(SND_NAV);
    app_rebuild(app);
}

static void sw_app_all_clicked(lv_event_t *e)
{
    App *app = (App *)lv_event_get_user_data(e);
    if (!app || g_sw_touch.consumed) return;
    S.apps_all = true;
    S.apps_on_cats = false;
    S.apps_on_dock = false;
    S.apps_view_start = 0;
    app->app_focus = 0;
    audio_play(SND_ENTER);
    app_rebuild(app);
}

static void sw_apps_sort_recent(App *app)
{
    if (!app) return;
    int n = app->app_filter_count;
    for (int i = 1; i < n; i++) {
        int key = app->app_filter[i];
        if (key < 0 || key >= app->apps.count) continue;
        long long kt = app->apps.apps[key].last_run;
        int j = i - 1;
        while (j >= 0) {
            int prev = app->app_filter[j];
            long long pt = (prev >= 0 && prev < app->apps.count)
                               ? app->apps.apps[prev].last_run : 0;
            if (pt >= kt) break;
            app->app_filter[j + 1] = prev;
            j--;
        }
        app->app_filter[j + 1] = key;
    }
}

/* Switch app pages always list apps by most-recently-run.  The single-row
 * library view shows everything (category tabs only live in the full-screen
 * all-apps view). */
static void sw_apps_prepare(App *app)
{
    if (!app) return;
    if (!S.apps_all) {
        snprintf(app->app_cat, sizeof(app->app_cat), "all");
        app->app_cat_focus = 0;
    }
    app_filter_apps(app);
    sw_apps_sort_recent(app);
}

static void sw_build_apps_title(App *app, lv_obj_t *root, int W, float U,
                                const HomeColors *c, int top_h, int pad_x)
{
    S.top_count = 0;
    S.top_strip = NULL;
    S.top_index = 0;
    memset(S.top_tabs, 0, sizeof(S.top_tabs));

    int cfg_tabh = theme_style()->layout_ui.home_tab_h;
    if (cfg_tabh < 30) cfg_tabh = 68;
    int cfg_dot = theme_style()->layout_ui.home_tab_dot;
    if (cfg_dot < 6) cfg_dot = 16;
    int tab_h = lh_px((float)cfg_tabh * U);
    if (tab_h > top_h - lh_px(14 * U)) tab_h = top_h - lh_px(14 * U);
    if (tab_h < 34) tab_h = 34;
    int dot = lh_px((float)cfg_dot * U);
    if (dot < 10) dot = 10;
    int label_h = tab_h - dot - lh_px(4 * U);
    int md_line = lv_font_get_line_height(FONT_MD);
    if (label_h < md_line) label_h = md_line;
    int strip_y = (top_h - tab_h) / 2;

    if (!S.apps_all) {
        /* Single-row library page only shows the "应用库" title; category
         * tabs appear after entering the full-screen all-apps view. */
        const char *label = tr("应用库");
        int tw = ui_text_width(label, (int)strlen(label), FONT_MD, 0) +
                 lh_px(20 * U);
        if (tw < lh_px(84 * U)) tw = lh_px(84 * U);
        lv_obj_t *tab = lh_box(root, pad_x, strip_y, tw, tab_h, tab_h / 2,
                               c->card, LV_OPA_TRANSP);
        lv_obj_remove_flag(tab, LV_OBJ_FLAG_CLICKABLE);
        lh_label(tab, label, FONT_MD, c->text, 255, 0, 0, tw, label_h,
                 LV_TEXT_ALIGN_CENTER);
        lv_obj_t *d = lh_box(tab, (tw - dot) / 2, tab_h - dot, dot, dot,
                             dot / 2, c->accent, LV_OPA_COVER);
        lv_obj_set_style_shadow_width(d, lh_px(8 * U), 0);
        lv_obj_set_style_shadow_color(d, lv_color_hex(c->accent), 0);
        lv_obj_set_style_shadow_opa(d, 120, 0);
        return;
    }

    /* Full-screen view keeps the page title at the far left and shows the
     * application categories as a horizontally scrolling strip. */
    const char *title = tr("应用库");
    int title_w = ui_text_width(title, (int)strlen(title), FONT_MD, 0) +
                  lh_px(18 * U);
    if (title_w < lh_px(84 * U)) title_w = lh_px(84 * U);
    lv_obj_t *title_lbl = lh_label(root, title, FONT_MD, c->text, 255,
                                   pad_x, strip_y, title_w, label_h,
                                   LV_TEXT_ALIGN_LEFT);
    lv_obj_remove_flag(title_lbl, LV_OBJ_FLAG_CLICKABLE);

    int gap = lh_px(8 * U);
    int text_pad = lh_px(20 * U);
    int cats = apps_category_count();
    int widths[16];
    if (cats > 16) cats = 16;
    for (int i = 0; i < cats; i++) {
        const char *label = tr(apps_category_label(i));
        int tw = ui_text_width(label, (int)strlen(label), FONT_MD, 0) +
                 text_pad * 2;
        if (tw < lh_px(84 * U)) tw = lh_px(84 * U);
        widths[i] = tw;
    }
    int strip_x = pad_x + title_w + lh_px(10 * U);
    int max_avail = W - strip_x - pad_x - lh_px(470 * U);
    if (max_avail < lh_px(240 * U)) max_avail = W - strip_x - pad_x;
    if (max_avail < lh_px(120 * U)) max_avail = lh_px(120 * U);
    int total_w = 0;
    for (int i = 0; i < cats; i++)
        total_w += widths[i] + (i > 0 ? gap : 0);
    int view_w = total_w < max_avail ? total_w : max_avail;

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

    int cur_cat = apps_category_index(app->app_cat);
    int tx = 0;
    lv_obj_t *focus_tab = NULL;
    for (int i = 0; i < cats; i++) {
        bool sel = i == cur_cat;
        int tw = widths[i];
        lv_obj_t *tab = lh_box(strip, tx, 0, tw, tab_h, tab_h / 2,
                               c->card, LV_OPA_TRANSP);
        lv_obj_add_flag(tab, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(tab, sw_cat_clicked, LV_EVENT_CLICKED, app);
        lv_obj_set_user_data(tab, (void *)(intptr_t)i);
        lh_label(tab, apps_category_label(i), FONT_MD,
                 sel ? c->text : c->muted, sel ? 255 : 210,
                 0, 0, tw, label_h, LV_TEXT_ALIGN_CENTER);
        if (sel) {
            lv_obj_t *d = lh_box(tab, (tw - dot) / 2, tab_h - dot,
                                 dot, dot, dot / 2, c->accent, LV_OPA_COVER);
            lv_obj_set_style_shadow_width(d, lh_px(8 * U), 0);
            lv_obj_set_style_shadow_color(d, lv_color_hex(c->accent), 0);
            lv_obj_set_style_shadow_opa(d, 120, 0);
            focus_tab = tab;
        }
        tx += tw + gap;
    }
    lv_obj_update_layout(strip);
    if (focus_tab) ui_scroll_into_view(focus_tab, false);
}

static void sw_app_clicked(lv_event_t *e)
{
    App *app = (App *)lv_event_get_user_data(e);
    if (!app || g_sw_touch.consumed) return;
    int gi = (int)(intptr_t)lv_obj_get_user_data((lv_obj_t *)lv_event_get_target(e));
    if (gi < 0 || gi >= app->apps.count) return;
    audio_play(SND_ENTER);
    app_launch_app_entry(app, gi);
}

static void sw_scroll_set_focus(App *app, int idx)
{
    if (!app || idx < 0 || idx >= S.app_item_count) return;
    bool games = S.scroll_mode == 2;
    int old = games ? S.selected : app->app_focus;
    if (old == idx) return;
    if (old >= 0 && old < S.app_item_count && S.app_titles[old])
        lv_obj_add_flag(S.app_titles[old], LV_OBJ_FLAG_HIDDEN);
    if (games) { S.selected = idx; S.zone = SW_ZONE_GAMES; }
    else app->app_focus = idx;
    if (S.app_titles[idx])
        lv_obj_remove_flag(S.app_titles[idx], LV_OBJ_FLAG_HIDDEN);
    if (S.app_cards[idx]) ui_report_focus_widget(S.app_cards[idx]);
}

static void sw_apps_scroll_event(lv_event_t *e)
{
    App *app = (App *)lv_event_get_user_data(e);
    lv_obj_t *strip = (lv_obj_t *)lv_event_get_target(e);
    if (!app || !strip) return;
    if (S.scroll_mode == 1 &&
        (app->screen != SCREEN_APPS || S.apps_all)) return;
    if (S.scroll_mode == 2 && app->screen != SCREEN_HOME) return;
    if (S.scroll_mode == 0) return;
    int tile = S.apps_tile;
    int gap = S.apps_gap_x;
    if (tile <= 0) return;
    int W = lv_obj_get_width(strip);
    if (W <= 0) return;
    int sx = lv_obj_get_scroll_x(strip);
    int pitch = tile + gap;
    int n = S.app_item_count;
    if (n <= 0) return;
    int idx = (int)lroundf((float)sx / (float)pitch);
    if (idx < 0) idx = 0;
    if (idx >= n) idx = n - 1;
    sw_scroll_set_focus(app, idx);
}

static void sw_build(App *app, lv_obj_t *root_unused)
{
    (void)root_unused;
    if (!app) return;
    bool apps_page = app->screen == SCREEN_APPS;
    lv_obj_t *root;
    int W, H;
    lh_home_prepare(app, &root, &W, &H);
    float U = lh_layout_scale(app, H);
    HomeColors c;
    lh_colors(&c);

    memset(S.dock_objs, 0, sizeof(S.dock_objs));
    S.clock = S.batt_label = S.batt_icon = S.batt_fill = NULL;
    S.batt_bolt = S.wifi_img = S.wifi_slash = NULL;
    S.bt_img = S.bt_slash = NULL;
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
    /* Top-left: app-library title, or horizontally arranged platform tabs
     * for quick multi-platform switching; 主页 (all games) is the default
     * selected tab. */
    if (apps_page) {
        sw_build_apps_title(app, root, W, U, &c, top_h, pad_x);
    } else if (theme_style()->layout_ui.home_show_tabs) {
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
    int avatar_d = lh_px(70 * U);
    if (avatar_d < 34) avatar_d = 34;
    if (avatar_d > stat_h) avatar_d = stat_h;
    int avatar_x = W - pad_x - avatar_d;
    lh_avatar_badge(app, root, avatar_x, (stat_h - avatar_d) / 2, avatar_d,
                    PAL.accent, PAL.accent2);
    int rx = W - pad_x - avatar_d - lh_px(14 * U) - bat_pct_w;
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
    S.bt_slash = lh_icon(root, rx, sy + (stat_h - bt_sz) / 2, bt_sz,
                         ICON_SLASH, c.muted, 150);
    if (S.bt_slash) lv_obj_add_flag(S.bt_slash, LV_OBJ_FLAG_HIDDEN);
    rx -= lh_px(6 * U) + wifi_sz;
    S.wifi_img = lh_icon(root, rx, sy + (stat_h - wifi_sz) / 2, wifi_sz,
                         ICON_WIFI, c.text, 230);
    S.wifi_slash = lh_icon(root, rx, sy + (stat_h - wifi_sz) / 2, wifi_sz,
                           ICON_SLASH, c.text, 230);
    if (S.wifi_slash) lv_obj_add_flag(S.wifi_slash, LV_OBJ_FLAG_HIDDEN);
    rx -= lh_px(14 * U) + clk_w;
    S.clock = lh_label(root, clock_s, FONT_LG, c.text, 255, rx, sy, clk_w,
                       stat_h, LV_TEXT_ALIGN_RIGHT);

    /* Collect the games list or filtered app list early: the dock position
     * and the content block are resolved together from measured sizes. */
    GameList list;
    memset(&list, 0, sizeof(list));
    int n = 0;
    bool apps_all_tile = false;
    if (apps_page) {
        sw_apps_prepare(app);
        int raw_n = app->app_filter_count;
        int max_apps = sw_cfg_max();
        apps_all_tile = !S.apps_all && raw_n > max_apps;
        n = apps_all_tile ? max_apps + 1 : raw_n;
        if (n <= 0) app->app_focus = 0;
        else {
            if (app->app_focus < 0) app->app_focus = 0;
            if (app->app_focus >= n) app->app_focus = n - 1;
        }
    } else {
        sw_collect(app, &list);
        n = sw_display_count(&list);
        if (S.selected < 0) S.selected = 0;
        if (S.selected >= n) S.selected = n - 1;
        if (n <= 0) S.selected = 0;
        sw_window_follow(n);
    }

    /* ── Bottom hint strip (auto height from measured font metrics) ── */
    int hint_line = lv_font_get_line_height(FONT_SM);
    int hint_pad_y = lh_px(12 * U);
    if (hint_pad_y < 4) hint_pad_y = 4;
    int hint_h = hint_line + hint_pad_y * 2;
    int sep_y = H - hint_h;

    /* No separator line above the hint strip; larger hint typography. */
    lh_box(root, 0, sep_y, W, hint_h, 0, c.bg, LV_OPA_COVER);
    char sw_hint_fmt[192];
    snprintf(sw_hint_fmt, sizeof(sw_hint_fmt), "%s",
             tr(apps_page ? "{A} 打开  {X} 编辑  {Y} 新增  {B} 返回"
                          : "{A} 启动  {X} 选项  {Y} 搜索  {B} 返回"));
    char sw_hint[224];
    ui_button_hint(app, sw_hint, sizeof(sw_hint), sw_hint_fmt);
    lh_label(root, sw_hint, FONT_SM, c.muted,
             225, pad_x, sep_y, W - pad_x * 2, hint_h,
             LV_TEXT_ALIGN_LEFT);
    const char *right_hint = apps_page ? "应用库" : "Switch 首页";
    if (apps_page) {
        if (S.apps_on_dock && S.dock_index >= 0 && S.dock_index < DOCK_COUNT)
            right_hint = DOCK_LABELS[S.dock_index];
    } else if (S.zone == SW_ZONE_DOCK && S.dock_index >= 0 &&
               S.dock_index < DOCK_COUNT) {
        right_hint = DOCK_LABELS[S.dock_index];
    }
    lh_label(root, right_hint, FONT_SM, c.muted, 185, pad_x,
             sep_y, W - pad_x * 2, hint_h, LV_TEXT_ALIGN_RIGHT);

    /* ── Dock + cover geometry ──────────────────────────────────── */
    int cfg_circle = theme_style()->layout_ui.home_dock_circle;
    if (cfg_circle < 60) cfg_circle = 126;
    int cfg_dock_gap = theme_style()->layout_ui.home_dock_gap;
    if (cfg_dock_gap < 4) cfg_dock_gap = 22;
    int circle_norm = lh_px((float)cfg_circle * U);
    int dock_gap = lh_px((float)cfg_dock_gap * U);
    int dock_pad_y = lh_px(14 * U);
    int dock_h = circle_norm + dock_pad_y * 2;
    int avail = W - pad_x * 2;
    const int cover_cols = sw_cfg_cols();
    bool show_names = theme_style()->layout_ui.home_show_names;
    int name_h = lv_font_get_line_height(FONT_LG) + lh_px(6 * U);
    int name_gap = lh_px(10 * U);
    int title_block = show_names ? name_h + name_gap : 0;

    int page_start = S.view_start;
    int page_end = page_start + cover_cols;
    if (page_end > n) page_end = n;
    int vis_n = page_end - page_start;
    if (vis_n < 1) vis_n = 1;

    int item_w[SW_MAX_COLS];
    int item_x[SW_MAX_COLS];
    int item_h = 0, total_w = 0, icon_sz = 64;
    int area_top = top_h;
    bool draw_dock = !(apps_page && S.apps_all);
    if (!draw_dock) S.apps_on_dock = false;
    int dock_top = sep_y - dock_h - lh_px(24 * U);
    if (dock_top < area_top + 140) dock_top = area_top + 140;
    if (dock_top + dock_h > sep_y) dock_top = sep_y - dock_h;
    int area_h = draw_dock ? dock_top - area_top : sep_y - area_top;
    if (area_h < 140) area_h = 140;

    if (!apps_page) {
        for (int pass = 0; pass < 3; pass++) {
            if (n > 0) {
                int cfg_gap = theme_style()->layout_ui.home_cover_gap;
                if (cfg_gap < 0) cfg_gap = 12;
                int cover_gap = lh_px((float)cfg_gap * U);
                int sz = (W - pad_x * 2 - cover_gap * (cover_cols - 1)) / cover_cols;
                if (sz > (int)(area_h * 0.86f)) sz = (int)(area_h * 0.86f);
                if (sz < 64) sz = 64;
                icon_sz = sz;
                item_h = icon_sz;
                total_w = 0;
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
            }
        }
    }
    int radius = lh_px(30 * U);
    if (radius > icon_sz / 6) radius = icon_sz / 6;
    if (radius < 8) radius = 8;

    /* Draw the rounded dock panel + circles, except on the full-screen
     * all-apps view which has no bottom dock bar. */
    if (draw_dock) {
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
        /* Rounded dock panel wraps the circles with a small even gap; the
         * circle row is centred both horizontally and vertically inside it. */
        if (theme_style()->layout_ui.home_dock_panel) {
            /* Semicircular pill ends on the dock panel. */
            int dock_r = dock_h / 2;
            lv_obj_t *dock_bar = lh_box(root, panel_x, dock_top, panel_w,
                                        dock_h, dock_r, PAL.surface,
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
            bool focused = apps_page ? (S.apps_on_dock && S.dock_index == i)
                                     : (S.zone == SW_ZONE_DOCK && S.dock_index == i);
            bool page_active = apps_page && i == DOCK_APPS;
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

            uint32_t ic_col = (focused || page_active) ? c.accent : c.muted;
            if (i == DOCK_FAVORITES && !focused && !page_active) ic_col = 0xFFE8272A;
            int isz = sz * 47 / 100;
            lv_obj_t *im = lh_icon(circle, (sz - isz) / 2, (sz - isz) / 2,
                                   isz, DOCK_ICONS[i], ic_col, 255);
            (void)im;
            dx += sz + dock_gap;
        }
    }

    /* ── App grid (应用库) ─────────────────────────────────────── */
    if (apps_page) {
        int cols = sw_cfg_cols();
        if (cols < 1) cols = 4;
        if (cols > SW_MAX_COLS) cols = SW_MAX_COLS;
        int cfg_gap = theme_style()->layout_ui.home_cover_gap;
        if (cfg_gap < 0) cfg_gap = 12;
        int gap = lh_px((float)cfg_gap * U);
        if (gap < 4) gap = 4;
        int avail_w = W - pad_x * 2;

        /* Single-row app library mirrors the Switch home cover row: the
         * selected app's name sits above the row, no captions under icons. */
        int app_title_h = lv_font_get_line_height(FONT_LG);
        int app_title_gap = lh_px(10 * U);
        int app_title_block = app_title_gap + app_title_h + lh_px(6 * U);
        int avail_h = area_h - lh_px(16 * U) - app_title_block;
        if (avail_h < lh_px(120 * U)) avail_h = lh_px(120 * U);
        int tile = (avail_w - gap * (cols - 1)) / cols;
        if (tile > (int)(avail_h * 0.98f)) tile = (int)(avail_h * 0.98f);
        if (tile < lh_px(96 * U)) tile = lh_px(96 * U);
        int tile_r = lh_px(28 * U);
        if (tile_r > tile / 5) tile_r = tile / 5;
        if (tile_r < 10) tile_r = 10;
        S.apps_cols = cols;
        S.apps_rows = 1;

        int per_page = cols;
        /* Slide the visible window one item at a time (same behaviour as the
         * Switch home cover row) instead of flipping whole pages. */
        int vs = S.apps_view_start;
        int max_start = n > per_page ? n - per_page : 0;
        if (vs > max_start) vs = max_start;
        if (vs < 0) vs = 0;
        if (app->app_focus < vs) vs = app->app_focus;
        else if (app->app_focus >= vs + per_page)
            vs = app->app_focus - per_page + 1;
        if (vs > max_start) vs = max_start;
        if (vs < 0) vs = 0;
        S.apps_view_start = vs;
        app->app_page = 0;
        int app_page_start = vs;
        int app_vis = n - app_page_start;
        if (app_vis > per_page) app_vis = per_page;
        if (app_vis < 0) app_vis = 0;
        bool grid_focused = !S.apps_on_dock && !S.apps_on_cats;

        if (S.apps_all && n > 0) {
            /* Full-screen all-apps layout: square artwork tiles in a 6-column
             * grid across the whole screen, no captions under every tile;
             * only the selected app's name floats near the focused tile. */
            int gcols = W >= 1000 * U ? 6 : 5;
            if (gcols > 6) gcols = 6;
            int grows = 4;
            int ggapx = lh_px(16 * U);
            if (ggapx < 6) ggapx = 6;
            int ggapy = lh_px(14 * U);
            if (ggapy < 6) ggapy = 6;
            int g_avail_w = W - pad_x * 2;
            int g_avail_h = area_h - lh_px(12 * U);
            int gtw = (g_avail_w - ggapx * (gcols - 1)) / gcols;
            int gth = (g_avail_h - ggapy * (grows - 1)) / grows;
            int gtile = gtw < gth ? gtw : gth;
            if (gtile < lh_px(72 * U)) gtile = lh_px(72 * U);
            S.apps_cols = gcols;
            S.apps_rows = grows;
            int per_page2 = gcols * grows;
            int pages2 = (n + per_page2 - 1) / per_page2;
            int page2 = app->app_focus / per_page2;
            if (page2 < 0) page2 = 0;
            if (page2 >= pages2) page2 = pages2 - 1;
            int page_start2 = page2 * per_page2;
            int vis2 = n - page_start2;
            if (vis2 > per_page2) vis2 = per_page2;
            if (vis2 < 0) vis2 = 0;
            int used_rows = (vis2 + gcols - 1) / gcols;
            if (used_rows < 1) used_rows = 1;
            if (used_rows > grows) used_rows = grows;
            int total_h2 = used_rows * gtile + (used_rows - 1) * ggapy;
            int gy02 = area_top + (area_h - total_h2) / 2;
            if (gy02 < area_top + lh_px(4 * U))
                gy02 = area_top + lh_px(4 * U);
            int tile_r2 = lh_px(20 * U);
            if (tile_r2 > gtile / 5) tile_r2 = gtile / 5;
            if (tile_r2 < 8) tile_r2 = 8;
            int disc_inset = lh_px(10 * U);
            int sel_x = 0, sel_y = 0, sel_valid = 0;
            char sel_name[160] = "";
            for (int fi = 0; fi < vis2; fi++) {
                int fp = page_start2 + fi;
                if (fp < 0 || fp >= app->app_filter_count) continue;
                int gi = app->app_filter[fp];
                if (gi < 0 || gi >= app->apps.count) continue;
                AppEntry *entry = &app->apps.apps[gi];
                int r = fi / gcols;
                int col = fi % gcols;
                /* Rows stay left-aligned on the same grid origin; a short
                 * last row must not be centered. */
                int grid_w = gcols * gtile + (gcols - 1) * ggapx;
                int rx = (W - grid_w) / 2;
                int x = rx + col * (gtile + ggapx);
                int y = gy02 + r * (gtile + ggapy);
                bool sel = fp == app->app_focus;
                lv_obj_t *card = lh_box(root, x, y, gtile, gtile, tile_r2,
                                        c.card, LV_OPA_COVER);
                lv_obj_set_style_border_width(card, 1, 0);
                lv_obj_set_style_border_color(card, lv_color_hex(c.line), 0);
                lv_obj_set_style_border_opa(card, 160, 0);
                lv_obj_set_style_shadow_width(card,
                    sel ? lh_px(22 * U) : lh_px(6 * U), 0);
                lv_obj_set_style_shadow_color(card, lv_color_hex(0x000000), 0);
                lv_obj_set_style_shadow_opa(card, sel ? 120 : 45, 0);
                lv_obj_set_style_shadow_offset_y(card, lh_px(6 * U), 0);
                lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_add_flag(card, LV_OBJ_FLAG_SNAPPABLE);
                lv_obj_add_event_cb(card, sw_app_clicked,
                                    LV_EVENT_CLICKED, app);
                sw_touch_attach(card, app);
                lv_obj_set_user_data(card, (void *)(intptr_t)gi);
                bool drew_icon = false;
                if (entry->icon[0] && file_exists(entry->icon)) {
                    char *src = ui_img_src(entry->icon);
                    if (src) {
                        lv_obj_t *img = lv_image_create(card);
                        lv_obj_remove_style_all(img);
                        lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
                        lv_obj_set_pos(img, 0, 0);
                        lv_obj_set_size(img, gtile, gtile);
                        lv_image_set_src(img, src);
                        lv_image_set_inner_align(img,
                                                 LV_IMAGE_ALIGN_CONTAIN);
                        free(src);
                        drew_icon = true;
                    }
                }
                if (!drew_icon) {
                    int dsz = gtile - disc_inset * 2;
                    if (dsz < 12) dsz = 12;
                    lv_obj_t *disc = lh_box(card, disc_inset, disc_inset,
                                            dsz, dsz, dsz / 2,
                                            sel ? c.accent : c.card,
                                            LV_OPA_COVER);
                    lv_obj_set_style_border_width(disc, 1, 0);
                    lv_obj_set_style_border_color(disc,
                        lv_color_hex(c.line), 0);
                    lv_obj_set_style_border_opa(disc, 180, 0);
                    char glyph[8] = {0};
                    const char *p = entry->name[0] ? entry->name : "?";
                    int bytes = 1;
                    unsigned char ch = (unsigned char)*p;
                    if ((ch & 0xE0) == 0xC0) bytes = 2;
                    else if ((ch & 0xF0) == 0xE0) bytes = 3;
                    else if ((ch & 0xF8) == 0xF0) bytes = 4;
                    memcpy(glyph, p, (size_t)bytes);
                    lh_label(disc, glyph, FONT_XL, 0xFFFFFFFF, 255,
                             0, 0, dsz, dsz, LV_TEXT_ALIGN_CENTER);
                }
                if (sel) {
                    sel_x = x;
                    sel_y = y;
                    sel_valid = 1;
                    snprintf(sel_name, sizeof(sel_name), "%s", entry->name);
                    if (grid_focused) ui_report_focus_widget(card);
                }
            }
            if (sel_valid) {
                int fw = ui_text_width(sel_name, (int)strlen(sel_name),
                                       FONT_SM, 0) + lh_px(30 * U);
                if (fw > W - pad_x * 2) fw = W - pad_x * 2;
                int ph = lv_font_get_line_height(FONT_SM) + lh_px(12 * U);
                int px = sel_x + (gtile - fw) / 2;
                if (px < pad_x) px = pad_x;
                if (px + fw > W - pad_x) px = W - pad_x - fw;
                int py = sel_y + gtile + lh_px(6 * U);
                if (py + ph > area_top + area_h - lh_px(2 * U))
                    py = sel_y - ph - lh_px(6 * U);
                if (py < area_top + lh_px(2 * U))
                    py = area_top + lh_px(2 * U);
                lv_obj_t *pill = lh_box(root, px, py, fw, ph, ph / 2,
                                        c.card, LV_OPA_COVER);
                lv_obj_set_style_border_width(pill, 1, 0);
                lv_obj_set_style_border_color(pill, lv_color_hex(c.line), 0);
                lv_obj_set_style_border_opa(pill, 200, 0);
                lv_obj_set_style_shadow_width(pill, lh_px(12 * U), 0);
                lv_obj_set_style_shadow_color(pill, lv_color_hex(0x000000), 0);
                lv_obj_set_style_shadow_opa(pill, 110, 0);
                lv_obj_set_style_shadow_offset_y(pill, lh_px(4 * U), 0);
                lv_obj_remove_flag(pill, LV_OBJ_FLAG_CLICKABLE);
                lh_label(pill, sel_name, FONT_SM, c.text, 255,
                         lh_px(15 * U), 0, fw - lh_px(30 * U), ph,
                         LV_TEXT_ALIGN_CENTER);
            }
        } else if (n <= 0) {
            lh_label(root, tr("还没有应用"), FONT_XL, c.muted, 255, 0,
                     area_top, W, area_h, LV_TEXT_ALIGN_CENTER);
        } else {
            /* Single-row app carousel is a real horizontally scrollable
             * strip so touch dragging scrolls the row naturally; releasing
             * snaps focus to the nearest card. */
            int strip_h = app_title_block + tile;
            int strip_y = area_top + (area_h - strip_h) / 2;
            if (strip_y < area_top + lh_px(4 * U))
                strip_y = area_top + lh_px(4 * U);
            int pitch = tile + gap;
            int strip_x = pad_x;
            int strip_w = W - pad_x * 2;
            int content_w = n * tile + (n - 1) * gap;
            S.apps_cols = cols;
            S.apps_rows = 1;
            S.apps_tile = tile;
            S.apps_gap_x = gap;
            S.apps_pad_x = pad_x;
            S.scroll_mode = 1;
            S.app_item_count = n;
            memset(S.app_cards, 0, sizeof(S.app_cards));
            memset(S.app_titles, 0, sizeof(S.app_titles));
            lv_obj_t *strip = lv_obj_create(root);
            lv_obj_remove_style_all(strip);
            lv_obj_set_pos(strip, strip_x, strip_y);
            lv_obj_set_size(strip, strip_w, strip_h);
            lv_obj_set_style_bg_opa(strip, LV_OPA_TRANSP, 0);
            lv_obj_set_style_pad_all(strip, 0, 0);
            lv_obj_set_scroll_dir(strip, LV_DIR_HOR);
            lv_obj_set_scrollbar_mode(strip, LV_SCROLLBAR_MODE_OFF);
            lv_obj_add_flag(strip, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_add_event_cb(strip, sw_apps_scroll_event,
                                LV_EVENT_SCROLL_END, app);
            lv_obj_t *sp_l = lh_box(strip, 0, 0, 1, 1, 0, c.bg,
                                    LV_OPA_TRANSP);
            lv_obj_remove_flag(sp_l, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_remove_flag(sp_l, LV_OBJ_FLAG_SNAPPABLE);
            lv_obj_t *sp_r = lh_box(strip, content_w - 1, 0, 1, 1, 0,
                                    c.bg, LV_OPA_TRANSP);
            lv_obj_remove_flag(sp_r, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_remove_flag(sp_r, LV_OBJ_FLAG_SNAPPABLE);

            int title_y = (app_title_block - app_title_h) / 2;
            for (int fi = 0; fi < n; fi++) {
                int fp = fi;
                bool is_all_tile = apps_all_tile && fp == n - 1;
                AppEntry *entry = NULL;
                int gi = -1;
                if (!is_all_tile) {
                    if (fp < 0 || fp >= app->app_filter_count) continue;
                    gi = app->app_filter[fp];
                    if (gi < 0 || gi >= app->apps.count) continue;
                    entry = &app->apps.apps[gi];
                }
                int x = fi * pitch;
                int y = app_title_block;
                bool sel = fp == app->app_focus;
                if (is_all_tile) {
                    int d = tile * 76 / 100;
                    if (d < lh_px(72 * U)) d = lh_px(72 * U);
                    int cx = x + (tile - d) / 2;
                    int cy = y + (tile - d) / 2;
                    lv_obj_t *circle = lh_box(strip, cx, cy, d, d, d / 2,
                                              c.card, LV_OPA_COVER);
                    lv_obj_set_style_border_width(circle, 1, 0);
                    lv_obj_set_style_border_color(circle,
                        lv_color_hex(c.line), 0);
                    lv_obj_set_style_border_opa(circle, 170, 0);
                    lv_obj_set_style_shadow_width(circle,
                        sel ? lh_px(34 * U) : lh_px(8 * U), 0);
                    lv_obj_set_style_shadow_color(circle,
                        lv_color_hex(0x000000), 0);
                    lv_obj_set_style_shadow_opa(circle, sel ? 130 : 55, 0);
                    lv_obj_set_style_shadow_offset_y(circle,
                        lh_px(10 * U), 0);
                    lv_obj_add_flag(circle, LV_OBJ_FLAG_CLICKABLE);
                    lv_obj_add_flag(circle, LV_OBJ_FLAG_SNAPPABLE);
                    lv_obj_add_event_cb(circle, sw_app_all_clicked,
                                        LV_EVENT_CLICKED, app);
                    int sq = d * 14 / 100;
                    if (sq < 8) sq = 8;
                    int sqg = d * 4 / 100;
                    if (sqg < 3) sqg = 3;
                    int gw = sq * 2 + sqg;
                    int gx = (d - gw) / 2;
                    int gyi = (d - gw) / 2;
                    for (int gr = 0; gr < 2; gr++) {
                        for (int gc = 0; gc < 2; gc++) {
                            lv_obj_t *b = lh_box(circle,
                                gx + gc * (sq + sqg),
                                gyi + gr * (sq + sqg), sq, sq,
                                lh_px(4 * U),
                                sel ? c.text : c.muted, 255);
                            lv_obj_remove_flag(b, LV_OBJ_FLAG_CLICKABLE);
                        }
                    }
                    lv_obj_t *tl = lh_label(strip, tr("显示全部应用"),
                             FONT_LG, c.text, 255, x, title_y, tile,
                             app_title_h, LV_TEXT_ALIGN_CENTER);
                    if (!sel) lv_obj_add_flag(tl, LV_OBJ_FLAG_HIDDEN);
                    S.app_cards[fi] = circle;
                    S.app_titles[fi] = tl;
                    if (sel) ui_report_focus_widget(circle);
                    continue;
                }
                lv_obj_t *card = lh_box(strip, x, y, tile, tile, tile_r,
                                        c.card, LV_OPA_COVER);
                lv_obj_set_style_border_width(card, 1, 0);
                lv_obj_set_style_border_color(card,
                    lv_color_hex(c.line), 0);
                lv_obj_set_style_border_opa(card, 160, 0);
                lv_obj_set_style_shadow_width(card,
                    sel ? lh_px(34 * U) : lh_px(8 * U), 0);
                lv_obj_set_style_shadow_color(card, lv_color_hex(0x000000), 0);
                lv_obj_set_style_shadow_opa(card, sel ? 130 : 55, 0);
                lv_obj_set_style_shadow_offset_y(card, lh_px(10 * U), 0);
                lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_add_event_cb(card, sw_app_clicked,
                                    LV_EVENT_CLICKED, app);
                lv_obj_set_user_data(card, (void *)(intptr_t)gi);
                bool drew_icon = false;
                if (entry->icon[0] && file_exists(entry->icon)) {
                    char *src = ui_img_src(entry->icon);
                    if (src) {
                        lv_obj_t *img = lv_image_create(card);
                        lv_obj_remove_style_all(img);
                        lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
                        lv_obj_set_pos(img, 0, 0);
                        lv_obj_set_size(img, tile, tile);
                        lv_image_set_src(img, src);
                        lv_image_set_inner_align(img,
                                                 LV_IMAGE_ALIGN_CONTAIN);
                        free(src);
                        drew_icon = true;
                    }
                }
                if (!drew_icon) {
                    lv_obj_t *disc = lh_box(card, lh_px(20 * U),
                                            lh_px(20 * U),
                                            tile - lh_px(40 * U),
                                            tile - lh_px(40 * U),
                                            (tile - lh_px(40 * U)) / 2,
                                            sel ? c.accent : c.card,
                                            LV_OPA_COVER);
                    lv_obj_set_style_border_width(disc, 1, 0);
                    lv_obj_set_style_border_color(disc,
                        lv_color_hex(c.line), 0);
                    lv_obj_set_style_border_opa(disc, 180, 0);
                    char glyph[8] = {0};
                    const char *p = entry->name[0] ? entry->name : "?";
                    int bytes = 1;
                    unsigned char ch = (unsigned char)*p;
                    if ((ch & 0xE0) == 0xC0) bytes = 2;
                    else if ((ch & 0xF0) == 0xE0) bytes = 3;
                    else if ((ch & 0xF8) == 0xF0) bytes = 4;
                    memcpy(glyph, p, (size_t)bytes);
                    lh_label(disc, glyph, FONT_HERO, 0xFFFFFFFF, 255,
                             0, 0, tile - lh_px(40 * U),
                             tile - lh_px(40 * U), LV_TEXT_ALIGN_CENTER);
                }
                lv_obj_t *tl = lh_label(strip, entry->name, FONT_LG,
                         c.text, 255, x, title_y, tile, app_title_h,
                         LV_TEXT_ALIGN_CENTER);
                if (!sel) lv_obj_add_flag(tl, LV_OBJ_FLAG_HIDDEN);
                S.app_cards[fi] = card;
                S.app_titles[fi] = tl;
                if (sel) ui_report_focus_widget(card);
            }
            lv_obj_update_layout(strip);
            int scroll_x = app->app_focus * pitch;
            int max_scroll = content_w - strip_w;
            if (max_scroll < 0) max_scroll = 0;
            if (scroll_x < 0) scroll_x = 0;
            if (scroll_x > max_scroll) scroll_x = max_scroll;
            lv_obj_scroll_to_x(strip, scroll_x, LV_ANIM_OFF);
        }
        if (draw_dock && S.apps_on_dock && S.dock_index >= 0 &&
            S.dock_index < DOCK_COUNT && S.dock_objs[S.dock_index])
            ui_report_focus_widget(S.dock_objs[S.dock_index]);
    } else if (n <= 0) {
        lh_label(root, "还没有游戏", FONT_XL, c.muted, 255, 0, area_top,
                 W, area_h, LV_TEXT_ALIGN_CENTER);
    } else {
        /* Switch home game row: same native momentum carousel as the app
         * library so touch dragging follows the finger and coasts. */
        int cover_cols = sw_cfg_cols();
        if (cover_cols < 1) cover_cols = 4;
        if (cover_cols > SW_MAX_COLS) cover_cols = SW_MAX_COLS;
        int cfg_gap = theme_style()->layout_ui.home_cover_gap;
        if (cfg_gap < 0) cfg_gap = 12;
        int cover_gap = lh_px((float)cfg_gap * U);
        if (cover_gap < 4) cover_gap = 4;
        int htitle_h = lv_font_get_line_height(FONT_LG);
        int htitle_gap = lh_px(10 * U);
        int htitle_block = htitle_gap + htitle_h + lh_px(6 * U);
        int avail_w2 = W - pad_x * 2;
        int sz = (avail_w2 - cover_gap * (cover_cols - 1)) / cover_cols;
        int max_h2 = (int)((area_h - lh_px(16 * U) - htitle_block) * 0.98f);
        if (sz > max_h2) sz = max_h2;
        if (sz < lh_px(96 * U)) sz = lh_px(96 * U);
        int pitch2 = sz + cover_gap;
        int strip_x2 = pad_x;
        int strip_w2 = W - pad_x * 2;
        int strip_h2 = htitle_block + sz;
        int strip_y2 = area_top + (area_h - strip_h2) / 2;
        if (strip_y2 < area_top + lh_px(4 * U))
            strip_y2 = area_top + lh_px(4 * U);
        int content_w2 = n * sz + (n - 1) * cover_gap;
        S.apps_tile = sz;
        S.apps_gap_x = cover_gap;
        S.apps_pad_x = pad_x;
        S.scroll_mode = 2;
        S.app_item_count = n;
        memset(S.app_cards, 0, sizeof(S.app_cards));
        memset(S.app_titles, 0, sizeof(S.app_titles));
        lv_obj_t *strip = lv_obj_create(root);
        lv_obj_remove_style_all(strip);
        lv_obj_set_pos(strip, strip_x2, strip_y2);
        lv_obj_set_size(strip, strip_w2, strip_h2);
        lv_obj_set_style_bg_opa(strip, LV_OPA_TRANSP, 0);
        lv_obj_set_style_pad_all(strip, 0, 0);
        lv_obj_set_scroll_dir(strip, LV_DIR_HOR);
        lv_obj_set_scrollbar_mode(strip, LV_SCROLLBAR_MODE_OFF);
        lv_obj_add_flag(strip, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(strip, sw_apps_scroll_event,
                            LV_EVENT_SCROLL_END, app);
        lv_obj_t *sp_l = lh_box(strip, 0, 0, 1, 1, 0, c.bg,
                                LV_OPA_TRANSP);
        lv_obj_remove_flag(sp_l, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *sp_r = lh_box(strip, content_w2 - 1, 0, 1, 1, 0,
                                c.bg, LV_OPA_TRANSP);
        lv_obj_remove_flag(sp_r, LV_OBJ_FLAG_CLICKABLE);
        bool show_names = theme_style()->layout_ui.home_show_names;
        int title_y2 = (htitle_block - htitle_h) / 2;
        int radius = lh_px(30 * U);
        if (radius > sz / 6) radius = sz / 6;
        if (radius < 8) radius = 8;
        for (int i = 0; i < n; i++) {
            bool all_tile = sw_is_all_tile(&list, i);
            bool sel = i == S.selected;
            int x = i * pitch2;
            int y = htitle_block;
            lv_obj_t *card = NULL;
            if (all_tile) {
                int d = sz * 76 / 100;
                if (d < lh_px(72 * U)) d = lh_px(72 * U);
                int cx = x + (sz - d) / 2;
                int cy = y + (sz - d) / 2;
                card = lh_box(strip, cx, cy, d, d, d / 2, c.card,
                              LV_OPA_COVER);
                lv_obj_set_style_border_width(card, 1, 0);
                lv_obj_set_style_border_color(card, lv_color_hex(c.line), 0);
                lv_obj_set_style_border_opa(card, 170, 0);
                int sq = d * 14 / 100;
                if (sq < 8) sq = 8;
                int sqg = d * 4 / 100;
                if (sqg < 3) sqg = 3;
                int gw = sq * 2 + sqg;
                int gx = (d - gw) / 2;
                int gyi = (d - gw) / 2;
                for (int gr = 0; gr < 2; gr++) {
                    for (int gc = 0; gc < 2; gc++) {
                        lv_obj_t *b = lh_box(card,
                            gx + gc * (sq + sqg),
                            gyi + gr * (sq + sqg), sq, sq,
                            lh_px(4 * U),
                            sel ? c.text : c.muted, 255);
                        lv_obj_remove_flag(b, LV_OBJ_FLAG_CLICKABLE);
                    }
                }
            } else {
                Game *g = list.items[i];
                card = lh_cover(strip, g, x, y, sz, sz, radius, true, true,
                                FONT_XXL, 0xFFFFFFFF);
            }
            lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(card, sw_card_clicked, LV_EVENT_CLICKED, app);
            lv_obj_set_user_data(card, (void *)(intptr_t)i);
            if (sel) {
                lv_obj_set_style_shadow_width(card, lh_px(34 * U), 0);
                lv_obj_set_style_shadow_offset_y(card, lh_px(12 * U), 0);
                lv_obj_set_style_shadow_color(card, lv_color_hex(0x000000), 0);
                lv_obj_set_style_shadow_opa(card, 120, 0);
            }
            lv_obj_t *tl = NULL;
            if (show_names) {
                const char *tname = all_tile ? "显示所有游戏"
                                             : lh_game_name(list.items[i]);
                tl = lh_label(strip, tname, FONT_LG, c.text, 255,
                              x, title_y2, sz, htitle_h,
                              LV_TEXT_ALIGN_CENTER);
                if (!sel) lv_obj_add_flag(tl, LV_OBJ_FLAG_HIDDEN);
            }
            S.app_cards[i] = card;
            S.app_titles[i] = tl;
            if (sel) ui_report_focus_widget(card);
        }
        lv_obj_update_layout(strip);
        int scroll_x = S.selected * pitch2;
        int max_scroll = content_w2 - strip_w2;
        if (max_scroll < 0) max_scroll = 0;
        if (scroll_x < 0) scroll_x = 0;
        if (scroll_x > max_scroll) scroll_x = max_scroll;
        lv_obj_scroll_to_x(strip, scroll_x, LV_ANIM_OFF);
    }
    game_list_free(&list);

    if (!apps_page && !S.apps_all && S.zone == SW_ZONE_DOCK &&
        S.dock_index >= 0 && S.dock_index < DOCK_COUNT &&
        S.dock_objs[S.dock_index])
        ui_report_focus_widget(S.dock_objs[S.dock_index]);

    if (S.picker_open) sw_draw_picker(app, root, W, H, U, &c);
    if (apps_page && S.apps_all) sw_touch_attach(root, app);
    if (apps_page && !S.apps_all) {
        g_sw_touch.active = false;
        g_sw_touch.consumed = false;
    }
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

static bool sw_apps_input(App *app, InputAction action)
{
    if (!app || action == IN_NONE) return false;
    sw_apps_prepare(app);
    int raw_n = app->app_filter_count;
    int max_apps = sw_cfg_max();
    bool all_tile = !S.apps_all && raw_n > max_apps;
    int total = all_tile ? max_apps + 1 : raw_n;
    if (total <= 0) app->app_focus = 0;
    else {
        if (app->app_focus < 0) app->app_focus = 0;
        if (app->app_focus >= total) app->app_focus = total - 1;
    }

    if (action == IN_LB || action == IN_RB) {
        if (!S.apps_all) {
            /* Touch swipe left/right (routed as RB/LB by the root gesture
             * handler) steps through the single-row app carousel one item. */
            int dir = action == IN_RB ? 1 : -1;
            if (total > 0 && app->app_focus + dir >= 0 &&
                app->app_focus + dir < total)
                app->app_focus += dir;
            audio_play(SND_NAV);
            app_rebuild(app);
            return true;
        }
        static int64_t last_sw_cat_ms;
        int64_t now = lv_tick_get();
        if (now - last_sw_cat_ms < 220 && last_sw_cat_ms != 0) return true;
        last_sw_cat_ms = now;
        int cats = apps_category_count();
        if (cats > 0) {
            int step = action == IN_LB ? -1 : 1;
            int cat = apps_category_index(app->app_cat);
            cat = (cat + step + cats) % cats;
            S.apps_on_dock = false;
            S.apps_on_cats = false;
            S.apps_view_start = 0;
            app->app_focus = 0;
            app_set_app_category(app, apps_category_id(cat));
            audio_play(SND_NAV);
            app_rebuild(app);
        }
        return true;
    }

    if (S.apps_all) S.apps_on_dock = false;
    if (S.apps_on_dock) {
        if (action == IN_LEFT || action == IN_RIGHT) {
            int dir = action == IN_LEFT ? -1 : 1;
            S.dock_index = (S.dock_index + dir + DOCK_COUNT) % DOCK_COUNT;
            audio_play(SND_NAV);
            app_rebuild(app);
            return true;
        }
        if (action == IN_UP) {
            S.apps_on_dock = false;
            S.apps_on_cats = false;
            audio_play(SND_NAV);
            app_rebuild(app);
            return true;
        }
        if (action == IN_CONFIRM || action == IN_A) {
            sw_activate_dock(app, S.dock_index);
            return true;
        }
        if (action == IN_CANCEL || action == IN_B || action == IN_PAD_BACK) {
            S.apps_on_dock = false;
            audio_play(SND_BACK);
            app_rebuild(app);
            return true;
        }
        if (action == IN_Y || action == IN_START) {
            app_open_tool_menu(app);
            return true;
        }
        return true;
    }

    if (S.apps_all) {
        int gcols = S.apps_cols > 0 ? S.apps_cols : 8;
        int f = app->app_focus;
        if (action == IN_LEFT) {
            if (f > 0) app->app_focus = f - 1;
            audio_play(SND_NAV);
            app_rebuild(app);
            return true;
        }
        if (action == IN_RIGHT) {
            if (f + 1 < total) app->app_focus = f + 1;
            audio_play(SND_NAV);
            app_rebuild(app);
            return true;
        }
        if (action == IN_UP) {
            if (f >= gcols) app->app_focus = f - gcols;
            audio_play(SND_NAV);
            app_rebuild(app);
            return true;
        }
        if (action == IN_DOWN) {
            if (f + gcols < total) {
                app->app_focus = f + gcols;
                audio_play(SND_NAV);
                app_rebuild(app);
                return true;
            }
            /* Full-screen all-apps view has no bottom dock: DOWN on the last
             * row is a no-op when there are no more apps below. */
            return true;
        }
    }

    if (action == IN_LEFT) {
        if (total > 0 && app->app_focus > 0) app->app_focus--;
        audio_play(SND_NAV);
        app_rebuild(app);
        return true;
    }
    if (action == IN_RIGHT) {
        if (total > 0 && app->app_focus + 1 < total) app->app_focus++;
        audio_play(SND_NAV);
        app_rebuild(app);
        return true;
    }
    if (action == IN_UP) {
        return true;
    }
    if (action == IN_DOWN) {
        S.apps_on_dock = true;
        S.dock_index = DOCK_APPS;
        audio_play(SND_NAV);
        app_rebuild(app);
        return true;
    }
    bool on_all_tile = all_tile && app->app_focus == total - 1;
    if (action == IN_CONFIRM || action == IN_A) {
        if (on_all_tile) {
            S.apps_all = true;
            S.apps_on_cats = false;
            S.apps_on_dock = false;
            S.apps_view_start = 0;
            app->app_focus = 0;
            audio_play(SND_ENTER);
            app_rebuild(app);
            return true;
        }
        if (!on_all_tile && total > 0 && app->app_focus >= 0 &&
            app->app_focus < app->app_filter_count) {
            int gi = app->app_filter[app->app_focus];
            if (gi >= 0 && gi < app->apps.count) {
                audio_play(SND_ENTER);
                app_launch_app_entry(app, gi);
            }
        }
        return true;
    }
    if (action == IN_X) {
        if (!on_all_tile && total > 0 && app->app_focus >= 0 &&
            app->app_focus < app->app_filter_count) {
            int gi = app->app_filter[app->app_focus];
            if (gi >= 0 && gi < app->apps.count) {
                audio_play(SND_NAV);
                app_open_app_editor(app, gi);
            }
        }
        return true;
    }
    if (action == IN_Y) {
        int idx = apps_add(&app->apps, "新应用", "true");
        if (idx >= 0) {
            S.apps_all = false;
            S.apps_on_cats = false;
            S.apps_view_start = 0;
            app_set_app_category(app, "all");
            app->app_focus = app->app_filter_count > 0
                                 ? app->app_filter_count - 1 : 0;
            app_open_app_editor(app, idx);
        }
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
    if (action == IN_CANCEL || action == IN_B || action == IN_PAD_BACK) {
        if (S.apps_all) {
            S.apps_all = false;
            S.apps_view_start = 0;
            app->app_focus = 0;
            audio_play(SND_BACK);
            app_rebuild(app);
            return true;
        }
        S.apps_on_dock = false;
        S.apps_on_cats = false;
        S.apps_all = false;
        S.apps_view_start = 0;
        S.zone = SW_ZONE_GAMES;
        audio_play(SND_BACK);
        app_goto_screen(app, SCREEN_HOME);
        return true;
    }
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
    S.batt_bolt = S.wifi_img = S.wifi_slash = NULL;
    S.bt_img = S.bt_slash = NULL;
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
    II_DOCK_APPS,
    II_DOCK_FAVORITES,
    II_DOCK_GALLERY,
    II_DOCK_STORE,
    II_DOCK_FILES,
    II_DOCK_SETTINGS,
    II_DOCK_COUNT
};

static const char *const II_DOCK_LABELS[II_DOCK_COUNT] = {
    "主页", "游戏库", "应用库", "收藏", "截图", "应用商店", "文件管理", "设置",
};

static const int II_DOCK_ICONS[II_DOCK_COUNT] = {
    ICON_HOME, ICON_GAMEPAD, ICON_GRID, ICON_HEART,
    ICON_CAMERA, ICON_BAG, ICON_FOLDER, ICON_GEAR,
};

static const uint32_t II_DOCK_COLORS[II_DOCK_COUNT] = {
    0xFF7FE3FF, 0xFF79E8C8, 0xFF93E88B, 0xFFFF86B7,
    0xFFFFC26E, 0xFFB795FF, 0xFFFFE079, 0xFF8EC5FF,
};

/* Saturated, brighter variants for the light theme so the dock icons keep
 * their colour instead of reading as washed-out pastels on white glass. */
static const uint32_t II_DOCK_COLORS_LIGHT[II_DOCK_COUNT] = {
    0xFF179FD4, 0xFF12AD8C, 0xFF3CB84A, 0xFFE34784,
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
    lv_obj_t *wifi_icon;
    lv_obj_t *wifi_slash;
    lv_obj_t *bt_icon;
    lv_obj_t *bt_slash;
    int batt_fill_maxw;
    int last_wifi_state;
    int last_bt_state;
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
    bool fav = app->screen == SCREEN_FAVORITES;
    if (fav)
        snprintf(key, sizeof(key), "fav/s%d/f%d", app->sort_mode,
                 app->filter_mode);
    else if (I.mode == II_MODE_PLATFORM && I.platform_id[0])
        snprintf(key, sizeof(key), "p:%s/s%d/f%d", I.platform_id,
                 app->sort_mode, app->filter_mode);
    else
        snprintf(key, sizeof(key), "all/s%d/f%d", app->sort_mode,
                 app->filter_mode);
    if (!g_ii_collect_valid || strcmp(key, g_ii_collect_key) != 0) {
        game_list_free(&g_ii_collect_cache);
        SortMode sort = (SortMode)app->sort_mode;
        FilterMode filter = (FilterMode)app->filter_mode;
        if (fav)
            g_ii_collect_cache = library_query(&app->library, "favorites",
                                               sort, filter, NULL);
        else if (I.mode == II_MODE_PLATFORM && I.platform_id[0])
            g_ii_collect_cache = library_query(&app->library, I.platform_id,
                                               sort, filter, NULL);
        else
            g_ii_collect_cache = library_query(&app->library, "all",
                                               sort, filter, NULL);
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

/* The 2x2 feature tile follows the first item of the current sorted /
 * filtered collection, so Start-menu sorting controls the whole grid order. */
static Game *ii_grid_hero(const GameList *list)
{
    if (!list || list->count <= 0) return NULL;
    return list->items[0];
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

/* Item to focus in the adjacent page when flipping horizontally from
 * `selected`.  Keeps the focus on the same row number instead of jumping to
 * the destination page's first item or its last-row/last-column item; on the
 * next page enter at the left edge of that row, on the previous page enter
 * at its right edge.  Falls back to the page-level edges when the page cache
 * is unavailable (e.g. allocation failure). */
static int ii_grid_edge_target(const IiGrid *g, int selected, int dir)
{
    if (!g || g->cols < 1 || g->rows < 1 || dir == 0) return selected;
    int fallback = dir > 0 ? g->next_item : g->prev_item;
    if (!g_grid_cache.valid || !g_grid_cache.pages || g->page < 0 ||
        g_grid_cache.page_count <= 0)
        return fallback;
    int cur_local = -1;
    for (int i = 0; i < g->count; i++) {
        if (g->item_idx[i] == selected) { cur_local = i; break; }
    }
    if (cur_local < 0) return fallback;
    int target_page = g->page + dir;
    if (target_page < 0 || target_page >= g_grid_cache.page_count)
        return fallback;
    const IiGrid *tp = &g_grid_cache.pages[target_page];
    int cur_r = g->item_r[cur_local];
    int best = -1, best_row = 9999, best_edge = 9999, best_c = 9999;
    for (int i = 0; i < tp->count; i++) {
        int r0 = tp->item_r[i];
        int r1 = r0 + (tp->item_sr[i] > 0 ? tp->item_sr[i] : 1) - 1;
        int rdiff;
        if (cur_r >= r0 && cur_r <= r1) rdiff = 0;
        else if (r1 < cur_r) rdiff = cur_r - r1;
        else rdiff = r0 - cur_r;
        int c0 = tp->item_c[i];
        int c1 = c0 + (tp->item_sc[i] > 0 ? tp->item_sc[i] : 1) - 1;
        int edge = dir > 0 ? c0 : -c1;
        if (best < 0 || rdiff < best_row ||
            (rdiff == best_row && edge < best_edge) ||
            (rdiff == best_row && edge == best_edge && c0 < best_c)) {
            best = i;
            best_row = rdiff;
            best_edge = edge;
            best_c = c0;
        }
    }
    if (best < 0) return fallback;
    int idx = tp->item_idx[best];
    return idx >= 0 ? idx : fallback;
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
            /* No horizontal neighbour in the same row band: flip to the
             * adjacent page, keeping the current row number. */
            int tgt = ii_grid_edge_target(g, g->sel, left ? -1 : 1);
            if (tgt >= 0) return tgt;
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

static void ii_apply_link_icons(App *app)
{
    int ws = lh_wifi_link_state(app);
    if (ws != I.last_wifi_state) {
        I.last_wifi_state = ws;
        IiSkin k;
        ii_skin(&k, app);
        uint32_t col = ws == LH_LINK_ON ? k.text : k.muted;
        lv_opa_t opa = ws == LH_LINK_ON ? 245
                                        : (ws == LH_LINK_IDLE ? 145 : 110);
        lh_link_icon_look(I.wifi_icon, col, opa);
        lh_link_icon_look(I.wifi_slash, col, opa);
        lh_link_slash_show(I.wifi_slash, ws == LH_LINK_OFF);
    }
    int bs = lh_bt_link_state(app);
    if (bs != I.last_bt_state) {
        I.last_bt_state = bs;
        IiSkin k;
        ii_skin(&k, app);
        uint32_t col = bs == LH_LINK_ON ? k.accent : k.muted;
        lv_opa_t opa = bs == LH_LINK_ON ? 255
                                        : (bs == LH_LINK_IDLE ? 145 : 110);
        lh_link_icon_look(I.bt_icon, col, opa);
        lh_link_icon_look(I.bt_slash, col, opa);
        lh_link_slash_show(I.bt_slash, bs == LH_LINK_OFF);
    }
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
    ii_apply_link_icons(app);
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

/* When a bottom-dock item is activated, keep keyboard focus on that dock
 * item after the target page finishes building/rebuilding.  The ring only
 * moves back into the content grid when the user presses UP/B. */
static int ii_dock_focus_screen = -1;

static void ii_activate_dock(App *app, int idx)
{
    if (!app || idx < 0 || idx >= II_DOCK_COUNT) return;
    I.dock_index = idx;
    ii_dock_focus_screen = -1;
    switch (idx) {
        case II_DOCK_HOME:
            I.mode = II_MODE_ALL;
            I.platform_id[0] = '\0';
            I.selected = 0;
            I.zone = II_ZONE_DOCK;
            I.dock_index = II_DOCK_HOME;
            ii_dock_focus_screen = SCREEN_HOME;
            if (app->screen != SCREEN_HOME) {
                app_goto_screen(app, SCREEN_HOME);
            } else {
                audio_play(SND_NAV);
                app_rebuild(app);
            }
            break;
        case II_DOCK_GAMES:
            I.mode = II_MODE_ALL;
            I.platform_id[0] = '\0';
            I.selected = 0;
            I.zone = II_ZONE_DOCK;
            I.dock_index = II_DOCK_GAMES;
            ii_dock_focus_screen = SCREEN_GAMES;
            if (app->screen != SCREEN_GAMES) {
                app_goto_screen(app, SCREEN_GAMES);
            } else {
                audio_play(SND_NAV);
                app_rebuild(app);
            }
            break;
        case II_DOCK_FAVORITES:
            audio_play(SND_ENTER);
            ii_dock_focus_screen = SCREEN_FAVORITES;
            app_goto_screen(app, SCREEN_FAVORITES);
            break;
        case II_DOCK_APPS:
            audio_play(SND_ENTER);
            ii_dock_focus_screen = SCREEN_APPS;
            app_goto_screen(app, SCREEN_APPS);
            break;
        case II_DOCK_GALLERY:
            audio_play(SND_ENTER);
            ii_dock_focus_screen = SCREEN_GALLERY;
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
    Game *hero = ii_grid_hero(&list);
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
    if (app && app->screen == SCREEN_FAVORITES) return "收藏";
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
    Game *hero = ii_grid_hero(&list);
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
        hero = ii_grid_hero(list);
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

static bool ii_toast_visible(const App *app)
{
    return ui_toast_active(app);
}

static void ii_gpu_prep_bg(App *app)
{
    if (I.snap_bg_ok) return;
    if (!app || !I.grid_clip || !lv_obj_is_valid(I.grid_clip)) return;
    /* Never bake a transient toast into the GPU grid panel background: the
     * presenter composites that snapshot over the LVGL page, so toast pixels
     * captured here would outlive the toast widget and linger in the grid. */
    if (ii_toast_visible(app)) return;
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
    Game *hero = ii_grid_hero(&list);
    if (!hero && list.count > 0) hero = list.items[0];
    IiSkin k;
    ii_skin(&k, app);
    bool inv = ii_inval_suppress();
    lv_obj_clean(I.grid_layer);
    ii_inval_restore(inv);
    I.grid_prev_item = ii_grid_edge_target(&I.cur_layout.grid, I.selected, -1);
    I.grid_next_item = ii_grid_edge_target(&I.cur_layout.grid, I.selected, 1);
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
    if ((app->screen != SCREEN_GAMES && app->screen != SCREEN_FAVORITES) ||
        app->ui_suspended) return false;
    if (lock_screen_ui_visible(app)) return false;
    if (app->modal != MODAL_NONE || app->ui.modal != NULL) return false;
    /* The GPU grid overlay is composited above the LVGL surface and would
     * clip a visible toast.  Keep the LVGL grid on screen until it expires. */
    if (ii_toast_visible(app)) return false;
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

/* Point an adjacent page layout at the row-preserving target item for the
 * current flip (the page itself was prebuilt with the page-level edge). */
static void ii_layout_patch_target(int dir, int want)
{
    if (dir != 1 && dir != -1) return;
    IiPageLayout *l = ii_layout_by_off(dir);
    if (!l || !l->valid || want < 0) return;
    for (int i = 0; i < l->count; i++) {
        if (l->tiles[i].item_idx == want) {
            l->target = want;
            l->grid.sel = want;
            return;
        }
    }
}

static bool ii_gpu_start_drag(App *app, int dir)
{
    if (!app || !present_page_slide_supported() || dir == 0) return false;
    if (ii_toast_visible(app)) return false;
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
    ii_layout_patch_target(dir, dir > 0 ? I.grid_next_item : I.grid_prev_item);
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
    I.cur_layout.grid.sel = I.selected;
    I.grid_prev_item = ii_grid_edge_target(&I.cur_layout.grid, I.selected, -1);
    I.grid_next_item = ii_grid_edge_target(&I.cur_layout.grid, I.selected, 1);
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
        Game *hero = ii_grid_hero(&list);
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
    if ((app->screen != SCREEN_GAMES && app->screen != SCREEN_FAVORITES) ||
        app->ui_suspended) {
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
    bool toast_live = ii_toast_visible(app);
    if (toast_live && I.grid_override) {
        if (I.drag_animating) lv_anim_delete(&I, ii_drag_anim_exec);
        I.drag_animating = false;
        I.gpu_drag = false;
        I.drag_tracking = false;
        I.drag_locked = false;
        ii_grid_override_disable(app);
    }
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
    if (!I.snap_bg_ok && !touch && !toast_live) ii_gpu_prep_bg(app);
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
    if (!moving && !toast_live && !I.grid_override && I.snap_bg_ok &&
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
        I.cur_layout.grid.sel = idx;
        I.grid_prev_item = ii_grid_edge_target(&I.cur_layout.grid, idx, -1);
        I.grid_next_item = ii_grid_edge_target(&I.cur_layout.grid, idx, 1);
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
                lv_anim_set_duration(&a, theme_anim_ms(220));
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
    lv_anim_set_duration(&a, theme_anim_ms(200));
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_exec_cb(&a, ii_drag_anim_exec);
    lv_anim_start(&a);
    return true;
}


/* ── iiSU home: random apps + games ─────────────────────────────────────── */
#define II_HOME_TILES 4

typedef struct {
    bool valid;
    bool is_app;
    bool pinned;
    int app_index;
    int col;
    int row;
    int span;
    char id[128];
    char name[160];
} IiHomePick;

typedef struct {
    bool is_app;
    int index;
} IiHomePoolItem;

static IiHomePick H_pick[II_HOME_TILES];
static int H_pick_count;
static int H_selected;
static lv_obj_t *H_tiles[II_HOME_TILES];
static lv_obj_t *H_cursor_obj;
static int H_cursor_c = -1, H_cursor_r = -1;
static int H_cell_x, H_cell_y, H_cell_w, H_cell_gap, H_cell_rad;
static float H_U = 1.0f;
static uint32_t H_rng_state;
static bool H_initialized;
static bool H_xmenu_open;
static int H_xmenu_focus;
static lv_obj_t *H_xmenu_layer;
static lv_obj_t *H_xmenu_rows[2];
static lv_obj_t *H_xmenu_labels[2];
static bool H_move_active;
static int H_move_slot = -1;
static int H_move_orig_selected;
static IiHomePick H_move_backup[II_HOME_TILES];
static int H_move_backup_count;
static int H_slot_cx[II_HOME_TILES];
static int H_slot_cy[II_HOME_TILES];
static int H_screen_w;
static int H_screen_h;
static int H_grid_cols = 8;
static int H_grid_rows = 3;
static lv_obj_t *H_rings[II_HOME_TILES];
static int H_drawn_x[II_HOME_TILES];
static int H_drawn_y[II_HOME_TILES];
static int H_drawn_w[II_HOME_TILES];
static int H_drawn_h[II_HOME_TILES];
static bool H_drawn_valid[II_HOME_TILES];
static bool H_animate_next;
static bool H_layout_dirty;
static bool H_scan_requested;

static uint32_t ii_home_rand(void)
{
    if (!H_rng_state) {
        H_rng_state = (uint32_t)time(NULL) ^ ((uint32_t)getpid() << 16) ^
                      (uint32_t)lv_tick_get() ^ 0x9E3779B9u;
        if (!H_rng_state) H_rng_state = 1;
    }
    uint32_t x = H_rng_state;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    H_rng_state = x;
    return x;
}

static void ii_home_fill_pick(IiHomePick *dest, const App *app,
                               const IiHomePoolItem *it, bool pinned)
{
    memset(dest, 0, sizeof(*dest));
    dest->valid = true;
    dest->is_app = it->is_app;
    dest->pinned = pinned;
    dest->col = -1;
    dest->row = -1;
    dest->span = 1;
    if (it->is_app) {
        const AppEntry *a = &app->apps.apps[it->index];
        dest->app_index = it->index;
        snprintf(dest->id, sizeof(dest->id), "%s", a->id);
        snprintf(dest->name, sizeof(dest->name), "%s",
                 a->name[0] ? a->name : a->id);
    } else {
        const Game *g = &app->library.games[it->index];
        dest->app_index = -1;
        snprintf(dest->id, sizeof(dest->id), "%s", g->id ? g->id : "");
        snprintf(dest->name, sizeof(dest->name), "%s", lh_game_name(g));
    }
}

static bool ii_home_rect_free(const bool occ[II_MAX_COLS * II_MAX_ROWS],
                              int cols, int rows,
                              int c, int r, int span)
{
    if (c < 0 || r < 0 || span < 1 || c + span > cols || r + span > rows)
        return false;
    for (int rr = r; rr < r + span; rr++)
        for (int cc = c; cc < c + span; cc++)
            if (occ[rr * cols + cc]) return false;
    return true;
}

static void ii_home_rect_mark(bool occ[II_MAX_COLS * II_MAX_ROWS],
                              int cols, int rows,
                              int c, int r, int span, bool on)
{
    for (int rr = r; rr < r + span; rr++)
        for (int cc = c; cc < c + span; cc++)
            if (rr >= 0 && rr < rows && cc >= 0 && cc < cols)
                occ[rr * cols + cc] = on;
}

static void ii_home_pref_pos(int idx, int count, int cols, int rows,
                             int *pc, int *pr)
{
    if (pc) *pc = 0;
    if (pr) *pr = 0;
    if (idx <= 0) return;
    int nsmall = count - 1;
    int j = idx - 1;
    int rem = cols - 2;
    if (rem < 1) rem = 1;
    if (nsmall > 0 && rem >= nsmall) {
        int start_col = 2 + (rem - nsmall) / 2;
        int srow = rows >= 3 ? 1 : 0;
        if (start_col + j >= cols) start_col = cols - nsmall;
        if (start_col < 0) start_col = 0;
        if (pc) *pc = start_col + j;
        if (pr) *pr = srow;
        return;
    }
    int placed = 0;
    for (int rr = 0; rr < rows; rr++) {
        for (int cc = 2; cc < cols; cc++) {
            if (placed == j) {
                if (pc) *pc = cc;
                if (pr) *pr = rr;
                return;
            }
            placed++;
        }
    }
    if (pc) *pc = j % cols;
    if (pr) *pr = (j / cols) % rows;
}

static void ii_home_ensure_positions(int count, int cols, int rows)
{
    if (cols < 1) cols = 1;
    if (rows < 1) rows = 1;
    if (cols > II_MAX_COLS) cols = II_MAX_COLS;
    if (rows > II_MAX_ROWS) rows = II_MAX_ROWS;
    H_grid_cols = cols;
    H_grid_rows = rows;
    if (count > II_HOME_TILES) count = II_HOME_TILES;
    bool occ[II_MAX_COLS * II_MAX_ROWS];
    memset(occ, 0, sizeof(occ));
    bool changed = false;
    for (int i = 0; i < count; i++) {
        int span = (i == 0 && cols >= 2 && rows >= 2) ? 2 : 1;
        if (H_pick[i].span != span) {
            H_pick[i].span = span;
            H_pick[i].col = -1;
            H_pick[i].row = -1;
            changed = true;
        }
    }
    for (int i = 0; i < count; i++) {
        int span = H_pick[i].span < 1 ? 1 : H_pick[i].span;
        int c = H_pick[i].col, r = H_pick[i].row;
        if (c >= 0 && r >= 0 &&
            ii_home_rect_free(occ, cols, rows, c, r, span)) {
            ii_home_rect_mark(occ, cols, rows, c, r, span, true);
            continue;
        }
        int pc, pr;
        ii_home_pref_pos(i, count, cols, rows, &pc, &pr);
        int bestc = -1, bestr = -1, bestscore = 1 << 30;
        for (int rr = 0; rr + span <= rows; rr++) {
            for (int cc = 0; cc + span <= cols; cc++) {
                if (!ii_home_rect_free(occ, cols, rows, cc, rr, span))
                    continue;
                /* Strongly prefer keeping the requested row so adapting a
                 * saved layout to fewer columns keeps the small tiles
                 * together on their row instead of scattering one above. */
                int sc = abs(cc - pc) + abs(rr - pr) * 4;
                if (sc < bestscore) {
                    bestscore = sc;
                    bestc = cc;
                    bestr = rr;
                }
            }
        }
        if (bestc < 0) {
            for (int rr = 0; rr + span <= rows && bestc < 0; rr++)
                for (int cc = 0; cc + span <= cols; cc++)
                    if (ii_home_rect_free(occ, cols, rows, cc, rr, span)) {
                        bestc = cc;
                        bestr = rr;
                        break;
                    }
        }
        if (bestc < 0) { bestc = 0; bestr = 0; }
        if (H_pick[i].col != bestc || H_pick[i].row != bestr)
            changed = true;
        H_pick[i].col = bestc;
        H_pick[i].row = bestr;
        ii_home_rect_mark(occ, cols, rows, bestc, bestr, span, true);
    }
    if (changed) H_layout_dirty = true;
}

static void ii_home_resolve_collisions(int moved, int cols, int rows)
{
    if (cols < 1) cols = 1;
    if (rows < 1) rows = 1;
    if (cols > II_MAX_COLS) cols = II_MAX_COLS;
    if (rows > II_MAX_ROWS) rows = II_MAX_ROWS;
    int count = H_pick_count;
    if (count > II_HOME_TILES) count = II_HOME_TILES;
    if (moved < 0 || moved >= count) return;
    bool occ[II_MAX_COLS * II_MAX_ROWS];
    memset(occ, 0, sizeof(occ));
    int mspan = H_pick[moved].span < 1 ? 1 : H_pick[moved].span;
    int mc = H_pick[moved].col, mr = H_pick[moved].row;
    ii_home_rect_mark(occ, cols, rows, mc, mr, mspan, true);
    bool collided[II_HOME_TILES];
    memset(collided, 0, sizeof(collided));
    for (int i = 0; i < count; i++) {
        if (i == moved) continue;
        int span = H_pick[i].span < 1 ? 1 : H_pick[i].span;
        int c = H_pick[i].col, r = H_pick[i].row;
        bool overlap = !(c + span <= mc || c >= mc + mspan ||
                         r + span <= mr || r >= mr + mspan);
        if (overlap || !ii_home_rect_free(occ, cols, rows, c, r, span)) {
            collided[i] = true;
            continue;
        }
        ii_home_rect_mark(occ, cols, rows, c, r, span, true);
    }
    for (int i = 0; i < count; i++) {
        if (!collided[i]) continue;
        int span = H_pick[i].span < 1 ? 1 : H_pick[i].span;
        int oldc = H_pick[i].col, oldr = H_pick[i].row;
        if (oldc < 0) oldc = 0;
        if (oldr < 0) oldr = 0;
        int bestc = -1, bestr = -1, bestscore = 1 << 30;
        for (int rr = 0; rr + span <= rows; rr++) {
            for (int cc = 0; cc + span <= cols; cc++) {
                if (!ii_home_rect_free(occ, cols, rows, cc, rr, span))
                    continue;
                int sc = abs(cc - oldc) + abs(rr - oldr);
                if (sc < bestscore) {
                    bestscore = sc;
                    bestc = cc;
                    bestr = rr;
                }
            }
        }
        if (bestc < 0) continue;
        H_pick[i].col = bestc;
        H_pick[i].row = bestr;
        ii_home_rect_mark(occ, cols, rows, bestc, bestr, span, true);
    }
}

static void ii_home_pick_random(App *app)
{
    memset(H_pick, 0, sizeof(H_pick));
    H_pick_count = 0;
    H_selected = 0;
    if (!app) return;
    int an = app->apps.count;
    if (an < 0) an = 0;
    if (an > 64) an = 64;
    int gn = app->library.game_count;
    if (gn < 0) gn = 0;
    IiHomePoolItem sel[II_HOME_TILES];
    bool sel_pin[II_HOME_TILES];
    memset(sel, 0, sizeof(sel));
    memset(sel_pin, 0, sizeof(sel_pin));
    int sn = 0;
    bool apps_exist = false, games_exist = false;
    for (int i = 0; i < an; i++) {
        apps_exist = true;
        if (app_pinned_contains(app, app->apps.apps[i].id) &&
            sn < II_HOME_TILES) {
            sel[sn] = (IiHomePoolItem){ true, i };
            sel_pin[sn++] = true;
        }
    }
    for (int i = 0; i < gn; i++) {
        const Game *g = &app->library.games[i];
        if (g->hidden) continue;
        games_exist = true;
        if (g->fixed && sn < II_HOME_TILES) {
            sel[sn] = (IiHomePoolItem){ false, i };
            sel_pin[sn++] = true;
        }
    }
    int cap = an + gn;
    IiHomePoolItem *pool = cap > 0
        ? (IiHomePoolItem *)malloc((size_t)cap * sizeof(*pool)) : NULL;
    int n = 0;
    if (pool) {
        for (int i = 0; i < an; i++) {
            bool pinned = app_pinned_contains(app, app->apps.apps[i].id);
            if (!pinned) pool[n++] = (IiHomePoolItem){ true, i };
        }
        for (int i = 0; i < gn; i++) {
            const Game *g = &app->library.games[i];
            if (g->hidden || g->fixed) continue;
            pool[n++] = (IiHomePoolItem){ false, i };
        }
    }
    int need = II_HOME_TILES - sn;
    if (need < 0) need = 0;
    int add_n = 0;
    if (pool && n > 0 && need > 0) {
        add_n = n < need ? n : need;
        for (int i = 0; i < add_n; i++) {
            int j = i + (int)(ii_home_rand() % (uint32_t)(n - i));
            IiHomePoolItem tmp = pool[i];
            pool[i] = pool[j];
            pool[j] = tmp;
            sel[sn + i] = pool[i];
            sel_pin[sn + i] = false;
        }
    }
    int total = sn + add_n;
    if (total > 0 && pool && n > add_n && apps_exist && games_exist) {
        bool have_app = false, have_game = false;
        for (int i = 0; i < total; i++) {
            if (sel[i].is_app) have_app = true;
            else have_game = true;
        }
        if (!have_app || !have_game) {
            bool want_app = !have_app;
            int cand = -1;
            for (int i = add_n; i < n; i++) {
                if (pool[i].is_app == want_app) { cand = i; break; }
            }
            int slot = -1;
            for (int i = total - 1; i >= 0; i--) {
                if (!sel_pin[i] && sel[i].is_app != want_app) {
                    slot = i;
                    break;
                }
            }
            if (cand >= 0 && slot >= 0) sel[slot] = pool[cand];
        }
    }
    free(pool);
    H_pick_count = total;
    if (H_pick_count > 0) {
        int big = H_pick_count > 1
            ? (int)(ii_home_rand() % (uint32_t)H_pick_count) : 0;
        IiHomePoolItem tmp = sel[0];
        sel[0] = sel[big];
        sel[big] = tmp;
        bool tp = sel_pin[0];
        sel_pin[0] = sel_pin[big];
        sel_pin[big] = tp;
        for (int i = 0; i < H_pick_count; i++)
            ii_home_fill_pick(&H_pick[i], app, &sel[i], sel_pin[i]);
    }
}

static bool ii_home_layout_has(bool is_app, const char *id)
{
    for (int i = 0; i < H_pick_count && i < II_HOME_TILES; i++) {
        if (H_pick[i].valid && H_pick[i].is_app == is_app &&
            strcmp(H_pick[i].id, id) == 0)
            return true;
    }
    return false;
}

static bool ii_home_layout_append_pinned(App *app, bool is_app, int index)
{
    if (!app || index < 0) return false;
    IiHomePoolItem it = { is_app, index };
    const char *id = is_app ? app->apps.apps[index].id
                            : (app->library.games[index].id
                               ? app->library.games[index].id : "");
    if (!id || !*id || ii_home_layout_has(is_app, id)) return false;
    IiHomePick np;
    ii_home_fill_pick(&np, app, &it, true);
    if (H_pick_count < II_HOME_TILES) {
        H_pick[H_pick_count++] = np;
    } else {
        int replace = -1;
        for (int i = II_HOME_TILES - 1; i >= 0; i--) {
            if (H_pick[i].valid && !H_pick[i].pinned) { replace = i; break; }
        }
        if (replace < 0) return false;
        H_pick[replace] = np;
    }
    return true;
}

static void ii_home_sync_apps(App *app)
{
    if (!app) return;
    bool changed = false;
    for (int i = 0; i < H_pick_count && i < II_HOME_TILES; ) {
        IiHomePick *p = &H_pick[i];
        if (!p->valid || !p->is_app) { i++; continue; }
        int idx = -1;
        for (int j = 0; j < app->apps.count; j++) {
            if (strcmp(app->apps.apps[j].id, p->id) == 0) {
                idx = j;
                break;
            }
        }
        if (idx < 0) {
            for (int k = i; k + 1 < H_pick_count; k++)
                H_pick[k] = H_pick[k + 1];
            H_pick_count--;
            memset(&H_pick[H_pick_count], 0, sizeof(H_pick[H_pick_count]));
            changed = true;
            continue;
        }
        p->app_index = idx;
        const AppEntry *a = &app->apps.apps[idx];
        snprintf(p->name, sizeof(p->name), "%s",
                 a->name[0] ? a->name : a->id);
        i++;
    }
    if (changed) {
        if (H_pick_count <= 0) H_selected = 0;
        else if (H_selected >= H_pick_count) H_selected = H_pick_count - 1;
        H_layout_dirty = true;
    }
}

static void ii_home_load_layout(App *app)
{
    memset(H_pick, 0, sizeof(H_pick));
    H_pick_count = 0;
    H_selected = 0;
    bool changed = false;
    if (!app) return;
    const char *p = app->config.home_layout;
    while (p && *p && H_pick_count < II_HOME_TILES) {
        const char *semi = strchr(p, ';');
        size_t len = semi ? (size_t)(semi - p) : strlen(p);
        if (len > 0 && len < 512) {
            char ent[512];
            memcpy(ent, p, len);
            ent[len] = '\0';
            char *save = NULL;
            char *kind = strtok_r(ent, "|", &save);
            char *id = strtok_r(NULL, "|", &save);
            char *cs = strtok_r(NULL, "|", &save);
            char *rs = strtok_r(NULL, "|", &save);
            char *ss = strtok_r(NULL, "|", &save);
            if (kind && id && *id && cs && rs && ss &&
                (kind[0] == 'a' || kind[0] == 'g')) {
                bool is_app = kind[0] == 'a';
                int app_idx = -1;
                const char *gid = "";
                if (is_app) {
                    for (int i = 0; i < app->apps.count; i++) {
                        if (strcmp(app->apps.apps[i].id, id) == 0) {
                            app_idx = i;
                            break;
                        }
                    }
                } else {
                    Game *g = library_find_game(&app->library, id);
                    if (g) app_idx = (int)(g - app->library.games);
                }
                if (app_idx >= 0 && !ii_home_layout_has(is_app, id)) {
                    IiHomePoolItem it = { is_app, app_idx };
                    bool pinned = is_app ? app_pinned_contains(app, id)
                                         : (app->library.games[app_idx].fixed);
                    IiHomePick np;
                    ii_home_fill_pick(&np, app, &it, pinned);
                    np.col = atoi(cs);
                    np.row = atoi(rs);
                    np.span = atoi(ss);
                    if (np.span < 1 || np.span > 2) np.span = 1;
                    H_pick[H_pick_count++] = np;
                    (void)gid;
                }
            }
        }
        if (!semi) break;
        p = semi + 1;
    }
    /* Pinned apps and fixed games always stay on Home. */
    for (int i = 0; i < app->apps.count; i++) {
        if (app_pinned_contains(app, app->apps.apps[i].id) &&
            ii_home_layout_append_pinned(app, true, i))
            changed = true;
    }
    for (int i = 0; i < app->library.game_count; i++) {
        if (app->library.games[i].fixed &&
            !app->library.games[i].hidden &&
            ii_home_layout_append_pinned(app, false, i))
            changed = true;
    }
    if (changed) H_layout_dirty = true;
}

static void ii_home_save_layout(App *app)
{
    if (!app) return;
    int cols = H_grid_cols > 0 ? H_grid_cols : 8;
    int rows = H_grid_rows > 0 ? H_grid_rows : 3;
    if (H_pick_count > 0) ii_home_ensure_positions(H_pick_count, cols, rows);
    char buf[2048];
    size_t used = 0;
    buf[0] = '\0';
    for (int i = 0; i < H_pick_count && i < II_HOME_TILES; i++) {
        if (!H_pick[i].valid || !H_pick[i].id[0]) continue;
        int n = snprintf(buf + used, sizeof(buf) - used,
                         "%s%c|%s|%d|%d|%d",
                         used ? ";" : "",
                         H_pick[i].is_app ? 'a' : 'g',
                         H_pick[i].id, H_pick[i].col, H_pick[i].row,
                         H_pick[i].span);
        if (n < 0 || used + (size_t)n >= sizeof(buf)) break;
        used += (size_t)n;
    }
    if (strcmp(app->config.home_layout, buf) != 0 ||
        !app->config.home_layout_ready) {
        snprintf(app->config.home_layout, sizeof(app->config.home_layout),
                 "%s", buf);
        app->config.home_layout_ready = true;
        app_save_settings(app);
    } else {
        app->config.home_layout_ready = true;
    }
}

static const char *ii_home_first_glyph(const char *s, char *buf, size_t n)
{
    if (!s || !*s) return "?";
    unsigned char c = (unsigned char)s[0];
    size_t len = c >= 0xF0 ? 4 : (c >= 0xE0 ? 3 : (c >= 0xC0 ? 2 : 1));
    if (len >= n) len = n - 1;
    memcpy(buf, s, len);
    buf[len] = '\0';
    return buf;
}

static void ii_home_update_title(App *app, bool dock_focus);

static int ii_home_tile_at(int c, int r)
{
    if (c < 0 || r < 0 || c >= H_grid_cols || r >= H_grid_rows) return -1;
    for (int i = 0; i < H_pick_count && i < II_HOME_TILES; i++) {
        if (!H_pick[i].valid) continue;
        int span = H_pick[i].span < 1 ? 1 : H_pick[i].span;
        if (c >= H_pick[i].col && c < H_pick[i].col + span &&
            r >= H_pick[i].row && r < H_pick[i].row + span)
            return i;
    }
    return -1;
}

static void ii_home_cursor_sync_widget(void)
{
    if (!H_cursor_obj || !lv_obj_is_valid(H_cursor_obj)) return;
    if (H_cursor_c < 0 || H_cursor_r < 0) return;
    int x = H_cell_x + H_cursor_c * (H_cell_w + H_cell_gap);
    int y = H_cell_y + H_cursor_r * (H_cell_w + H_cell_gap);
    lv_obj_set_pos(H_cursor_obj, x, y);
    lv_obj_set_size(H_cursor_obj, H_cell_w, H_cell_w);
    lv_obj_set_style_radius(H_cursor_obj, H_cell_rad, 0);
}

static void ii_home_apply_focus(App *app)
{
    if (!app) return;
    IiSkin k;
    ii_skin(&k, app);
    int border_style = app->config.icon_border;
    if (border_style < 0 || border_style > 2) border_style = 0;
    for (int i = 0; i < H_pick_count && i < II_HOME_TILES; i++) {
        if (H_tiles[i] && lv_obj_is_valid(H_tiles[i]))
            ii_apply_tile_focus_style(H_tiles[i], border_style,
                                      i == H_selected, &k, H_U);
    }
    if (H_selected >= 0 && H_selected < H_pick_count &&
        H_tiles[H_selected] && lv_obj_is_valid(H_tiles[H_selected])) {
        ui_report_focus_widget(H_tiles[H_selected]);
    } else if (H_cursor_obj && lv_obj_is_valid(H_cursor_obj) &&
               H_cursor_c >= 0 && H_cursor_r >= 0) {
        ii_home_cursor_sync_widget();
        ui_report_focus_widget(H_cursor_obj);
    }
    ii_home_update_title(app, false);
}

static void ii_home_set_selected(App *app, int slot)
{
    if (!app || slot < 0 || slot >= H_pick_count) return;
    if (H_cursor_c != H_pick[slot].col || H_cursor_r != H_pick[slot].row) {
        H_cursor_c = H_pick[slot].col;
        H_cursor_r = H_pick[slot].row;
    }
    H_selected = slot;
    I.zone = II_ZONE_GRID;
    ii_home_apply_focus(app);
}

static void ii_home_launch(App *app)
{
    if (!app || H_selected < 0 || H_selected >= H_pick_count) return;
    IiHomePick *p = &H_pick[H_selected];
    if (!p->valid) return;
    if (p->is_app) {
        int idx = -1;
        for (int i = 0; i < app->apps.count; i++) {
            if (strcmp(app->apps.apps[i].id, p->id) == 0) { idx = i; break; }
        }
        if (idx >= 0) {
            audio_play(SND_ENTER);
            app_launch_app_entry(app, idx);
        }
    } else {
        Game *g = library_find_game(&app->library, p->id);
        if (g) {
            audio_play(SND_ENTER);
            app_launch_game(app, g);
        }
    }
}

static void ii_home_tile_clicked(lv_event_t *e)
{
    App *app = (App *)lv_event_get_user_data(e);
    if (!app) return;
    if (H_xmenu_open || H_move_active) return;
    int slot = (int)(intptr_t)lv_obj_get_user_data((lv_obj_t *)lv_event_get_target(e));
    if (slot < 0 || slot >= H_pick_count) return;
    ii_home_set_selected(app, slot);
    ii_home_launch(app);
}

static void ii_home_dock_clicked(lv_event_t *e)
{
    App *app = (App *)lv_event_get_user_data(e);
    if (!app) return;
    if (H_xmenu_open || H_move_active) return;
    int idx = (int)(intptr_t)lv_obj_get_user_data((lv_obj_t *)lv_event_get_target(e));
    I.zone = II_ZONE_DOCK;
    ii_activate_dock(app, idx);
}

static void ii_home_pos_x_exec(void *var, int32_t v)
{
    lv_obj_t *o = (lv_obj_t *)var;
    if (o && lv_obj_is_valid(o)) lv_obj_set_style_translate_x(o, v, 0);
}

static void ii_home_pos_y_exec(void *var, int32_t v)
{
    lv_obj_t *o = (lv_obj_t *)var;
    if (o && lv_obj_is_valid(o)) lv_obj_set_style_translate_y(o, v, 0);
}

static void ii_home_animate_pos(lv_obj_t *o, int oldx, int oldy,
                                int newx, int newy, int duration_ms)
{
    if (!o || !lv_obj_is_valid(o)) return;
    int dx = oldx - newx;
    int dy = oldy - newy;
    if (dx == 0 && dy == 0) return;
    if (duration_ms < 80) duration_ms = 80;
    /* Slide via style translation so the widget's final coordinates (and the
     * presenter focus ring) are already at the destination cell.  This keeps
     * the moving icons smooth without the focus frame trailing behind them. */
    lv_obj_set_style_translate_x(o, dx, 0);
    lv_obj_set_style_translate_y(o, dy, 0);
    lv_anim_t a;
    if (dx != 0) {
        lv_anim_init(&a);
        lv_anim_set_var(&a, o);
        lv_anim_set_exec_cb(&a, ii_home_pos_x_exec);
        lv_anim_set_values(&a, dx, 0);
        lv_anim_set_duration(&a, theme_anim_ms(duration_ms));
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
    }
    if (dy != 0) {
        lv_anim_init(&a);
        lv_anim_set_var(&a, o);
        lv_anim_set_exec_cb(&a, ii_home_pos_y_exec);
        lv_anim_set_values(&a, dy, 0);
        lv_anim_set_duration(&a, theme_anim_ms(duration_ms));
        lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
        lv_anim_start(&a);
    }
}

static lv_obj_t *ii_home_make_tile(App *app, lv_obj_t *parent, int slot,
                                   int x, int y, int w, int h, int radius,
                                   const IiSkin *k, float U, bool big)
{
    if (slot < 0 || slot >= H_pick_count) return NULL;
    IiHomePick *p = &H_pick[slot];
    Game *g = p->is_app ? NULL : library_find_game(&app->library, p->id);
    const AppEntry *ae = NULL;
    if (p->is_app) {
        for (int i = 0; i < app->apps.count; i++) {
            if (strcmp(app->apps.apps[i].id, p->id) == 0) {
                ae = &app->apps.apps[i];
                p->app_index = i;
                break;
            }
        }
    }
    if (!p->is_app && !g) return NULL;
    if (p->is_app && !ae) return NULL;
    if (slot >= 0 && slot < II_HOME_TILES) {
        H_slot_cx[slot] = x + w / 2;
        H_slot_cy[slot] = y + h / 2;
    }

    int border_style = app->config.icon_border;
    if (border_style < 0 || border_style > 2) border_style = 0;
    bool selected = (slot == H_selected);
    if (border_style == 1) {
        int rp = selected ? lh_px(5 * U) : lh_px(3 * U);
        if (rp < 2) rp = 2;
        lv_obj_t *ring = lh_box(parent, x - rp, y - rp, w + rp * 2,
                                h + rp * 2, radius + rp, k->accent,
                                selected ? 255 : (k->light ? 200 : 150));
        lv_obj_set_style_bg_grad_color(ring, lv_color_hex(k->accent2), 0);
        lv_obj_set_style_bg_grad_dir(ring, LV_GRAD_DIR_HOR, 0);
        lv_obj_remove_flag(ring, LV_OBJ_FLAG_CLICKABLE);
        if (slot >= 0 && slot < II_HOME_TILES) H_rings[slot] = ring;
    }
    int pad_txt = lh_px((big ? 18.0f : 8.0f) * U);
    if (pad_txt < 4) pad_txt = 4;
    int font_h = lv_font_get_line_height(big ? FONT_LG : FONT_XS);
    int lab_h = font_h + lh_px((big ? 22.0f : 12.0f) * U);
    lv_obj_t *tile = NULL;
    if (!p->is_app) {
        tile = lh_cover_cached(parent, g, x, y, w, h, radius, false, false,
                               big ? FONT_XXL : FONT_LG, 0xFFFFFFFF);
        lv_obj_set_style_bg_color(tile, lv_color_hex(k->tile_bg), 0);
    } else {
        tile = lh_box(parent, x, y, w, h, radius, k->tile_bg, LV_OPA_COVER);
        lv_obj_set_style_border_width(tile, 1, 0);
        lv_obj_set_style_border_color(tile, lv_color_hex(k->border), 0);
        lv_obj_set_style_border_opa(tile, k->border_opa, 0);
        int icon_pad = lh_px((big ? 16.0f : 7.0f) * U);
        if (icon_pad < 4) icon_pad = 4;
        int avail_w = w - icon_pad * 2;
        int avail_h = h - lab_h - icon_pad * 2;
        if (avail_w < 18) avail_w = 18;
        if (avail_h < 18) avail_h = 18;
        int isz = avail_w < avail_h ? avail_w : avail_h;
        int ix = (w - isz) / 2;
        int iy = icon_pad + (avail_h - isz) / 2;
        if (ae->icon[0] && file_exists(ae->icon)) {
            char *src = ui_img_src(ae->icon);
            if (src) {
                lv_obj_t *img = lv_image_create(tile);
                lv_obj_remove_style_all(img);
                lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE |
                                        LV_OBJ_FLAG_SCROLLABLE);
                lv_obj_set_pos(img, ix, iy);
                lv_obj_set_size(img, isz, isz);
                lv_image_set_src(img, src);
                lv_image_set_inner_align(img, LV_IMAGE_ALIGN_CONTAIN);
                free(src);
            }
        } else {
            int disc = isz;
            lv_obj_t *d = lh_box(tile, ix, iy, disc, disc, disc / 2,
                                 k->accent, LV_OPA_COVER);
            lv_obj_set_style_bg_grad_color(d, lv_color_hex(k->accent2), 0);
            lv_obj_set_style_bg_grad_dir(d, LV_GRAD_DIR_VER, 0);
            lv_obj_remove_flag(d, LV_OBJ_FLAG_CLICKABLE);
            char init[8];
            lh_label(d, ii_home_first_glyph(p->name, init, sizeof(init)),
                     big ? FONT_HERO : FONT_XL, 0xFFFFFFFF, 255, 0, 0, disc,
                     disc, LV_TEXT_ALIGN_CENTER);
        }
    }
    lv_obj_set_style_clip_corner(tile, true, 0);
    lv_opa_t scrim_opa = p->is_app ? (k->light ? 135 : 150)
                                   : (k->light ? 80 : 110);
    lv_obj_t *scrim = lh_box(tile, 0, h - lab_h, w, lab_h, 0, 0x000000,
                             scrim_opa);
    lv_obj_remove_flag(scrim, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_t *name = lh_label(tile, p->name,
                              big ? FONT_LG : FONT_XS, 0xFFFFFFFF, 255,
                              pad_txt, h - lab_h, w - pad_txt * 2, lab_h,
                              big ? LV_TEXT_ALIGN_LEFT : LV_TEXT_ALIGN_CENTER);
    lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
    if (big) {
        const char *kind = p->is_app ? "应用" : "游戏";
        int kh = lh_px(34 * U);
        if (kh < 22) kh = 22;
        int kw = ui_text_width(kind, (int)strlen(kind), FONT_XS, 0) +
                 lh_px(24 * U);
        int kx = lh_px(14 * U), ky = lh_px(14 * U);
        lv_obj_t *pill = ii_panel(tile, kx, ky, kw, kh, kh / 2,
                                  0x990B1224, LV_OPA_COVER, 0xFFFFFFFF, 170,
                                  1, 0, 0);
        lh_label(pill, kind, FONT_XS, 0xFFFFFFFF, 255, 0, 0, kw, kh,
                 LV_TEXT_ALIGN_CENTER);
    }
    ii_apply_tile_focus_style(tile, border_style, selected, k, U);
    lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(tile, ii_home_tile_clicked, LV_EVENT_CLICKED, app);
    lv_obj_set_user_data(tile, (void *)(intptr_t)slot);
    return tile;
}

static void ii_home_update_title(App *app, bool dock_focus)
{
    if (!app || !I.title_pill || !lv_obj_is_valid(I.title_pill)) return;
    IiSkin k;
    ii_skin(&k, app);
    if (dock_focus) {
        ii_set_title_content(app, &k, NULL, true);
        return;
    }
    int w = I.title_w - I.title_pad * 2;
    int h = I.title_h;
    if (w < 1) w = 1;
    int lh = FONT_XL ? FONT_XL->line_height : h;
    if (lh < 1) lh = h;
    int ty = (h - lh) / 2;
    if (ty < 0) ty = 0;
    const char *txt = "主页";
    char namebuf[160];
    if (H_pick_count > 0 && H_selected >= 0 && H_selected < H_pick_count) {
        snprintf(namebuf, sizeof(namebuf), "%s", tr(H_pick[H_selected].name));
        txt = namebuf;
    }
    int tw = ui_text_width(txt, (int)strlen(txt), FONT_XL, 0);
    if (tw > w) tw = w;
    if (tw < 1) tw = 1;
    int tx = I.title_pad + (w - tw) / 2;
    if (I.title_label && lv_obj_is_valid(I.title_label) &&
        lv_obj_get_parent(I.title_label) == I.title_pill) {
        const char *cur = lv_label_get_text(I.title_label);
        if (!cur || strcmp(cur, txt) != 0)
            lv_label_set_text(I.title_label, txt);
        lv_obj_set_style_text_color(I.title_label, lv_color_hex(k.text), 0);
        lv_obj_set_style_text_opa(I.title_label, 255, 0);
        lv_obj_set_pos(I.title_label, tx, ty);
        lv_obj_set_size(I.title_label, tw, lh);
    } else {
        lv_obj_clean(I.title_pill);
        I.title_label = ii_title_label_create(I.title_pill, txt, k.text, 255,
                                              tx, ty, tw, lh);
    }
    I.title_is_dock = false;
}

bool layout_home_ii_pin_item(App *app, bool is_app, const char *id, bool pin)
{
    if (!app || !id || !*id) return false;
    int app_idx = -1;
    Game *game = NULL;
    if (is_app) {
        for (int i = 0; i < app->apps.count; i++) {
            if (strcmp(app->apps.apps[i].id, id) == 0) {
                app_idx = i;
                break;
            }
        }
        if (app_idx < 0) return false;
    } else {
        game = library_find_game(&app->library, id);
        if (!game) return false;
    }

    int found = -1;
    if (H_initialized) {
        for (int i = 0; i < H_pick_count && i < II_HOME_TILES; i++) {
            if (H_pick[i].valid && H_pick[i].is_app == is_app &&
                strcmp(H_pick[i].id, id) == 0) {
                found = i;
                break;
            }
        }
    }
    if (pin && H_initialized && found < 0 &&
        H_pick_count >= II_HOME_TILES) {
        bool have_random = false;
        for (int i = 0; i < II_HOME_TILES; i++)
            if (H_pick[i].valid && !H_pick[i].pinned) { have_random = true; break; }
        if (!have_random) return false; /* all four slots pinned */
    }

    if (is_app) {
        app_pinned_set(app, id, pin);
    } else if (game->fixed != pin) {
        game->fixed = pin;
        library_save_game(game);
    }

    if (H_initialized) {
        if (pin) {
            if (found >= 0) {
                H_pick[found].pinned = true;
            } else {
                IiHomePoolItem it;
                if (is_app) {
                    it = (IiHomePoolItem){ true, app_idx };
                } else {
                    int gidx = (int)(game - app->library.games);
                    it = (IiHomePoolItem){ false, gidx };
                }
                IiHomePick np;
                ii_home_fill_pick(&np, app, &it, true);
                if (H_pick_count < II_HOME_TILES) {
                    H_pick[H_pick_count++] = np;
                } else {
                    int replace = -1;
                    for (int i = II_HOME_TILES - 1; i >= 0; i--) {
                        if (!H_pick[i].pinned) { replace = i; break; }
                    }
                    if (replace < 0) replace = II_HOME_TILES - 1;
                    H_pick[replace] = np;
                }
            }
        } else if (found >= 0) {
            for (int i = found; i + 1 < H_pick_count; i++)
                H_pick[i] = H_pick[i + 1];
            H_pick_count--;
            memset(&H_pick[H_pick_count], 0, sizeof(H_pick[H_pick_count]));
            if (H_selected >= H_pick_count)
                H_selected = H_pick_count > 0 ? H_pick_count - 1 : 0;
            if (H_selected < 0) H_selected = 0;
        }
    }
    if (H_initialized) H_layout_dirty = true;
    if (app->screen == SCREEN_HOME) app_rebuild(app);
    return true;
}

static void ii_home_move_start(App *app);

static void ii_home_xmenu_close(App *app)
{
    if (H_xmenu_layer && lv_obj_is_valid(H_xmenu_layer))
        lv_obj_del(H_xmenu_layer);
    H_xmenu_layer = NULL;
    H_xmenu_rows[0] = H_xmenu_rows[1] = NULL;
    H_xmenu_labels[0] = H_xmenu_labels[1] = NULL;
    H_xmenu_open = false;
    if (app && app->screen == SCREEN_HOME) ii_home_apply_focus(app);
}

static void ii_home_xmenu_style(App *app, int focus)
{
    H_xmenu_focus = focus < 0 ? 0 : (focus > 1 ? 1 : focus);
    IiSkin k;
    ii_skin(&k, app);
    for (int i = 0; i < 2; i++) {
        lv_obj_t *row = H_xmenu_rows[i];
        if (!row || !lv_obj_is_valid(row)) continue;
        bool on = (i == H_xmenu_focus);
        lv_obj_set_style_bg_opa(row, on ? 255 : (k.light ? 150 : 120), 0);
        lv_obj_set_style_bg_color(
            row, lv_color_hex(on ? (k.light ? 0xFFEAF3FF : 0xFF223354)
                                 : (k.light ? 0xFFFFFFFF : 0xFF141D34)), 0);
        lv_obj_t *lab = H_xmenu_labels[i];
        if (lab && lv_obj_is_valid(lab))
            lv_obj_set_style_text_color(lab, lv_color_hex(k.text), 0);
    }
    if (H_xmenu_rows[H_xmenu_focus] &&
        lv_obj_is_valid(H_xmenu_rows[H_xmenu_focus]))
        ui_report_focus_widget(H_xmenu_rows[H_xmenu_focus]);
}

static void ii_home_xmenu_activate(App *app, int option)
{
    if (!app) return;
    if (option == 0) {
        bool can = (H_selected >= 0 && H_selected < H_pick_count &&
                    H_pick[H_selected].valid);
        ii_home_xmenu_close(app);
        if (can) {
            audio_play(SND_ENTER);
            ii_home_move_start(app);
        }
    } else if (option == 1) {
        bool is_app = H_pick[H_selected].is_app;
        char rid[128];
        snprintf(rid, sizeof(rid), "%s", H_pick[H_selected].id);
        ii_home_xmenu_close(app);
        if (layout_home_ii_pin_item(app, is_app, rid, false)) {
            audio_play(SND_BACK);
            ui_toast(app, "已从主页移除");
        }
    }
}

static void ii_home_xmenu_row_clicked(lv_event_t *e)
{
    App *app = (App *)lv_event_get_user_data(e);
    int opt = (int)(intptr_t)lv_obj_get_user_data(
        (lv_obj_t *)lv_event_get_target(e));
    if (!app || !H_xmenu_open) return;
    H_xmenu_focus = opt;
    ii_home_xmenu_style(app, opt);
    ii_home_xmenu_activate(app, opt);
}

static void ii_home_xmenu_open(App *app)
{
    if (!app || !app->ui.root || H_xmenu_open) return;
    if (H_selected < 0 || H_selected >= H_pick_count ||
        !H_pick[H_selected].valid)
        return;
    lv_obj_t *root = app->ui.root;
    int W = H_screen_w > 0 ? H_screen_w : app->backend.width;
    int H = H_screen_h > 0 ? H_screen_h : app->backend.height;
    if (W <= 0) W = 1920;
    if (H <= 0) H = 1080;
    float U = H_U > 0.4f ? H_U : 1.0f;
    IiSkin k;
    ii_skin(&k, app);
    int bw = lh_px(2 * U);
    if (bw < 1) bw = 1;

    H_xmenu_layer = lh_box(root, 0, 0, W, H, 0, 0x000000, 120);
    lv_obj_add_flag(H_xmenu_layer, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_flag(H_xmenu_layer, LV_OBJ_FLAG_SCROLLABLE);

    int pw = lh_px(460 * U);
    if (pw < 280) pw = 280;
    if (pw > W - 40) pw = W - 40;
    int pad = lh_px(22 * U);
    if (pad < 10) pad = 10;
    int title_h = lh_px(64 * U);
    if (title_h < 36) title_h = 36;
    int row_h = lh_px(76 * U);
    if (row_h < 46) row_h = 46;
    int ph = pad * 2 + title_h + row_h * 2;
    int px = (W - pw) / 2;
    int py = (H - ph) / 2;
    lv_obj_t *panel = ii_panel(H_xmenu_layer, px, py, pw, ph,
                               lh_px(30 * U), k.panel, LV_OPA_COVER,
                               k.border, k.border_opa, bw,
                               lh_px(30 * U), k.light ? 65 : 110);
    lh_label(panel, "图标操作", FONT_LG, k.text, 255,
             0, pad, pw, title_h, LV_TEXT_ALIGN_CENTER);
    const char *labels[2] = { "移动图标", "从主页移除" };
    for (int i = 0; i < 2; i++) {
        int ry = pad + title_h + i * row_h;
        lv_obj_t *row = lh_box(panel, pad, ry + lh_px(4 * U),
                               pw - pad * 2, row_h - lh_px(10 * U),
                               lh_px(20 * U),
                               k.light ? 0xFFFFFFFF : 0xFF141D34,
                               k.light ? 150 : 120);
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(k.border), 0);
        lv_obj_set_style_border_opa(row, k.border_opa, 0);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, ii_home_xmenu_row_clicked,
                            LV_EVENT_CLICKED, app);
        lv_obj_set_user_data(row, (void *)(intptr_t)i);
        H_xmenu_rows[i] = row;
        H_xmenu_labels[i] = lh_label(row, labels[i], FONT_MD, k.text, 255,
                                     lh_px(28 * U), 0,
                                     pw - pad * 2 - lh_px(56 * U),
                                     row_h - lh_px(10 * U),
                                     LV_TEXT_ALIGN_LEFT);
    }
    H_xmenu_open = true;
    ii_home_xmenu_style(app, 0);
}

static void ii_home_move_start(App *app)
{
    if (!app || H_selected < 0 || H_selected >= H_pick_count) return;
    H_move_active = true;
    H_move_slot = H_selected;
    H_move_orig_selected = H_selected;
    H_move_backup_count = H_pick_count;
    memcpy(H_move_backup, H_pick, sizeof(H_pick));
    app_rebuild(app);
}

void layout_home_ii_move_start(struct App *app)
{
    if (!app || app->screen != SCREEN_HOME) return;
    if (H_xmenu_open) ii_home_xmenu_close(app);
    if (H_selected < 0 || H_selected >= H_pick_count ||
        !H_pick[H_selected].valid)
        return;
    ii_home_move_start(app);
}

static bool ii_home_xmenu_input(App *app, InputAction action)
{
    if (action == IN_UP || action == IN_DOWN ||
        action == IN_LEFT || action == IN_RIGHT) {
        H_xmenu_focus = 1 - H_xmenu_focus;
        audio_play(SND_NAV);
        ii_home_xmenu_style(app, H_xmenu_focus);
        return true;
    }
    if (action == IN_CONFIRM || action == IN_PAD_CONFIRM || action == IN_A) {
        int opt = H_xmenu_focus;
        ii_home_xmenu_activate(app, opt);
        return true;
    }
    if (action == IN_CANCEL || action == IN_B ||
        action == IN_PAD_CANCEL || action == IN_PAD_BACK) {
        audio_play(SND_BACK);
        ii_home_xmenu_close(app);
        return true;
    }
    return true;
}

static bool ii_home_move_input(App *app, InputAction action)
{
    if (action == IN_CONFIRM || action == IN_PAD_CONFIRM || action == IN_A) {
        H_move_active = false;
        H_move_slot = -1;
        H_layout_dirty = true;
        audio_play(SND_ENTER);
        ui_toast(app, "图标位置已更新");
        app_rebuild(app);
        return true;
    }
    if (action == IN_CANCEL || action == IN_B || action == IN_PAD_CANCEL ||
        action == IN_PAD_BACK) {
        memcpy(H_pick, H_move_backup, sizeof(H_pick));
        H_pick_count = H_move_backup_count;
        H_selected = H_move_orig_selected;
        H_move_active = false;
        H_move_slot = -1;
        H_animate_next = true;
        if (app) backend_set_focus_rect(&app->backend, 0, 0, 0, 0, 0, false);
        audio_play(SND_BACK);
        ui_toast(app, "已取消移动");
        app_rebuild(app);
        return true;
    }
    int dx = 0, dy = 0;
    if (action == IN_LEFT) dx = -1;
    else if (action == IN_RIGHT) dx = 1;
    else if (action == IN_UP) dy = -1;
    else if (action == IN_DOWN) dy = 1;
    else return true;
    int cur = H_move_slot;
    if (cur < 0 || cur >= H_pick_count) cur = H_selected;
    if (cur < 0 || cur >= H_pick_count) return true;
    int cols = H_grid_cols > 0 ? H_grid_cols : 8;
    int rows = H_grid_rows > 0 ? H_grid_rows : 3;
    int span = H_pick[cur].span < 1 ? 1 : H_pick[cur].span;
    int nc = H_pick[cur].col + dx;
    int nr = H_pick[cur].row + dy;
    if (nc < 0 || nr < 0 || nc + span > cols || nr + span > rows)
        return true;
    H_pick[cur].col = nc;
    H_pick[cur].row = nr;
    /* Restore every other icon to its position when this move started, then
     * only push aside the ones whose original cells are covered again.  When
     * the moving icon leaves an original cell free, the displaced icon snaps
     * back to its original position automatically. */
    for (int i = 0; i < H_pick_count && i < H_move_backup_count; i++) {
        if (i == cur) continue;
        H_pick[i].col = H_move_backup[i].col;
        H_pick[i].row = H_move_backup[i].row;
        H_pick[i].span = H_move_backup[i].span;
    }
    ii_home_resolve_collisions(cur, cols, rows);
    H_move_slot = cur;
    H_selected = cur;
    H_animate_next = true;
    if (app) backend_set_focus_rect(&app->backend, 0, 0, 0, 0, 0, false);
    audio_play(SND_NAV);
    app_rebuild(app);
    return true;
}

static bool ii_home_input(App *app, InputAction action)
{
    if (!app || action == IN_NONE) return false;
    if (H_xmenu_open) return ii_home_xmenu_input(app, action);
    if (H_move_active) return ii_home_move_input(app, action);
    if (I.zone == II_ZONE_DOCK) {
        if (action == IN_LEFT || action == IN_RIGHT) {
            int dir = action == IN_LEFT ? -1 : 1;
            I.dock_index = (I.dock_index + dir + II_DOCK_COUNT) % II_DOCK_COUNT;
            audio_play(SND_NAV);
            if (I.dock_index >= 0 && I.dock_index < II_DOCK_COUNT &&
                I.dock_objs[I.dock_index] &&
                lv_obj_is_valid(I.dock_objs[I.dock_index])) {
                ui_report_focus_widget(I.dock_objs[I.dock_index]);
                ii_home_update_title(app, true);
            }
            return true;
        }
        if (action == IN_UP) {
            I.zone = II_ZONE_GRID;
            audio_play(SND_NAV);
            ii_home_apply_focus(app);
            return true;
        }
        if (action == IN_CONFIRM || action == IN_A) {
            int idx = I.dock_index;
            ii_activate_dock(app, idx);
            return true;
        }
        if (action == IN_CANCEL || action == IN_B || action == IN_PAD_BACK) {
            I.zone = II_ZONE_GRID;
            audio_play(SND_BACK);
            ii_home_apply_focus(app);
            return true;
        }
        if (action == IN_Y || action == IN_START) {
            app_open_tool_menu(app);
            return true;
        }
        return true;
    }
    if (action == IN_LEFT || action == IN_RIGHT ||
        action == IN_UP || action == IN_DOWN) {
        int cols = H_grid_cols > 0 ? H_grid_cols : 8;
        int rows = H_grid_rows > 0 ? H_grid_rows : 3;
        if (H_cursor_c < 0 || H_cursor_c >= cols ||
            H_cursor_r < 0 || H_cursor_r >= rows) {
            H_cursor_c = 0;
            H_cursor_r = 0;
            if (H_selected >= 0 && H_selected < H_pick_count) {
                H_cursor_c = H_pick[H_selected].col;
                H_cursor_r = H_pick[H_selected].row;
            }
        }
        int c = H_cursor_c, r = H_cursor_r;
        int slot = ii_home_tile_at(c, r);
        int nc = c, nr = r;
        if (action == IN_LEFT || action == IN_RIGHT) {
            if (slot >= 0) {
                int span = H_pick[slot].span < 1 ? 1 : H_pick[slot].span;
                nc = action == IN_RIGHT ? H_pick[slot].col + span
                                        : H_pick[slot].col - 1;
            } else {
                nc = c + (action == IN_RIGHT ? 1 : -1);
            }
        } else {
            if (slot >= 0) {
                int span = H_pick[slot].span < 1 ? 1 : H_pick[slot].span;
                nr = action == IN_DOWN ? H_pick[slot].row + span
                                       : H_pick[slot].row - 1;
            } else {
                nr = r + (action == IN_DOWN ? 1 : -1);
            }
        }
        if (nc < 0) nc = 0;
        if (nc >= cols) nc = cols - 1;
        if (nr < 0) nr = 0;
        if (nr >= rows) {
            if (action == IN_DOWN) {
                I.zone = II_ZONE_DOCK;
                audio_play(SND_NAV);
                if (I.dock_index >= 0 && I.dock_index < II_DOCK_COUNT &&
                    I.dock_objs[I.dock_index] &&
                    lv_obj_is_valid(I.dock_objs[I.dock_index])) {
                    ui_report_focus_widget(I.dock_objs[I.dock_index]);
                    ii_home_update_title(app, true);
                }
            }
            return true;
        }
        if (nc == c && nr == r) return true;
        int landed = ii_home_tile_at(nc, nr);
        if (landed >= 0) {
            nc = H_pick[landed].col;
            nr = H_pick[landed].row;
        }
        H_cursor_c = nc;
        H_cursor_r = nr;
        H_selected = landed;
        I.zone = II_ZONE_GRID;
        audio_play(SND_NAV);
        ii_home_apply_focus(app);
        return true;
    }
    if (action == IN_CONFIRM || action == IN_A) {
        ii_home_launch(app);
        return true;
    }
    if (action == IN_X) {
        if (H_selected >= 0 && H_selected < H_pick_count &&
            H_pick[H_selected].valid) {
            if (H_pick[H_selected].is_app) {
                int idx = -1;
                for (int i = 0; i < app->apps.count; i++) {
                    if (strcmp(app->apps.apps[i].id, H_pick[H_selected].id) == 0) {
                        idx = i;
                        break;
                    }
                }
                if (idx >= 0) {
                    audio_play(SND_NAV);
                    app_open_app_editor(app, idx);
                }
            } else {
                Game *g = library_find_game(&app->library, H_pick[H_selected].id);
                if (g) {
                    audio_play(SND_NAV);
                    app_open_game_menu(app, g);
                }
            }
        }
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
    if (action == IN_CANCEL || action == IN_B || action == IN_PAD_BACK)
        return true;
    return true;
}

/* Shared responsive square grid for the iiSU Home / Apps / Library pages.
 * Rows stay capped at three on every aspect ratio.  On 16:9 the width-fitted
 * grid already fills the panel well, so the theme column count is kept.  On
 * 3:2 / 4:3 panels the same width-fitted squares leave large vertical gaps;
 * the grid then grows its cells to the three-row height limit and picks the
 * column count that best fills the content panel. */
static void ii_grid_fit_square(int inner_x, int inner_y, int inner_w,
                               int inner_h, int gap, float U,
                               int *out_cols, int *out_rows, int *out_tile,
                               int *out_x0, int *out_y0)
{
    if (inner_w < 1) inner_w = 1;
    if (inner_h < 1) inner_h = 1;
    int base_cols = theme_style()->layout_ui.home_cols;
    if (base_cols < 4 || base_cols > II_MAX_COLS) base_cols = 8;
    int min_tw = lh_px(110 * U);
    if (min_tw < 44) min_tw = 44;
    int fit_cols = inner_w / min_tw;
    if (fit_cols < base_cols) base_cols = fit_cols;
    if (base_cols < 3) base_cols = 3;
    if (base_cols > II_MAX_COLS) base_cols = II_MAX_COLS;

    int cols = base_cols;
    int tile = (inner_w - gap * (cols - 1)) / cols;
    if (tile < 20) tile = 20;
    int rows = (inner_h + gap) / (tile + gap);
    if (rows < 1) rows = 1;
    if (rows > 3) rows = 3;

    int tile_h3 = (inner_h - gap * 2) / 3;
    if (rows == 3 && tile_h3 > 20 &&
        (long)tile_h3 * 100 > (long)tile * 115) {
        float best_score = -1.0f;
        int best_cols = cols, best_tile = tile;
        for (int c = 3; c <= base_cols; c++) {
            int tw = (inner_w - gap * (c - 1)) / c;
            if (tw < 20) continue;
            int t = tw < tile_h3 ? tw : tile_h3;
            if (t < 20) continue;
            int gw = c * t + (c - 1) * gap;
            int gh = 3 * t + 2 * gap;
            if (gw > inner_w || gh > inner_h) continue;
            float fw = (float)gw / (float)inner_w;
            float fh = (float)gh / (float)inner_h;
            float fill = fw < fh ? fw : fh;
            float score = fill * 100000.0f +
                          (float)c * (float)t * (float)t;
            if (score > best_score) {
                best_score = score;
                best_cols = c;
                best_tile = t;
            }
        }
        cols = best_cols;
        tile = best_tile;
        rows = 3;
    }

    int gw = cols * tile + (cols - 1) * gap;
    int gh = rows * tile + (rows - 1) * gap;
    int gx0 = inner_x + (inner_w - gw) / 2;
    int gy0 = inner_y + (inner_h - gh) / 2;
    if (gx0 < inner_x) gx0 = inner_x;
    if (gy0 < inner_y) gy0 = inner_y;
    if (out_cols) *out_cols = cols;
    if (out_rows) *out_rows = rows;
    if (out_tile) *out_tile = tile;
    if (out_x0) *out_x0 = gx0;
    if (out_y0) *out_y0 = gy0;
}

/* Responsive 16:9 thumbnail grid for the iiSU screenshot gallery. */
static void ii_grid_fit_gallery(int inner_x, int inner_y, int inner_w,
                                int inner_h, int gap, float U,
                                int *out_cols, int *out_rows,
                                int *out_tw, int *out_th,
                                int *out_x0, int *out_y0)
{
    if (inner_w < 1) inner_w = 1;
    if (inner_h < 1) inner_h = 1;
    int base_cols = 5;
    if (inner_w < lh_px(760 * U)) base_cols = 4;
    if (inner_w < lh_px(540 * U)) base_cols = 3;
    if (base_cols < 2) base_cols = 2;

    int cols = base_cols;
    int tile_w = (inner_w - gap * (cols - 1)) / cols;
    if (tile_w < 20) tile_w = 20;
    int tile_h = tile_w * 9 / 16;
    if (tile_h < 20) tile_h = 20;
    int rows = (inner_h + gap) / (tile_h + gap);
    if (rows < 1) rows = 1;
    if (rows > 3) rows = 3;
    for (int tries = 0; tries < 4 && rows < 2 && cols > 2; tries++) {
        cols--;
        tile_w = (inner_w - gap * (cols - 1)) / cols;
        if (tile_w < 20) tile_w = 20;
        tile_h = tile_w * 9 / 16;
        if (tile_h < 20) tile_h = 20;
        rows = (inner_h + gap) / (tile_h + gap);
        if (rows < 1) rows = 1;
        if (rows > 3) rows = 3;
    }

    int tile_h3 = (inner_h - gap * 2) / 3;
    if (rows == 3 && tile_h3 > 20 &&
        (long)tile_h3 * 100 > (long)tile_h * 115) {
        float best_score = -1.0f;
        int best_cols = cols, best_tw = tile_w, best_th = tile_h;
        for (int c = 2; c <= base_cols; c++) {
            int tw = (inner_w - gap * (c - 1)) / c;
            if (tw < 20) continue;
            int th = tw * 9 / 16;
            if (th < 20) th = 20;
            if (th > tile_h3) {
                th = tile_h3;
                tw = th * 16 / 9;
            }
            if (tw < 20) continue;
            int gw = c * tw + (c - 1) * gap;
            int gh = 3 * th + 2 * gap;
            if (gw > inner_w || gh > inner_h) continue;
            float fw = (float)gw / (float)inner_w;
            float fh = (float)gh / (float)inner_h;
            float fill = fw < fh ? fw : fh;
            float score = fill * 100000.0f +
                          (float)c * (float)tw * (float)th;
            if (score > best_score) {
                best_score = score;
                best_cols = c;
                best_tw = tw;
                best_th = th;
            }
        }
        cols = best_cols;
        tile_w = best_tw;
        tile_h = best_th;
        rows = 3;
    }

    int gw = cols * tile_w + (cols - 1) * gap;
    int gh = rows * tile_h + (rows - 1) * gap;
    int gx0 = inner_x + (inner_w - gw) / 2;
    int gy0 = inner_y + (inner_h - gh) / 2;
    if (gx0 < inner_x) gx0 = inner_x;
    if (gy0 < inner_y) gy0 = inner_y;
    if (out_cols) *out_cols = cols;
    if (out_rows) *out_rows = rows;
    if (out_tw) *out_tw = tile_w;
    if (out_th) *out_th = tile_h;
    if (out_x0) *out_x0 = gx0;
    if (out_y0) *out_y0 = gy0;
}

static void ii_build_home(App *app, lv_obj_t *root_unused)
{
    (void)root_unused;
    if (!app) return;
    bool animate_layout = H_animate_next && !app->config.reduce_motion;
    H_animate_next = false;
    lv_obj_t *root;
    int W, H;
    lh_home_prepare(app, &root, &W, &H);
    float U = lh_layout_scale(app, H);
    H_U = U;
    IiSkin k;
    ii_skin(&k, app);

    memset(I.dock_objs, 0, sizeof(I.dock_objs));
    memset(H_tiles, 0, sizeof(H_tiles));
    memset(H_rings, 0, sizeof(H_rings));
    memset(H_slot_cx, 0, sizeof(H_slot_cx));
    memset(H_slot_cy, 0, sizeof(H_slot_cy));
    H_xmenu_layer = NULL;
    H_xmenu_rows[0] = H_xmenu_rows[1] = NULL;
    H_xmenu_labels[0] = H_xmenu_labels[1] = NULL;
    H_xmenu_open = false;
    H_screen_w = W;
    H_screen_h = H;
    H_cursor_obj = NULL;
    ii_collect_invalidate();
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
    I.title_pill = NULL;
    I.title_label = NULL;
    I.grid_clip = NULL;
    I.grid_layer = NULL;
    I.title_is_dock = false;
    I.title_w = I.title_h = I.title_pad = 0;
    I.clock = I.date_label = I.batt_label = I.batt_icon = I.batt_fill = NULL;
    I.wifi_icon = I.wifi_slash = I.bt_icon = I.bt_slash = NULL;
    I.last_wifi_state = I.last_bt_state = -999;
    I.batt_fill_maxw = 0;
    I.last_clock[0] = '\0';
    I.last_date[0] = '\0';
    I.last_batt = -999;
    I.last_charging = -1;
    I.dots_layer = NULL;
    I.page_index = I.page_total = 0;
    {
        bool keep_dock = (ii_dock_focus_screen == SCREEN_HOME);
        if (keep_dock) ii_dock_focus_screen = -1;
        I.zone = keep_dock ? II_ZONE_DOCK : II_ZONE_GRID;
    }
    I.dock_index = II_DOCK_HOME;
    I.mode = II_MODE_ALL;
    I.platform_id[0] = '\0';

    if (!H_initialized) {
        bool need_initial_scan = app->library.game_count == 0 &&
                                 app->config.root_count > 0 && !H_scan_requested;
        if (need_initial_scan && !app->scan_running) {
            /* Ensure the game library scan has produced its games before we
             * either fill Home for the first time or restore a saved layout
             * that may reference games. */
            H_scan_requested = true;
            app_start_background_scan(app);
            memset(H_pick, 0, sizeof(H_pick));
            H_pick_count = 0;
            H_selected = 0;
        } else if (app->config.home_layout_ready &&
                   (!app->scan_running || app->library.game_count > 0)) {
            /* A cached library is already usable while a background refresh
             * runs, so restore the saved Home immediately instead of waiting
             * for the whole scan to finish. */
            ii_home_load_layout(app);
            H_initialized = true;
        } else if (app->scan_running) {
            memset(H_pick, 0, sizeof(H_pick));
            H_pick_count = 0;
            H_selected = 0;
        } else if (app->config.home_layout_ready) {
            ii_home_load_layout(app);
            H_initialized = true;
        } else {
            /* First fill: mixed apps + games, then persisted for later boots. */
            ii_home_pick_random(app);
            H_initialized = true;
            H_layout_dirty = true;
        }
    }
    if (H_initialized) ii_home_sync_apps(app);
    if (H_pick_count <= 0) H_selected = 0;
    else if (H_selected >= H_pick_count) H_selected = H_pick_count - 1;
    ii_draw_backdrop(root, W, H, U, app, NULL, &k);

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
    int c_radio = lh_px(31 * U);
    if (c_radio < 16) c_radio = 16;
    int radio_gap = lh_px(5 * U);
    if (radio_gap < 3) radio_gap = 3;
    int right_pad = lh_px(18 * U);
    int sep_w = ui_text_width("|", 1, FONT_MD, 0) + lh_px(18 * U);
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
                  fdate + lh_px(10 * U) + c_radio + radio_gap + c_radio +
                  lh_px(10 * U) + c_bat + lh_px(6 * U) + fpct;
    if (right_w > W / 3) right_w = W / 3;
    int right_x = avatar_x - gap - right_w;
    int left_x = pad;
    int left_w = lh_px(280 * U);
    if (left_w > W / 4) left_w = W / 4;
    if (left_w < lh_px(150 * U)) left_w = lh_px(150 * U);
    int center_x = left_x + left_w + gap;
    int center_w = right_x - gap - center_x;
    int bw_pill = lh_px(2 * U);
    if (bw_pill < 1) bw_pill = 1;

    /* Top-left: plain Home pill (the All Games pill belongs to 游戏库). */
    lv_obj_t *lp = ii_panel(root, left_x, top_y, left_w, top_h, top_h / 2,
                            k.panel, k.panel_opa, k.border, k.border_opa,
                            bw_pill, lh_px(18 * U), k.light ? 45 : 75);
    lv_obj_remove_flag(lp, LV_OBJ_FLAG_CLICKABLE);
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
    int text_y = top_y + (top_h - lh_md - lh_xs - lh_px(10 * U)) / 2;
    lh_label(root, tr("主页"), FONT_MD, k.text, 255, tx, text_y, tw, lh_md,
             LV_TEXT_ALIGN_LEFT);
    lh_label(root, tr("随机推荐"), FONT_XS, k.muted, 225, tx,
             text_y + lh_md + lh_px(10 * U), tw, lh_xs, LV_TEXT_ALIGN_LEFT);

    /* Centre title pill. */
    if (center_w > lh_px(120 * U)) {
        lv_obj_t *tp = ii_panel(root, center_x, top_y, center_w, top_h,
                                top_h / 2, k.panel, k.panel_opa, k.border,
                                k.border_opa, bw_pill, lh_px(24 * U),
                                k.light ? 55 : 85);
        I.title_pill = tp;
        I.title_w = center_w;
        I.title_h = top_h;
        I.title_pad = lh_px(28 * U);
    }
    /* Right status pill + avatar. */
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
    cx += fdate + lh_px(10 * U);
    int rcy = cy - c_radio / 2;
    I.wifi_icon = lh_icon(root, cx, rcy, c_radio, ICON_WIFI, k.muted, 140);
    I.wifi_slash = lh_icon(root, cx, rcy, c_radio, ICON_SLASH, k.muted, 140);
    if (I.wifi_slash) lv_obj_add_flag(I.wifi_slash, LV_OBJ_FLAG_HIDDEN);
    cx += c_radio + radio_gap;
    I.bt_icon = lh_icon(root, cx, rcy, c_radio, ICON_BLUETOOTH, k.muted, 140);
    I.bt_slash = lh_icon(root, cx, rcy, c_radio, ICON_SLASH, k.muted, 140);
    if (I.bt_slash) lv_obj_add_flag(I.bt_slash, LV_OBJ_FLAG_HIDDEN);
    cx += c_radio + lh_px(10 * U);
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
    lh_avatar_badge(app, root, avatar_x, top_y, avatar_d, k.accent,
                    k.accent2);

    /* Panel + dock geometry (no pagination dots on Home). */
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

    int gp = lh_px(26 * U);
    if (gp < 8) gp = 8;
    int inner_x = panel_x + gp;
    int inner_y = panel_y + gp;
    int inner_w = panel_w - gp * 2;
    int inner_h = panel_h - gp * 2;
    /* Same responsive grid dimensions as the Game Library page (three rows
     * on every aspect ratio, with columns adapted for 16:9 / 3:2 / 4:3). */
    int tgap = lh_px(18 * U);
    if (tgap < 4) tgap = 4;
    int cols = 8, rows = 3, tile_w = 0, grid_x0 = inner_x, gy0 = inner_y;
    ii_grid_fit_square(inner_x, inner_y, inner_w, inner_h, tgap, U,
                       &cols, &rows, &tile_w, &grid_x0, &gy0);
    int gh = rows * tile_w + (rows - 1) * tgap;
    int grid_w = cols * tile_w + (cols - 1) * tgap;
    /* Light guide dividers for every cell of the shared grid. */
    uint32_t div_col = k.light ? 0xFF8FA8CC : 0xFF9FB4D6;
    lv_opa_t div_opa = k.light ? 85 : 70;
    for (int c = 1; c < cols; c++) {
        int x = grid_x0 + c * (tile_w + tgap) - tgap / 2;
        lh_box(root, x, gy0, 1, gh, 0, div_col, div_opa);
    }
    for (int r = 1; r < rows; r++) {
        int y = gy0 + r * (tile_w + tgap) - tgap / 2;
        lh_box(root, grid_x0, y, grid_w, 1, 0, div_col, div_opa);
    }
    int big_rows = rows < 2 ? rows : 2;
    int big_w = 2 * tile_w + tgap;
    int big_h = big_rows * tile_w + (big_rows - 1) * tgap;
    int big_rad = (int)((float)tile_w * 0.16f);
    if (big_rad < 8) big_rad = 8;
    int small_rad = (int)((float)tile_w * 0.14f);
    if (small_rad < 6) small_rad = 6;

    ii_home_ensure_positions(H_pick_count, cols, rows);
    if (H_layout_dirty && H_initialized) {
        ii_home_save_layout(app);
        H_layout_dirty = false;
    }
    if (H_pick_count <= 0) {
        const char *empty_msg =
            (!app->config.home_layout_ready && app->scan_running)
                ? "正在准备游戏库..." : "还没有应用或游戏";
        lh_label(root, tr(empty_msg), FONT_XL, k.muted, 230,
                 panel_x, panel_y, panel_w, panel_h, LV_TEXT_ALIGN_CENTER);
    } else {
        for (int slot = 0; slot < H_pick_count && slot < II_HOME_TILES; slot++) {
            int span = H_pick[slot].span < 1 ? 1 : H_pick[slot].span;
            bool big = (span == 2);
            int tw = big ? big_w : tile_w;
            int th = big ? big_h : tile_w;
            int x = grid_x0 + H_pick[slot].col * (tile_w + tgap);
            int y = gy0 + H_pick[slot].row * (tile_w + tgap);
            lv_obj_t *tile = ii_home_make_tile(app, root, slot, x, y,
                                               tw, th,
                                               big ? big_rad : small_rad, &k,
                                               U, big);
            H_tiles[slot] = tile;
            if (animate_layout && tile && H_drawn_valid[slot] &&
                (H_drawn_x[slot] != x || H_drawn_y[slot] != y ||
                 H_drawn_w[slot] != tw || H_drawn_h[slot] != th)) {
                int oldx = H_drawn_x[slot];
                int oldy = H_drawn_y[slot];
                int dur = (slot == H_selected) ? 220 : 380;
                ii_home_animate_pos(tile, oldx, oldy, x, y, dur);
                lv_obj_t *ring = H_rings[slot];
                if (ring && lv_obj_is_valid(ring)) {
                    int dx = oldx - x, dy = oldy - y;
                    int rx = lv_obj_get_x(ring), ry = lv_obj_get_y(ring);
                    ii_home_animate_pos(ring, rx + dx, ry + dy, rx, ry, dur);
                }
            }
            H_drawn_x[slot] = x;
            H_drawn_y[slot] = y;
            H_drawn_w[slot] = tw;
            H_drawn_h[slot] = th;
            H_drawn_valid[slot] = true;
        }
        for (int slot = H_pick_count; slot < II_HOME_TILES; slot++)
            H_drawn_valid[slot] = false;
    }

    H_cell_x = grid_x0;
    H_cell_y = gy0;
    H_cell_w = tile_w;
    H_cell_gap = tgap;
    H_cell_rad = small_rad;
    if (H_cursor_c < 0 || H_cursor_c >= cols ||
        H_cursor_r < 0 || H_cursor_r >= rows) {
        H_cursor_c = 0;
        H_cursor_r = 0;
        if (H_selected >= 0 && H_selected < H_pick_count) {
            H_cursor_c = H_pick[H_selected].col;
            H_cursor_r = H_pick[H_selected].row;
        }
    }
    if (H_selected < 0) {
        int cs = ii_home_tile_at(H_cursor_c, H_cursor_r);
        if (cs >= 0) H_selected = cs;
    }
    if (H_selected >= 0 && H_selected < H_pick_count) {
        int in = ii_home_tile_at(H_cursor_c, H_cursor_r);
        if (in != H_selected) {
            H_cursor_c = H_pick[H_selected].col;
            H_cursor_r = H_pick[H_selected].row;
        }
    }
    {
        lv_obj_t *cur = lv_obj_create(root);
        lv_obj_remove_style_all(cur);
        lv_obj_set_style_bg_opa(cur, LV_OPA_TRANSP, 0);
        lv_obj_remove_flag(cur, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(cur, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_pos(cur, grid_x0, gy0);
        lv_obj_set_size(cur, tile_w, tile_w);
        lv_obj_set_style_radius(cur, small_rad, 0);
        H_cursor_obj = cur;
        ii_home_cursor_sync_widget();
    }

    /* Corner hint pills. */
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
        if (H_move_active) {
            char a_hint[160], b_hint[160];
            ii_make_hint(app, a_hint, sizeof(a_hint), "{A}", "更新位置");
            ii_make_hint(app, b_hint, sizeof(b_hint), "{B}", "取消移动");
            lh_label(hl, "方向键 移动图标", FONT_SM, k.text, 240, lpad,
                     ly, hint_w - lpad * 2, line_h, LV_TEXT_ALIGN_LEFT);
            lh_label(hl, a_hint, FONT_SM, k.text, 240, lpad,
                     ly + line_h + lh_px(4 * U), hint_w - lpad * 2,
                     line_h, LV_TEXT_ALIGN_LEFT);
            lh_label(hr, b_hint, FONT_SM, k.text, 240, lpad,
                     ly, hint_w - lpad * 2, line_h, LV_TEXT_ALIGN_LEFT);
            lh_label(hr, "正在移动图标", FONT_SM, k.text, 240, lpad,
                     ly + line_h + lh_px(4 * U), hint_w - lpad * 2,
                     line_h, LV_TEXT_ALIGN_LEFT);
        } else {
            const char *toks[2] = {"{Y}", "{X}"};
            const char *zh[2] = {"搜索", "选项"};
            const char *rtoks[2] = {"{A}", "{START}"};
            const char *rzh[2] = {"启动", "菜单"};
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
    }

    /* Colourful icon dock. */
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
        lv_obj_add_event_cb(item, ii_home_dock_clicked, LV_EVENT_CLICKED, app);
        lv_obj_set_user_data(item, (void *)(intptr_t)i);
        I.dock_objs[i] = item;
        uint32_t icon_col = k.light ? II_DOCK_COLORS_LIGHT[i]
                                    : II_DOCK_COLORS[i];
        lh_icon(item, (dock_item - isz) / 2, (dock_item - isz) / 2, isz,
                II_DOCK_ICONS[i], icon_col, 255);
    }

    if (I.zone == II_ZONE_DOCK && I.dock_index >= 0 &&
        I.dock_index < II_DOCK_COUNT && I.dock_objs[I.dock_index] &&
        lv_obj_is_valid(I.dock_objs[I.dock_index])) {
        ui_report_focus_widget(I.dock_objs[I.dock_index]);
    } else if (H_selected >= 0 && H_selected < H_pick_count &&
               H_tiles[H_selected] && lv_obj_is_valid(H_tiles[H_selected])) {
        ui_report_focus_widget(H_tiles[H_selected]);
    } else if (H_cursor_obj && lv_obj_is_valid(H_cursor_obj)) {
        ii_home_cursor_sync_widget();
        ui_report_focus_widget(H_cursor_obj);
    }
    ii_home_update_title(app, I.zone == II_ZONE_DOCK);
    ii_update_status(app);
}


/* ── iiSU App Library: same glass-grid visual language as Game Library ─── */
#define II_APPS_MAX_TILES (II_MAX_COLS * II_MAX_ROWS)
static lv_obj_t *A_tiles[II_APPS_MAX_TILES];
static int A_count;
static int A_fps[II_APPS_MAX_TILES];
static int A_cols;
static int A_rows;
static float A_U = 1.0f;

/* Same layout rule as the Game Library: filter_pos 0 defaults to a 2x2
 * feature tile, everything else defaults to 1x1, and any app's icon size can
 * be overridden by the user (1x1 / 2x2 / 3x3, like Game.icon_size).  The
 * packer mirrors the game grid so large tiles never strand a page. */
typedef struct {
    int total;
    int cols, rows;
    int page, pages;
    int count;
    int fp[II_APPS_MAX_TILES];
    int r[II_APPS_MAX_TILES];
    int c[II_APPS_MAX_TILES];
    int sc[II_APPS_MAX_TILES];
    int sr[II_APPS_MAX_TILES];
    int cell[II_APPS_MAX_TILES];
} IiAppGrid;

static int ii_apps_entry_icon_size(const App *app, int fp)
{
    if (!app || fp < 0 || fp >= app->app_filter_count) return 0;
    int idx = app->app_filter[fp];
    if (idx < 0 || idx >= app->apps.count) return 0;
    return app->apps.apps[idx].icon_size;
}

static void ii_apps_span_for(const App *app, int fp, int cols, int rows,
                             int *out_sc, int *out_sr)
{
    int sc = 1, sr = 1;
    int isz = ii_apps_entry_icon_size(app, fp);
    if (isz >= 1 && isz <= 3) {
        sc = isz;
        sr = isz;
    } else if (fp == 0) {
        sc = 2;
        sr = 2;
    }
    if (sc > cols) sc = cols;
    if (sr > rows) sr = rows;
    if (sc < 1) sc = 1;
    if (sr < 1) sr = 1;
    if (out_sc) *out_sc = sc;
    if (out_sr) *out_sr = sr;
}

static int ii_apps_span_priority(const App *app, int fp, int cols, int rows)
{
    int sc = 1, sr = 1;
    ii_apps_span_for(app, fp, cols, rows, &sc, &sr);
    int area = sc * sr;
    int isz = ii_apps_entry_icon_size(app, fp);
    if (fp == 0 && !(isz >= 1 && isz <= 3)) return 1000 + area;
    return area;
}

static bool ii_apps_pack_try(IiAppGrid *out, App *app, const int *ids,
                             int count, int cols, int rows)
{
    for (int i = 0; i < II_APPS_MAX_TILES; i++) {
        out->cell[i] = -1;
        out->fp[i] = -1;
        out->r[i] = out->c[i] = out->sc[i] = out->sr[i] = 0;
    }
    out->cols = cols;
    out->rows = rows;
    out->total = app ? app->app_filter_count : 0;
    out->count = 0;
    if (count < 0 || count > II_APPS_MAX_TILES) return false;
    int order[II_APPS_MAX_TILES];
    int prio[II_APPS_MAX_TILES];
    for (int local = 0; local < count; local++) {
        order[local] = local;
        prio[local] = ii_apps_span_priority(app, ids[local], cols, rows);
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
        int fp = ids[local];
        int sc = 1, sr = 1;
        ii_apps_span_for(app, fp, cols, rows, &sc, &sr);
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
        out->fp[local] = fp;
        out->r[local] = ar;
        out->c[local] = ac;
        out->sc[local] = sc;
        out->sr[local] = sr;
        for (int rr = 0; rr < sr; rr++)
            for (int cc = 0; cc < sc; cc++)
                out->cell[(ar + rr) * cols + ac + cc] = local;
    }
    out->count = count;
    return true;
}

static int ii_apps_build_page(App *app, IiAppGrid *out, int total,
                              bool *placed, int cols, int rows)
{
    int accepted[II_APPS_MAX_TILES];
    int n = 0;
    int max_slots = cols * rows;
    if (max_slots > II_APPS_MAX_TILES) max_slots = II_APPS_MAX_TILES;
    IiAppGrid work;
    memset(&work, 0, sizeof(work));
    work.cols = cols;
    work.rows = rows;
    work.total = total;
    for (int i = 0; i < II_APPS_MAX_TILES; i++) {
        work.cell[i] = -1;
        work.fp[i] = -1;
    }
    for (int i = 0; i < total; i++) {
        if (placed[i]) continue;
        if (n >= max_slots) break;
        int sc = 1, sr = 1;
        ii_apps_span_for(app, i, cols, rows, &sc, &sr);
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
            work.fp[li] = i;
            work.r[li] = ar;
            work.c[li] = ac;
            work.sc[li] = 1;
            work.sr[li] = 1;
            work.cell[ar * cols + ac] = li;
            work.count = n;
            placed[i] = true;
            continue;
        }

        int work_ids[II_APPS_MAX_TILES];
        for (int j = 0; j < n; j++) work_ids[j] = accepted[j];
        work_ids[n] = i;
        IiAppGrid scratch;
        memset(&scratch, 0, sizeof(scratch));
        if (ii_apps_pack_try(&scratch, app, work_ids, n + 1, cols, rows)) {
            accepted[n++] = i;
            placed[i] = true;
            work = scratch;
            work.cols = cols;
            work.rows = rows;
            work.total = total;
            work.count = n;
            continue;
        }

        int temp[II_APPS_MAX_TILES];
        for (int j = 0; j < n; j++) temp[j] = accepted[j];
        int keep = n;
        int removed[II_APPS_MAX_TILES];
        int removed_n = 0;
        bool fit = false;
        while (keep > 0) {
            int pos = -1;
            for (int j = keep - 1; j >= 0; j--) {
                int gi = temp[j];
                int isc = 1, isr = 1;
                ii_apps_span_for(app, gi, cols, rows, &isc, &isr);
                if (isc == 1 && isr == 1) {
                    pos = j;
                    break;
                }
            }
            if (pos < 0) break;
            removed[removed_n++] = temp[pos];
            for (int j = pos; j < keep - 1; j++) temp[j] = temp[j + 1];
            keep--;
            int test[II_APPS_MAX_TILES];
            for (int j = 0; j < keep; j++) test[j] = temp[j];
            test[keep] = i;
            memset(&scratch, 0, sizeof(scratch));
            if (ii_apps_pack_try(&scratch, app, test, keep + 1, cols, rows)) {
                for (int r = 0; r < removed_n; r++)
                    placed[removed[r]] = false;
                for (int j = 0; j < keep; j++) accepted[j] = temp[j];
                accepted[keep] = i;
                n = keep + 1;
                placed[i] = true;
                work = scratch;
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
    if (work.count != n) {
        memset(out, 0, sizeof(*out));
        out->cols = cols;
        out->rows = rows;
        out->total = total;
        if (!ii_apps_pack_try(out, app, accepted, n, cols, rows)) {
            for (int i = 0; i < n; i++) placed[accepted[i]] = false;
            int first = accepted[0];
            placed[first] = true;
            accepted[0] = first;
            n = 1;
            memset(out, 0, sizeof(*out));
            out->cols = cols;
            out->rows = rows;
            out->total = total;
            ii_apps_pack_try(out, app, accepted, 1, cols, rows);
        }
        out->count = n;
        return n;
    }
    *out = work;
    out->cols = cols;
    out->rows = rows;
    out->total = total;
    out->count = n;
    return n;
}

#define II_APPS_MAX_PAGES 64
static IiAppGrid g_app_pages[II_APPS_MAX_PAGES];
static int g_app_pages_n;
static int g_app_pages_total;
static int g_app_pages_cols;
static int g_app_pages_rows;
static unsigned g_app_pages_hash;
static bool g_app_pages_valid;

static unsigned ii_apps_layout_hash(const App *app, int total)
{
    unsigned h = 2166136261u;
    for (int i = 0; i < total; i++) {
        int idx = (app && i < app->app_filter_count) ? app->app_filter[i] : -1;
        unsigned v = (unsigned)(idx + 2);
        v = v * 31u + (unsigned)ii_apps_entry_icon_size(app, i);
        h = (h ^ v) * 16777619u;
    }
    h = (h ^ (unsigned)total) * 16777619u;
    return h;
}

static bool ii_apps_layout_ensure(const App *app, int total, int cols, int rows)
{
    if (total <= 0 || !app) {
        g_app_pages_valid = true;
        g_app_pages_n = 0;
        g_app_pages_total = total;
        g_app_pages_cols = cols;
        g_app_pages_rows = rows;
        g_app_pages_hash = ii_apps_layout_hash(app, total);
        return false;
    }
    if (total > 64) total = 64;
    unsigned h = ii_apps_layout_hash(app, total);
    if (g_app_pages_valid && g_app_pages_total == total &&
        g_app_pages_cols == cols && g_app_pages_rows == rows &&
        g_app_pages_hash == h)
        return true;
    bool placed[64];
    memset(placed, 0, sizeof(placed));
    int placed_count = 0;
    int page_count = 0;
    while (placed_count < total && page_count < II_APPS_MAX_PAGES) {
        IiAppGrid tmp;
        memset(&tmp, 0, sizeof(tmp));
        int n = ii_apps_build_page((App *)app, &tmp, total, placed,
                                   cols, rows);
        if (n <= 0) break;
        tmp.page = page_count;
        g_app_pages[page_count++] = tmp;
        placed_count += n;
    }
    if (placed_count < total || page_count <= 0) {
        g_app_pages_valid = false;
        g_app_pages_n = 0;
        return false;
    }
    for (int p = 0; p < page_count; p++) g_app_pages[p].pages = page_count;
    g_app_pages_n = page_count;
    g_app_pages_total = total;
    g_app_pages_cols = cols;
    g_app_pages_rows = rows;
    g_app_pages_hash = h;
    g_app_pages_valid = true;
    return true;
}

static int ii_apps_page_for_focus(const App *app, int total, int cols,
                                  int rows, int fp, int *out_pages)
{
    if (total <= 0) {
        if (out_pages) *out_pages = 1;
        return 0;
    }
    if (!ii_apps_layout_ensure(app, total, cols, rows)) {
        if (out_pages) *out_pages = 1;
        return 0;
    }
    if (out_pages) *out_pages = g_app_pages_n;
    for (int p = 0; p < g_app_pages_n; p++) {
        for (int li = 0; li < g_app_pages[p].count; li++) {
            if (g_app_pages[p].fp[li] == fp) return p;
        }
    }
    return 0;
}

static bool ii_apps_page_layout(const App *app, int total, int cols, int rows,
                                int page, IiAppGrid *out, int *out_pages)
{
    if (!out) return false;
    memset(out, 0, sizeof(*out));
    out->cols = cols;
    out->rows = rows;
    out->total = total;
    out->pages = 1;
    if (out_pages) *out_pages = 1;
    if (total <= 0) return false;
    if (!ii_apps_layout_ensure(app, total, cols, rows)) return false;
    if (g_app_pages_n <= 0) return false;
    if (page < 0) page = 0;
    if (page >= g_app_pages_n) page = g_app_pages_n - 1;
    *out = g_app_pages[page];
    out->page = page;
    out->pages = g_app_pages_n;
    if (out_pages) *out_pages = g_app_pages_n;
    return out->count > 0;
}

static int ii_apps_grid_local(const IiAppGrid *g, int fp)
{
    if (!g) return -1;
    for (int i = 0; i < g->count; i++)
        if (g->fp[i] == fp) return i;
    return -1;
}

static int ii_apps_edge_target(const IiAppGrid *g, int cur_local, int dir)
{
    if (!g || cur_local < 0 || cur_local >= g->count || dir == 0)
        return g && cur_local >= 0 && cur_local < g->count ? g->fp[cur_local] : -1;
    int target_page = g->page + dir;
    if (!g_app_pages_valid || target_page < 0 || target_page >= g_app_pages_n)
        return g->fp[cur_local];
    const IiAppGrid *tp = &g_app_pages[target_page];
    if (tp->count <= 0) return g->fp[cur_local];
    int cr0 = g->r[cur_local];
    int cr1 = cr0 + (g->sr[cur_local] > 0 ? g->sr[cur_local] : 1) - 1;
    int best = -1, best_row = 9999, best_edge = 9999, best_c = 9999;
    for (int i = 0; i < tp->count; i++) {
        int r0 = tp->r[i];
        int r1 = r0 + (tp->sr[i] > 0 ? tp->sr[i] : 1) - 1;
        int rdiff;
        if (cr0 >= r0 && cr0 <= r1) rdiff = 0;
        else if (r1 < cr0) rdiff = cr0 - r1;
        else rdiff = r0 - cr0;
        int c0 = tp->c[i];
        int c1 = c0 + (tp->sc[i] > 0 ? tp->sc[i] : 1) - 1;
        int edge = dir > 0 ? c0 : -c1;
        if (best < 0 || rdiff < best_row ||
            (rdiff == best_row && edge < best_edge) ||
            (rdiff == best_row && edge == best_edge && c0 < best_c)) {
            best = i;
            best_row = rdiff;
            best_edge = edge;
            best_c = c0;
        }
    }
    return best >= 0 ? tp->fp[best] : g->fp[cur_local];
}

static bool ii_apps_grid_move(const IiAppGrid *g, int cur_focus,
                              InputAction action, int *out_next,
                              bool *to_dock)
{
    if (to_dock) *to_dock = false;
    if (!g || !out_next || g->count <= 0) return false;
    int cur = ii_apps_grid_local(g, cur_focus);
    if (cur < 0) return false;
    int cr0 = g->r[cur], cc0 = g->c[cur];
    int cr1 = cr0 + (g->sr[cur] > 0 ? g->sr[cur] : 1) - 1;
    int cc1 = cc0 + (g->sc[cur] > 0 ? g->sc[cur] : 1) - 1;

    if (action == IN_LEFT || action == IN_RIGHT) {
        bool left = action == IN_LEFT;
        int best = -1, b1 = 9999, b2 = 9999;
        for (int i = 0; i < g->count; i++) {
            if (i == cur) continue;
            int r0 = g->r[i], c0 = g->c[i];
            int r1 = r0 + g->sr[i] - 1;
            int c1 = c0 + g->sc[i] - 1;
            if (r1 < cr0 || r0 > cr1) continue;
            if (left) {
                if (c1 >= cc0) continue;
                int d = cc0 - c1;
                int dy = ii_iabs((r0 + r1) - (cr0 + cr1));
                if (d < b1 || (d == b1 && dy < b2)) {
                    b1 = d;
                    b2 = dy;
                    best = i;
                }
            } else {
                if (c0 <= cc1) continue;
                int d = c0 - cc1;
                int dy = ii_iabs((r0 + r1) - (cr0 + cr1));
                if (d < b1 || (d == b1 && dy < b2)) {
                    b1 = d;
                    b2 = dy;
                    best = i;
                }
            }
        }
        if (best >= 0) {
            *out_next = g->fp[best];
            return true;
        }
        int tgt = ii_apps_edge_target(g, cur, left ? -1 : 1);
        if (tgt >= 0) *out_next = tgt;
        return tgt >= 0;
    }

    if (action == IN_UP || action == IN_DOWN) {
        bool up = action == IN_UP;
        int ccenter = cc0 + cc1;
        int best = -1, b1 = up ? -1 : 9999, b2 = 9999;
        for (int i = 0; i < g->count; i++) {
            if (i == cur) continue;
            int r0 = g->r[i], c0 = g->c[i];
            int r1 = r0 + g->sr[i] - 1;
            int c1 = c0 + g->sc[i] - 1;
            if (up) {
                if (r1 >= cr0) continue;
            } else {
                if (r0 <= cr1) continue;
            }
            if (c1 < cc0 || c0 > cc1) continue;
            int dx = ii_iabs((c0 + c1) - ccenter);
            int row_key = up ? r1 : r0;
            bool better = up ? (row_key > b1 || (row_key == b1 && dx < b2))
                             : (row_key < b1 || (row_key == b1 && dx < b2));
            if (better) {
                b1 = row_key;
                b2 = dx;
                best = i;
            }
        }
        if (best < 0) {
            for (int i = 0; i < g->count; i++) {
                if (i == cur) continue;
                int r0 = g->r[i], c0 = g->c[i];
                int r1 = r0 + g->sr[i] - 1;
                int c1 = c0 + g->sc[i] - 1;
                if (up) {
                    if (r1 >= cr0) continue;
                } else {
                    if (r0 <= cr1) continue;
                }
                int dx = ii_iabs((c0 + c1) - ccenter);
                int row_key = up ? r1 : r0;
                bool better = up ? (row_key > b1 || (row_key == b1 && dx < b2))
                                 : (row_key < b1 || (row_key == b1 && dx < b2));
                if (better) {
                    b1 = row_key;
                    b2 = dx;
                    best = i;
                }
            }
        }
        if (best >= 0) {
            *out_next = g->fp[best];
            return true;
        }
        if (!up && cr1 >= g->rows - 1 && to_dock) *to_dock = true;
        return false;
    }
    return false;
}

static void ii_apps_update_title(App *app);
static void ii_apps_apply_focus(App *app, int filter_pos);

static int ii_apps_cur_filter_pos(App *app)
{
    if (!app || app->app_filter_count <= 0) return -1;
    int f = app->app_focus;
    if (f < 0) f = 0;
    if (f >= app->app_filter_count) f = app->app_filter_count - 1;
    return f;
}

static void ii_apps_cycle_category(App *app, int dir)
{
    int n = apps_category_count();
    if (n <= 1) return;
    int cur = apps_category_index(app->app_cat);
    int next = (cur + dir + n) % n;
    app->app_page = 0;
    app_set_app_category(app, apps_category_id(next));
    audio_play(SND_NAV);
}

static void ii_apps_platform_clicked(lv_event_t *e)
{
    App *app = (App *)lv_event_get_user_data(e);
    if (app) ii_apps_cycle_category(app, 1);
}

static void ii_apps_update_title(App *app)
{
    if (!app || !I.title_pill || !lv_obj_is_valid(I.title_pill)) return;
    IiSkin k;
    ii_skin(&k, app);
    int w = I.title_w - I.title_pad * 2;
    int h = I.title_h;
    if (w < 1) w = 1;
    int lh = FONT_XL ? FONT_XL->line_height : h;
    if (lh < 1) lh = h;
    int ty = (h - lh) / 2;
    if (ty < 0) ty = 0;
    const char *txt = tr("应用库");
    int fp = ii_apps_cur_filter_pos(app);
    if (fp >= 0 && fp < app->app_filter_count) {
        int idx = app->app_filter[fp];
        if (idx >= 0 && idx < app->apps.count && app->apps.apps[idx].name[0])
            txt = app->apps.apps[idx].name;
    }
    int tw = ui_text_width(txt, (int)strlen(txt), FONT_XL, 0);
    if (tw > w) tw = w;
    if (tw < 1) tw = 1;
    int tx = I.title_pad + (w - tw) / 2;
    if (I.title_label && lv_obj_is_valid(I.title_label) &&
        lv_obj_get_parent(I.title_label) == I.title_pill) {
        const char *cur = lv_label_get_text(I.title_label);
        if (!cur || strcmp(cur, txt) != 0)
            lv_label_set_text(I.title_label, txt);
        lv_obj_set_style_text_color(I.title_label, lv_color_hex(k.text), 0);
        lv_obj_set_style_text_opa(I.title_label, 255, 0);
        lv_obj_set_pos(I.title_label, tx, ty);
        lv_obj_set_size(I.title_label, tw, lh);
    } else {
        lv_obj_clean(I.title_pill);
        I.title_label = ii_title_label_create(I.title_pill, txt, k.text, 255,
                                              tx, ty, tw, lh);
    }
    I.title_is_dock = false;
}

static void ii_apps_apply_focus(App *app, int filter_pos)
{
    if (!app) return;
    IiSkin k;
    ii_skin(&k, app);
    int bs = app->config.icon_border;
    if (bs < 0 || bs > 2) bs = 0;
    int focus_li = -1;
    for (int li = 0; li < A_count; li++) {
        int fp = A_fps[li];
        if (fp == filter_pos) focus_li = li;
        lv_obj_t *tile = A_tiles[li];
        if (!tile || !lv_obj_is_valid(tile)) continue;
        ii_apply_tile_focus_style(tile, bs, fp == filter_pos, &k, A_U);
    }
    if (focus_li >= 0 && focus_li < A_count && A_tiles[focus_li] &&
        lv_obj_is_valid(A_tiles[focus_li]))
        ui_report_focus_widget(A_tiles[focus_li]);
    ii_apps_update_title(app);
}

static void ii_apps_tile_clicked(lv_event_t *e)
{
    App *app = (App *)lv_event_get_user_data(e);
    if (!app) return;
    int fp = (int)(intptr_t)lv_obj_get_user_data((lv_obj_t *)lv_event_get_target(e));
    if (fp < 0 || fp >= app->app_filter_count) return;
    int total = app->app_filter_count;
    int cols = A_cols > 0 ? A_cols : 8;
    int rows = A_rows > 0 ? A_rows : 3;
    int new_page = ii_apps_page_for_focus(app, total, cols, rows, fp, NULL);
    app->app_focus = fp;
    app->app_page = new_page;
    int idx = app->app_filter[fp];
    if (idx >= 0 && idx < app->apps.count) {
        audio_play(SND_ENTER);
        app_launch_app_entry(app, idx);
    }
}

static void ii_apps_dock_clicked(lv_event_t *e)
{
    App *app = (App *)lv_event_get_user_data(e);
    if (!app) return;
    int idx = (int)(intptr_t)lv_obj_get_user_data((lv_obj_t *)lv_event_get_target(e));
    I.zone = II_ZONE_DOCK;
    ii_activate_dock(app, idx);
}

static lv_obj_t *ii_apps_make_tile(App *app, lv_obj_t *parent,
                                   int filter_pos, int x, int y, int w, int h,
                                   int radius, const IiSkin *k, float U,
                                   bool selected, bool big)
{
    if (filter_pos < 0 || filter_pos >= app->app_filter_count) return NULL;
    int idx = app->app_filter[filter_pos];
    if (idx < 0 || idx >= app->apps.count) return NULL;
    const AppEntry *ae = &app->apps.apps[idx];
    int border_style = app->config.icon_border;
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
    lv_obj_t *tile = lh_box(parent, x, y, w, h, radius, k->tile_bg,
                            LV_OPA_COVER);
    lv_obj_set_style_clip_corner(tile, true, 0);
    lv_obj_set_style_border_width(tile, 1, 0);
    lv_obj_set_style_border_color(tile, lv_color_hex(k->border), 0);
    lv_obj_set_style_border_opa(tile, k->border_opa, 0);
    int minwh = w < h ? w : h;
    if (ae->icon[0] && file_exists(ae->icon)) {
        /* Fill the whole tile cell like a game cover; the round-corner clip
         * on the tile keeps the artwork inside the grid shape. */
        char *src = ui_img_src(ae->icon);
        if (src) {
            lv_obj_t *img = lv_image_create(tile);
            lv_obj_remove_style_all(img);
            lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE |
                                    LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_pos(img, 0, 0);
            lv_obj_set_size(img, w, h);
            lv_image_set_src(img, src);
            lv_image_set_inner_align(img, LV_IMAGE_ALIGN_COVER);
            free(src);
        }
    } else {
        int isz = (int)((float)minwh * 0.68f);
        if (isz < 18) isz = 18;
        int ix = (w - isz) / 2;
        int iy = (h - isz) / 2 - lh_px((big ? 12 : 8) * U);
        lv_obj_t *d = lh_box(tile, ix, iy, isz, isz, isz / 2, k->accent,
                             LV_OPA_COVER);
        lv_obj_set_style_bg_grad_color(d, lv_color_hex(k->accent2), 0);
        lv_obj_set_style_bg_grad_dir(d, LV_GRAD_DIR_VER, 0);
        lv_obj_remove_flag(d, LV_OBJ_FLAG_CLICKABLE);
        char init[8];
        const char *nm = ae->name[0] ? ae->name : ae->id;
        lh_label(d, ii_home_first_glyph(nm, init, sizeof(init)), FONT_XL,
                 0xFFFFFFFF, 255, 0, 0, isz, isz, LV_TEXT_ALIGN_CENTER);
    }
    int pad_txt = lh_px((big ? 20 : 8) * U);
    if (pad_txt < 4) pad_txt = 4;
    const lv_font_t *lab_font = big ? FONT_LG : FONT_XS;
    int font_h = lv_font_get_line_height(lab_font);
    int lab_h = font_h + lh_px((big ? 24 : 12) * U);
    lv_opa_t scrim_opa = k->light ? 135 : 150;
    lv_obj_t *scrim = lh_box(tile, 0, h - lab_h, w, lab_h, 0, 0x000000,
                             scrim_opa);
    lv_obj_remove_flag(scrim, LV_OBJ_FLAG_CLICKABLE);
    const char *nm = ae->name[0] ? ae->name : ae->id;
    lv_obj_t *name = lh_label(tile, nm, lab_font, 0xFFFFFFFF, 235, pad_txt,
                              h - lab_h, w - pad_txt * 2, lab_h,
                              LV_TEXT_ALIGN_CENTER);
    lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
    ii_apply_tile_focus_style(tile, border_style, selected, k, U);
    lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(tile, ii_apps_tile_clicked, LV_EVENT_CLICKED, app);
    lv_obj_set_user_data(tile, (void *)(intptr_t)filter_pos);
    return tile;
}

static void ii_build_apps(App *app)
{
    if (!app) return;
    lv_obj_t *root;
    int W, H;
    lh_home_prepare(app, &root, &W, &H);
    float U = lh_layout_scale(app, H);
    A_U = U;
    IiSkin k;
    ii_skin(&k, app);

    app_filter_apps(app);
    int total_apps = app->app_filter_count;
    if (total_apps <= 0) app->app_focus = 0;
    else {
        if (app->app_focus < 0) app->app_focus = 0;
        if (app->app_focus >= total_apps) app->app_focus = total_apps - 1;
    }

    memset(I.dock_objs, 0, sizeof(I.dock_objs));
    memset(A_tiles, 0, sizeof(A_tiles));
    A_count = 0;
    I.title_pill = NULL;
    I.title_label = NULL;
    I.title_w = I.title_h = I.title_pad = 0;
    I.title_is_dock = false;
    I.clock = I.date_label = I.batt_label = I.batt_icon = I.batt_fill = NULL;
    I.wifi_icon = I.wifi_slash = I.bt_icon = I.bt_slash = NULL;
    I.last_wifi_state = I.last_bt_state = -999;
    I.batt_fill_maxw = 0;
    I.last_clock[0] = '\0';
    I.last_date[0] = '\0';
    I.last_batt = -999;
    I.last_charging = -1;
    I.dots_layer = NULL;
    I.screen_w = W;
    {
        bool keep_dock = (ii_dock_focus_screen == SCREEN_APPS);
        if (keep_dock) ii_dock_focus_screen = -1;
        I.zone = keep_dock ? II_ZONE_DOCK : II_ZONE_GRID;
    }
    I.dock_index = II_DOCK_APPS;

    ii_draw_backdrop(root, W, H, U, app, NULL, &k);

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
    int c_radio = lh_px(31 * U);
    if (c_radio < 16) c_radio = 16;
    int radio_gap = lh_px(5 * U);
    if (radio_gap < 3) radio_gap = 3;
    int right_pad = lh_px(18 * U);
    int sep_w = ui_text_width("|", 1, FONT_MD, 0) + lh_px(18 * U);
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
                  fdate + lh_px(10 * U) + c_radio + radio_gap + c_radio +
                  lh_px(10 * U) + c_bat + lh_px(6 * U) + fpct;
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

    /* Top-left: app category pill (click or LB/RB cycles categories). */
    lv_obj_t *lp = ii_panel(root, left_x, top_y, left_w, top_h, top_h / 2,
                            k.panel, k.panel_opa, k.border, k.border_opa,
                            bw_pill, lh_px(18 * U), k.light ? 45 : 75);
    lv_obj_add_flag(lp, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(lp, ii_apps_platform_clicked, LV_EVENT_CLICKED, app);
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
    lh_icon(bc, (bd - bisz) / 2, (bd - bisz) / 2, bisz, ICON_BAG,
            0xFFFFFFFF, 255);
    int tx = bx + bd + lh_px(12 * U);
    int tw = left_x + left_w - tx - lh_px(16 * U);
    if (tw < lh_px(40 * U)) tw = lh_px(40 * U);
    int lh_md = lv_font_get_line_height(FONT_MD);
    int lh_xs = lv_font_get_line_height(FONT_XS);
    int text_y = top_y + (top_h - lh_md - lh_xs - lh_px(10 * U)) / 2;
    int cidx = apps_category_index(app->app_cat);
    const char *cat_label = apps_category_label(cidx);
    if (strcmp(app->app_cat, "all") == 0) cat_label = "全部应用";
    lh_label(root, cat_label, FONT_MD, k.text, 255, tx, text_y, tw, lh_md,
             LV_TEXT_ALIGN_LEFT);
    char cntbuf[96];
    snprintf(cntbuf, sizeof(cntbuf), "%d %s", total_apps, tr("个应用"));
    lh_label(root, cntbuf, FONT_XS, k.muted, 225, tx,
             text_y + lh_md + lh_px(10 * U), tw, lh_xs, LV_TEXT_ALIGN_LEFT);
    ii_badge(root, left_x - lh_px(10 * U), top_y - badge_h / 2,
             lb_w, badge_h, U, lbtok);
    ii_badge(root, left_x + left_w - rb_w + lh_px(10 * U),
             top_y - badge_h / 2, rb_w, badge_h, U, rbtok);

    if (center_w > lh_px(120 * U)) {
        lv_obj_t *tp = ii_panel(root, center_x, top_y, center_w, top_h,
                                top_h / 2, k.panel, k.panel_opa, k.border,
                                k.border_opa, bw_pill, lh_px(24 * U),
                                k.light ? 55 : 85);
        I.title_pill = tp;
        I.title_w = center_w;
        I.title_h = top_h;
        I.title_pad = lh_px(28 * U);
    }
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
    cx += fdate + lh_px(10 * U);
    int rcy = cy - c_radio / 2;
    I.wifi_icon = lh_icon(root, cx, rcy, c_radio, ICON_WIFI, k.muted, 140);
    I.wifi_slash = lh_icon(root, cx, rcy, c_radio, ICON_SLASH, k.muted, 140);
    if (I.wifi_slash) lv_obj_add_flag(I.wifi_slash, LV_OBJ_FLAG_HIDDEN);
    cx += c_radio + radio_gap;
    I.bt_icon = lh_icon(root, cx, rcy, c_radio, ICON_BLUETOOTH, k.muted, 140);
    I.bt_slash = lh_icon(root, cx, rcy, c_radio, ICON_SLASH, k.muted, 140);
    if (I.bt_slash) lv_obj_add_flag(I.bt_slash, LV_OBJ_FLAG_HIDDEN);
    cx += c_radio + lh_px(10 * U);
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
    lh_avatar_badge(app, root, avatar_x, top_y, avatar_d, k.accent,
                    k.accent2);

    /* Panel + dock + pagination geometry (matches Game Library). */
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

    int gp = lh_px(26 * U);
    if (gp < 8) gp = 8;
    int inner_x = panel_x + gp;
    int inner_y = panel_y + gp;
    int inner_w = panel_w - gp * 2;
    int inner_h = panel_h - gp * 2;
    int tgap = lh_px(18 * U);
    if (tgap < 4) tgap = 4;
    int cols = 8, rows = 3, tile_w = 0, grid_x0 = inner_x, gy0 = inner_y;
    ii_grid_fit_square(inner_x, inner_y, inner_w, inner_h, tgap, U,
                       &cols, &rows, &tile_w, &grid_x0, &gy0);
    A_cols = cols;
    A_rows = rows;
    int radius_cap = (int)((float)tile_w * 0.30f);
    int base_radius = (int)((float)tile_w * 0.14f);
    if (base_radius < 6) base_radius = 6;
    if (radius_cap < base_radius) radius_cap = base_radius;

    int pages = 1;
    int page = ii_apps_page_for_focus(app, total_apps, cols, rows,
                                      app->app_focus, &pages);
    IiAppGrid ag;
    ii_apps_page_layout(app, total_apps, cols, rows, page, &ag, &pages);
    page = ag.page;
    app->app_page = page;
    A_count = ag.count;
    for (int li = 0; li < A_count && li < II_APPS_MAX_TILES; li++)
        A_fps[li] = ag.fp[li];

    if (total_apps <= 0) {
        lh_label(root, tr("还没有应用"), FONT_XL, k.muted, 230,
                 panel_x, panel_y, panel_w, panel_h, LV_TEXT_ALIGN_CENTER);
    } else {
        for (int li = 0; li < A_count; li++) {
            int fp = ag.fp[li];
            int x = grid_x0 + ag.c[li] * (tile_w + tgap);
            int y = gy0 + ag.r[li] * (tile_w + tgap);
            int w = ag.sc[li] * tile_w + (ag.sc[li] - 1) * tgap;
            int h = ag.sr[li] * tile_w + (ag.sr[li] - 1) * tgap;
            int minwh = w < h ? w : h;
            int radius = (int)((float)minwh * 0.14f);
            if (radius < 6) radius = 6;
            if (radius > radius_cap) radius = radius_cap;
            bool big = ag.sc[li] > 1 || ag.sr[li] > 1;
            A_tiles[li] = ii_apps_make_tile(app, root, fp, x, y, w, h,
                                            radius, &k, U,
                                            fp == app->app_focus, big);
        }
    }

    /* Page indicator dots. */
    I.page_dots_y = dots_y;
    I.page_dots_h = dots_h;
    I.tile_U = U;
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
        ii_draw_dots(app, &k, page, pages);
    }

    /* Hints. */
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
        const char *zh[2] = {"新增", "编辑"};
        const char *rtoks[2] = {"{A}", "{START}"};
        const char *rzh[2] = {"打开", "菜单"};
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
        lv_obj_add_event_cb(item, ii_apps_dock_clicked, LV_EVENT_CLICKED, app);
        lv_obj_set_user_data(item, (void *)(intptr_t)i);
        I.dock_objs[i] = item;
        uint32_t icon_col = k.light ? II_DOCK_COLORS_LIGHT[i]
                                    : II_DOCK_COLORS[i];
        lh_icon(item, (dock_item - isz) / 2, (dock_item - isz) / 2, isz,
                II_DOCK_ICONS[i], icon_col, 255);
    }

    if (I.zone == II_ZONE_DOCK && I.dock_index >= 0 &&
        I.dock_index < II_DOCK_COUNT && I.dock_objs[I.dock_index] &&
        lv_obj_is_valid(I.dock_objs[I.dock_index])) {
        ui_report_focus_widget(I.dock_objs[I.dock_index]);
    } else if (A_count > 0) {
        for (int li = 0; li < A_count; li++) {
            if (A_fps[li] == app->app_focus && A_tiles[li] &&
                lv_obj_is_valid(A_tiles[li])) {
                ui_report_focus_widget(A_tiles[li]);
                break;
            }
        }
    }
    ii_apps_update_title(app);
    ii_update_status(app);
}

/* Shared directional navigation for the iiSU content library grids.
 * Left/right walk within a row and flip pages at the row edge, keeping the
 * focus on the same row number in the destination page (entering at the left
 * edge for the next page, or at the right edge for the previous page), while
 * up/down stay on the current page and drop to the dock from the bottom row.
 * Never page vertically. */
static int ii_paged_grid_step(int f, int start, int count, int cols,
                              int total, int per, InputAction action,
                              bool *to_dock)
{
    if (to_dock) *to_dock = false;
    if (f < start || f >= start + count || cols < 1 || per < 1) return f;
    int local = f - start;
    int row = local / cols;
    int col = local % cols;
    int rows = (count + cols - 1) / cols;
    int next = f;
    if (action == IN_LEFT) {
        if (col > 0) next = f - 1;
        else {
            int ts = start - per;
            if (ts >= 0) {
                int tc = total - ts;
                if (tc > per) tc = per;
                int trows = (tc + cols - 1) / cols;
                int tr = row < trows ? row : trows - 1;
                int rlocal = tr * cols;
                int rlen = tc - rlocal;
                if (rlen > cols) rlen = cols;
                if (rlen > 0) next = ts + rlocal + rlen - 1;
            }
        }
    } else if (action == IN_RIGHT) {
        if (col < cols - 1 && local + 1 < count) next = f + 1;
        else {
            int ts = start + per;
            if (ts < total) {
                int tc = total - ts;
                if (tc > per) tc = per;
                int trows = (tc + cols - 1) / cols;
                int tr = row < trows ? row : trows - 1;
                int rlocal = tr * cols;
                int rlen = tc - rlocal;
                if (rlen > cols) rlen = cols;
                if (rlen > 0) next = ts + rlocal;
            }
        }
    } else if (action == IN_UP) {
        if (row > 0) next = f - cols;
    } else if (action == IN_DOWN) {
        if (row + 1 < rows) {
            int nl = local + cols;
            if (nl >= count) nl = count - 1;
            next = start + nl;
        } else if (to_dock) {
            *to_dock = true;
        }
    }
    return next;
}

static bool ii_apps_input(App *app, InputAction action)
{
    if (!app || action == IN_NONE) return false;
    app_filter_apps(app);
    if (I.zone == II_ZONE_DOCK) {
        if (action == IN_LEFT || action == IN_RIGHT) {
            int dir = action == IN_LEFT ? -1 : 1;
            I.dock_index = (I.dock_index + dir + II_DOCK_COUNT) % II_DOCK_COUNT;
            audio_play(SND_NAV);
            if (I.dock_objs[I.dock_index] &&
                lv_obj_is_valid(I.dock_objs[I.dock_index]))
                ui_report_focus_widget(I.dock_objs[I.dock_index]);
            return true;
        }
        if (action == IN_UP) {
            I.zone = II_ZONE_GRID;
            audio_play(SND_NAV);
            ii_apps_apply_focus(app, ii_apps_cur_filter_pos(app));
            return true;
        }
        if (action == IN_CONFIRM || action == IN_A) {
            int idx = I.dock_index;
            ii_activate_dock(app, idx);
            return true;
        }
        if (action == IN_CANCEL || action == IN_B || action == IN_PAD_BACK) {
            I.zone = II_ZONE_GRID;
            audio_play(SND_BACK);
            ii_apps_apply_focus(app, ii_apps_cur_filter_pos(app));
            return true;
        }
        if (action == IN_Y || action == IN_START) {
            app_open_tool_menu(app);
            return true;
        }
        return true;
    }
    int count = app->app_filter_count;
    int f = ii_apps_cur_filter_pos(app);
    if (action == IN_LEFT || action == IN_RIGHT || action == IN_UP ||
        action == IN_DOWN) {
        if (count <= 0) {
            if (action == IN_DOWN) {
                I.zone = II_ZONE_DOCK;
                audio_play(SND_NAV);
                if (I.dock_objs[I.dock_index] &&
                    lv_obj_is_valid(I.dock_objs[I.dock_index]))
                    ui_report_focus_widget(I.dock_objs[I.dock_index]);
            }
            return true;
        }
        int cols = A_cols > 0 ? A_cols : 8;
        int rows = A_rows > 0 ? A_rows : 3;
        int pages = 1;
        int old_page = ii_apps_page_for_focus(app, count, cols, rows, f,
                                              &pages);
        IiAppGrid ag;
        ii_apps_page_layout(app, count, cols, rows, old_page, &ag, &pages);
        bool to_dock = false;
        int next = f;
        ii_apps_grid_move(&ag, f, action, &next, &to_dock);
        if (to_dock) {
            I.zone = II_ZONE_DOCK;
            audio_play(SND_NAV);
            if (I.dock_objs[I.dock_index] &&
                lv_obj_is_valid(I.dock_objs[I.dock_index]))
                ui_report_focus_widget(I.dock_objs[I.dock_index]);
            return true;
        }
        if (next != f && next >= 0 && next < count) {
            int new_page = ii_apps_page_for_focus(app, count, cols, rows,
                                                  next, NULL);
            app->app_focus = next;
            app->app_page = new_page;
            audio_play(SND_NAV);
            if (new_page != old_page) app_rebuild(app);
            else ii_apps_apply_focus(app, next);
        }
        return true;
    }
    if (action == IN_CONFIRM || action == IN_A) {
        if (f >= 0 && f < count) {
            int idx = app->app_filter[f];
            if (idx >= 0 && idx < app->apps.count) {
                audio_play(SND_ENTER);
                app_launch_app_entry(app, idx);
            }
        }
        return true;
    }
    if (action == IN_X) {
        if (f >= 0 && f < count) {
            int idx = app->app_filter[f];
            if (idx >= 0 && idx < app->apps.count)
                app_open_app_editor(app, idx);
        }
        return true;
    }
    if (action == IN_Y) {
        int idx = apps_add(&app->apps, "新应用", "true");
        if (idx >= 0) {
            app_set_app_category(app, "all");
            app_filter_apps(app);
            app->app_focus = app->app_filter_count > 0
                                 ? app->app_filter_count - 1 : 0;
            app_open_app_editor(app, idx);
        }
        return true;
    }
    if (action == IN_SELECT) {
        app->modal = MODAL_HELP;
        ui_build_modal(app);
        return true;
    }
    if (action == IN_START) {
        app_open_tool_menu(app);
        return true;
    }
    if (action == IN_LB || action == IN_RB) {
        ii_apps_cycle_category(app, action == IN_LB ? -1 : 1);
        return true;
    }
    if (action == IN_CANCEL || action == IN_B || action == IN_PAD_BACK) {
        audio_play(SND_BACK);
        app_goto_screen(app, SCREEN_HOME);
        return true;
    }
    return true;
}

/* ── iiSU Screenshots: same glass-grid visual language as Game/App Library ── */
#define II_GAL_MAX_TILES (II_MAX_COLS * II_MAX_ROWS)
static lv_obj_t *G_tiles[II_GAL_MAX_TILES];
static int G_count;
static int G_start;
static int G_per;
static int G_cols;
static int G_rows;
static float G_U = 1.0f;

static void ii_gallery_update_title(App *app);
static void ii_gallery_apply_focus(App *app, int focus);

static void ii_gallery_update_title(App *app)
{
    if (!app || !I.title_pill || !lv_obj_is_valid(I.title_pill)) return;
    IiSkin k;
    ii_skin(&k, app);
    int w = I.title_w - I.title_pad * 2;
    int h = I.title_h;
    if (w < 1) w = 1;
    int lh = FONT_XL ? FONT_XL->line_height : h;
    if (lh < 1) lh = h;
    int ty = (h - lh) / 2;
    if (ty < 0) ty = 0;
    char shown[128] = "";
    int total = gallery_shot_total();
    int f = gallery_focus_index();
    if (total > 0 && f >= 0 && f < total) {
        const char *nm = gallery_shot_name_at(f);
        if (nm && nm[0]) snprintf(shown, sizeof(shown), "%s", nm);
        char *dot = strrchr(shown, '.');
        if (dot && dot != shown) *dot = '\0';
    }
    const char *txt = shown[0] ? shown : tr("截图");
    int tw = ui_text_width(txt, (int)strlen(txt), FONT_XL, 0);
    if (tw > w) tw = w;
    if (tw < 1) tw = 1;
    int tx = I.title_pad + (w - tw) / 2;
    if (I.title_label && lv_obj_is_valid(I.title_label) &&
        lv_obj_get_parent(I.title_label) == I.title_pill) {
        const char *cur = lv_label_get_text(I.title_label);
        if (!cur || strcmp(cur, txt) != 0)
            lv_label_set_text(I.title_label, txt);
        lv_obj_set_style_text_color(I.title_label, lv_color_hex(k.text), 0);
        lv_obj_set_style_text_opa(I.title_label, 255, 0);
        lv_obj_set_pos(I.title_label, tx, ty);
        lv_obj_set_size(I.title_label, tw, lh);
    } else {
        lv_obj_clean(I.title_pill);
        I.title_label = ii_title_label_create(I.title_pill, txt, k.text, 255,
                                              tx, ty, tw, lh);
    }
    I.title_is_dock = false;
}

static void ii_gallery_apply_focus(App *app, int focus)
{
    if (!app) return;
    gallery_set_focus_index(focus);
    IiSkin k;
    ii_skin(&k, app);
    int bs = app->config.icon_border;
    if (bs < 0 || bs > 2) bs = 0;
    for (int li = 0; li < G_count; li++) {
        lv_obj_t *tile = G_tiles[li];
        if (!tile || !lv_obj_is_valid(tile)) continue;
        int idx = G_start + li;
        bool sel = gallery_shot_is_selected(idx);
        ii_apply_tile_focus_style(tile, bs, idx == focus, &k, G_U);
        if (sel && idx != focus) {
            int bw = lh_px(3 * G_U);
            if (bw < 2) bw = 2;
            lv_obj_set_style_border_width(tile, bw, 0);
            lv_obj_set_style_border_color(tile, lv_color_hex(k.accent), 0);
            lv_obj_set_style_border_opa(tile, 255, 0);
        }
    }
    int li = focus - G_start;
    if (li >= 0 && li < G_count && G_tiles[li] &&
        lv_obj_is_valid(G_tiles[li]))
        ui_report_focus_widget(G_tiles[li]);
    ii_gallery_update_title(app);
}

static void ii_gallery_tile_clicked(lv_event_t *e)
{
    App *app = (App *)lv_event_get_user_data(e);
    if (!app) return;
    int idx = (int)(intptr_t)lv_obj_get_user_data(
        (lv_obj_t *)lv_event_get_target(e));
    int total = gallery_shot_total();
    if (idx < 0 || idx >= total) return;
    int f = gallery_focus_index();
    if (idx == f) {
        audio_play(SND_ENTER);
        gallery_open_at(app, idx);
        return;
    }
    int per = G_per > 0 ? G_per : 1;
    int old_page = f / per;
    int new_page = idx / per;
    gallery_set_focus_index(idx);
    audio_play(SND_NAV);
    if (new_page != old_page) app_rebuild(app);
    else ii_gallery_apply_focus(app, idx);
}

static lv_obj_t *ii_gallery_make_tile(App *app, lv_obj_t *parent, int idx,
                                      int x, int y, int w, int h, int radius,
                                      const IiSkin *k, float U, bool focused)
{
    int total = gallery_shot_total();
    if (idx < 0 || idx >= total) return NULL;
    bool selected = gallery_shot_is_selected(idx);
    int border_style = app ? app->config.icon_border : 0;
    if (border_style < 0 || border_style > 2) border_style = 0;
    if (border_style == 1) {
        int rp = focused ? lh_px(5 * U) : lh_px(3 * U);
        if (rp < 2) rp = 2;
        lv_obj_t *ring = lh_box(parent, x - rp, y - rp, w + rp * 2,
                                h + rp * 2, radius + rp, k->accent,
                                focused ? 255 : (k->light ? 200 : 150));
        lv_obj_set_style_bg_grad_color(ring, lv_color_hex(k->accent2), 0);
        lv_obj_set_style_bg_grad_dir(ring, LV_GRAD_DIR_HOR, 0);
        lv_obj_remove_flag(ring, LV_OBJ_FLAG_CLICKABLE);
    }
    lv_obj_t *tile = lh_box(parent, x, y, w, h, radius, k->tile_bg,
                            LV_OPA_COVER);
    lv_obj_set_style_clip_corner(tile, true, 0);
    lv_obj_set_style_border_width(tile, 1, 0);
    lv_obj_set_style_border_color(tile, lv_color_hex(k->border), 0);
    lv_obj_set_style_border_opa(tile, k->border_opa, 0);

    gallery_ensure_thumb(idx);
    const char *path = gallery_shot_thumb_at(idx);
    if (!path || !*path || !file_exists(path))
        path = gallery_shot_path_at(idx);
    if (path && *path && file_exists(path)) {
        char *src = ui_img_src(path);
        if (src) {
            lv_obj_t *img = lv_image_create(tile);
            lv_obj_remove_style_all(img);
            lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE |
                                    LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_set_pos(img, 0, 0);
            lv_obj_set_size(img, w, h);
            lv_image_set_src(img, src);
            lv_image_set_inner_align(img, LV_IMAGE_ALIGN_COVER);
            free(src);
        }
    } else {
        int isz = w < h ? w : h;
        int icz = isz * 34 / 100;
        if (icz < 16) icz = 16;
        lh_icon(tile, (w - icz) / 2, (h - icz) / 2, icz, ICON_CAMERA,
                k->text, 150);
    }

    int pad_txt = lh_px(10 * U);
    if (pad_txt < 4) pad_txt = 4;
    int font_h = lv_font_get_line_height(FONT_XS);
    int lab_h = font_h + lh_px(12 * U);
    if (lab_h > h) lab_h = h;
    lv_opa_t scrim_opa = k->light ? 150 : 165;
    lv_obj_t *scrim = lh_box(tile, 0, h - lab_h, w, lab_h, 0, 0x000000,
                             scrim_opa);
    lv_obj_remove_flag(scrim, LV_OBJ_FLAG_CLICKABLE);

    char shown[96];
    const char *nm = gallery_shot_name_at(idx);
    snprintf(shown, sizeof(shown), "%s", nm ? nm : "");
    char *dot = strrchr(shown, '.');
    if (dot && dot != shown) *dot = '\0';
    lv_obj_t *name = lh_label(tile, shown, FONT_XS, 0xFFFFFFFF, 255, pad_txt,
                              h - lab_h, w - pad_txt * 2, lab_h,
                              LV_TEXT_ALIGN_CENTER);
    lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);

    if (selected) {
        int d = w < h ? w : h;
        d = d * 30 / 100;
        if (d < 18) d = 18;
        if (d > 34) d = 34;
        lv_obj_t *badge = lh_box(tile, w - d - 8, 8, d, d, d / 2, k->accent,
                                 LV_OPA_COVER);
        lv_obj_remove_flag(badge, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_t *mark = lv_label_create(badge);
        lv_obj_remove_style_all(mark);
        lv_label_set_text(mark, LV_SYMBOL_OK);
        lv_obj_set_style_text_font(mark, FONT_XS, 0);
        lv_obj_set_style_text_color(mark, lv_color_hex(0xFFFFFF), 0);
        lv_obj_center(mark);
    }

    ii_apply_tile_focus_style(tile, border_style, focused, k, U);
    if (selected && !focused) {
        int bw = lh_px(3 * U);
        if (bw < 2) bw = 2;
        lv_obj_set_style_border_width(tile, bw, 0);
        lv_obj_set_style_border_color(tile, lv_color_hex(k->accent), 0);
        lv_obj_set_style_border_opa(tile, 255, 0);
    }
    lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(tile, ii_gallery_tile_clicked, LV_EVENT_CLICKED, app);
    lv_obj_set_user_data(tile, (void *)(intptr_t)idx);
    return tile;
}

static void ii_build_gallery(App *app)
{
    if (!app) return;
    lv_obj_t *root;
    int W, H;
    lh_home_prepare(app, &root, &W, &H);
    float U = lh_layout_scale(app, H);
    G_U = U;
    IiSkin k;
    ii_skin(&k, app);

    gallery_scan_now();
    int total = gallery_shot_total();
    int focus = gallery_focus_index();
    if (total <= 0) focus = 0;
    else {
        if (focus < 0) focus = 0;
        if (focus >= total) focus = total - 1;
    }
    gallery_set_focus_index(focus);

    memset(I.dock_objs, 0, sizeof(I.dock_objs));
    memset(G_tiles, 0, sizeof(G_tiles));
    G_count = 0;
    G_start = 0;
    G_per = 0;
    G_cols = 0;
    G_rows = 0;
    I.title_pill = NULL;
    I.title_label = NULL;
    I.title_w = I.title_h = I.title_pad = 0;
    I.title_is_dock = false;
    I.clock = I.date_label = I.batt_label = I.batt_icon = I.batt_fill = NULL;
    I.wifi_icon = I.wifi_slash = I.bt_icon = I.bt_slash = NULL;
    I.last_wifi_state = I.last_bt_state = -999;
    I.batt_fill_maxw = 0;
    I.last_clock[0] = '\0';
    I.last_date[0] = '\0';
    I.last_batt = -999;
    I.last_charging = -1;
    I.dots_layer = NULL;
    I.screen_w = W;
    {
        bool keep_dock = (ii_dock_focus_screen == SCREEN_GALLERY);
        if (keep_dock) ii_dock_focus_screen = -1;
        I.zone = keep_dock ? II_ZONE_DOCK : II_ZONE_GRID;
    }
    I.dock_index = II_DOCK_GALLERY;

    ii_draw_backdrop(root, W, H, U, app, NULL, &k);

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
    int c_radio = lh_px(31 * U);
    if (c_radio < 16) c_radio = 16;
    int radio_gap = lh_px(5 * U);
    if (radio_gap < 3) radio_gap = 3;
    int right_pad = lh_px(18 * U);
    int sep_w = ui_text_width("|", 1, FONT_MD, 0) + lh_px(18 * U);
    char r2tok[24];
    ui_button_hint(app, r2tok, sizeof(r2tok), "{R2}");
    int badge_h = lh_px(26 * U);
    if (badge_h < 16) badge_h = 16;
    int r2_w = ui_text_width(r2tok, (int)strlen(r2tok), FONT_XS, 0) +
               lh_px(22 * U);
    if (r2_w < lh_px(34 * U)) r2_w = lh_px(34 * U);
    int right_w = right_pad * 2 + c_clock + lh_px(8 * U) + fclk + sep_w +
                  fdate + lh_px(10 * U) + c_radio + radio_gap + c_radio +
                  lh_px(10 * U) + c_bat + lh_px(6 * U) + fpct;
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

    /* Top-left pill: screenshot count. */
    ii_panel(root, left_x, top_y, left_w, top_h, top_h / 2,
             k.panel, k.panel_opa, k.border, k.border_opa,
             bw_pill, lh_px(18 * U), k.light ? 45 : 75);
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
    lh_icon(bc, (bd - bisz) / 2, (bd - bisz) / 2, bisz, ICON_CAMERA,
            0xFFFFFFFF, 255);
    int tx = bx + bd + lh_px(12 * U);
    int tw = left_x + left_w - tx - lh_px(16 * U);
    if (tw < lh_px(40 * U)) tw = lh_px(40 * U);
    int lh_md = lv_font_get_line_height(FONT_MD);
    int lh_xs = lv_font_get_line_height(FONT_XS);
    int text_y = top_y + (top_h - lh_md - lh_xs - lh_px(10 * U)) / 2;
    lh_label(root, "截图", FONT_MD, k.text, 255, tx, text_y, tw, lh_md,
             LV_TEXT_ALIGN_LEFT);
    char cntbuf[96];
    snprintf(cntbuf, sizeof(cntbuf), "%d %s", total, tr("张截图"));
    lh_label(root, cntbuf, FONT_XS, k.muted, 225, tx,
             text_y + lh_md + lh_px(10 * U), tw, lh_xs, LV_TEXT_ALIGN_LEFT);

    if (center_w > lh_px(120 * U)) {
        lv_obj_t *tp = ii_panel(root, center_x, top_y, center_w, top_h,
                                top_h / 2, k.panel, k.panel_opa, k.border,
                                k.border_opa, bw_pill, lh_px(24 * U),
                                k.light ? 55 : 85);
        I.title_pill = tp;
        I.title_w = center_w;
        I.title_h = top_h;
        I.title_pad = lh_px(28 * U);
    }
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
    cx += fdate + lh_px(10 * U);
    int rcy = cy - c_radio / 2;
    I.wifi_icon = lh_icon(root, cx, rcy, c_radio, ICON_WIFI, k.muted, 140);
    I.wifi_slash = lh_icon(root, cx, rcy, c_radio, ICON_SLASH, k.muted, 140);
    if (I.wifi_slash) lv_obj_add_flag(I.wifi_slash, LV_OBJ_FLAG_HIDDEN);
    cx += c_radio + radio_gap;
    I.bt_icon = lh_icon(root, cx, rcy, c_radio, ICON_BLUETOOTH, k.muted, 140);
    I.bt_slash = lh_icon(root, cx, rcy, c_radio, ICON_SLASH, k.muted, 140);
    if (I.bt_slash) lv_obj_add_flag(I.bt_slash, LV_OBJ_FLAG_HIDDEN);
    cx += c_radio + lh_px(10 * U);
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
    lh_avatar_badge(app, root, avatar_x, top_y, avatar_d, k.accent,
                    k.accent2);

    /* Panel + dock + pagination geometry (matches Game/App Library). */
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

    int gp = lh_px(26 * U);
    if (gp < 8) gp = 8;
    int inner_x = panel_x + gp;
    int inner_y = panel_y + gp;
    int inner_w = panel_w - gp * 2;
    int inner_h = panel_h - gp * 2;
    int tgap = lh_px(18 * U);
    if (tgap < 4) tgap = 4;
    int cols = 5, rows = 3, tile_w = 0, tile_h = 0;
    int grid_x0 = inner_x, gy0 = inner_y;
    ii_grid_fit_gallery(inner_x, inner_y, inner_w, inner_h, tgap, U,
                        &cols, &rows, &tile_w, &tile_h, &grid_x0, &gy0);
    int per = cols * rows;
    if (per < 1) per = 1;
    G_cols = cols;
    G_rows = rows;
    G_per = per;
    int radius = (int)((float)tile_w * 0.12f);
    if (radius < 6) radius = 6;

    int pages = total > 0 ? (total + per - 1) / per : 1;
    int page = focus / per;
    if (page < 0) page = 0;
    if (page >= pages) page = pages - 1;
    G_start = page * per;
    G_count = total - G_start;
    if (G_count > per) G_count = per;
    if (G_count < 0) G_count = 0;

    if (total <= 0) {
        int empty_lh = lv_font_get_line_height(FONT_XL);
        int sub_lh = lv_font_get_line_height(FONT_MD);
        int empty_gap = lh_px(16 * U);
        int empty_y = panel_y + (panel_h - empty_lh - empty_gap - sub_lh) / 2;
        lh_label(root, "还没有截图", FONT_XL, k.muted, 230,
                 panel_x, empty_y, panel_w, empty_lh, LV_TEXT_ALIGN_CENTER);
        lh_label(root, "按手柄截图键拍一张，截取的画面会出现在这里", FONT_MD,
                 k.muted, 190, panel_x + lh_px(40 * U),
                 empty_y + empty_lh + empty_gap,
                 panel_w - lh_px(80 * U), sub_lh, LV_TEXT_ALIGN_CENTER);
    } else {
        for (int li = 0; li < G_count; li++) {
            int idx = G_start + li;
            int r = li / cols, c = li % cols;
            int x = grid_x0 + c * (tile_w + tgap);
            int y = gy0 + r * (tile_h + tgap);
            G_tiles[li] = ii_gallery_make_tile(app, root, idx, x, y,
                                               tile_w, tile_h, radius, &k,
                                               U, idx == focus);
        }
    }

    /* Page indicator dots. */
    I.page_dots_y = dots_y;
    I.page_dots_h = dots_h;
    I.tile_U = U;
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
        ii_draw_dots(app, &k, page, pages);
    }

    /* Hints. */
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
        int sel = gallery_selected_total();
        const char *yzh = sel <= 0 ? "多选"
                          : (sel < total ? "全选" : "取消");
        const char *toks[2] = {"{Y}", "{X}"};
        const char *zh[2] = {yzh, "删除"};
        const char *rtoks[2] = {"{A}", "{START}"};
        const char *rzh[2] = {"预览", "菜单"};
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
        lv_obj_add_event_cb(item, ii_apps_dock_clicked, LV_EVENT_CLICKED, app);
        lv_obj_set_user_data(item, (void *)(intptr_t)i);
        I.dock_objs[i] = item;
        uint32_t icon_col = k.light ? II_DOCK_COLORS_LIGHT[i]
                                    : II_DOCK_COLORS[i];
        lh_icon(item, (dock_item - isz) / 2, (dock_item - isz) / 2, isz,
                II_DOCK_ICONS[i], icon_col, 255);
    }

    if (I.zone == II_ZONE_DOCK && I.dock_index >= 0 &&
        I.dock_index < II_DOCK_COUNT && I.dock_objs[I.dock_index] &&
        lv_obj_is_valid(I.dock_objs[I.dock_index])) {
        ui_report_focus_widget(I.dock_objs[I.dock_index]);
    } else if (G_count > 0) {
        int li = focus - G_start;
        if (li >= 0 && li < G_count && G_tiles[li] &&
            lv_obj_is_valid(G_tiles[li]))
            ui_report_focus_widget(G_tiles[li]);
    }
    ii_gallery_update_title(app);
    ii_update_status(app);
    gallery_build_overlays(app);
}

static bool ii_gallery_input(App *app, InputAction action)
{
    if (!app || action == IN_NONE) return false;
    if (gallery_overlay_input(app, action)) return true;
    int total = gallery_shot_total();
    int f = gallery_focus_index();
    if (total <= 0) f = 0;
    else {
        if (f < 0) f = 0;
        if (f >= total) f = total - 1;
    }
    if (I.zone == II_ZONE_DOCK) {
        if (action == IN_LEFT || action == IN_RIGHT) {
            int dir = action == IN_LEFT ? -1 : 1;
            I.dock_index = (I.dock_index + dir + II_DOCK_COUNT) % II_DOCK_COUNT;
            audio_play(SND_NAV);
            if (I.dock_objs[I.dock_index] &&
                lv_obj_is_valid(I.dock_objs[I.dock_index]))
                ui_report_focus_widget(I.dock_objs[I.dock_index]);
            return true;
        }
        if (action == IN_UP) {
            I.zone = II_ZONE_GRID;
            audio_play(SND_NAV);
            ii_gallery_apply_focus(app, f);
            return true;
        }
        if (action == IN_CONFIRM || action == IN_A) {
            int idx = I.dock_index;
            ii_activate_dock(app, idx);
            return true;
        }
        if (action == IN_CANCEL || action == IN_B || action == IN_PAD_BACK) {
            I.zone = II_ZONE_GRID;
            audio_play(SND_BACK);
            ii_gallery_apply_focus(app, f);
            return true;
        }
        if (action == IN_Y || action == IN_START) {
            app_open_tool_menu(app);
            return true;
        }
        return true;
    }
    if (total <= 0) {
        if (action == IN_DOWN) {
            I.zone = II_ZONE_DOCK;
            audio_play(SND_NAV);
            if (I.dock_objs[I.dock_index] &&
                lv_obj_is_valid(I.dock_objs[I.dock_index]))
                ui_report_focus_widget(I.dock_objs[I.dock_index]);
            return true;
        }
        if (action == IN_START) {
            app_open_tool_menu(app);
            return true;
        }
        if (action == IN_CANCEL || action == IN_B || action == IN_PAD_BACK) {
            audio_play(SND_BACK);
            app_goto_screen(app, SCREEN_HOME);
            return true;
        }
        return true;
    }
    if (action == IN_LEFT || action == IN_RIGHT || action == IN_UP ||
        action == IN_DOWN) {
        int cols = G_cols > 0 ? G_cols : 5;
        int per = G_per > 0 ? G_per : 15;
        int start = (f / per) * per;
        int page_count = total - start;
        if (page_count > per) page_count = per;
        bool to_dock = false;
        int next = ii_paged_grid_step(f, start, page_count, cols, total,
                                      per, action, &to_dock);
        if (to_dock) {
            I.zone = II_ZONE_DOCK;
            audio_play(SND_NAV);
            if (I.dock_objs[I.dock_index] &&
                lv_obj_is_valid(I.dock_objs[I.dock_index]))
                ui_report_focus_widget(I.dock_objs[I.dock_index]);
            return true;
        }
        if (next != f && next >= 0 && next < total) {
            int old_page = f / per;
            int new_page = next / per;
            gallery_set_focus_index(next);
            audio_play(SND_NAV);
            if (new_page != old_page) app_rebuild(app);
            else ii_gallery_apply_focus(app, next);
        }
        return true;
    }
    if (action == IN_CONFIRM || action == IN_A) {
        audio_play(SND_ENTER);
        gallery_open_at(app, f);
        return true;
    }
    if (action == IN_X) {
        gallery_request_delete(app);
        return true;
    }
    if (action == IN_Y) {
        gallery_select_cycle_y(app);
        return true;
    }
    if (action == IN_START) {
        app_open_tool_menu(app);
        return true;
    }
    if (action == IN_LB || action == IN_RB) return true;
    if (action == IN_CANCEL || action == IN_B || action == IN_PAD_BACK) {
        if (gallery_selected_total() > 0) {
            gallery_clear_selection();
            audio_play(SND_BACK);
            app_rebuild(app);
            return true;
        }
        audio_play(SND_BACK);
        app_goto_screen(app, SCREEN_HOME);
        return true;
    }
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
    {
        bool keep_dock = (ii_dock_focus_screen == app->screen &&
                          (app->screen == SCREEN_GAMES ||
                           app->screen == SCREEN_FAVORITES));
        if (keep_dock) ii_dock_focus_screen = -1;
        I.zone = keep_dock ? II_ZONE_DOCK : II_ZONE_GRID;
    }
    if (app->screen == SCREEN_FAVORITES) I.dock_index = II_DOCK_FAVORITES;
    else if (app->screen == SCREEN_GAMES) I.dock_index = II_DOCK_GAMES;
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
    I.wifi_icon = I.wifi_slash = I.bt_icon = I.bt_slash = NULL;
    I.last_wifi_state = I.last_bt_state = -999;
    I.batt_fill_maxw = 0;
    I.last_clock[0] = '\0';
    I.last_date[0] = '\0';
    I.last_batt = -999;
    I.last_charging = -1;
    ii_build_platforms(app);
    I.top_index = ii_top_current(app);

    GameList list;
    ii_collect(app, &list);
    Game *hero = ii_grid_hero(&list);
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
    int c_radio = lh_px(31 * U);
    if (c_radio < 16) c_radio = 16;
    int radio_gap = lh_px(5 * U);
    if (radio_gap < 3) radio_gap = 3;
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
                  fdate + lh_px(10 * U) + c_radio + radio_gap + c_radio +
                  lh_px(10 * U) + c_bat + lh_px(6 * U) + fpct;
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
    if (app->screen != SCREEN_FAVORITES) {
        lv_obj_add_flag(lp, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(lp, ii_platform_clicked, LV_EVENT_CLICKED, app);
    }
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
    lh_icon(bc, (bd - bisz) / 2, (bd - bisz) / 2, bisz,
            app->screen == SCREEN_FAVORITES ? ICON_HEART : ICON_HOME,
            0xFFFFFFFF, 255);
    int tx = bx + bd + lh_px(12 * U);
    int tw = left_x + left_w - tx - lh_px(16 * U);
    if (tw < lh_px(40 * U)) tw = lh_px(40 * U);
    int lh_md = lv_font_get_line_height(FONT_MD);
    int lh_xs = lv_font_get_line_height(FONT_XS);
    int text_y = top_y + (top_h - lh_md - lh_xs - lh_px(10 * U)) / 2;
    lh_label(root, ii_platform_label(app), FONT_MD, k.text, 255, tx, text_y,
             tw, lh_md, LV_TEXT_ALIGN_LEFT);
    char cntbuf[96];
    snprintf(cntbuf, sizeof(cntbuf), "%d %s", total, tr("个游戏"));
    lh_label(root, cntbuf, FONT_XS, k.muted, 225, tx,
             text_y + lh_md + lh_px(10 * U), tw, lh_xs, LV_TEXT_ALIGN_LEFT);
    if (app->screen != SCREEN_FAVORITES) {
        ii_badge(root, left_x - lh_px(10 * U), top_y - badge_h / 2,
                 lb_w, badge_h, U, lbtok);
        ii_badge(root, left_x + left_w - rb_w + lh_px(10 * U),
                 top_y - badge_h / 2, rb_w, badge_h, U, rbtok);
    }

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
    cx += fdate + lh_px(10 * U);
    int rcy = cy - c_radio / 2;
    I.wifi_icon = lh_icon(root, cx, rcy, c_radio, ICON_WIFI, k.muted, 140);
    I.wifi_slash = lh_icon(root, cx, rcy, c_radio, ICON_SLASH, k.muted, 140);
    if (I.wifi_slash) lv_obj_add_flag(I.wifi_slash, LV_OBJ_FLAG_HIDDEN);
    cx += c_radio + radio_gap;
    I.bt_icon = lh_icon(root, cx, rcy, c_radio, ICON_BLUETOOTH, k.muted, 140);
    I.bt_slash = lh_icon(root, cx, rcy, c_radio, ICON_SLASH, k.muted, 140);
    if (I.bt_slash) lv_obj_add_flag(I.bt_slash, LV_OBJ_FLAG_HIDDEN);
    cx += c_radio + lh_px(10 * U);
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
    lh_avatar_badge(app, root, avatar_x, top_y, avatar_d, k.accent,
                    k.accent2);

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
    int tgap = lh_px(18 * U);
    if (tgap < 4) tgap = 4;
    int cols = 8, rows = 3, tile_w = 0, grid_x0 = inner_x, gy0 = inner_y;
    ii_grid_fit_square(inner_x, inner_y, inner_w, inner_h, tgap, U,
                       &cols, &rows, &tile_w, &grid_x0, &gy0);
    I.cols = cols;
    I.rows = rows;

    IiGrid grid;
    ii_grid_init(&grid, &list, hero, I.selected, cols, rows);
    int base_radius = (int)((float)tile_w * 0.14f);
    if (base_radius < 6) base_radius = 6;
    int radius_cap = (int)((float)tile_w * 0.30f);
    if (radius_cap < base_radius) radius_cap = base_radius;
    I.grid_panel_x = panel_x;
    I.grid_panel_y = panel_y;
    I.grid_panel_w = panel_w;
    I.grid_panel_h = panel_h;
    I.grid_inner_x = grid_x0;
    I.grid_inner_y = inner_y;
    I.grid_tile_w = tile_w;
    I.grid_tgap = tgap;
    I.grid_gy0 = gy0;
    I.grid_radius_cap = radius_cap;
    I.grid_prev_item = ii_grid_edge_target(&grid, I.selected, -1);
    I.grid_next_item = ii_grid_edge_target(&grid, I.selected, 1);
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
            lv_anim_set_duration(&a, theme_anim_ms(240));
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
            I.cur_layout.grid.sel = next;
            I.grid_prev_item = ii_grid_edge_target(grid, next, -1);
            I.grid_next_item = ii_grid_edge_target(grid, next, 1);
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
    I.grid_prev_item = ii_grid_edge_target(grid, next, -1);
    I.grid_next_item = ii_grid_edge_target(grid, next, 1);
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
    if (app->screen == SCREEN_HOME) return ii_home_input(app, action);
    if (app->screen == SCREEN_APPS) return ii_apps_input(app, action);
    if (app->screen == SCREEN_GALLERY) return ii_gallery_input(app, action);
    if (I.drag_animating || I.drag_tracking || I.drag_locked) return true;

    if (action == IN_PAGE_PREV || action == IN_PAGE_NEXT) {
        GameList list;
        ii_collect(app, &list);
        Game *hero = ii_grid_hero(&list);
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
        int next = ii_grid_edge_target(&grid, I.selected, dir);
        if (next >= 0 && next < total && next != I.selected) {
            I.zone = II_ZONE_GRID;
            I.grid_prev_item = ii_grid_edge_target(&grid, I.selected, -1);
            I.grid_next_item = ii_grid_edge_target(&grid, I.selected, 1);
            if (dir > 0) I.grid_next_item = next;
            else I.grid_prev_item = next;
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
        if (app->screen == SCREEN_FAVORITES) return true;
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
    Game *hero = ii_grid_hero(&list);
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
        if (action == IN_CANCEL || action == IN_B || action == IN_PAD_BACK) {
            game_list_free(&list);
            if (app->screen == SCREEN_GAMES ||
                app->screen == SCREEN_FAVORITES) {
                audio_play(SND_BACK);
                app_goto_screen(app, SCREEN_HOME);
            }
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
                I.grid_prev_item = ii_grid_edge_target(&grid, I.selected, -1);
                I.grid_next_item = ii_grid_edge_target(&grid, I.selected, 1);
                int edge = dir > 0 ? I.grid_next_item : I.grid_prev_item;
                if (next == edge && ii_gpu_page_flip(app, dir)) {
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
        if (app->screen == SCREEN_GAMES || app->screen == SCREEN_FAVORITES) {
            app_goto_screen(app, SCREEN_HOME);
        }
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
    if (app->screen == SCREEN_HOME) {
        if (H_pick_count <= 0) H_selected = 0;
        else if (H_selected >= H_pick_count) H_selected = H_pick_count - 1;
        return;
    }
    if (app->screen == SCREEN_APPS) {
        app_filter_apps(app);
        if (app->app_focus < 0) app->app_focus = 0;
        if (app->app_filter_count > 0 &&
            app->app_focus >= app->app_filter_count)
            app->app_focus = app->app_filter_count - 1;
        if (app->app_focus < 0) app->app_focus = 0;
        return;
    }
    if (app->screen == SCREEN_GALLERY) {
        int total = gallery_shot_total();
        int f = gallery_focus_index();
        if (total <= 0) f = 0;
        else {
            if (f < 0) f = 0;
            if (f >= total) f = total - 1;
        }
        gallery_set_focus_index(f);
        return;
    }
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
    if (app && (app->screen == SCREEN_APPS ||
                app->screen == SCREEN_GALLERY)) return NULL;
    if (app && app->screen == SCREEN_HOME) {
        if (H_selected < 0 || H_selected >= H_pick_count) return NULL;
        if (H_pick[H_selected].is_app) return NULL;
        return library_find_game(&app->library, H_pick[H_selected].id);
    }
    GameList list;
    ii_collect(app, &list);
    Game *hero = ii_grid_hero(&list);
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
    if (ii_toast_visible(app)) {
        if (I.grid_override) ii_grid_override_disable(app);
        return;
    }
    if (app && (app->screen == SCREEN_GAMES ||
                app->screen == SCREEN_FAVORITES) && I.grid_override) {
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
    if (app && (app->screen == SCREEN_GAMES ||
                app->screen == SCREEN_FAVORITES)) {
        ii_slide_cache_tick(app);
        ii_drag_update(app);
    }
}
static void ii_destroy(App *app)
{
    (void)app;
    H_xmenu_open = false;
    H_xmenu_layer = NULL;
    H_xmenu_rows[0] = H_xmenu_rows[1] = NULL;
    H_xmenu_labels[0] = H_xmenu_labels[1] = NULL;
    H_move_active = false;
    H_move_slot = -1;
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
    I.wifi_icon = I.wifi_slash = I.bt_icon = I.bt_slash = NULL;
    I.last_wifi_state = I.last_bt_state = -999;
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

/* ── Generic profile dispatcher ─────────────────────────────────────────── */
static const char *lh_profile(void)
{
    const char *e = theme_style()->layout_ui.home_engine;
    if (e && (!strcmp(e, "iisu") || !strcmp(e, "switch")))
        return e;
    const char *id = theme_style()->layout;
    if (id && strcmp(id, "switch_home") == 0) return "switch";
    if (id && strcmp(id, "iisu_home") == 0) return "iisu";
    return "iisu";
}

static void lh_build(App *app, lv_obj_t *root)
{
    if (strcmp(lh_profile(), "switch") == 0) sw_build(app, root);
    else if (app && app->screen == SCREEN_HOME) ii_build_home(app, root);
    else if (app && app->screen == SCREEN_APPS) ii_build_apps(app);
    else if (app && app->screen == SCREEN_GALLERY) ii_build_gallery(app);
    else ii_build(app, root);
}
static void lh_update(App *app)
{
    if (strcmp(lh_profile(), "switch") == 0) sw_update(app);
    else ii_update(app);
}
static bool lh_input(App *app, InputAction action)
{
    if (strcmp(lh_profile(), "switch") == 0) {
        if (app && app->screen == SCREEN_APPS) return sw_apps_input(app, action);
        return sw_input(app, action);
    }
    return ii_input(app, action);
}
static void lh_clamp(App *app)
{
    if (strcmp(lh_profile(), "switch") == 0) sw_clamp(app);
    else ii_clamp(app);
}
static Game *lh_focused(App *app)
{
    if (strcmp(lh_profile(), "switch") == 0) {
        if (app && app->screen == SCREEN_APPS) return NULL;
        return sw_focused(app);
    }
    return ii_focused(app);
}
static bool lh_at_top_edge(App *app)
{
    if (strcmp(lh_profile(), "switch") == 0) return sw_at_top_edge(app);
    return ii_at_top_edge(app);
}
static void lh_resume(App *app)
{
    if (strcmp(lh_profile(), "switch") == 0) sw_resume(app);
    else ii_resume(app);
}
static void lh_destroy(App *app)
{
    if (strcmp(lh_profile(), "switch") == 0) sw_destroy(app);
    else ii_destroy(app);
}
static void lh_settings(App *app, lv_obj_t *root)
{
    int style = strcmp(lh_profile(), "iisu") == 0 ? 1 : 0;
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

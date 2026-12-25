// SPDX-License-Identifier: GPL-3.0-or-later
#include "app.h"
#include "i18n.h"
#include "ui_glass_components.h"
#include "ui_glass_backdrop.h"
#include "apps.h"
#include "theme.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct {
    App *app;
    int index;
    bool long_fired;
    bool pressed;
    uint32_t press_ms;
} AppClickCtx;

typedef struct {
    App *app;
    int cat;
} AppCatCtx;

typedef struct {
    App *app;
    int row;
} AppEditRowCtx;

typedef struct {
    App *app;
    int dir;
} AppCatNavCtx;

static void ctx_free(lv_event_t *e)
{
    free(lv_event_get_user_data(e));
}

static void scroll_settled(lv_event_t *e)
{
    /* Redrawing the whole scroller on every SCROLL event made long lists
     * flash: the page was invalidated and re-uploaded continuously while the
     * content had already damaged only the moved rows.  Settle once at the
     * end instead. */
    if (lv_event_get_code(e) != LV_EVENT_SCROLL_END) return;
    /* Presenter glass redraws itself; invalidating the whole scroller here
     * made every step upload the entire list viewport. */
    if (backdrop_presenter_glass_active()) return;
    lv_obj_t *obj = lv_event_get_target(e);
    lv_obj_invalidate(obj);
    backdrop_live_invalidate();
    lv_obj_t *parent = lv_obj_get_parent(obj);
    if (parent) lv_obj_invalidate(parent);
}


static void app_card_clicked(lv_event_t *e)
{
    AppClickCtx *ctx = lv_event_get_user_data(e);
    if (!ctx) return;
    if (ctx->long_fired) {
        ctx->long_fired = false;
        return;
    }
    App *app = ctx->app;
    app->app_on_categories = false;
    for (int i = 0; i < app->app_filter_count; i++) {
        if (app->app_filter[i] == ctx->index) {
            app->app_focus = i;
            app->app_focus_want = i;
            break;
        }
    }
    /* Touch selection shows the same frame as the pad. */
    lv_obj_t *card = lv_event_get_target(e);
    if (card) {
        ui_focus_rainbow_animate(card);
        lv_refr_now(NULL);
    }
    audio_play(SND_ENTER);
    app_launch_external(app);
}

static void app_edit_row_free(lv_event_t *e)
{
    free(lv_event_get_user_data(e));
}

static void app_edit_row_clicked(lv_event_t *e)
{
    AppEditRowCtx *ctx = lv_event_get_user_data(e);
    if (!ctx) return;
    App *app = ctx->app;
    app->app_edit_row = ctx->row;
    ui_update_modal_app(app);
    audio_play(SND_NAV);
    app_input(app, IN_CONFIRM, NULL);
}

static void app_card_pressed(lv_event_t *e)
{
    AppClickCtx *ctx = lv_event_get_user_data(e);
    if (!ctx) return;
    ctx->pressed = true;
    ctx->press_ms = lv_tick_get();
}

static void app_card_released(lv_event_t *e)
{
    AppClickCtx *ctx = lv_event_get_user_data(e);
    if (!ctx || !ctx->pressed) return;
    ctx->pressed = false;
    lv_indev_t *indev = lv_indev_active();
    if (indev && (lv_indev_get_scroll_obj(indev) ||
                  lv_indev_get_scroll_dir(indev) != LV_DIR_NONE ||
                  lv_indev_get_gesture_dir(indev) != LV_DIR_NONE))
        return;
    if (lv_tick_get() - ctx->press_ms < 450) return;

    App *app = ctx->app;
    ctx->long_fired = true;
    app->app_on_categories = false;
    for (int i = 0; i < app->app_filter_count; i++) {
        if (app->app_filter[i] == ctx->index) {
            app->app_focus = i;
            app->app_focus_want = i;
            break;
        }
    }
    audio_play(SND_NAV_STRONG);
    app_open_app_editor(app, ctx->index);
}

static void category_clicked(lv_event_t *e)
{
    AppCatCtx *ctx = lv_event_get_user_data(e);
    if (!ctx) return;
    app_set_app_category(ctx->app, apps_category_id(ctx->cat));
    audio_play(SND_NAV_STRONG);
}

static void add_app_clicked(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    int idx = apps_add(&app->apps, "新应用", "true");
    if (idx < 0) return;
    app_set_app_category(app, "all");
    app->app_focus = app->app_filter_count > 0 ? app->app_filter_count - 1 : 0;
    app->app_focus_want = app->app_focus;
    app_open_app_editor(app, idx);
}

static void show_all_clicked(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    app_set_app_category(app, "all");
}

static const char *app_status_text(App *app, const AppEntry *entry)
{
    static char buf[32];
    if (app_task_state(app, entry->id, buf, sizeof(buf)))
        return buf;
    if (app->launcher.active && app->launcher.external && app->launcher.game_id &&
        strcmp(app->launcher.game_id, entry->id) == 0) {
        if (strcmp(app->runtime.foreground, "taiji") == 0 &&
            strcmp(app->runtime.app_state, "background") == 0)
            return "后台";
        if (app->ui_suspended) {
            if (strcmp(app->runtime.foreground, "taiji") == 0)
                return "暂停";
            return "运行";
        }
        return "前台";
    }
    snprintf(buf, sizeof(buf), "%s", apps_runtime_state_label(&app->runtime, entry));
    return buf;
}

static uint32_t app_status_color(const char *status)
{
    if (strcmp(status, "前台") == 0) return PAL.success;
    if (strcmp(status, "暂停") == 0) return PAL.accent2;
    if (strcmp(status, "运行") == 0 || strcmp(status, "后台") == 0) return PAL.warning;
    if (strcmp(status, "失败") == 0) return PAL.danger;
    return PAL.text3;
}

static int category_count(App *app, const char *id)
{
    int n = 0;
    for (int i = 0; i < app->apps.count; i++) {
        if (apps_category_matches(&app->apps.apps[i], id)) n++;
    }
    return n;
}

static void apps_add_btn_cb(lv_event_t *e)
{
    app_input(lv_event_get_user_data(e), IN_Y, NULL);
}

static void category_nav_free(lv_event_t *e)
{
    free(lv_event_get_user_data(e));
}

static void category_nav_clicked(lv_event_t *e)
{
    AppCatNavCtx *ctx = lv_event_get_user_data(e);
    if (!ctx) return;
    app_input(ctx->app, ctx->dir > 0 ? IN_RB : IN_LB, NULL);
}

static lv_obj_t *build_category_nav(App *app, int x, int w, const char *label, bool right)
{
    UiLayout *L = &app->layout;
    int navd = ui_min(L->app_cat_h, w) - 4;
    if (navd < 20) navd = 20;
    (void)label;
    bool flat = ui_flat_mode();
    int nav_r = navd / 2;
    /* Live translucent circle: category chips can slide underneath it and
     * remain visible. */
    lv_obj_t *nav = ui_rect(app->ui.root, x + (w - navd) / 2,
                            L->app_cat_y + 2, navd, navd, nav_r,
                            flat ? PAL.card : PAL.surface);
    if (flat) {
        /* Same circular card style as the bottom dock categories on home. */
        lv_obj_set_style_bg_opa(nav, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(nav, 0, 0);
        lv_obj_set_style_shadow_width(nav, ui_scale_y(8), 0);
        lv_obj_set_style_shadow_offset_y(nav, ui_scale_y(4), 0);
        lv_obj_set_style_shadow_color(nav, lv_color_hex(0x000000), 0);
        lv_obj_set_style_shadow_opa(nav, 70, 0);
    } else {
        /* Floating glass disc: keep a translucent fill and a stronger shadow so
         * it separates from the long category bar underneath. */
        lv_obj_set_style_bg_opa(nav, 115, 0);
        lv_obj_set_style_border_width(nav, 1, 0);
        lv_obj_set_style_border_color(nav, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_border_opa(nav, 150, 0);
        lv_obj_set_style_shadow_width(nav, 8, 0);
        lv_obj_set_style_shadow_offset_y(nav, 2, 0);
        lv_obj_set_style_shadow_color(nav, lv_color_hex(0x000000), 0);
        lv_obj_set_style_shadow_opa(nav, 28, 0);
        lv_obj_set_style_shadow_spread(nav, 0, 0);
        /* This is a hand-built floating disc, not another flat deferred-glass
         * rectangle; keep its fill/shadow intact. */
        lv_obj_add_flag(nav, LV_OBJ_FLAG_USER_1);
    }
    if (right) app->ui.app_nav_right = nav;
    else app->ui.app_nav_left = nav;
    lv_font_t *nav_font = flat ? FONT_MD : FONT_SM;
    int nav_lh = ui_text_height(nav_font);
    ui_label_center(nav, right ? LV_SYMBOL_RIGHT : LV_SYMBOL_LEFT,
                    nav_font, PAL.accent, 0, (navd - nav_lh) / 2,
                    navd, nav_lh);
    lv_obj_add_flag(nav, LV_OBJ_FLAG_CLICKABLE);
    AppCatNavCtx *ctx = xmalloc(sizeof(*ctx));
    ctx->app = app;
    ctx->dir = right ? 1 : -1;
    lv_obj_add_event_cb(nav, category_nav_clicked, LV_EVENT_CLICKED, ctx);
    lv_obj_add_event_cb(nav, category_nav_free, LV_EVENT_DELETE, ctx);
    return nav;
}

static void build_category_tabs(App *app, lv_obj_t *bar)
{
    UiLayout *L = &app->layout;
    int cats = apps_category_count();
    bool compact = ui_embedded_compact();
    int gap = compact ? 3 : ui_clamp(L->w * 8 / 1000, 6, 14);
    int x = 0;
    lv_obj_t *focus_tab = NULL;
    lv_obj_t *selected_tab = NULL;
    app->ui.app_cat_count = 0;
    for (int i = 0; i < cats; i++) {
        const char *id = apps_category_id(i);
        bool selected = strcmp(app->app_cat, id) == 0;
        bool focused = app->app_on_categories && app->app_cat_focus == i;
        /* Every category stays in the strip on every aspect ratio; the bar
         * scrolls horizontally instead of dropping labels.  Compact panels
         * simply use a smaller chip and tighter padding. */
        int count = category_count(app, id);
        char label[64];
        snprintf(label, sizeof(label), "%s %d",
                 tr(apps_category_label(i)), count);
        lv_font_t *cat_font = compact ? FONT_XS
                                      : (L->app_cat_h >= 60 ? FONT_MD : FONT_SM);
        lv_point_t sz = {0, 0};
        lv_txt_get_size(&sz, label, cat_font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        int min_w = compact
            ? ui_clamp((int)(70.0f * (float)L->h / 1080.0f), 48, 80)
            : ui_clamp((int)(110.0f * (float)L->h / 1080.0f), 84, 170);
        int tab_w = sz.x + (compact ? 16 : 40);
        if (tab_w < min_w) tab_w = min_w;
        /* Secondary menu options: one glass bar underneath, flat text on
         * top.  No per-chip glass boxes. */
        lv_obj_t *tab = ui_comp_tab(bar, x, 0, tab_w, L->app_cat_h,
                                    label, cat_font, selected);
        if (focused) ui_set_focus_ring(tab, true, PAL.accent);
        AppCatCtx *ctx = xmalloc(sizeof(*ctx));
        ctx->app = app;
        ctx->cat = i;
        lv_obj_add_event_cb(tab, category_clicked, LV_EVENT_CLICKED, ctx);
        lv_obj_add_event_cb(tab, ctx_free, LV_EVENT_DELETE, ctx);
        app->ui.app_cat_tabs[app->ui.app_cat_count++] = tab;
        if (focused) focus_tab = tab;
        if (selected) selected_tab = tab;
        x += tab_w + gap;
    }
    lv_obj_update_layout(bar);
    if (focus_tab) lv_obj_scroll_to_view(focus_tab, LV_ANIM_ON);
    else if (selected_tab) lv_obj_scroll_to_view(selected_tab, LV_ANIM_ON);
    lv_obj_invalidate(bar);
    lv_obj_invalidate(lv_screen_active());
}

static bool app_badge_wanted(const char *status)
{
    return status && (strcmp(status, "暂停") == 0 ||
                      strcmp(status, "后台") == 0);
}

static void app_status_badge_create(App *app, int slot, lv_obj_t *card,
                                    const char *status, int w, int h)
{
    if (!app_badge_wanted(status)) return;
    int badge_w = ui_clamp(w * 32 / 100, 42, 92);
    int badge_text_h = ui_text_height(FONT_XS);
    int badge_h = ui_clamp(h * 9 / 100, 18, 28);
    if (badge_h < badge_text_h + 4) badge_h = badge_text_h + 4;
    lv_obj_t *badge = ui_rect(card, w - badge_w - 8, 8, badge_w, badge_h,
                              badge_h / 2, app_status_color(status));
    lv_obj_set_style_bg_opa(badge, 36, 0);
    lv_obj_set_style_border_width(badge, 1, 0);
    lv_obj_set_style_border_color(badge, lv_color_hex(app_status_color(status)), 0);
    lv_obj_set_style_border_opa(badge, 130, 0);
    app->ui.app_status[slot] = ui_label_center(badge, status, FONT_XS,
                              app_status_color(status), 0,
                              (badge_h - badge_text_h) / 2,
                              badge_w, badge_text_h);
}

static void build_app_card(App *app, AppEntry *entry, int global_index, int slot,
                           int x, int y, int w, int h)
{
    int radius = ui_clamp(ui_min(w, h) * 9 / 100, 12, 28);
    lv_obj_t *card = ui_comp_card(app->ui.app_grid ? app->ui.app_grid : app->ui.root,
                             x, y, w, h, radius);
    /* ui_comp_card already installs an opaque theme-coloured base under the
     * baked glass.  Do not make it translucent again: an undefined bake would
     * then show the previous page through the whole card. */
    lv_obj_set_style_border_opa(card, PAL.is_light ? 120 : 80, 0);
    lv_obj_set_style_clip_corner(card, true, 0);
    lv_obj_set_style_shadow_width(card, 18, 0);
    lv_obj_set_style_shadow_color(card, lv_color_hex(PAL.is_light ? 0x406080 : 0x000000), 0);
    lv_obj_set_style_shadow_opa(card, PAL.is_light ? 35 : 60, 0);
    lv_obj_set_style_shadow_offset_y(card, 5, 0);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);

    bool tight = h < 110;
    lv_font_t *title_font = h > 190 ? FONT_LG : (h > 140 ? FONT_MD : FONT_SM);
    int title_line = ui_text_height(title_font);
    int sub_line = ui_text_height(FONT_XS);
    int bottom_pad = tight ? 4 : 8;
    bool show_sub = !tight;
    int block_h = title_line + (show_sub ? sub_line + 4 : 0);
    int block_top = h - bottom_pad - block_h;

    /* 小卡片优先保证图标和文字不互相挤压；空间不足时先去掉副标题。 */
    int icon_y = tight ? 4 : ui_clamp(h * 9 / 100, 8, 26);
    if (block_top < icon_y + 18 && show_sub) {
        show_sub = false;
        block_h = title_line;
        block_top = h - bottom_pad - block_h;
    }
    int icon_size = ui_min(w - 24, tight ? h * 42 / 100 : h * 56 / 100);
    int icon_x = (w - icon_size) / 2;
    int icon_room = block_top - 4 - icon_y;
    if (icon_room < 18) icon_room = 18;
    if (icon_size > icon_room) icon_size = icon_room;
    if (entry->icon[0] && file_exists(entry->icon)) {
        lv_obj_t *img = ui_image(card, entry->icon, icon_x, icon_y, icon_size, icon_size, 18, false);
        lv_obj_set_style_bg_opa(img, LV_OPA_TRANSP, 0);
    } else {
        char glyph[8] = {0};
        const char *p = entry->name[0] ? entry->name : "?";
        int bytes = 1;
        unsigned char c = (unsigned char)*p;
        if ((c & 0xE0) == 0xC0) bytes = 2;
        else if ((c & 0xF0) == 0xE0) bytes = 3;
        else if ((c & 0xF8) == 0xF0) bytes = 4;
        memcpy(glyph, p, (size_t)bytes);
        lv_obj_t *disc = ui_rect(card, icon_x, icon_y, icon_size, icon_size,
                                 icon_size / 2, PAL.elevated);
        lv_obj_set_style_bg_opa(disc, 150, 0);
        lv_font_t *glyph_font = icon_size > 120 ? FONT_HERO :
                                (icon_size > 72 ? FONT_XXL :
                                 (icon_size > 48 ? FONT_XL : FONT_LG));
        ui_label_center(disc, glyph, glyph_font,
                        0xFFFFFFFF, 0, 0, icon_size, icon_size);
    }

    const char *status = app_status_text(app, entry);
    app->ui.app_status[slot] = NULL;
    app_status_badge_create(app, slot, card, status, w, h);
    if (app_favorite_contains(app, entry->id))
        ui_label_center(card, LV_SYMBOL_OK, FONT_XS, PAL.accent,
                        w - 22, 6, 16, 16);

    int title_y = block_top;
    lv_obj_t *title = ui_label_center(card, entry->name, title_font, PAL.text,
                                      4, title_y, w - 8, title_line);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    app->ui.app_titles[slot] = title;

    const char *mode = entry->mode == APP_MODE_HANDOFF ? "太极退出" :
                       entry->mode == APP_MODE_RESIDENT ? "太极留在后台" : "自动";
    const char *cat = tr(apps_category_label(apps_category_index(entry->category)));
    char sub[96];
    snprintf(sub, sizeof(sub), "%s / %s%s", cat, tr(mode),
             entry->background ? tr(" / 后台") : "");
    if (show_sub) {
        int sub_y = h - bottom_pad - sub_line;
        lv_obj_t *sl = ui_label_center(card, sub, FONT_XS, PAL.text3,
                                       6, sub_y, w - 12, sub_line);
        lv_label_set_long_mode(sl, LV_LABEL_LONG_DOT);
    }

    AppClickCtx *ctx = xmalloc(sizeof(*ctx));
    ctx->app = app;
    ctx->index = global_index;
    ctx->long_fired = false;
    ctx->pressed = false;
    ctx->press_ms = 0;
    lv_obj_add_event_cb(card, app_card_pressed, LV_EVENT_PRESSED, ctx);
    lv_obj_add_event_cb(card, app_card_released, LV_EVENT_RELEASED, ctx);
    lv_obj_add_event_cb(card, app_card_clicked, LV_EVENT_CLICKED, ctx);
    lv_obj_add_event_cb(card, ctx_free, LV_EVENT_DELETE, ctx);
    app->ui.app_cards[slot] = card;
    app->ui.app_card_indices[slot] = global_index;
    app->ui.app_card_count = slot + 1;
}


static void apps_fill_grid(App *app, int count)
{
    lv_obj_t *grid = app->ui.app_grid;
    if (!grid) return;
    int cols = app->app_cols_rendered > 0 ? app->app_cols_rendered : 4;
    int cw = app->ui.app_card_w, ch = app->ui.app_card_h;
    int gap = app->ui.app_card_gap;
    if (cw < 40 || ch < 40) return;
    app->ui.app_card_count = 0;
    int items = count < 256 ? count : 256;
    for (int i = 0; i < items; i++) {
        int c = i % cols, r = i / cols;
        int gi = app->app_filter[i];
        build_app_card(app, &app->apps.apps[gi], gi, i,
                       c * (cw + gap), r * (ch + gap), cw, ch);
    }
}

/* Category switch without rebuilding the page frame: only the chip strip and
 * the cards are recreated, so a switch costs milliseconds instead of
 * re-baking every glass surface on the screen. */
void ui_apps_refresh_grid(App *app)
{
    if (!app || !app->ui.app_grid || !lv_obj_is_valid(app->ui.app_grid)) return;
    if (app->ui.app_catbar && lv_obj_is_valid(app->ui.app_catbar)) {
        lv_obj_clean(app->ui.app_catbar);
        backdrop_set_live_backdrop(true);
        build_category_tabs(app, app->ui.app_catbar);
        backdrop_set_live_backdrop(false);
        if (app->ui.app_add_btn && lv_obj_is_valid(app->ui.app_add_btn))
            lv_obj_move_foreground(app->ui.app_add_btn);
    }
    lv_obj_clean(app->ui.app_grid);
    apps_fill_grid(app, app->app_filter_count);
    app->ui.app_focus_drawn = -1;
    ui_update_apps(app);
    lv_refr_now(NULL);
    backend_present(&app->backend);
}

static const char *apps_focus_name(App *app)
{
    if (app && app->app_focus >= 0 && app->app_focus < app->app_filter_count) {
        int gi = app->app_filter[app->app_focus];
        if (gi >= 0 && gi < app->apps.count)
            return app->apps.apps[gi].name[0] ? app->apps.apps[gi].name : "应用";
    }
    return "应用";
}

/* Re-bake the floating category glass from the page content after a scroll
 * settles.  The chrome is hidden for the snapshot so the glass samples the
 * app icons underneath its real position, not itself. */
static void app_grid_scroll_settled(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (!app) return;
    if (getenv("TAIJI_SCROLL_DEBUG")) backdrop_debug_wallpaper();
    if (getenv("TAIJI_SCROLL_DEBUG") && app->ui.app_grid) {
        lv_obj_t *g = app->ui.app_grid;
        lv_obj_t *p = lv_obj_get_parent(g);
        lv_obj_t *pp = p ? lv_obj_get_parent(p) : NULL;
        fprintf(stderr, "[scroll] grid=%d inner=%d panel=%d screen=%d\n",
                (int)lv_obj_get_scroll_y(g),
                p ? (int)lv_obj_get_scroll_y(p) : -999,
                pp ? (int)lv_obj_get_scroll_y(pp) : -999,
                (int)lv_obj_get_scroll_y(lv_screen_active()));
    }
    /* The glass material is sampled in screen space, so every scroll frame
     * must re-render the visible cards at their new coordinates.  Debouncing
     * this made the wallpaper crop travel with the cards while the grid was
     * moving, which read as the wallpaper scrolling. */
    if (backdrop_gpu_live_active()) {
        /* A synchronous glass pass here costs ~200 ms per scroll frame on
         * this device, so coalesce until the scroll settles. */
        backdrop_schedule_reposition();
        return;
    }
    lv_obj_t *panel = app->ui.app_cat_panel;
    lv_obj_t *bar = app->ui.app_catbar;
    lv_obj_t *nl = app->ui.app_nav_left;
    lv_obj_t *nr = app->ui.app_nav_right;
    if (panel && lv_obj_is_valid(panel)) lv_obj_add_flag(panel, LV_OBJ_FLAG_HIDDEN);
    if (bar && lv_obj_is_valid(bar)) lv_obj_add_flag(bar, LV_OBJ_FLAG_HIDDEN);
    if (nl && lv_obj_is_valid(nl)) lv_obj_add_flag(nl, LV_OBJ_FLAG_HIDDEN);
    if (nr && lv_obj_is_valid(nr)) lv_obj_add_flag(nr, LV_OBJ_FLAG_HIDDEN);
    lv_refr_now(NULL);
    ui_glass_snapshot_clear();
    ui_glass_snapshot_begin();
    if (panel && lv_obj_is_valid(panel)) lv_obj_remove_flag(panel, LV_OBJ_FLAG_HIDDEN);
    if (bar && lv_obj_is_valid(bar)) lv_obj_remove_flag(bar, LV_OBJ_FLAG_HIDDEN);
    if (nl && lv_obj_is_valid(nl)) lv_obj_remove_flag(nl, LV_OBJ_FLAG_HIDDEN);
    if (nr && lv_obj_is_valid(nr)) lv_obj_remove_flag(nr, LV_OBJ_FLAG_HIDDEN);
    backdrop_rebake_all();
    lv_obj_invalidate(lv_screen_active());
}

void ui_build_apps(App *app)
{
    UiLayout *L = &app->layout;
    if (app->app_reset_focus) {
        app->app_reset_focus = false;
        app->app_focus = 0;
        app->app_focus_want = 0;
        app->app_page = 0;
        app->app_on_categories = false;
    }
    app_filter_apps(app);
    ui_screen_background(app, NULL, PAL.accent);
    /* One build per screen: pages are rebuilt after a resize, and appending a
     * second card set over the previous one produced overlapping grids. */
    lv_obj_clean(app->ui.root);
    app->ui.app_card_count = 0;
    app->ui.app_focus_drawn = -1;
    app->ui.app_focus_ring = NULL;
    app->ui.app_cat_count = 0;
    app->ui.app_page_label = NULL;

    int count = app->app_filter_count;
    if (app->app_focus < 0) app->app_focus = 0;
    if (app->app_focus >= count && count > 0) app->app_focus = count - 1;
    app->app_page = 0;
    app->ui.app_page_start = 0;
    app->ui.app_grid = NULL;
    app->ui.app_catbar = NULL;
    app->ui.app_add_btn = NULL;
    app->app_cols_rendered = 0;

    char sub[160];
    int cat_count = category_count(app, app->app_cat);
    snprintf(sub, sizeof(sub), "%s / %d 个应用 / %s 返回",
             app->app_cat[0] ? tr(apps_category_label(apps_category_index(app->app_cat))) : tr("全部"),
             cat_count, backend_guide_label(&app->backend));
    int sub_w = L->w - L->pad * 2 - 110;
    if (sub_w < 80) sub_w = 80;
    app->ui.app_grid_count = ui_label(app->ui.root, sub, FONT_XS, PAL.text2,
                                      L->app_inset, L->content_y, sub_w, 22);
    lv_obj_add_flag(app->ui.app_grid_count, LV_OBJ_FLAG_HIDDEN);
    /* The chip strip is created after the add button; keep the button on top
     * so the last (partially scrolled) chip never covers it. */

    if (count == 0) {
        int pw = ui_min(L->w - L->pad * 2, 560);
        int ph = ui_min(L->app_grid_h, 300);
        int px = (L->w - pw) / 2;
        int py = L->app_grid_y + (L->app_grid_h - ph) / 2;
        lv_obj_t *panel = ui_comp_card(app->ui.root, px, py, pw, ph, 24);
        lv_obj_set_style_bg_opa(panel, 220, 0);
        const char *title = app->apps.count == 0 ? "还没有应用" : "这个分类还没有应用";
        bool show_sub = ph >= 150;
        lv_font_t *title_font = ph < 150 ? FONT_MD : FONT_XL;
        int title_line = lv_font_get_line_height(title_font);
        int title_y = ph < 150 ? 8 : ui_clamp(ph * 12 / 100, 10, 30);
        int title_h = title_line + 4;
        ui_label_center(panel, title, title_font, PAL.text,
                        20, title_y, pw - 40, title_h);
        lv_font_t *sub_font = ph < 220 ? FONT_XS : FONT_SM;
        int sub_line = lv_font_get_line_height(sub_font);
        int sub_y = title_y + title_h + 6;
        int sub_h = show_sub ? sub_line * 2 + 4 : 0;
        if (show_sub) {
            lv_obj_t *sub = ui_label_center(panel,
                app->apps.count == 0
                    ? "添加常用的播放器、工具或模拟器，启动后会进入前台独占。"
                    : "切换到“全部”，或编辑应用修改分类。",
                sub_font, PAL.text2, 30, sub_y, pw - 60, sub_h);
            lv_label_set_long_mode(sub, LV_LABEL_LONG_WRAP);
        }
        int bw = ui_min(pw - 80, 220);
        int bh = ui_clamp(ph * 16 / 100, 34, 52);
        int by = ph - bh - 10;
        if (by < sub_y + sub_h + 8) by = sub_y + sub_h + 8;
        if (by + bh > ph - 6) by = ph - bh - 6;
        lv_obj_t *btn = ui_comp_primary(panel, (pw - bw) / 2, by, bw, bh,
                                        app->apps.count == 0 ? "添加应用"
                                                             : "显示全部");
        lv_obj_add_event_cb(btn, app->apps.count == 0 ? add_app_clicked : show_all_clicked,
                            LV_EVENT_CLICKED, app);
    } else {
        int gap = ui_clamp(L->w * 12 / 1000, 6, 24);
        lv_obj_t *grid = lv_obj_create(app->ui.root);
        lv_obj_remove_style_all(grid);
        lv_obj_set_pos(grid, ui_scale_x(L->app_grid_x), ui_scale_y(L->app_grid_y));
        /* Use the whole content slot: card pitch is chosen so 2.45 rows are
         * visible, and the rest scrolls.  Clipping this viewport to 2.45 rows
         * left an empty band below it on 1080p. */
        int grid_h = L->app_grid_h;
        if (grid_h < 60) grid_h = 60;
        lv_obj_set_size(grid, ui_scale_x(L->app_grid_w), ui_scale_y(grid_h));
        lv_obj_set_style_pad_all(grid, 0, 0);
        int cat_gap = ui_clamp((int)((float)L->h * 0.018f), 12, 26);
        lv_obj_set_style_pad_top(grid,
            ui_scale_y(L->app_cat_h + cat_gap), 0);
        lv_obj_set_style_bg_opa(grid, LV_OPA_TRANSP, 0);
        lv_obj_set_scroll_dir(grid, LV_DIR_VER);
        ui_scrollbar_style(grid);
        lv_obj_add_flag(grid, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(grid, scroll_settled, LV_EVENT_SCROLL, NULL);
        lv_obj_add_event_cb(grid, scroll_settled, LV_EVENT_SCROLL_END, NULL);
        lv_obj_add_event_cb(grid, app_grid_scroll_settled,
                            LV_EVENT_SCROLL_END, app);
        app->app_cols_rendered = L->app_cols;
        app->ui.app_grid = grid;
        app->ui.app_add_btn = NULL;
        app->ui.app_card_w = L->app_card_w;
        app->ui.app_card_h = L->app_card_h;
        app->ui.app_card_gap = gap;

        /* No pagination: every filtered application is a child of the scroller
         * and the viewport decides what is visible. */
        apps_fill_grid(app, count);
        lv_obj_update_layout(grid);
        /* One ring object for the whole grid. Changing styles on the cards
         * themselves left the old ring visible for a frame when moving fast. */
        lv_obj_t *ring = lv_obj_create(grid);
        lv_obj_remove_style_all(ring);
        lv_obj_set_style_bg_opa(ring, LV_OPA_TRANSP, 0);
        /* No LVGL border: the focus frame is drawn by the presenter. */
        lv_obj_set_style_border_width(ring, 0, 0);
        lv_obj_set_style_shadow_width(ring, 0, 0);
        lv_obj_remove_flag(ring, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(ring, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_flag(ring, LV_OBJ_FLAG_IGNORE_LAYOUT);
        app->ui.app_focus_ring = ring;
        ui_focus_rainbow_animate(ring);
        lv_obj_scroll_to_y(grid, 0, LV_ANIM_OFF);
        if (app->ui.app_card_count > 0) {
            int focus = app->app_focus;
            if (focus < 0) focus = 0;
            if (focus >= app->ui.app_card_count) focus = app->ui.app_card_count - 1;
            ui_scroll_into_view(app->ui.app_cards[focus], false);
            lv_obj_invalidate(grid);
            lv_obj_invalidate(lv_screen_active());
        }
    }

    /* Build the floating category bar after the grid so its glass can be
     * baked from a snapshot of the live page (icons included), not just the
     * wallpaper. */
    lv_refr_now(NULL);
    ui_glass_snapshot_begin();
    /* Scale the shoulder pills with the content padding.  Absolute caps made
     * them shrink to half size on HiDPI, where the logical canvas is 2x. */
    int nav_w = ui_clamp(L->app_cat_h, 36, 72);
    int nav_gap = ui_clamp(L->app_inset + 12, 14, 22);
    int nav_inset = ui_clamp(L->app_inset / 2, 5, 12);
    /* Keep the round arrow buttons clear of the category bar's outer rim. */
    int nav_rim_pad = ui_clamp((int)((float)L->app_cat_h * 0.18f), 8, 16);
    int nav_lx = L->app_inset + nav_inset;
    int nav_rx = L->w - L->app_inset - nav_w - nav_inset;
    int bar_x = nav_lx;
    int bar_w = (nav_rx + nav_w) - nav_lx;
    int bar_h = L->app_cat_h + 8;
    /* Only the floating category chrome is re-baked on scroll; the cards and
     * action bar keep their existing bakes so they cannot ghost each other. */
    backdrop_set_live_mode(true);
    /* The category bar and chips sit over the scrolling icon grid: this is the
     * one chrome cluster that keeps the live page snapshot in GPU mode. */
    backdrop_set_live_backdrop(true);
    /* Floating glass bar like the control centre: one panel above the page,
     * with the chips and shoulder buttons layered on top of it. */
    lv_obj_t *cat_panel = backdrop_glass(app->ui.root,
        ui_scale_x(bar_x), ui_scale_y(L->app_cat_y - 4),
        ui_scale_x(bar_w), ui_scale_y(bar_h),
        ui_scale_y(bar_h / 2), PAL.is_light ? 135 : 112, GLASS_BAR);
    build_category_nav(app, nav_lx + nav_rim_pad, nav_w,
                       backend_shoulder_left_label(&app->backend), false);
    build_category_nav(app, nav_rx - nav_rim_pad, nav_w,
                       backend_shoulder_right_label(&app->backend), true);

    /* Keep "+ 新增" clear of the right shoulder pill, and end the category
     * strip before it.  Previously the chip sat on top of ZR and the last
     * category was clipped underneath both. */
    /* The strip runs under both shoulder buttons so chips are not clipped at
     * the nav edges; content padding keeps them starting after the left one. */
    int cat_x = nav_lx + nav_w + nav_gap + nav_rim_pad;
    int cat_right = nav_rx - nav_gap - nav_rim_pad;
    if (cat_right < cat_x + 80) cat_right = cat_x + 80;
    lv_obj_t *catbar = lv_obj_create(app->ui.root);
    lv_obj_remove_style_all(catbar);
    lv_obj_set_pos(catbar, ui_scale_x(cat_x), ui_scale_y(L->app_cat_y));
    lv_obj_set_size(catbar, ui_scale_x(cat_right - cat_x),
                    ui_scale_y(L->app_cat_h));
    lv_obj_set_style_clip_corner(catbar, true, 0);
    lv_obj_set_style_pad_all(catbar, 0, 0);
    lv_obj_set_style_pad_left(catbar, 0, 0);
    lv_obj_set_style_pad_right(catbar, 0, 0);
    lv_obj_set_style_bg_opa(catbar, LV_OPA_TRANSP, 0);
    lv_obj_set_scroll_dir(catbar, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(catbar, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(catbar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(catbar, scroll_settled, LV_EVENT_SCROLL, NULL);
    lv_obj_add_event_cb(catbar, scroll_settled, LV_EVENT_SCROLL_END, NULL);
    build_category_tabs(app, catbar);
    backdrop_set_live_backdrop(false);
    backdrop_set_live_mode(false);

    app->ui.app_catbar = catbar;
    app->ui.app_cat_panel = cat_panel;

    /* Category layers above the scrolling grid, in the same order as the
     * control centre: glass panel, chip strip, shoulder buttons. */
    if (cat_panel && lv_obj_is_valid(cat_panel))
        lv_obj_move_foreground(cat_panel);
    if (app->ui.app_catbar && lv_obj_is_valid(app->ui.app_catbar))
        lv_obj_move_foreground(app->ui.app_catbar);
    if (app->ui.app_nav_left && lv_obj_is_valid(app->ui.app_nav_left))
        lv_obj_move_foreground(app->ui.app_nav_left);
    if (app->ui.app_nav_right && lv_obj_is_valid(app->ui.app_nav_right))
        lv_obj_move_foreground(app->ui.app_nav_right);

    /* D-pad movement is implicit; keep the action bar to actions only. */
    ui_footer_pill(app, apps_focus_name(app), count,
                   "A 启动", "", "X 编辑", "Y 新增");
    app->ui.app_page_label = NULL;
    ui_update_apps(app);
}

void ui_update_apps(App *app)
{
    int old_focus = app->ui.app_focus_drawn;
    bool full = old_focus < 0;
    for (int i = 0; i < app->ui.app_card_count; i++) {
        int gi = app->ui.app_card_indices[i];
        if (gi < 0 || gi >= app->apps.count) continue;
        bool focused = i == app->app_focus;
        AppEntry *entry = &app->apps.apps[gi];
        /* Only the title colour changes on the cards themselves. */
        if (full || i == old_focus || i == app->app_focus) {
            if (app->ui.app_titles[i]) {
                lv_obj_set_style_text_color(app->ui.app_titles[i],
                                            lv_color_hex(focused ? PAL.text : PAL.text2), 0);
            }
        }
        const char *status = app_status_text(app, entry);
        if (!app_badge_wanted(status)) {
            if (app->ui.app_status[i]) {
                lv_obj_t *badge = lv_obj_get_parent(app->ui.app_status[i]);
                app->ui.app_status[i] = NULL;
                if (badge) lv_obj_del(badge);
            }
        } else if (!app->ui.app_status[i]) {
            lv_obj_t *card = app->ui.app_cards[i];
            if (card) {
                int vw = ui_unscale_x(lv_obj_get_width(card));
                int vh = ui_unscale_y(lv_obj_get_height(card));
                app_status_badge_create(app, i, card, status, vw, vh);
            }
        } else {
            lv_label_set_text(app->ui.app_status[i], status);
            lv_obj_t *badge = lv_obj_get_parent(app->ui.app_status[i]);
            if (badge) {
                lv_obj_set_style_border_color(badge,
                    lv_color_hex(app_status_color(status)), 0);
                lv_obj_set_style_bg_color(badge,
                    lv_color_hex(app_status_color(status)), 0);
            }
        }
        if (focused && app->ui.app_grid)
            ui_scroll_into_view(app->ui.app_cards[i], true);
    }
    /* Move the single ring object onto the focused card. LVGL invalidates the
     * old and new ring areas, and no other card can keep a stale ring. */
    if (app->ui.app_focus_ring) {
        int f = app->app_focus;
        if (f >= 0 && f < app->ui.app_card_count && app->ui.app_cards[f]) {
            lv_obj_t *card = app->ui.app_cards[f];
            int old = app->ui.app_focus_drawn;
            /* Erase the old ring first: hide it, then repaint the old card. */
            lv_obj_add_flag(app->ui.app_focus_ring, LV_OBJ_FLAG_HIDDEN);
            lv_obj_invalidate(app->ui.app_focus_ring);
            if (old >= 0 && old < app->ui.app_card_count &&
                app->ui.app_cards[old])
                lv_obj_invalidate(app->ui.app_cards[old]);
            lv_obj_set_pos(app->ui.app_focus_ring,
                           lv_obj_get_x(card), lv_obj_get_y(card));
            lv_obj_set_size(app->ui.app_focus_ring,
                            lv_obj_get_width(card), lv_obj_get_height(card));
            lv_obj_set_style_radius(app->ui.app_focus_ring,
                                    lv_obj_get_style_radius(card, 0), 0);
            /* The border colour is driven by the rainbow animation; do not
             * overwrite it here or the ring stays a fixed blue. */
            lv_obj_set_style_shadow_width(app->ui.app_focus_ring,
                app->config.low_power ? 0 : 22, 0);
            lv_obj_clear_flag(app->ui.app_focus_ring, LV_OBJ_FLAG_HIDDEN);
            lv_obj_move_foreground(app->ui.app_focus_ring);
            ui_focus_rainbow_animate(card);
            lv_obj_invalidate(app->ui.app_focus_ring);
            lv_obj_invalidate(card);
        } else {
            lv_obj_add_flag(app->ui.app_focus_ring, LV_OBJ_FLAG_HIDDEN);
        }
    }
    app->ui.app_focus_drawn = app->app_focus;
    /* lv_obj_invalidate() normally resumes the display refresh timer, but on
     * this build the timer stayed paused and the screen only updated a few
     * times per second. Resume it explicitly after a focus change. */
    {
        lv_timer_t *rt = lv_display_get_refr_timer(lv_display_get_default());
        if (rt) lv_timer_resume(rt);
    }
    if (app->ui.app_grid_count) {
        char sub[160];
        snprintf(sub, sizeof(sub), "%s / %d 个应用 / %s 返回",
                 tr(apps_category_label(apps_category_index(app->app_cat))),
                 category_count(app, app->app_cat),
                 backend_guide_label(&app->backend));
        lv_label_set_text(app->ui.app_grid_count, tr(sub));
    }
    ui_footer_update(app, apps_focus_name(app), app->app_filter_count);
}

static const char *const APP_EDIT_CFG_LABELS[12] = {
    "名称", "启动命令", "图标路径", "分类", "启动方式", "返回太极时",
    "显示后端", "重型程序", "启动时", "终端模式", "第三方应用缩放",
    "图标大小"
};

static int app_edit_nrows(const App *app)
{
    return (app && app->app_edit_from_home) ? 14 : 13;
}

static int app_edit_delete_row(const App *app)
{
    return app_edit_nrows(app) - 1;
}

static bool app_edit_row_is_move(const App *app, int row)
{
    return app && app->app_edit_from_home && row == 0;
}

static int app_edit_cfg_row(const App *app, int row)
{
    if (app && app->app_edit_from_home) {
        if (row <= 0 || row >= 13) return -1;
        return row - 1;
    }
    if (row < 0 || row > 11) return -1;
    return row;
}

static void app_edit_fill_values(const AppEntry *a, App *app, char values[14][640])
{
    snprintf(values[0], 640, "%s", a->name);
    snprintf(values[1], 640, "%s", a->command);
    snprintf(values[2], 640, "%s", a->icon[0] ? a->icon : "自动文字图标");
    int cat = apps_category_index(a->category);
    if (cat == 0) cat = apps_category_count() - 1;
    snprintf(values[3], 640, "%s", tr(apps_category_label(cat)));
    snprintf(values[4], 640, "%s", a->mode == APP_MODE_HANDOFF ? "太极退出" :
             a->mode == APP_MODE_RESIDENT ? "太极留在后台" : "自动");
    snprintf(values[5], 640, "%s", a->on_return == APP_ON_RETURN_RUN ? "继续运行" :
             a->on_return == APP_ON_RETURN_CLOSE ? "关闭" : "暂停");
    snprintf(values[6], 640, "%s", a->backend == APP_BACKEND_WAYLAND ? "Wayland" :
             a->backend == APP_BACKEND_X11 ? "X11" : "自动");
    snprintf(values[7], 640, "%s", a->heavy ? "是" : "否");
    snprintf(values[8], 640, "%s", a->background ? "不抢前台" : "显示前台");
    snprintf(values[9], 640, "%s", a->terminal == APP_TERMINAL_YES ? "是" :
             a->terminal == APP_TERMINAL_NO ? "否" : "自动");
    {
        if (a->scale == 0)
            snprintf(values[10], 640, "跟随全局 (%d%%)",
                     app_third_party_scale_setting(app));
        else
            snprintf(values[10], 640, "%d%%", a->scale);
    }
    {
        int isz = a->icon_size;
        if (isz >= 1 && isz <= 3) {
            snprintf(values[11], 640, "%dx%d", isz, isz);
        } else {
            int fp = -1;
            if (app && app->app_filter_count > 0 &&
                app->app_edit_index >= 0) {
                for (int i = 0; i < app->app_filter_count; i++) {
                    if (app->app_filter[i] == app->app_edit_index) {
                        fp = i;
                        break;
                    }
                }
            }
            snprintf(values[11], 640, "%s",
                     fp == 0 ? "2x2 (默认)" : "1x1 (默认)");
        }
    }
    snprintf(values[12], 640, "删除“%s”", a->name);
    values[13][0] = '\0';
}


/* Row selection styling shared by build and in-place update. */
static void app_edit_style_row(lv_obj_t *r, lv_obj_t *value, bool sel,
                               bool danger)
{
    if (!r) return;
    /* The row material is the kit row (ui_comp_row) over the frosted sheet;
     * selection is drawn by the animated presenter ring around the row. */
    lv_obj_set_style_border_width(r, 0, 0);
    if (value) {
        /* On the milky sheet text2 is only ~2:1 against the body; values use
         * the primary text colour, the dangerous delete row stays red. */
        lv_obj_set_style_text_color(value,
            lv_color_hex(danger ? PAL.danger : PAL.text), 0);
    }
    if (sel) ui_focus_rainbow_animate(r);
}

/* Layout-derived editor sheet: the panel, the header, the list and every row
 * are all placed in the sheet's pixel space (see ui_modal_begin_editor()).
 * Only the inner list scrolls. */
/* Publish the editor to the taiji-dialog layer: the compositor gives that
 * layer the live frosted backdrop, exactly like the control centre.  Called
 * on open and on every row change. */
static void app_edit_publish(App *app)
{
    if (!app || app->app_edit_index < 0 || app->app_edit_index >= app->apps.count)
        return;
    AppEntry *a = &app->apps.apps[app->app_edit_index];
    int nrows = app_edit_nrows(app);
    int del_row = app_edit_delete_row(app);
    char base_values[14][640];
    app_edit_fill_values(a, app, base_values);
    char values[14][640];
    const char *labels[14];
    for (int row = 0; row < nrows; row++) {
        if (app_edit_row_is_move(app, row)) {
            labels[row] = "移动图标";
            snprintf(values[row], 640, "方向键调整位置");
        } else if (row == del_row) {
            labels[row] = "删除应用";
            snprintf(values[row], 640, "%s", base_values[12]);
        } else {
            int c = app_edit_cfg_row(app, row);
            if (c < 0) c = 0;
            if (c > 11) c = 11;
            labels[row] = APP_EDIT_CFG_LABELS[c];
            snprintf(values[row], 640, "%s", base_values[c]);
        }
    }
    /* Layer geometry is in output (physical) pixels; the layout is virtual. */
    float base = ui_get_base_scale();
    if (base < 0.1f) base = 1.0f;
    /* The sheet must sit inside the usable page area: below the top bar and
     * above the action bar, then centred by the layer itself.  A test hook
     * (TAIJI_MODAL_TEST_SIZE=WxH) substitutes a 3:2 / 4:3 layout so the
     * derived geometry can be checked without changing the output mode. */
    int lw = app->layout.w;
    int lh = app->layout.h;
    int usable_h = app->layout.content_h;
    const char *ts = getenv("TAIJI_MODAL_TEST_SIZE");
    int tw = 0, th = 0;
    if (ts && *ts && sscanf(ts, "%dx%d", &tw, &th) == 2 &&
        tw > 300 && th > 300) {
        lw = tw;
        lh = th;
        usable_h = th - th * 30 / 100;
    }
    if (usable_h <= 0) usable_h = lh * 70 / 100;
    int w = (int)((float)lw * 0.68f * base);
    int h = (int)((float)usable_h * 0.90f * base);
    if (w > 1100) w = 1100;
    if (ts || getenv("TAIJI_MODAL_DEBUG"))
        fprintf(stderr, "[dialog] layout=%dx%d sheet=%dx%d\n", lw, lh, w, h);
    if (w < 200) w = 200;
    if (h < 200) h = 200;
    char *msg = malloc(8192);
    if (!msg) return;
    size_t used = 0;
    used += (size_t)snprintf(msg + used, 8192 - used,
                             "show\x1f应用设置\x1f%d\x1f%d\x1f%d",
                             app->app_edit_row, w, h);
    const LayoutUiStyle *lui = &theme_style()->layout_ui;
    if (lui->dialog_flat && used < 8000)
        used += (size_t)snprintf(msg + used, 8192 - used,
                                 "\x1f@flat\x1e%d,%d,1",
                                 lui->dialog_alpha, lui->dialog_row_alpha);
    for (int i = 0; i < nrows && used < 8000; i++) {
        used += (size_t)snprintf(msg + used, 8192 - used,
                                 "\x1f%s\x1e%s", labels[i], values[i]);
    }
    dialog_overlay_send(msg);
    free(msg);
}

void ui_build_modal_app(App *app)
{
    if (app->app_edit_index < 0 || app->app_edit_index >= app->apps.count) return;
    AppEntry *a = &app->apps.apps[app->app_edit_index];
    const int nrows = app_edit_nrows(app);
    const int del_row = app_edit_delete_row(app);
    app_edit_publish(app);
    /* While the editor is open its rows must not reuse a row body that a
     * normal list baked from the page texture: that material never fades, so
     * it punched through the dialog's 180 ms fade and looked like half the
     * list had lost its glass. */
    backdrop_set_modal_build(true);
    /* The sheet is the app-editor layout: keep it close to the page's
     * physical size so the 11 rows and values stay legible on 3:2/4:3
     * panels (59 % made the dialog scale ~0.57 and the text tiny). */
    int sw = app->layout.w * 72 / 100;
    int sh = app->layout.h * 84 / 100;
    /* A fresh (offscreen) group for the fitted sheet.  A scrollable object
     * created by default stores a pointer to the default group's internal
     * list, and the next create restores that pointer to the *previous*
     * default group: a scroll by an ancestor then walks a freed group and
     * segfaults.  This dialog never scrolls itself, so give it a clean group
     * and leave the default one alone. */
    /* One sheet, created by the shared glass library.  Its draw scale is
     * already in effect (set by ui_modal_panel), so all children below are
     * placed in virtual units exactly like every other dialog. */
    lv_obj_t *content = ui_modal_panel(app, sw, sh);
    if (!content) {
        backdrop_set_modal_build(false);
        return;
    }
    /* Inside the fitted sheet the draw scale is 1.  Build the rows with a
     * clean temporary group: a scrollable object created under the default
     * group stores a pointer into it, and the next create can restore a
     * dangling one, which crashes on the first scroll. */
    lv_group_t *save_group = lv_group_get_default();
    lv_group_t *own_group = lv_group_create();
    lv_group_set_default(own_group);
    lv_obj_add_event_cb(content, ui_modal_click_stop, LV_EVENT_CLICKED, NULL);

    /* ---- measure: rows in design units (root scale) ------------------- */
    int inner_x = 16;
    int title_h = lv_font_get_line_height(FONT_XL);
    int sub_h = lv_font_get_line_height(FONT_XS);
    int sub_gap = 2;
    int top = 8 + title_h + sub_gap + sub_h + 8;
    int foot_h = lv_font_get_line_height(FONT_XS);
    int bottom = foot_h + 8;
    int list_x = inner_x;
    int list_w = sw - inner_x * 2;
    int list_y = top;
    int list_h = sh - top - bottom;
    if (list_h < 40) list_h = sh - top;
    if (list_h < 1) list_h = 1;
    const int row_gap = 3;
    int text_h = lv_font_get_line_height(FONT_SM) +
                 lv_font_get_line_height(FONT_XS) + 8;
    int rh_max = 44;
    int rh = (list_h - row_gap * (nrows - 1)) / nrows;
    if (rh > rh_max) rh = rh_max;
    int rh_min = text_h < 32 ? text_h : 32;
    int pitch = (rh >= rh_min ? rh : rh_min) + row_gap;

    char base[14][640];
    app_edit_fill_values(a, app, base);
    char values[14][640];
    const char *labels[14];
    for (int row = 0; row < nrows; row++) {
        if (app_edit_row_is_move(app, row)) {
            labels[row] = "移动图标";
            snprintf(values[row], 640, "方向键调整位置");
        } else if (row == del_row) {
            labels[row] = "删除应用";
            snprintf(values[row], 640, "%s", base[12]);
        } else {
            int c = app_edit_cfg_row(app, row);
            if (c < 0) c = 0;
            if (c > 11) c = 11;
            labels[row] = APP_EDIT_CFG_LABELS[c];
            snprintf(values[row], 640, "%s", base[c]);
        }
    }

    /* ---- build: convert design units to the sheet's fitted pixels and
     * create every part through the kit -------------------------------- */
    int xs = 1;
    /* One glass sheet: the library body installed on the fitted wrapper
     * before this page rebuild; rows are inset glass panels on top of it. */
    ui_label_raw(content, "应用设置", FONT_XL, PAL.text, inner_x * xs,
                 8 * xs, (sw - inner_x * 2) * xs, title_h * xs);
    char edit_hint[96];
    ui_button_hint(app, edit_hint, sizeof(edit_hint),
                   "{A} 编辑 / {B} 取消");
    ui_label_raw(content, edit_hint, FONT_XS, PAL.text, inner_x * xs,
                 (8 + title_h + sub_gap) * xs, (sw - inner_x * 2) * xs,
                 sub_h * xs);
    /* The page (and its footer pill) is hidden behind the dialog, so the
     * editor carries its own action hints on the sheet. */
    char foot_hint[160];
    ui_button_hint(app, foot_hint, sizeof(foot_hint),
                   "{A} 编辑 / {B} 保存");
    ui_label_raw(content, foot_hint, FONT_XS, PAL.text, inner_x * xs,
                 (sh - foot_h - 8) * xs, (sw - inner_x * 2) * xs,
                 foot_h * xs);

    lv_obj_t *list = lv_obj_create(content);
    lv_obj_remove_style_all(list);
    lv_obj_set_pos(list, list_x * xs, list_y * xs);
    lv_obj_set_size(list, list_w * xs, list_h * xs);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_OFF);
    /* Only this list scrolls; rows keep their taps and the list never takes
     * a click that would close the dialog. */
    lv_obj_clear_flag(list, LV_OBJ_FLAG_CLICKABLE);
    app->ui.app_edit_list = list;
    app->ui.app_edit_row_count = nrows;

    {
        const char *ts = getenv("TAIJI_MODAL_TEST_SIZE");
        fprintf(stderr,
                "[modal] type=12 panel=%dx%d rows=%d rh=%d layout=%dx%d "
                "free=%dx%d scale=%.3f panel_at=%d,%d list=%dx%d%s%s\n",
                (int)lv_obj_get_width(content), (int)lv_obj_get_height(content),
                nrows, rh, (int)app->layout.w, (int)app->layout.h,
                app->ui.modal_panel_w, app->ui.modal_panel_h,
                (double)app->ui.modal_scale,
                (int)lv_obj_get_x(content), (int)lv_obj_get_y(content),
                list_w * xs, list_h * xs, ts ? " sim=" : "", ts ? ts : "");
    }

    for (int row = 0; row < nrows; row++) {
        bool sel = row == app->app_edit_row;
        int ry = row * pitch;
        if (ry >= list_h) continue;
        /* Every row is a kit row (liquid glass over the frosted sheet). */
        lv_obj_t *r = ui_comp_row(list, 0, ry * xs, list_w * xs, rh * xs,
                                  (rh / 4) * xs);
        if (!r) continue;
        /* The row sizes are already scaled for the sheet (its base scale is
         * the root scale, but the pixels are per-unit fit); drop the scroll
         * list's default pad so the row spans the full sheet width. */
        lv_obj_set_style_pad_all(r, 0, 0);
        app->ui.app_edit_rows[row] = r;
        int lh = lv_font_get_line_height(FONT_SM);
        int vh = lv_font_get_line_height(FONT_XS);
        int ly = ((rh - lh - vh) / 2) * xs;
        if (ly < 2 * xs) ly = 2 * xs;
        bool danger = (row == del_row);
        ui_label_raw(r, labels[row], FONT_SM,
                     danger ? PAL.danger : PAL.text,
                     10 * xs, ly, (list_w * 36 / 100) * xs, lh * xs);
        lv_obj_t *v = ui_label_raw(r, values[row], FONT_XS,
                                   danger ? PAL.danger : PAL.text,
                                   (list_w * 36 / 100) * xs,
                                   ((rh - vh) / 2) * xs,
                                   (list_w * 64 / 100 - 10) * xs, vh * xs);
        lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
        app->ui.app_edit_values[row] = v;
        app_edit_style_row(r, v, sel, danger);
        AppEditRowCtx *ectx = xmalloc(sizeof(*ectx));
        ectx->app = app;
        ectx->row = row;
        lv_obj_add_event_cb(r, app_edit_row_clicked, LV_EVENT_CLICKED, ectx);
        lv_obj_add_event_cb(r, app_edit_row_free, LV_EVENT_DELETE, ectx);
    }
    if (app->app_edit_row >= 0 && app->app_edit_row < nrows &&
        app->ui.app_edit_rows[app->app_edit_row]) {
        lv_obj_update_layout(list);
        lv_obj_scroll_to_view(app->ui.app_edit_rows[app->app_edit_row],
                              LV_ANIM_OFF);
    }
    if (save_group) lv_group_set_default(save_group);
    ui_modal_build_done(app, content);
}

void ui_update_modal_app(App *app)
{
    if (!app || app->app_edit_index < 0 || app->app_edit_index >= app->apps.count)
        return;
    AppEntry *a = &app->apps.apps[app->app_edit_index];
    char base[14][640];
    app_edit_fill_values(a, app, base);
    char values[14][640];
    int del_row = app->ui.app_edit_row_count > 0
                      ? app->ui.app_edit_row_count - 1 : app_edit_delete_row(app);
    for (int row = 0; row < app->ui.app_edit_row_count && row < 14; row++) {
        if (app_edit_row_is_move(app, row)) {
            snprintf(values[row], 640, "方向键调整位置");
        } else if (row == del_row) {
            snprintf(values[row], 640, "%s", base[12]);
        } else {
            int c = app_edit_cfg_row(app, row);
            if (c < 0) c = 0;
            if (c > 11) c = 11;
            snprintf(values[row], 640, "%s", base[c]);
        }
    }
    static int last_row = -1;
    int cur = app->app_edit_row;
    for (int row = 0; row < app->ui.app_edit_row_count && row < 14; row++) {
        lv_obj_t *r = app->ui.app_edit_rows[row];
        if (!r) continue;
        if (row == cur || row == last_row)
            app_edit_style_row(r, app->ui.app_edit_values[row], row == cur,
                               row == del_row);
        if (app->ui.app_edit_values[row])
            lv_label_set_text(app->ui.app_edit_values[row], values[row]);
    }
    last_row = cur;
    app_edit_publish(app);
    if (cur >= 0 && cur < app->ui.app_edit_row_count &&
        app->ui.app_edit_rows[cur]) {
        /* The rows and the list are in dialog units; the generic helper
         * compared unscaled coordinates, so scroll the kit list itself. */
        if (!ui_obj_fully_visible_in_clip(app->ui.app_edit_rows[cur]))
            lv_obj_scroll_to_view(app->ui.app_edit_rows[cur], LV_ANIM_OFF);
        ui_focus_rainbow_animate(app->ui.app_edit_rows[cur]);
    }
}

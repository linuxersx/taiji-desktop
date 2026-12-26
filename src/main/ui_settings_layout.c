// SPDX-License-Identifier: GPL-3.0-or-later
/* Layout-aware Settings screen for the Switch / iiSU / Desktop home layouts.
 *
 * The old glass settings page is kept for the legacy game_desktop layout;
 * new layouts own the whole Settings screen so its palette, surfaces and
 * typography follow the selected layout preset as well as the colour theme. */
#include "ui_settings_layout.h"
#include "app.h"
#include "ui.h"
#include "ui_glass_components.h"
#include "layout.h"
#include "layout_home_util.h"
#include "theme.h"
#include "i18n.h"
#include "audio.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef struct { App *app; int index; } SetCtx;

typedef struct {
    int style;
    uint32_t bg, panel, rail, row_sel, text, muted, accent, line;
    uint32_t border;
    lv_opa_t border_opa;
    lv_opa_t panel_opa;
    int style_label;
} SetSkin;

static void set_free_ctx(lv_event_t *e) { free(lv_event_get_user_data(e)); }

bool ui_settings_layout_active(App *app)
{
    if (!app) return false;
    const LayoutPlugin *plugin = layout_find(theme_style()->layout);
    return plugin && plugin->settings_build != NULL;
}

static void skin_for(App *app, int style, SetSkin *k)
{
    HomeColors c;
    lh_colors(&c);
    memset(k, 0, sizeof(*k));
    k->style = style;
    if (style == 1) { /* iiSU */
        bool light = PAL.is_light;
        int opacity = app ? app->config.glass_opacity : 70;
        int tint = app ? app->config.glass_tint : 0;
        bool outline = app ? app->config.glass_outline : true;
        k->bg = light ? 0xFFE6F0FF : 0xFF070C1A;
        k->panel = lh_glass_tint_panel(light ? 0xFFFFFFFF : 0xFF111A31,
                                       tint, light);
        k->rail = k->panel;
        k->text = light ? 0xFF172033 : 0xFFFFFFFF;
        k->muted = light ? 0xFF586780 : 0xFFAEBBD6;
        k->accent = light ? 0xFF2E9BFF : 0xFF63D8FF;
        k->line = light ? 0xFFC9D8F0 : 0xFF344466;
        k->border = 0xFFFFFFFF;
        k->border_opa = outline ? (light ? 235 : 64) : 0;
        k->panel_opa = (lv_opa_t)lh_glass_alpha(opacity);
        k->row_sel = k->accent;
        k->style_label = 1;
    } else { /* Switch */
        k->bg = c.bg;
        k->panel = c.card;
        k->rail = c.card;
        k->text = c.text;
        k->muted = c.muted;
        k->accent = c.accent;
        k->line = c.line;
        k->border = c.line;
        k->border_opa = 170;
        k->panel_opa = LV_OPA_COVER;
        k->row_sel = c.accent;
        k->style_label = 0;
    }
}

static int settings_style_for(const ThemeStyle *st)
{
    const char *e = st ? st->layout_ui.home_engine : NULL;
    if (e && strcmp(e, "iisu") == 0) return 1;
    const char *id = st ? st->layout : NULL;
    if (id && strcmp(id, "iisu_home") == 0) return 1;
    return 0;
}

/* Replicates ui_build_settings()'s return-from-licence row fix-up. */
static bool g_themed_license_was_open;

static void themed_precheck(App *app)
{
    if (app->settings_license) {
        g_themed_license_was_open = true;
    } else if (g_themed_license_was_open) {
        g_themed_license_was_open = false;
        if (app->settings_cat == 5 && !app->settings_about) {
            app->settings_row = 6;
            app->settings_on_rail = false;
        }
    }
}

static void themed_rail_clicked(lv_event_t *e)
{
    SetCtx *ctx = lv_event_get_user_data(e);
    if (!ctx || !ctx->app) return;
    App *app = ctx->app;
    app->settings_cat = ctx->index;
    app->settings_row = 0;
    app->settings_page = 0;
    app->settings_on_rail = false;
    app->settings_about = false;
    app->settings_license = false;
    app_settings_category_entered(app, app->settings_cat);
    audio_play(SND_NAV);
    app_rebuild(app);
}

static void themed_row_clicked(lv_event_t *e)
{
    SetCtx *ctx = lv_event_get_user_data(e);
    if (!ctx || !ctx->app) return;
    App *app = ctx->app;
    app->settings_on_rail = false;
    app->settings_row = ctx->index;
    ui_update_settings(app);
    if (ctx->index >= 0 && ctx->index < app->ui.settings_row_count &&
        app->ui.settings_rows[ctx->index])
        ui_focus_rainbow_animate(app->ui.settings_rows[ctx->index]);
    app_settings_activate(app, ctx->index);
    if (app->modal == MODAL_CHOICE && app->choice_purpose == CHOICE_TIMEZONE) {
        int cur = app_timezone_current_option(app);
        if (cur >= 0 && cur != app->choice_focus) {
            app->choice_focus = cur;
            ui_refresh_modal(app);
        }
    }
}

static void themed_submenu_clicked(lv_event_t *e)
{
    SetCtx *ctx = lv_event_get_user_data(e);
    if (!ctx || !ctx->app) return;
    app_settings_submenu_click(ctx->app, ctx->index);
}

static lv_obj_t *add_scroll_area(lv_obj_t *parent, int x, int y, int w, int h)
{
    lv_obj_t *list = lv_obj_create(parent);
    lv_obj_remove_style_all(list);
    lv_obj_set_pos(list, x, y);
    lv_obj_set_size(list, w, h);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    ui_scrollbar_style(list);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);
    return list;
}

void ui_settings_layout_build(App *app, int style)
{
    if (!app) return;
    themed_precheck(app);

    lv_obj_t *root;
    int W, H;
    lh_home_prepare(app, &root, &W, &H);
    float U = lh_layout_scale(app, H);
    SetSkin k;
    skin_for(app, style, &k);

    app->ui.settings_row_count = 0;
    app->ui.settings_rail_count = 0;
    app->ui.settings_title = NULL;
    app->ui.settings_subtitle = NULL;
    app->ui.settings_hint_label = NULL;
    app->ui.settings_license_body = NULL;
    app->ui.settings_about_body = NULL;
    memset(app->ui.settings_rows, 0, sizeof(app->ui.settings_rows));
    memset(app->ui.settings_rail, 0, sizeof(app->ui.settings_rail));
    memset(app->ui.settings_rail_labels, 0, sizeof(app->ui.settings_rail_labels));

    int pad = lh_px(42 * U);
    int top_h = lh_px(112 * U);
    if (top_h < 56) top_h = 56;

    /* Full-screen base surface.  iiSU gets a soft blue-violet gradient with
     * floating accent orbs behind the translucent glass panels. */
    lv_obj_t *base = lh_box(root, 0, 0, W, H, 0, k.bg, LV_OPA_COVER);
    if (style == 1) {
        lv_obj_set_style_bg_grad_color(
            base, lv_color_hex(PAL.is_light ? 0xFFD6E6FF : 0xFF111B38), 0);
        lv_obj_set_style_bg_grad_dir(base, LV_GRAD_DIR_VER, 0);
        lh_draw_wallpaper(app, root, W, H, app->config.bg_dim, true);
    }

    const char *subtitle = NULL;
    const char *cat_name = app->settings_license ? "开源许可" :
                           (app->settings_about ? "关于本机" :
                            (app->settings_submenu >= 0
                                 ? app->settings_submenu_title
                                 : app_settings_category_name(app->settings_cat,
                                                              &subtitle)));
    if (app->settings_license) subtitle = "GPL-3.0-or-later 与第三方组件";
    else if (app->settings_about) subtitle = "版本与系统信息";
    else if (app->settings_submenu >= 0)
        app_settings_category_name(app->settings_cat, &subtitle);

    /* Flat title bar with key hints on the right (all layout styles). */
    lh_label(root, tr("设置"), FONT_XL, k.text, 255, pad, 0,
             W / 2, top_h, LV_TEXT_ALIGN_LEFT);
    app->ui.settings_hint_label = lh_label(root, "", FONT_MD, k.muted, 230,
                                           W / 2, 0, W - pad - W / 2, top_h,
                                           LV_TEXT_ALIGN_RIGHT);
    if (style != 1)
        lh_box(root, pad, top_h - 1, W - pad * 2, 1, 0, k.line, 160);

    int content_y = top_h + lh_px(14 * U);
    int content_bottom = H - lh_px(14 * U);
    int content_h = content_bottom - content_y;
    if (content_h < 120) content_h = 120;
    int gap = lh_px(22 * U);
    int rail_w = (int)((float)W * 0.21f);
    if (rail_w < lh_px(230 * U)) rail_w = lh_px(230 * U);
    if (rail_w > lh_px(380 * U)) rail_w = lh_px(380 * U);
    if (rail_w > W / 3) rail_w = W / 3;
    int panel_x = pad + rail_w + gap;
    int panel_w = W - pad - panel_x;
    if (panel_w < 200) panel_w = W - pad * 2;

    int radius = lh_px(style == 1 ? 32 * U : 28 * U);
    lv_obj_t *rail = lh_box(root, pad, content_y, rail_w, content_h, radius,
                            k.rail, k.panel_opa);
    lv_obj_set_style_border_width(rail, style == 1 ? 2 : 1, 0);
    lv_obj_set_style_border_color(rail, lv_color_hex(k.border), 0);
    lv_obj_set_style_border_opa(rail, k.border_opa, 0);
    if (style == 1) {
        lv_obj_set_style_shadow_width(rail, lh_px(26 * U), 0);
        lv_obj_set_style_shadow_color(rail, lv_color_hex(0x000000), 0);
        lv_obj_set_style_shadow_opa(rail, PAL.is_light ? 45 : 90, 0);
        lv_obj_set_style_shadow_offset_y(rail, lh_px(6 * U), 0);
    }

    int cats = app_settings_rail_count();
    int rp = lh_px(16 * U);
    int rgap = lh_px(10 * U);
    int rh = lh_px(80 * U);
    int max_rh = (content_h - rp * 2 - rgap * (cats > 0 ? cats - 1 : 0)) /
                 (cats > 0 ? cats : 1);
    if (rh > max_rh) rh = max_rh;
    if (rh < lv_font_get_line_height(FONT_LG) + lh_px(16 * U))
        rh = lv_font_get_line_height(FONT_LG) + lh_px(16 * U);
    for (int i = 0; i < cats && i < 16; i++) {
        int cat = app_settings_rail_cat(i);
        const char *sub = NULL;
        const char *name = app_settings_category_name(cat, &sub);
        int ry = rp + i * (rh + rgap);
        lv_obj_t *row = lh_box(rail, rp, ry, rail_w - rp * 2, rh,
                               lh_px(18 * U), k.accent, LV_OPA_TRANSP);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        SetCtx *ctx = malloc(sizeof(*ctx));
        if (ctx) {
            ctx->app = app;
            ctx->index = cat;
            lv_obj_add_event_cb(row, themed_rail_clicked, LV_EVENT_CLICKED, ctx);
            lv_obj_add_event_cb(row, set_free_ctx, LV_EVENT_DELETE, ctx);
        }
        lv_obj_t *lbl = lh_label(row, name, FONT_LG, k.text, 255,
                                 lh_px(24 * U), 0, rail_w - rp * 2 - lh_px(40 * U),
                                 rh, LV_TEXT_ALIGN_LEFT);
        app->ui.settings_rail[app->ui.settings_rail_count] = row;
        app->ui.settings_rail_labels[app->ui.settings_rail_count] = lbl;
        app->ui.settings_rail_count++;
    }

    lv_obj_t *panel = lh_box(root, panel_x, content_y, panel_w, content_h, radius,
                             k.panel, k.panel_opa);
    lv_obj_set_style_border_width(panel, style == 1 ? 2 : 1, 0);
    lv_obj_set_style_border_color(panel, lv_color_hex(k.border), 0);
    lv_obj_set_style_border_opa(panel, k.border_opa, 0);
    if (style == 1) {
        lv_obj_set_style_shadow_width(panel, lh_px(28 * U), 0);
        lv_obj_set_style_shadow_color(panel, lv_color_hex(0x000000), 0);
        lv_obj_set_style_shadow_opa(panel, PAL.is_light ? 45 : 95, 0);
        lv_obj_set_style_shadow_offset_y(panel, lh_px(6 * U), 0);
    }
    lv_obj_set_style_clip_corner(panel, true, 0);

    int inner = lh_px(34 * U);
    int title_h = lv_font_get_line_height(FONT_XL) + lh_px(6 * U);
    int sub_h = lv_font_get_line_height(FONT_SM) + lh_px(4 * U);
    int header_h = lh_px(18 * U) + title_h + lh_px(4 * U) + sub_h + lh_px(16 * U);
    app->ui.settings_title = lh_label(panel, cat_name, FONT_XL, k.text, 255,
                                      inner, lh_px(16 * U), panel_w - inner * 2,
                                      title_h, LV_TEXT_ALIGN_LEFT);
    app->ui.settings_subtitle = lh_label(panel, subtitle ? subtitle : "",
                                         FONT_SM, k.muted, 215, inner,
                                         lh_px(16 * U) + title_h + lh_px(4 * U),
                                         panel_w - inner * 2, sub_h,
                                         LV_TEXT_ALIGN_LEFT);
    lh_box(panel, inner, header_h, panel_w - inner * 2, 1, 0, k.line, 140);

    int body_y = header_h + lh_px(14 * U);
    int body_h = content_h - body_y - lh_px(14 * U);
    if (body_h < 60) body_h = 60;
    int body_w = panel_w - inner * 2;

    int total = 0;
    app_settings_rows(app, &total);
    int max_rows = (int)(sizeof(app->ui.settings_rows) /
                         sizeof(app->ui.settings_rows[0]));
    if (total > max_rows) total = max_rows;
    app->settings_page = 0;

    if (app->settings_license || app->settings_about) {
        lv_obj_t *body = add_scroll_area(panel, inner, body_y, body_w, body_h);
        int text_w = body_w - lh_px(20 * U);
        int text_line = FONT_MD->line_height;
        lv_obj_t *text = lh_label(body, "", FONT_MD, k.text, 235, 0, 0,
                                  text_w, text_line, LV_TEXT_ALIGN_LEFT);
        /* lh_label centres a fixed-height label; long document pages need
         * their own top-left anchored, scroll-height label. */
        lv_obj_set_pos(text, 0, 0);
        lv_obj_set_size(text, text_w, lh_px(1800 * U));
        lv_obj_set_style_text_opa(text, 235, 0);
        lv_label_set_long_mode(text, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_line_space(text, 4, 0);
        if (app->settings_license) {
            lv_label_set_text(text, tr(ui_settings_license_text()));
            app->ui.settings_license_body = body;
        } else {
            char buf[4096];
            ui_settings_sysinfo_text(app, buf, sizeof(buf));
            lv_label_set_text(text, buf);
            app->ui.settings_about_body = body;
        }
    } else if (app->settings_submenu >= 0) {
        int sub_n = app_settings_submenu_count(app);
        if (sub_n < 0) sub_n = 0;
        if (sub_n > 64) sub_n = 64;
        lv_obj_t *list = add_scroll_area(panel, inner, body_y, body_w, body_h);
        int row_h = lv_font_get_line_height(FONT_LG) + lh_px(34 * U);
        if (row_h < lh_px(56 * U)) row_h = lh_px(56 * U);
        int row_w = body_w - lh_px(8 * U);
        int row_hh = row_h - lh_px(6 * U);
        for (int i = 0; i < sub_n; i++) {
            int ry = i * row_h;
            lv_obj_t *r = lh_box(list, 0, ry, row_w, row_hh, lh_px(14 * U),
                                 k.row_sel, LV_OPA_TRANSP);
            lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
            SetCtx *ctx = malloc(sizeof(*ctx));
            if (ctx) {
                ctx->app = app;
                ctx->index = i;
                lv_obj_add_event_cb(r, themed_submenu_clicked,
                                    LV_EVENT_CLICKED, ctx);
                lv_obj_add_event_cb(r, set_free_ctx, LV_EVENT_DELETE, ctx);
            }
            bool armdeck_list = app->settings_submenu == CHOICE_ARMDECK_UPDATES;
            int label_pct = armdeck_list ? 52 : 64;
            lv_obj_t *tl = lh_label(r, app_settings_submenu_option_label(app, i), FONT_LG,
                                    k.text, 255, lh_px(18 * U), 0,
                                    row_w * label_pct / 100, row_hh,
                                    LV_TEXT_ALIGN_LEFT);
            lv_label_set_long_mode(tl, LV_LABEL_LONG_DOT);
            const char *note = app_settings_submenu_note(app, i);
            if (note && *note) {
                lv_obj_t *nl = lh_label(r, note,
                                        armdeck_list ? FONT_SM : FONT_MD,
                                        k.accent, 235,
                                        row_w * label_pct / 100, 0,
                                        row_w - row_w * label_pct / 100 - lh_px(18 * U),
                                        row_hh, LV_TEXT_ALIGN_RIGHT);
                lv_label_set_long_mode(nl, LV_LABEL_LONG_DOT);
            }
            if (i + 1 < sub_n) {
                lv_obj_t *sep = lh_box(list, lh_px(16 * U),
                                       ry + row_h - 4, body_w - lh_px(36 * U),
                                       1, 0, k.line, 90);
                (void)sep;
            }
            if (app->ui.settings_row_count <
                (int)(sizeof(app->ui.settings_rows) /
                      sizeof(app->ui.settings_rows[0])))
                app->ui.settings_rows[app->ui.settings_row_count++] = r;
        }
        if (sub_n == 0) {
            lv_obj_t *empty = lh_label(list, "没有可用项目", FONT_LG, k.muted,
                                       200, lh_px(18 * U), 0, row_w, row_hh,
                                       LV_TEXT_ALIGN_LEFT);
            (void)empty;
        }
    } else {
        lv_obj_t *list = add_scroll_area(panel, inner, body_y, body_w, body_h);
        int row_h = lv_font_get_line_height(FONT_LG) + lh_px(34 * U);
        if (row_h < lh_px(56 * U)) row_h = lh_px(56 * U);
        int row_hh = row_h - lh_px(6 * U);
        int row_w = body_w - lh_px(8 * U);
        int y_cursor = 0;
        int row = 0;
        while (row < total) {
            const char *gt = app_settings_group_title(app, row);
            int run_end = row + 1;
            while (run_end < total) {
                const char *g2 = app_settings_group_title(app, run_end);
                bool same = (gt && g2) ? strcmp(gt, g2) == 0
                                       : (!gt && !g2);
                if (!same) break;
                run_end++;
            }
            int run_n = run_end - row;
            int card_pad = lh_px(10 * U);
            int title_line = lv_font_get_line_height(FONT_SM);
            int title_h = gt && *gt ? title_line + lh_px(8 * U) : 0;
            int card_top = y_cursor;
            int card_h = card_pad + title_h + run_n * row_h +
                         card_pad - lh_px(6 * U);
            lv_obj_t *card = lh_box(list, 0, card_top, body_w, card_h,
                                    lh_px(22 * U), k.line, 22);
            lv_obj_set_style_border_width(card, 1, 0);
            lv_obj_set_style_border_color(card, lv_color_hex(k.line), 0);
            lv_obj_set_style_border_opa(card, 110, 0);
            lv_obj_remove_flag(card, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_remove_flag(card, LV_OBJ_FLAG_SCROLLABLE);
            if (title_h > 0) {
                lv_obj_t *gl = lh_label(card, gt, FONT_SM, k.muted, 220,
                                        lh_px(20 * U), card_pad,
                                        body_w - lh_px(40 * U), title_line,
                                        LV_TEXT_ALIGN_LEFT);
                lv_label_set_long_mode(gl, LV_LABEL_LONG_DOT);
            }
            int rows_top = card_top + card_pad + title_h;
            for (int i = 0; i < run_n; i++) {
                int ridx = row + i;
                char title[256] = {0}, value[512] = {0};
                int kind = 0;
                app_settings_row_info(app, ridx, title, sizeof(title), value,
                                      sizeof(value), &kind);
                char right[600];
                const char *tail = kind == 1 ? ">" : "";
                if (value[0]) snprintf(right, sizeof(right), "%s  %s", tr(value), tail);
                else snprintf(right, sizeof(right), "%s", tail);
                int ry = rows_top + i * row_h;
                lv_obj_t *r = lh_box(list, lh_px(8 * U), ry, row_w, row_hh,
                                     lh_px(14 * U), k.row_sel, LV_OPA_TRANSP);
                lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
                SetCtx *ctx = malloc(sizeof(*ctx));
                if (ctx) {
                    ctx->app = app;
                    ctx->index = ridx;
                    lv_obj_add_event_cb(r, themed_row_clicked, LV_EVENT_CLICKED, ctx);
                    lv_obj_add_event_cb(r, set_free_ctx, LV_EVENT_DELETE, ctx);
                }
                int rw = row_w;
                lh_label(r, title, FONT_LG, k.text, 255, lh_px(18 * U), 0,
                         rw * 55 / 100, row_hh, LV_TEXT_ALIGN_LEFT);
                lh_label(r, right, FONT_MD,
                         (kind == 3 || kind == 4) ? k.accent : k.muted, 235,
                         rw * 50 / 100, 0,
                         rw - rw * 50 / 100 - lh_px(18 * U),
                         row_hh, LV_TEXT_ALIGN_RIGHT);
                if (kind == 4) {
                    int bw = rw - lh_px(32 * U);
                    int bh = lh_px(4 * U);
                    if (bh < 3) bh = 3;
                    int bx = lh_px(16 * U);
                    int by = row_hh - bh - lh_px(8 * U);
                    lv_obj_t *track = lh_box(r, bx, by, bw, bh, bh / 2,
                                             k.line, 110);
                    lv_obj_t *fill = lh_box(r, bx, by, bw, bh, bh / 2,
                                            k.accent, 255);
                    lv_obj_set_user_data(track, (void *)(intptr_t)bw);
                    lv_obj_remove_flag(track, LV_OBJ_FLAG_CLICKABLE);
                    lv_obj_remove_flag(fill, LV_OBJ_FLAG_CLICKABLE);
                }
                if (i + 1 < run_n) {
                    lv_obj_t *sep = lh_box(list, lh_px(26 * U),
                                           ry + row_h - 4,
                                           row_w - lh_px(36 * U),
                                           1, 0, k.line, 85);
                    (void)sep;
                }
                if (app->ui.settings_row_count <
                    (int)(sizeof(app->ui.settings_rows) /
                          sizeof(app->ui.settings_rows[0])))
                    app->ui.settings_rows[app->ui.settings_row_count++] = r;
            }
            y_cursor = card_top + card_h + lh_px(12 * U);
            row = run_end;
        }
        if (total == 0) {
            lh_label(list, "这个分类暂时没有可调整的项目。", FONT_LG, k.muted,
                     230, 0, 0, body_w, row_h, LV_TEXT_ALIGN_LEFT);
        }
    }

    ui_settings_layout_update(app);
}

void ui_settings_layout_update(App *app)
{
    if (!app) return;
    if (app->config.volume < 0 || app->config.volume > 100) {
        app->config.volume = app->config.volume < 0 ? 0 : 100;
        audio_set_volume(app->config.volume);
        app_save_settings(app);
    }
    if (!app->ui.root) return;
    if (app->ui.settings_hint_label && lv_obj_is_valid(app->ui.settings_hint_label)) {
        char hintbuf[160] = "";
        if (app->settings_license || app->settings_about)
            ui_button_hint(app, hintbuf, sizeof(hintbuf), "{B} 返回");
        else if (app->settings_submenu >= 0)
            ui_button_hint(app, hintbuf, sizeof(hintbuf),
                           "{A} 确认 / {B} 返回");
        else if (app->settings_on_rail)
            ui_button_hint(app, hintbuf, sizeof(hintbuf),
                           app->layout.w < 600 ? "{A} 进入" : "{A} 进入 / {B} 返回");
        else
            ui_button_hint(app, hintbuf, sizeof(hintbuf),
                           "{A} 选择 / {B} 返回");
        const char *cur_hint = lv_label_get_text(app->ui.settings_hint_label);
        if (!cur_hint || strcmp(cur_hint, hintbuf) != 0)
            lv_label_set_text(app->ui.settings_hint_label, hintbuf);
    }

    SetSkin sk;
    skin_for(app, settings_style_for(theme_style()), &sk);
    for (int i = 0; i < app->ui.settings_rail_count; i++) {
        bool sel = app_settings_rail_cat(i) == app->settings_cat;
        lv_obj_t *row = app->ui.settings_rail[i];
        if (!row || !lv_obj_is_valid(row)) continue;
        bool rail_focus = sel && app->settings_on_rail;
        /* Only the flowing focus ring marks focus: no extra blue fill. */
        if (lv_obj_get_style_bg_opa(row, 0) != 0)
            lv_obj_set_style_bg_opa(row, 0, 0);
        ui_set_focus_ring(row, rail_focus, ui_focus_accent(i));
        lv_obj_t *lbl = app->ui.settings_rail_labels[i];
        if (lbl && app->ui.root) {
            lv_color_t want = lv_color_hex(sk.text);
            if (!lv_color_eq(lv_obj_get_style_text_color(lbl, 0), want))
                lv_obj_set_style_text_color(lbl, want, 0);
        }
    }

    if (app->settings_submenu >= 0) {
        int focus = app->settings_submenu_focus;
        for (int i = 0; i < app->ui.settings_row_count; i++) {
            lv_obj_t *row = app->ui.settings_rows[i];
            if (!row || !lv_obj_is_valid(row)) continue;
            bool sel = i == focus;
            if (lv_obj_get_style_bg_opa(row, 0) != 0)
                lv_obj_set_style_bg_opa(row, 0, 0);
            ui_set_focus_ring(row, sel,
                              ui_focus_accent(app->settings_cat * 100 + i));
            if (sel) ui_scroll_into_view(row, false);
        }
        if (focus >= 0 && focus < app->ui.settings_row_count &&
            app->ui.settings_rows[focus])
            ui_report_focus_widget(app->ui.settings_rows[focus]);
        return;
    }

    for (int i = 0; i < app->ui.settings_row_count; i++) {
        lv_obj_t *row = app->ui.settings_rows[i];
        if (!row || !lv_obj_is_valid(row)) continue;
        bool sel = !app->settings_on_rail && app->settings_row == i;
        char title[256] = {0}, value[512] = {0};
        int kind = 0;
        if (!app_settings_row_info(app, i, title, sizeof(title), value,
                                   sizeof(value), &kind))
            continue;
        bool slider_active = kind == 4 && app->settings_adjust_row == i;
        lv_opa_t row_opa = slider_active ? 34 : 0;
        if (lv_obj_get_style_bg_opa(row, 0) != row_opa) {
            if (slider_active) {
                lv_color_t want_bg = lv_color_hex(sk.accent);
                if (!lv_color_eq(lv_obj_get_style_bg_color(row, 0), want_bg))
                    lv_obj_set_style_bg_color(row, want_bg, 0);
            }
            lv_obj_set_style_bg_opa(row, row_opa, 0);
        }
        ui_set_focus_ring(row, sel, ui_focus_accent(app->settings_cat * 100 + i));
        char right[600];
        const char *tail = kind == 1 ? ">" : "";
        if (value[0]) snprintf(right, sizeof(right), "%s  %s", tr(value), tail);
        else snprintf(right, sizeof(right), "%s", tail);
        int seen = 0;
        uint32_t nch = lv_obj_get_child_count(row);
        for (uint32_t k = 0; k < nch; k++) {
            lv_obj_t *ch = lv_obj_get_child(row, (int32_t)k);
            if (!ch || !lv_obj_check_type(ch, &lv_label_class)) continue;
            const char *want = seen == 0 ? tr(title) : right;
            const char *cur = lv_label_get_text(ch);
            if (!cur || strcmp(cur, want) != 0)
                lv_label_set_text(ch, want);
            if (seen == 1) break;
            seen++;
        }
        if (kind == 4) {
            int pct = app_settings_slider_value(app, i);
            uint32_t nch = lv_obj_get_child_count(row);
            if (nch >= 4) {
                lv_obj_t *track = lv_obj_get_child(row, 2);
                lv_obj_t *fill = lv_obj_get_child(row, 3);
                if (track && fill && lv_obj_check_type(track, &lv_obj_class) &&
                    lv_obj_check_type(fill, &lv_obj_class)) {
                    int tw = (int)(intptr_t)lv_obj_get_user_data(track);
                    if (tw <= 0) tw = lv_obj_get_width(track);
                    int fw = pct < 0 ? 0 : tw * pct / 100;
                    if (pct >= 0 && fw < 4) fw = 4;
                    if (fw < 1) fw = 1;
                    if (lv_obj_get_width(fill) != fw)
                        lv_obj_set_width(fill, fw);
                    lv_opa_t fopa = pct < 0 ? 0 : 255;
                    lv_opa_t topa = pct < 0 ? 0 : 110;
                    if (lv_obj_get_style_bg_opa(fill, 0) != fopa)
                        lv_obj_set_style_bg_opa(fill, fopa, 0);
                    if (lv_obj_get_style_bg_opa(track, 0) != topa)
                        lv_obj_set_style_bg_opa(track, topa, 0);
                }
            }
        }
        if (sel) ui_scroll_into_view(row, false);
    }

    if (app->settings_on_rail) {
        int idx = app_settings_rail_index(app->settings_cat);
        if (idx >= 0 && idx < app->ui.settings_rail_count &&
            app->ui.settings_rail[idx]) {
            ui_report_focus_widget(app->ui.settings_rail[idx]);
            ui_scroll_into_view(app->ui.settings_rail[idx], false);
        }
    } else if (!app->settings_license && !app->settings_about &&
               app->settings_row >= 0 &&
               app->settings_row < app->ui.settings_row_count &&
               app->ui.settings_rows[app->settings_row]) {
        ui_report_focus_widget(app->ui.settings_rows[app->settings_row]);
    }
}

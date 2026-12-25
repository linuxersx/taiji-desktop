// SPDX-License-Identifier: GPL-3.0-or-later
#include "app.h"
#include "ui_glass_components.h"
#include "ui_glass_backdrop.h"
#include "i18n.h"
#include "theme.h"
#include "ui_settings_layout.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/statvfs.h>
#include <sys/utsname.h>

typedef struct { App *app; int index; } SetClickCtx;

/* app.c returns from the licence page with settings_row=3, although the
 * licence row is row 5.  Restore the correct row on the next normal build. */
static bool s_license_was_open;

/* Settings list scroll retention: selecting/toggling an option used to call
 * app_rebuild(), which recreated the list at y=0 and then scrolled the active
 * row into view — the page visibly jumped ("bounced") and lost the user's
 * position.  Remember the rows viewport offset per category and restore it
 * after every rebuild. */
static lv_obj_t *g_set_rows_list;
static int g_set_rows_scroll_y;
static int g_set_rows_cat = -1;

static void free_ctx(lv_event_t *e) { free(lv_event_get_user_data(e)); }

static void scroll_settled(lv_event_t *e)
{
    lv_obj_t *obj = lv_event_get_target(e);
    if (obj == g_set_rows_list) {
        int y = (int)lv_obj_get_scroll_y(obj);
        if (y >= 0) g_set_rows_scroll_y = y;
    }
    lv_obj_invalidate(obj);
    backdrop_live_invalidate();
    if (lv_event_get_code(e) == LV_EVENT_SCROLL_END) {
        lv_obj_t *parent = lv_obj_get_parent(obj);
        if (parent) lv_obj_invalidate(parent);
    }
}


static void rail_clicked(lv_event_t *e)
{
    SetClickCtx *ctx = lv_event_get_user_data(e);
    if (!ctx) return;
    App *app = ctx->app;
    app->settings_cat = ctx->index;
    app->settings_row = 0;
    app->settings_page = 0;
    app->settings_on_rail = false;
    app_settings_category_entered(app, app->settings_cat);
    app_rebuild(app);
    audio_play(SND_NAV);
}

static void row_clicked(lv_event_t *e)
{
    SetClickCtx *ctx = lv_event_get_user_data(e);
    if (!ctx) return;
    App *app = ctx->app;
    if (app->settings_submenu >= 0) {
        app->settings_submenu_focus = ctx->index;
        ui_update_settings(app);
        if (ctx->index >= 0 && ctx->index < app->ui.settings_row_count &&
            app->ui.settings_rows[ctx->index])
            ui_focus_rainbow_animate(app->ui.settings_rows[ctx->index]);
        app_settings_submenu_click(app, ctx->index);
        return;
    }
    app->settings_on_rail = false;
    app->settings_row = ctx->index;
    ui_update_settings(app);
    if (ctx->index >= 0 && ctx->index < app->ui.settings_row_count &&
        app->ui.settings_rows[ctx->index])
        ui_focus_rainbow_animate(app->ui.settings_rows[ctx->index]);

    app_settings_activate(app, app->settings_row);

    /* Touch path: open the time-zone list on the current zone instead of the
     * first entry.  (The keyboard path is owned by app.c.) */
    if (app->modal == MODAL_CHOICE && app->choice_purpose == CHOICE_TIMEZONE) {
        int cur = app_timezone_current_option(app);
        if (cur >= 0 && cur != app->choice_focus) {
            app->choice_focus = cur;
            ui_refresh_modal(app);
        }
    }
}

static void back_clicked(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (app && app->settings_submenu >= 0) {
        app_settings_submenu_back(app);
        return;
    }
    app_goto_screen(app, SCREEN_HOME);
    audio_play(SND_BACK);
}

static bool fs_space(const char *path, char *used, size_t used_n,
                     char *total, size_t total_n, char *free_out, size_t free_n)
{
    struct statvfs st;
    if (statvfs(path, &st) != 0 || st.f_blocks == 0) return false;
    off_t total_b = (off_t)st.f_blocks * (off_t)st.f_frsize;
    off_t free_b = (off_t)st.f_bavail * (off_t)st.f_frsize;
    off_t used_b = total_b - free_b;
    if (used_b < 0) used_b = 0;
    fs_format_size(used_b, used, used_n);
    fs_format_size(total_b, total, total_n);
    fs_format_size(free_b, free_out, free_n);
    return true;
}

const char *ui_settings_license_text(void)
{
    return
        "本项目代码与自有素材以 GPL-3.0-or-later 分发。\n"
        "Copyright (C) 2026 the Taiji Desktop project authors.\n\n"
        "完整许可证文本见安装目录：\n"
        "/usr/share/licenses/taiji/LICENSE\n\n"
        "第三方组件\n"
        "--------------------------------\n"
        "LVGL 9.6：MIT\n"
        "librime：BSD-3-Clause（运行时动态加载）\n"
        "SDL2：zlib\n"
        "libpng：libpng/zlib\n"
        "GLib / GIO：LGPL-2.1-or-later（动态链接）\n"
        "Wayland 与协议代码：MIT\n"
        "ZCOOL QingKe HuangYou 字体：SIL OFL 1.1\n"
        "uMTP-Responder：GPLv3（独立可执行文件）\n\n"
        "素材说明\n"
        "--------------------------------\n"
        "平台图标、音效和启动图是项目自有素材，随本项目以 GPL-3.0-or-later 授权。\n"
        "平台名称与图标属于各自厂商的商标，仅用于识别模拟平台。\n"
        "本项目与任何主机厂商无关联，也未获得其背书或赞助。\n\n"
        "uMTP-Responder 的完整对应源码随本项目提供，位于：\n"
        "third_party/umtp-responder\n";
}

void ui_settings_sysinfo_text(App *app, char *out, size_t out_size)
{
    unsigned long mem_total = 0, mem_avail = 0;
    FILE *f = fopen("/proc/meminfo", "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f)) {
            if (strncmp(line, "MemTotal:", 9) == 0)
                sscanf(line + 9, "%lu", &mem_total);
            else if (strncmp(line, "MemAvailable:", 13) == 0)
                sscanf(line + 13, "%lu", &mem_avail);
        }
        fclose(f);
    }
    char mem_used[32] = "-", mem_all[32] = "-";
    if (mem_total > 0) {
        unsigned long used = mem_total > mem_avail ? mem_total - mem_avail : 0;
        fs_format_size((off_t)used * 1024, mem_used, sizeof(mem_used));
        fs_format_size((off_t)mem_total * 1024, mem_all, sizeof(mem_all));
    }
    char root_used[32] = "-", root_total[32] = "-", root_free[32] = "-";
    fs_space("/", root_used, sizeof(root_used), root_total, sizeof(root_total),
             root_free, sizeof(root_free));

    char sd_line[640] = "未检测到";
    FILE *m = fopen("/proc/mounts", "r");
    if (m) {
        char dev[256], mp[512], type[64], opts[256];
        while (fscanf(m, "%255s %511s %63s %255s %*d %*d", dev, mp, type, opts) == 4) {
            if (strncmp(mp, "/run/media/", 11) != 0 &&
                strncmp(mp, "/media/", 7) != 0 &&
                strncmp(mp, "/mnt/", 5) != 0) continue;
            char su[32], st[32], sf[32];
            if (fs_space(mp, su, sizeof(su), st, sizeof(st), sf, sizeof(sf))) {
                snprintf(sd_line, sizeof(sd_line), "%s  已用 %s / %s，可用 %s",
                         mp, su, st, sf);
                break;
            }
        }
        fclose(m);
    }

    struct utsname u;
    memset(&u, 0, sizeof(u));
    uname(&u);
    char model[160] = "未知机型";
    const char *model_paths[] = {
        "/sys/firmware/devicetree/base/model",
        "/proc/device-tree/model"
    };
    for (size_t mi = 0; mi < sizeof(model_paths) / sizeof(model_paths[0]); mi++) {
        FILE *mf = fopen(model_paths[mi], "rb");
        if (!mf) continue;
        size_t got = fread(model, 1, sizeof(model) - 1, mf);
        fclose(mf);
        model[got] = '\0';
        model[strcspn(model, "\r\n")] = '\0';
        size_t ml = strlen(model);
        while (ml > 0 && (unsigned char)model[ml - 1] < 32) model[--ml] = '\0';
        if (model[0]) break;
        snprintf(model, sizeof(model), "未知机型");
    }
    char osname[256] = "未知系统";
    FILE *osf = fopen("/etc/os-release", "r");
    if (osf) {
        char line[256];
        while (fgets(line, sizeof(line), osf)) {
            if (strncmp(line, "PRETTY_NAME=", 12) != 0) continue;
            char *v = line + 12;
            while (*v == '"' || *v == '\'') v++;
            v[strcspn(v, "\r\n\"")] = '\0';
            snprintf(osname, sizeof(osname), "%s", v);
            break;
        }
        fclose(osf);
    }
    const char *session = getenv("TAIJI_SESSION_MODE");
    if (!session || !*session) session = "桌面";

#ifndef TAIJI_VERSION
#define TAIJI_VERSION "1.0.0"
#endif
    int disp_w = 0, disp_h = 0, lay_w = 0, lay_h = 0;
    ui_real_display_size(&disp_w, &disp_h);
    ui_real_layout_size(&lay_w, &lay_h);
    if (disp_w <= 0 || disp_h <= 0) {
        disp_w = app->backend.width;
        disp_h = app->backend.height;
    }
    if (lay_w <= 0 || lay_h <= 0) {
        lay_w = app->layout.w;
        lay_h = app->layout.h;
    }
    snprintf(out, out_size,
             "太极 / Taiji " TAIJI_VERSION "\n"
             "许可证：GPL-3.0-or-later\n"
             "LVGL 9.6 + SDL2\n\n"
             "系统：%s\n"
             "机型：%s\n"
             "设备：%s\n"
             "分辨率：%dx%d  界面：%dx%d\n"
             "渲染器：%s\n"
             "会话：%s\n\n"
             "内存：已用 %s / 共 %s\n"
             "系统存储：已用 %s / 共 %s\n"
             "SD 卡：%s\n\n"
             "内核：%s %s\n",
             osname, model,
             u.nodename[0] ? u.nodename : "未知",
             disp_w, disp_h, lay_w, lay_h,
             app->renderer_name[0] ? app->renderer_name : "自动",
             session,
             mem_used, mem_all, root_used, root_total, sd_line,
             u.sysname[0] ? u.sysname : "Linux",
             u.release[0] ? u.release : "-");
}

extern bool g_embedded_page;
void ui_build_settings(App *app)
{
    ui_screen_background(app, NULL, PAL.accent);

    if (app->settings_license) {
        s_license_was_open = true;
    } else if (s_license_was_open) {
        s_license_was_open = false;
        if (app->settings_cat == 5 && !app->settings_about) {
            app->settings_row = 6;
            app->settings_on_rail = false;
        }
    }

    UiLayout *L = &app->layout;
    int g_rail_phys_h = ui_scale_y(L->rail_h);
    bool compact = ui_embedded_compact();
    int side_gap = ui_clamp(L->w * 12 / 1000, 6, 24);
    if (compact) {
        L->rail_w = ui_clamp((int)(L->w * 0.30f), 84, 150);
        L->rail_h = L->footer_y - L->rail_y;
        L->settings_panel_h = L->footer_y - L->settings_panel_y;
    }
    /* Full-height rail: rows scroll inside it instead of the panel shrinking. */
    int rail_h = L->rail_h;
    /* Flush with the content panel's left edge (the embedded slot is inset by
     * ~18 px; compensate so the rail sits 6 px from the glass border). */
    int inner_left = lv_obj_get_x(app->ui.root);
    int rail_x = -inner_left + ui_embed_pad();
    if (rail_x > 0) rail_x = 0;
    int panel_x = L->rail_w + side_gap;
    int panel_w = L->w - panel_x - L->pad;
    if (panel_w < 80) panel_w = 80;
    /* Left category rail.  Size it once, exactly as tall as the embedded
     * content slot, so it lines up with the third-level panel on both edges;
     * its shadow breathes in the slot's reserved bottom room. */
    g_rail_phys_h = app->backend.height;
    if (g_rail_phys_h < 60) g_rail_phys_h = 60;
    rail_h = ui_unscale_y(g_rail_phys_h);
    lv_obj_t *rail = ui_comp_card(app->ui.root, rail_x, L->rail_y, L->rail_w, rail_h, 18);
    /* Snap the rail to 6 px from the content panel's left border, using
     * absolute coordinates so the draw-scale cannot shift it again. */
    lv_obj_update_layout(rail);
    {
        lv_area_t ra, pa;
        lv_obj_get_coords(rail, &ra);
        lv_obj_t *parent_panel = lv_obj_get_parent(lv_obj_get_parent(rail));
        if (parent_panel) {
            lv_obj_get_coords(parent_panel, &pa);
            int dx = (pa.x1 + ui_embed_pad()) - ra.x1;
            if (dx != 0) lv_obj_set_x(rail, lv_obj_get_x(rail) + dx);
            int dy = (pa.y1 + ui_embed_pad()) - ra.y1;
            if (dy != 0) lv_obj_set_y(rail, lv_obj_get_y(rail) + dy);
        }
    }
    lv_obj_set_style_bg_opa(rail, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(rail, 1, 0);
    lv_obj_set_style_border_color(rail, lv_color_hex(PAL.border), 0);
    lv_obj_set_style_pad_all(rail, 0, 0);
    lv_obj_remove_flag(rail, LV_OBJ_FLAG_SCROLLABLE);
    /* Keep the frosted background fixed; scroll an inner viewport. */
    lv_obj_t *rail_sc = lv_obj_create(rail);
    lv_obj_remove_style_all(rail_sc);
    lv_obj_set_pos(rail_sc, 0, 0);
    {
        /* Whole rows only: the rail never clips a glyph at rest. */
        int top = ui_scale_y(8);
        int pitch = ui_scale_y(L->rail_row_h + L->rail_gap);
        int rows = (g_rail_phys_h - top) / pitch;
        if (rows < 1) rows = 1;
        int vis = top + rows * pitch;
        if (vis > g_rail_phys_h) vis = g_rail_phys_h;
        lv_obj_set_size(rail_sc, ui_scale_x(L->rail_w), vis);
    }
    lv_obj_set_style_bg_opa(rail_sc, LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(rail_sc, 18, 0);
    lv_obj_set_style_clip_corner(rail_sc, true, 0);
    lv_obj_set_style_pad_bottom(rail_sc, 14, 0);
    lv_obj_set_scroll_dir(rail_sc, LV_DIR_VER);
    ui_scrollbar_style(rail_sc);
    lv_obj_add_flag(rail_sc, LV_OBJ_FLAG_SCROLLABLE);
    app->ui.settings_rail_count = 0;
    int cats = app_settings_rail_count();
    if (getenv("TGD_RAIL_PROBE"))
        fprintf(stderr, "[rail] settings h=%d row_h=%d gap=%d visible=%d rows=%d\n",
                rail_h, L->rail_row_h, L->rail_gap,
                (rail_h - 16 + L->rail_gap) / (L->rail_row_h + L->rail_gap),
                cats);
    int rail_rh = ui_clamp(L->rail_row_h + 6, 36, 62);
    int rail_gap = L->rail_gap;
    /* Keep the row height fixed and let the rail scroll.  Squeezing the rows
     * to fit every category clipped glyphs on small panels and made the rail
     * inconsistent with 商店 / 文件. */
    int rail_top = 8;
    lv_obj_t *rail_focus = NULL;
    for (int i = 0; i < cats && i < 16; i++) {
        int cat = app_settings_rail_cat(i);
        const char *sub = NULL;
        const char *name = app_settings_category_name(cat, &sub);
        bool selected = cat == app->settings_cat;
        /* The blue bar marks the category only while the third-level list has
         * the focus; on the rail itself the rainbow frame is the indicator. */
        bool bar = selected && !app->settings_on_rail && !app->menu_bar_focus;
        int rh = rail_rh;
        int rail_gutter = ui_clamp((int)((float)L->rail_w * 0.04f), 8, 14);
        int rw = L->rail_w - 12 - rail_gutter;
        if (rw < 60) rw = L->rail_w - 12;
        /* Secondary menu options are plain text on the rail's single glass
         * panel; they must not draw their own glass boxes. */
        lv_obj_t *row = ui_rect(rail_sc, 6, rail_top + i * (rh + rail_gap),
                                rw, rh, 4, PAL.surface);
        lv_obj_set_style_bg_opa(row, 0, 0);
        if (bar) {
            lv_obj_t *mark = lv_obj_create(row);
            lv_obj_remove_style_all(mark);
            lv_obj_set_pos(mark, 0, ui_scale_y(6));
            lv_obj_set_size(mark, ui_scale_x(3), ui_scale_y(rh - 12));
            lv_obj_set_style_radius(mark, ui_scale_x(2), 0);
            lv_obj_set_style_bg_color(mark, lv_color_hex(PAL.accent), 0);
            lv_obj_set_style_bg_opa(mark, LV_OPA_COVER, 0);
            lv_obj_remove_flag(mark, LV_OBJ_FLAG_CLICKABLE);
        }
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_font_t *rail_font = rh < 22 ? FONT_XS :
                               (L->w < 600 ? FONT_SM :
                                (rh >= 52 && L->w >= 700 ? FONT_LG : FONT_MD));
        int rail_line = ui_text_height(rail_font);
        lv_obj_t *lbl = ui_label(row, name, rail_font,
                                 PAL.text, 16,
                                 (rh - rail_line) / 2, rw - 28, rail_line);
        if (selected) lv_obj_set_style_text_letter_space(lbl, 1, 0);
        SetClickCtx *ctx = xmalloc(sizeof(*ctx));
        ctx->app = app;
        ctx->index = cat;
        lv_obj_add_event_cb(row, rail_clicked, LV_EVENT_CLICKED, ctx);
        lv_obj_add_event_cb(row, free_ctx, LV_EVENT_DELETE, ctx);
        app->ui.settings_rail_labels[app->ui.settings_rail_count] = lbl;
        app->ui.settings_rail[app->ui.settings_rail_count++] = row;
        if (selected) rail_focus = row;
    }
    /* Let the rail scroll freely (no row-pitch snapping): the focused category
     * is brought just inside the viewport, so the last item is never trapped
     * in a half-glyph position at the bottom. */
    if (rail_focus) ui_scroll_into_view(rail_focus, false);
    if (getenv("TGD_DUMP_RECT")) {
        lv_area_t ra, pa;
        lv_obj_get_coords(rail, &ra);
        lv_obj_t *par = lv_obj_get_parent(lv_obj_get_parent(rail));
        lv_obj_get_coords(par, &pa);
        fprintf(stderr, "[settings] rail_left=%d panel_left=%d gap=%d inner_left=%d\n",
                (int)ra.x1, (int)pa.x1, (int)(ra.x1 - pa.x1),
                (int)lv_obj_get_x(app->ui.root));
    }
    /* Right detail panel */
    L->settings_panel_x = panel_x;
    L->settings_panel_w = panel_w;

    /* No outer frame on the third level: like the file manager, the rows sit
     * directly on the page glass and only the category rail is a card. */
    lv_obj_t *panel = ui_obj(app->ui.root, L->settings_panel_x,
                             L->settings_panel_y, L->settings_panel_w,
                             L->settings_panel_h, 0, 0);
    if (!panel) return;
    lv_obj_set_style_bg_opa(panel, LV_OPA_TRANSP, 0);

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
    int inner = ui_clamp(L->settings_panel_w * 3 / 100, 14, 28);
    int panel_gutter = ui_clamp((int)((float)L->settings_panel_w * 0.018f), 14, 28);
    lv_font_t *title_font = L->w < 600 ? FONT_LG : FONT_XL;
    int title_line = ui_unscale_y(lv_font_get_line_height(title_font));
    int sub_line = ui_unscale_y(lv_font_get_line_height(FONT_XS));
    int title_y = 8;
    int sub_y = title_y + title_line + 6;
    int header_used = sub_y + sub_line + 8;
    if (compact) {
        header_used = 6;
        lv_label_set_text(app->ui.settings_title, "");
        lv_label_set_text(app->ui.settings_subtitle, "");
    } else if (header_used < L->settings_header_h) header_used = L->settings_header_h;
    app->ui.settings_title = ui_label(panel, cat_name, title_font,
                                      PAL.text, inner, title_y,
                                      L->settings_panel_w - inner * 2,
                                      title_line + 4);
    app->ui.settings_subtitle = ui_label(panel, subtitle, FONT_XS, PAL.text2,
                                         inner, sub_y,
                                         L->settings_panel_w - inner * 2,
                                         sub_line + 2);
    lv_obj_t *divider = ui_rect(panel, inner, header_used - (compact ? 2 : 6),
                                L->settings_panel_w - inner * 2, 1, 0, PAL.border);
    lv_obj_set_style_bg_opa(divider, 205, 0);

    int total = 0;
    app_settings_rows(app, &total);
    app->settings_page = 0;
    app->ui.settings_row_count = 0;
    app->ui.settings_license_body = NULL;
    app->ui.settings_about_body = NULL;
    if (app->settings_license) {
        int body_y = L->settings_header_h;
        int body_h = L->settings_panel_h - body_y - 12;
        if (body_h < 40) body_h = 40;
        lv_obj_t *body = lv_obj_create(panel);
        lv_obj_remove_style_all(body);
        lv_obj_set_pos(body, ui_scale_x(inner), ui_scale_y(body_y));
        lv_obj_set_size(body, ui_scale_x(L->settings_panel_w - inner * 2),
                        ui_scale_y(body_h));
        lv_obj_set_style_pad_all(body, 0, 0);
        lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, 0);
        lv_obj_set_scroll_dir(body, LV_DIR_VER);
        ui_scrollbar_style(body);
        lv_obj_add_flag(body, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(body, scroll_settled, LV_EVENT_SCROLL, NULL);
        lv_obj_add_event_cb(body, scroll_settled, LV_EVENT_SCROLL_END, NULL);
        lv_obj_t *text = ui_label(body, ui_settings_license_text(),
                                  L->settings_panel_w < 480 ? FONT_XS : FONT_SM,
                                  PAL.text2, 0, 0,
                                  L->settings_panel_w - inner * 2 - panel_gutter,
                                  1600);
        lv_label_set_long_mode(text, LV_LABEL_LONG_WRAP);
        lv_obj_set_style_text_line_space(text,
                                         L->settings_panel_w < 480 ? 1 : 3, 0);
        app->ui.settings_license_body = body;
    } else if (app->settings_about) {
        char text[4096];
        ui_settings_sysinfo_text(app, text, sizeof(text));
        int body_y = L->settings_header_h;
        int body_h = L->settings_panel_h - body_y - 12;
        if (body_h < 40) body_h = 40;
        lv_obj_t *body = lv_obj_create(panel);
        lv_obj_remove_style_all(body);
        lv_obj_set_pos(body, ui_scale_x(inner), ui_scale_y(body_y));
        lv_obj_set_size(body, ui_scale_x(L->settings_panel_w - inner * 2),
                        ui_scale_y(body_h));
        lv_obj_set_style_pad_all(body, 0, 0);
        lv_obj_set_style_bg_opa(body, LV_OPA_TRANSP, 0);
        lv_obj_set_scroll_dir(body, LV_DIR_VER);
        ui_scrollbar_style(body);
        lv_obj_add_flag(body, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(body, scroll_settled, LV_EVENT_SCROLL, NULL);
        lv_obj_add_event_cb(body, scroll_settled, LV_EVENT_SCROLL_END, NULL);
        lv_obj_t *label = ui_label(body, text,
                                   L->settings_panel_w < 480 ? FONT_XS : FONT_SM,
                                   PAL.text2, 0, 0,
                                   L->settings_panel_w - inner * 2 - panel_gutter,
                                   2400);
        lv_obj_set_style_text_line_space(label,
                                         L->settings_panel_w < 480 ? 1 : 3, 0);
        lv_label_set_long_mode(label, LV_LABEL_LONG_WRAP);
        app->ui.settings_about_body = body;
    } else {
        int list_y = header_used;
        /* Comfortable tiers, not list_h/3: the compact row never shrinks to
         * make the category fit, and the viewport clips the last row. */
        lv_font_t *title_font = L->w < 600 ? FONT_MD :
                                (L->w >= 700 ? FONT_LG : FONT_MD);
        int rh = compact ? 44 : L->settings_row_h;
        /* Rows must fit the title font's full line box; a 44 px row with a
         * 50+ px CJK line height clipped the top of the glyphs. */
        int need_h = lv_font_get_line_height(title_font) + 12;
        if (rh < need_h) rh = need_h;
        int avail_h = L->settings_panel_h - list_y - 8;
        int full_rows = rh > 0 ? avail_h / rh : 0;
        if (full_rows < 1) full_rows = 1;
        int list_h = full_rows * rh;
        if (list_h < 40) list_h = 40;
        /* Centre the visible rows in the area below the header; otherwise
         * the block hugged the header and left all the slack at the bottom. */
        int list_yc = list_y;
        if (avail_h > list_h) list_yc = list_y + (avail_h - list_h) / 2;
        lv_obj_t *list = lv_obj_create(panel);
        lv_obj_remove_style_all(list);
        lv_obj_set_pos(list, ui_scale_x(inner), ui_scale_y(list_yc));
        lv_obj_set_size(list, ui_scale_x(L->settings_panel_w - inner * 2), ui_scale_y(list_h));
        lv_obj_set_style_pad_all(list, 0, 0);
        lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
        lv_obj_set_scroll_dir(list, LV_DIR_VER);
        ui_scrollbar_style(list);
        lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(list, scroll_settled, LV_EVENT_SCROLL, NULL);
        lv_obj_add_event_cb(list, scroll_settled, LV_EVENT_SCROLL_END, NULL);
        g_set_rows_list = list;
        if (app->settings_cat != g_set_rows_cat) {
            g_set_rows_cat = app->settings_cat;
            g_set_rows_scroll_y = 0;
        }

        int list_w_full = L->settings_panel_w - inner * 2;
        int rw = list_w_full - panel_gutter;
        if (rw < 120) rw = list_w_full;
        bool submenu = app->settings_submenu >= 0;
        int sub_n = submenu ? app_settings_submenu_count(app) : 0;
        if (sub_n < 0) sub_n = 0;
        int max_rows = (int)(sizeof(app->ui.settings_rows) /
                             sizeof(app->ui.settings_rows[0]));
        if (sub_n > max_rows) sub_n = max_rows;
        int rows_n = submenu ? sub_n : total;
        if (rows_n > max_rows) rows_n = max_rows;
        for (int row = 0; row < rows_n; row++) {
            char title[256] = {0}, value[512] = {0};
            int kind = 0;
            if (submenu) {
                snprintf(title, sizeof(title), "%s",
                         app_settings_submenu_option_label(app, row));
                const char *note = app_settings_submenu_note(app, row);
                snprintf(value, sizeof(value), "%s", note ? note : "");
            } else {
                app_settings_row_info(app, row, title, sizeof(title), value, sizeof(value), &kind);
            }
            int ry = row * rh;
            /* Rows are rounded rectangles, not pills: the focus ring must
             * follow the element shape instead of its height. */
            int rr = ui_clamp(10, 8, 14);
            /* Third-level options are flat text on the content panel's
             * single glass sheet, like the secondary rail. */
            (void)rr;
            const char *tail = kind == 1 ? ">" : "";
            char right[600];
            if (value[0]) snprintf(right, sizeof(right), "%s  %s", tr(value), tail);
            else snprintf(right, sizeof(right), "%s", tail);
            lv_obj_t *r = ui_comp_setting_row(list, 0, ry, rw, rh,
                                              title, title_font, right, FONT_SM,
                                              kind == 3 || kind == 4);
            SetClickCtx *ctx = xmalloc(sizeof(*ctx));
            ctx->app = app;
            ctx->index = row;
            lv_obj_add_event_cb(r, row_clicked, LV_EVENT_CLICKED, ctx);
            lv_obj_add_event_cb(r, free_ctx, LV_EVENT_DELETE, ctx);
            if (app->ui.settings_row_count <
                (int)(sizeof(app->ui.settings_rows) /
                      sizeof(app->ui.settings_rows[0])))
                app->ui.settings_rows[app->ui.settings_row_count++] = r;
        }
        if (rows_n == 0) {
            ui_label(list, submenu ? "没有可用项目"
                                   : "这个分类暂时没有可调整的项目。",
                     FONT_MD, PAL.text2, 0, 0, rw, 30);
        }
        /* No bottom fade on the settings list: the dark strip read as a
         * black bar under the last row.  The list still scrolls. */
        lv_obj_update_layout(list);
        int focus_row = submenu ? app->settings_submenu_focus
                                : app->settings_row;
        if (!submenu && g_set_rows_scroll_y > 0)
            lv_obj_scroll_to_y(list, g_set_rows_scroll_y, LV_ANIM_OFF);
        if (rows_n > 0 && focus_row >= 0 &&
            focus_row < app->ui.settings_row_count) {
            ui_scroll_into_view(app->ui.settings_rows[focus_row], false);
            lv_obj_invalidate(list);
            lv_obj_invalidate(lv_screen_active());
        }
        g_set_rows_scroll_y = (int)lv_obj_get_scroll_y(list);
    }

    if (!g_embedded_page) {
    int bh = ui_clamp(L->footer_h - 14, 28, 36);
    lv_obj_t *back = ui_rect(app->ui.root, L->pad, L->footer_y + (L->footer_h - bh) / 2,
                             ui_min(96, L->rail_w), bh, bh / 2, PAL.surface);
    lv_obj_set_style_bg_opa(back, 170, 0);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    int back_h = ui_text_height(FONT_XS);
    ui_label_center(back, "返回", FONT_XS, PAL.text2, 0, (bh - back_h) / 2,
                    ui_min(96, L->rail_w), back_h);
    lv_obj_add_event_cb(back, back_clicked, LV_EVENT_CLICKED, app);

    int hint_w = L->w < 600 ? 170 : 300;
    char hintbuf[160];
    ui_button_hint(app, hintbuf, sizeof(hintbuf),
                   L->w < 600 ? "{A} 选择 / {B} 返回"
                              : "{A} 选择 / {B} 返回");
    lv_obj_t *hint = ui_label(app->ui.root, hintbuf,
                              FONT_XS, PAL.text2, L->w - L->pad - hint_w,
                              L->footer_y + (L->footer_h - 20) / 2,
                              hint_w, 22);
    lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_RIGHT, 0);
    app->ui.settings_hint_label = hint;
    }

    ui_update_settings(app);
    if (app->settings_about || app->settings_license)
        ui_footer_pill(app, "设置", 0, "", "B 返回", "", "");
    else
        ui_footer_pill(app, "设置", 0,
                       "A 选择", "B 返回", "", "");
    if (compact) {
        if (app->ui.settings_title) lv_obj_add_flag(app->ui.settings_title, LV_OBJ_FLAG_HIDDEN);
        if (app->ui.settings_subtitle) lv_obj_add_flag(app->ui.settings_subtitle, LV_OBJ_FLAG_HIDDEN);
    }
}

void ui_update_settings(App *app)
{
    /* Defence in depth for the legacy keyboard path in app.c, which added
     * 10 with a modulo of 110 and could leave volume at 105 %. */
    if (app->config.volume < 0 || app->config.volume > 100) {
        app->config.volume = app->config.volume < 0 ? 0 : 100;
        audio_set_volume(app->config.volume);
        app_save_settings(app);
    }
    if (ui_settings_layout_active(app)) {
        ui_settings_layout_update(app);
        return;
    }
    if (app->ui.settings_hint_label) {
        char hintbuf[160];
        if (app->settings_submenu >= 0)
            ui_button_hint(app, hintbuf, sizeof(hintbuf),
                           "{A} 确认 / {B} 返回");
        else if (app->settings_on_rail)
            ui_button_hint(app, hintbuf, sizeof(hintbuf),
                           app->layout.w < 600 ? "{A} 进入"
                                               : "{A} 进入 / {B} 返回");
        else
            ui_button_hint(app, hintbuf, sizeof(hintbuf),
                           app->layout.w < 600 ? "{A} 选择 / {B} 返回"
                                               : "{A} 选择 / {B} 返回");
        lv_label_set_text(app->ui.settings_hint_label, hintbuf);
    }
    /* Focus frame owner: the rail row while on the rail, otherwise the row. */
    if (app->settings_on_rail) {
        int idx = app_settings_rail_index(app->settings_cat);
        if (idx >= 0 && idx < app->ui.settings_rail_count &&
            app->ui.settings_rail[idx])
            ui_focus_rainbow_animate(app->ui.settings_rail[idx]);
    } else if (app->settings_row >= 0 &&
               app->settings_row < app->ui.settings_row_count &&
               app->ui.settings_rows[app->settings_row]) {
        ui_focus_rainbow_animate(app->ui.settings_rows[app->settings_row]);
    }
    for (int i = 0; i < app->ui.settings_rail_count; i++) {
        bool sel = app_settings_rail_cat(i) == app->settings_cat;
        bool bar = sel && !app->settings_on_rail && !app->menu_bar_focus;
        lv_obj_t *row = app->ui.settings_rail[i];
        lv_obj_set_style_bg_color(row, lv_color_hex(PAL.card), 0);
        lv_obj_set_style_bg_opa(row, 0, 0);
        lv_obj_set_style_radius(row, 4, 0);
        lv_obj_set_style_border_width(row, bar ? 3 : 0, 0);
        lv_obj_set_style_border_side(row, LV_BORDER_SIDE_LEFT, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(PAL.accent), 0);
        lv_obj_set_style_border_opa(row, bar ? 255 : 0, 0);
        ui_set_focus_ring(row, sel && app->settings_on_rail,
                          ui_focus_accent(i));
        lv_obj_t *lbl = app->ui.settings_rail_labels[i];
        if (lbl)
            lv_obj_set_style_text_color(lbl,
                lv_color_hex(PAL.text), 0);
    }
    if (app->settings_submenu >= 0) {
        int focus = app->settings_submenu_focus;
        for (int i = 0; i < app->ui.settings_row_count; i++) {
            lv_obj_t *row = app->ui.settings_rows[i];
            if (!row) continue;
            bool sel = i == focus;
            lv_obj_set_style_bg_opa(row, 0, 0);
            lv_obj_set_style_border_width(row, 0, 0);
            lv_obj_set_style_border_opa(row, 0, 0);
            ui_set_focus_ring(row, sel,
                              ui_focus_accent(app->settings_cat * 100 + i));
            if (sel) ui_scroll_into_view(row, false);
        }
        if (g_set_rows_list && lv_obj_is_valid(g_set_rows_list))
            g_set_rows_scroll_y = (int)lv_obj_get_scroll_y(g_set_rows_list);
        lv_obj_invalidate(lv_screen_active());
        return;
    }
    for (int i = 0; i < app->ui.settings_row_count; i++) {
        bool sel = !app->settings_on_rail && app->settings_row == i;
        lv_obj_t *row = app->ui.settings_rows[i];
        if (!row) continue;
        lv_obj_set_style_bg_opa(row, 0, 0);
        /* Selection is shown by the rainbow focus ring only; the old 3 px
         * accent bar on the left edge moved with the row and read as a
         * stray blue vertical line. */
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_set_style_border_opa(row, 0, 0);
        /* Refresh title/value text in place so toggles and cycles show their
         * new state without tearing down and re-creating the whole page. */
        char title[256] = {0}, value[512] = {0};
        int kind = 0;
        if (app_settings_row_info(app, i, title, sizeof(title),
                                  value, sizeof(value), &kind)) {
            char right[600];
            const char *tail = kind == 1 ? ">" : "";
            if (value[0])
                snprintf(right, sizeof(right), "%s  %s", tr(value), tail);
            else
                snprintf(right, sizeof(right), "%s", tail);
            int seen = 0;
            uint32_t nch = lv_obj_get_child_count(row);
            for (uint32_t k = 0; k < nch; k++) {
                lv_obj_t *ch = lv_obj_get_child(row, (int32_t)k);
                if (!ch || !lv_obj_check_type(ch, &lv_label_class)) continue;
                if (seen == 0) {
                    lv_label_set_text(ch, tr(title));
                } else if (seen == 1) {
                    lv_label_set_text(ch, right);
                    lv_obj_set_style_text_color(ch,
                        lv_color_hex(kind == 3 ? PAL.accent2 : PAL.text2), 0);
                    break;
                }
                seen++;
            }
        }
        ui_set_focus_ring(row, sel, ui_focus_accent(app->settings_cat * 100 + i));
        if (sel) ui_scroll_into_view(row, false);
    }
    if (g_set_rows_list && lv_obj_is_valid(g_set_rows_list))
        g_set_rows_scroll_y = (int)lv_obj_get_scroll_y(g_set_rows_list);
    lv_obj_invalidate(lv_screen_active());
}

// SPDX-License-Identifier: GPL-3.0-or-later
#include "app.h"
#include "i18n.h"
#include "theme.h"
#include "ui_glass_backdrop.h"
#include "ui_kit.h"
#include "system_brightness.h"
#include "gamepad_profile.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static const char *battery_health_text(const char *raw);

static int control_text_height(const char *text, lv_font_t *font, int width)
{
    if (!text) text = "";
    lv_point_t size = {0};
    int max_w = ui_scale_x(width > 0 ? width : 1);
    lv_text_get_size(&size, tr(text), font, 0, 0, max_w, LV_TEXT_FLAG_NONE);
    int h = ui_unscale_y(size.y) + 2;
    int line = ui_text_height(font);
    return h < line ? line : h;
}

/* 计算非网络卡片需要的内容高度；文字换行越多，卡片就越高。 */
static int control_required_content_h(App *app, int cw, int base_content_h)
{
    if (app->control_view == STATUS_WIFI) return base_content_h;
    bool tiny = base_content_h < 210;
    int header_h = tiny ? 26 : ui_clamp(base_content_h * 9 / 100, 32, 48);
    int card_y = header_h + 6;
    int base_card_h = base_content_h - card_y - 10;
    if (base_card_h < 40) base_card_h = 40;
    int need = base_card_h;

    if (app->control_view == STATUS_BATTERY) {
        int pct = app->sys.battery;
        bool has_cpu = app->perf.available;
        bool has_gpu = app->gpu.available;
        int modules = (has_cpu ? 1 : 0) + (has_gpu ? 1 : 0);
        bool compact;
        bool very_compact;
        if (modules >= 2) {
            very_compact = base_card_h < 260;
            compact = base_card_h < 380;
        } else {
            very_compact = base_card_h < 190;
            compact = base_card_h < 240;
        }
        int module_h = very_compact ? 30 : (compact ? 34 : 54);
        int module_gap = very_compact ? 2 : 4;
        int footer_h = (modules > 0 && base_card_h >= 270) ? 40 : 0;
        int bottom_pad = footer_h > 0 ? 0 : (very_compact ? 4 : 6);
        int modules_total = modules > 0 ?
            modules * module_h + (modules - 1) * module_gap + footer_h + 4 + bottom_pad : 0;

        char state[128];
        if (pct < 0) snprintf(state, sizeof(state), "没有检测到电池");
        else snprintf(state, sizeof(state), "%s  /  %s",
                      app->sys.charging ? "充电中" : "使用电池",
                      pct <= 15 ? "电量偏低" : "电量正常");
        int health = app->sys.battery_health;
        char hbuf[96];
        if (health >= 0) {
            const char *raw = battery_health_text(app->sys.battery_health_label);
            if (raw && *raw)
                snprintf(hbuf, sizeof(hbuf), "电池健康度  %d%%  /  %s", health, raw);
            else
                snprintf(hbuf, sizeof(hbuf), "电池健康度  %d%%", health);
        } else {
            snprintf(hbuf, sizeof(hbuf), "电池健康度  未知");
        }
        int text_w = cw - 24;
        if (text_w < 40) text_w = 40;
        lv_font_t *big_font = very_compact ? FONT_LG : (compact ? FONT_XL : FONT_XXL);
        lv_font_t *state_font = (compact || very_compact) ? FONT_XS : FONT_SM;
        int icon_size = very_compact ? 0 : (compact ? 30 : ui_clamp(base_card_h * 18 / 100, 36, 64));
        int h_icon = very_compact ? 0 : (compact ? 30 : icon_size + 6);
        int h_big = ui_text_height(big_font);
        int h_state = control_text_height(state, state_font, text_w);
        int h_health = control_text_height(hbuf, FONT_XS, text_w);
        int gaps = (h_icon > 0 ? 1 : 0) + 2;
        int bright_h = very_compact ? 32 : (compact ? 36 : 44);
        /* Include the header/card gutters so the panel grows to the real
         * content height first.  Scrolling is only needed when the screen
         * cannot provide this height. */
        need = h_icon + h_big + h_state + h_health + gaps + 6 +
               modules_total + bright_h + 2 + card_y + 10;
    } else if (app->control_view == STATUS_VOLUME) {
        bool compact = base_card_h < 180;
        int row_h = compact ? 30 : 34;
        const char *hint = !app->sysvol.available ? "系统音量不可用（需要 PipeWire / wpctl）" :
                           "拖动滑块";
        int hint_h = control_text_height(hint, FONT_XS, cw - 8);
        /* Count every volume row (master/output/apps/inputs); the old
         * estimate only reserved two lines, so the input group was clipped. */
        int rows = app_volume_rows(app, NULL, 0);
        if (rows < 1) rows = 4;
        int rows_h = rows * (row_h + 6) - 6 + 12;
        need = header_h + 6 + rows_h + 8 + hint_h + 12;
    } else if (app->control_view == STATUS_CLOCK) {
        time_t now = time(NULL);
        struct tm tmv;
        localtime_r(&now, &tmv);
        char datebuf[64];
        strftime(datebuf, sizeof(datebuf), "%Y-%m-%d  %A", &tmv);
        need = ui_text_height(FONT_HERO) + 4 +
               control_text_height(datebuf, FONT_MD, cw - 16) + 4 +
               ui_text_height(FONT_XS) + 12;
    } else if (app->control_view == STATUS_PAD) {
        const char *name = backend_controller_name(&app->backend);
        int batt = backend_controller_battery(&app->backend);
        lv_font_t *name_font = base_card_h >= 150 ? FONT_LG : FONT_MD;
        lv_font_t *line_font = base_card_h >= 150 ? FONT_SM : FONT_XS;
        const char *disp_name = name && *name ? name : "未连接手柄";
        char line[160];
        if (batt >= 0) snprintf(line, sizeof(line), "已连接  /  手柄电量 %d%%", batt);
        else if (name && *name) snprintf(line, sizeof(line), "已连接");
        else snprintf(line, sizeof(line), "使用键盘操作");
        char labels[128];
        snprintf(labels, sizeof(labels), "%s / %s    %s / %s",
                 backend_shoulder_left_label(&app->backend),
                 backend_shoulder_right_label(&app->backend),
                 backend_trigger_left_label(&app->backend),
                 backend_trigger_right_label(&app->backend));
        int text_w = cw - 16;
        char pad_hint[64];
        ui_button_hint(app, pad_hint, sizeof(pad_hint), "{A} 确认  {B} 返回");
        need = control_text_height(disp_name, name_font, text_w) + 4 +
               control_text_height(line, line_font, text_w) + 4 +
               control_text_height(labels, FONT_XS, text_w) + 4 +
               control_text_height(pad_hint, FONT_XS, text_w) + 16;
    }
    if (need < base_card_h) need = base_card_h;
    return card_y + need + 10;
}

typedef struct {
    App *app;
    int index;
} WifiClickCtx;

static void control_card_glow(App *app, lv_obj_t *obj, bool active, float cs)
{
    if (!obj) return;
    /* No hard outline and no glow: only the glass rim/focus frame. */
    (void)app; (void)cs; (void)active;
    lv_obj_set_style_border_width(obj, 0, 0);
    lv_obj_set_style_shadow_width(obj, 0, 0);
    lv_obj_set_style_shadow_opa(obj, 0, 0);
    lv_obj_set_style_shadow_spread(obj, 0, 0);
}

static void ctx_free(lv_event_t *e)
{
    free(lv_event_get_user_data(e));
}

typedef struct {
    App *app;
    int index;
} BtClickCtx;

static void bt_clicked(lv_event_t *e)
{
    BtClickCtx *ctx = lv_event_get_user_data(e);
    if (!ctx) return;
    app_control_connect_bluetooth(ctx->app, ctx->index);
}

typedef struct {
    App *app;
    int col;
} RadioClickCtx;

static void radio_row_clicked(lv_event_t *e)
{
    RadioClickCtx *ctx = lv_event_get_user_data(e);
    if (!ctx || !ctx->app) return;
    app_control_select_radio(ctx->app, ctx->col);
}


/* Plain colored badge, deliberately not ui_rect(): that helper queues a glass
 * bake, which left a dark circular frame behind the icon. */
static lv_obj_t *control_badge(lv_obj_t *parent, int x, int y, int d,
                               uint32_t color)
{
    lv_obj_t *b = lv_obj_create(parent);
    lv_obj_remove_style_all(b);
    lv_obj_set_pos(b, ui_scale_x(x), ui_scale_y(y));
    lv_obj_set_size(b, ui_scale_x(d), ui_scale_y(d));
    lv_obj_set_style_radius(b, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(b, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(b, 235, 0);
    lv_obj_set_style_border_width(b, 0, 0);
    lv_obj_set_style_shadow_width(b, 0, 0);
    lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_clear_flag(b, LV_OBJ_FLAG_CLICKABLE);
    return b;
}

static void control_badge_icon(lv_obj_t *badge, const char *symbol)
{
    if (!badge) return;
    lv_obj_t *l = lv_label_create(badge);
    lv_obj_remove_style_all(l);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    lv_label_set_text(l, symbol ? symbol : "");
    lv_obj_set_style_text_font(l, FONT_MD, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(0xEAF2FF), 0);
    /* Center the label object itself, not just its text alignment, so the
     * glyph sits exactly in the middle of the circle. */
    lv_obj_center(l);
}

static void control_radio_row(App *app, lv_obj_t *panel, int x, int y,
                              int w, int h, bool bt, float cs,
                              bool compact, bool tiny)
{
    int col = bt ? 1 : 0;
    bool selected = app->control_row == col;
    bool expanded = selected && app->control_expanded;
    bool on = bt ? app->bt.enabled : app->wifi.enabled;
    bool available = bt ? app->bt.available : app->wifi.available;
    (void)tiny;

    lv_obj_t *row = ui_rect(panel, x, y, w, h, 12,
                            expanded ? PAL.accent : PAL.card);
    lv_obj_set_style_bg_opa(row, expanded ? 34 : (selected ? 65 : 45), 0);
    lv_obj_set_style_border_width(row, 0, 0);
    control_card_glow(app, row, expanded, cs * 0.8f);
    /* Raised card material: deeper bevel, stronger top rim and inner bottom
     * shade carry the depth.  No outer drop shadow. */
    ui_glass_attach_kind(row, h / 2, false, GLASS_CARD);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    RadioClickCtx *rowctx = xmalloc(sizeof(*rowctx));
    rowctx->app = app;
    rowctx->col = col;
    lv_obj_add_event_cb(row, radio_row_clicked, LV_EVENT_CLICKED, rowctx);
    lv_obj_add_event_cb(row, ctx_free, LV_EVENT_DELETE, rowctx);
    if (app->control_col == 0 && selected)
        ui_set_focus_ring(row, true, PAL.accent);

    int pad = 8;
    int chev_w = 14;
    /* macOS Control Centre-style round icon badge. */
    int badge_d = h - 20;
    if (badge_d < 22) badge_d = 22;
    if (badge_d > 34) badge_d = 34;
    int badge_y = (h - badge_d) / 2;
    lv_obj_t *badge = control_badge(row, pad, badge_y, badge_d, 0x0A84FF);
    control_badge_icon(badge, bt ? LV_SYMBOL_BLUETOOTH : LV_SYMBOL_WIFI);
    int title_y = (h - 48) / 2;
    if (title_y < 6) title_y = 6;
    int sub_y = title_y + 24;
    int title_x = pad + badge_d + 12;
    ui_label(row, bt ? "蓝牙" : "Wi-Fi",
             compact ? FONT_SM : FONT_MD, PAL.text,
             title_x, title_y, w - title_x - chev_w - pad, 22);
    ui_label(row, expanded ? LV_SYMBOL_DOWN : LV_SYMBOL_RIGHT, FONT_XS,
             selected ? PAL.accent2 : PAL.text,
             w - chev_w - pad, (h - 16) / 2, chev_w, 16);

    char sub[256];
    sub[0] = '\0';
    if (bt) {
        const char *connected = NULL;
        for (int i = 0; i < app->bt.count; i++) {
            if (app->bt.items[i].connected) {
                connected = app->bt.items[i].name;
                break;
            }
        }
        if (!available) {
            snprintf(sub, sizeof(sub), "%s",
                     app->bt.message[0] ? app->bt.message : "不可用");
        } else if (!on) {
            snprintf(sub, sizeof(sub), "已关闭");
        } else if (connected) {
            snprintf(sub, sizeof(sub), "%s", connected);
        } else {
            snprintf(sub, sizeof(sub), "未连接");
        }
    } else {
        if (!available) {
            snprintf(sub, sizeof(sub), "%s",
                     app->wifi.message[0] ? app->wifi.message : "不可用");
        } else if (!on) {
            snprintf(sub, sizeof(sub), "已关闭");
        } else if (app->wifi.current_ssid[0]) {
            snprintf(sub, sizeof(sub), "%s", app->wifi.current_ssid);
        } else {
            snprintf(sub, sizeof(sub), "未连接");
        }
    }
    bool show_sub = h >= 50;
    lv_obj_t *value = ui_label(row, show_sub ? sub : "",
                               FONT_SM,
                               on ? PAL.text : PAL.text,
                               title_x, sub_y,
                               w - title_x - chev_w - pad, 24);
    lv_label_set_long_mode(value, LV_LABEL_LONG_DOT);


}

/* Right-hand audio pane: master, output device, microphone and per-app
 * streams all live in one list. */
static void control_volume_pane(App *app, lv_obj_t *panel, int x, int y,
                                int w, int h, bool compact)
{
    const AudioGraph *g = &app->audio;
    int row_h = compact ? 30 : 34;
    int gap = 6;
    VolRow rows[64];
    int n = app_volume_rows(app, rows, 64);
    int focus = app->control_focus;
    if (focus >= n) focus = n > 0 ? n - 1 : 0;
    int def_src = 0;
    for (int i = 0; i < g->source_count; i++)
        if (g->sources[i].is_default) { def_src = i; break; }

    lv_obj_t *list = lv_obj_create(panel);
    lv_obj_remove_style_all(list);
    lv_obj_set_pos(list, ui_scale_x(x), ui_scale_y(y));
    lv_obj_set_size(list, ui_scale_x(w), ui_scale_y(h));
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);
    ui_scrollbar_style(list);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);

    int pad = 6;
    int input_idx = n;
    for (int i = 0; i < n; i++)
        if (rows[i].kind == VOL_ROW_INPUT) { input_idx = i; break; }
    int vol_rows = input_idx;
    int in_rows = n - input_idx;
    int vol_h = vol_rows > 0 ? vol_rows * (row_h + gap) - gap + pad * 2 : 0;
    int in_top = vol_rows * (row_h + gap) + 8;
    int in_h = in_rows > 0 ? in_rows * (row_h + gap) - gap + pad * 2 : 0;
    if (vol_h > 0) {
        lv_obj_t *grp = ui_rect(list, 0, 0, w, vol_h, 12, PAL.card);
        lv_obj_set_style_bg_opa(grp, 42, 0);
        lv_obj_set_style_border_width(grp, 1, 0);
        lv_obj_set_style_border_color(grp, lv_color_hex(PAL.border), 0);
        lv_obj_set_style_border_opa(grp, 52, 0);
        ui_glass_attach(grp, 12, false);
    }
    if (in_h > 0) {
        lv_obj_t *grp = ui_rect(list, 0, in_top, w, in_h, 12, PAL.card);
        lv_obj_set_style_bg_opa(grp, 42, 0);
        lv_obj_set_style_border_width(grp, 1, 0);
        lv_obj_set_style_border_color(grp, lv_color_hex(PAL.border), 0);
        lv_obj_set_style_border_opa(grp, 52, 0);
        ui_glass_attach(grp, 12, false);
    }
    int cy = pad;
    lv_obj_t *focus_row = NULL;
    for (int r = 0; r < n; r++) {
        VolRow vr = rows[r];
        if (r == input_idx && input_idx < n) cy = in_top + pad;
        bool sub = (vr.kind == VOL_ROW_SINK || vr.kind == VOL_ROW_SOURCE ||
                    vr.kind == VOL_ROW_APP);
        int rx = pad + (sub ? 12 : 0);
        int rw = w - pad * 2 - (sub ? 12 : 0);
        bool focused = (app->control_col == 1 && r == focus);
        lv_obj_t *row = ui_rect(list, rx, cy, rw, row_h, 10,
                                focused ? PAL.accent : PAL.card);
        lv_obj_set_style_bg_opa(row, focused ? 58 : (sub ? 30 : 42), 0);
        lv_obj_set_style_border_width(row, 0, 0);
        ui_glass_attach(row, 10, false);
        if (focused) {
            ui_set_focus_ring(row, true, PAL.accent);
            focus_row = row;
        }

        char label[96] = "";
        char value[64] = "";
        int pct = -1;
        bool muted = false;
        bool expandable = false;
        bool expanded = false;
        bool selected = false;
        switch (vr.kind) {
        case VOL_ROW_MASTER:
            snprintf(label, sizeof(label), "主音量");
            pct = app->sysvol.percent;
            muted = app->sysvol.muted;
            break;
        case VOL_ROW_OUTPUT:
            snprintf(label, sizeof(label), "输出设备");
            if (g->sink_count == 0) {
                snprintf(value, sizeof(value), "无");
            } else {
                for (int i = 0; i < g->sink_count; i++)
                    if (g->sinks[i].is_default) {
                        snprintf(value, sizeof(value), "%s", g->sinks[i].name);
                        break;
                    }
            }
            expandable = g->sink_count > 0;
            expanded = app->vol_out_open;
            break;
        case VOL_ROW_SINK: {
            int si = vr.index;
            if (si >= 0 && si < g->sink_count) {
                snprintf(label, sizeof(label), "%s", g->sinks[si].name);
                pct = g->sinks[si].percent;
                muted = g->sinks[si].muted;
                selected = g->sinks[si].is_default;
            }
            break;
        }
        case VOL_ROW_INPUT:
            snprintf(label, sizeof(label), "输入设备");
            if (g->source_count == 0) {
                snprintf(value, sizeof(value), "无");
            } else {
                snprintf(value, sizeof(value), "%s", g->sources[def_src].name);
            }
            expandable = g->source_count > 0;
            expanded = app->vol_in_open;
            break;
        case VOL_ROW_SOURCE: {
            int si = vr.index;
            if (si >= 0 && si < g->source_count) {
                snprintf(label, sizeof(label), "%s", g->sources[si].name);
                pct = g->sources[si].percent;
                muted = g->sources[si].muted;
                selected = g->sources[si].is_default;
            }
            break;
        }
        case VOL_ROW_MIC:
        case VOL_ROW_MIC_MUTE:
            snprintf(label, sizeof(label), "麦克风");
            if (g->source_count > 0) {
                pct = g->sources[def_src].percent;
                muted = g->sources[def_src].muted;
            }
            break;
        case VOL_ROW_APPS:
            snprintf(label, sizeof(label), "应用程序");
            if (g->app_count == 0) snprintf(value, sizeof(value), "无");
            else snprintf(value, sizeof(value), "%d 个", g->app_count);
            expandable = g->app_count > 0;
            expanded = app->vol_apps_open;
            break;
        case VOL_ROW_APP: {
            int ai = vr.index;
            if (ai >= 0 && ai < g->app_count) {
                snprintf(label, sizeof(label), "%s", g->apps[ai].name);
                pct = g->apps[ai].percent;
                muted = g->apps[ai].muted;
            }
            break;
        }
        }
        if (pct >= 0) {
            if (value[0] == 0)
                snprintf(value, sizeof(value), "%s%d%%", muted ? "静音 " : "", pct);
            else
                snprintf(value + strlen(value), sizeof(value) - strlen(value),
                         "  %d%%", pct);
        }

        int text_x = 12;
        int text_w = rw - 28;
        if (expandable || value[0]) text_w -= 70;
        if (selected) {
            ui_label(row, LV_SYMBOL_OK, FONT_XS, PAL.success,
                     12, (row_h - 18) / 2, 16, 18);
            text_x = 32;
            text_w -= 20;
        }
        ui_label(row, label, compact ? FONT_XS : FONT_SM, PAL.text,
                 text_x, (row_h - 20) / 2, text_w, 20);
        if (value[0]) {
            int val_w = expandable ? 74 : 92;
            lv_obj_t *v = ui_label(row, value, compact ? FONT_XS : FONT_SM,
                                   selected ? PAL.accent2 : PAL.text,
                                   rw - 118, (row_h - 20) / 2, val_w, 20);
            lv_label_set_long_mode(v, LV_LABEL_LONG_DOT);
            lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
        }
        if (expandable) {
            ui_label(row, expanded ? LV_SYMBOL_UP : LV_SYMBOL_DOWN,
                     FONT_XS, PAL.text, rw - 30, (row_h - 16) / 2, 16, 16);
        }
        if (pct >= 0) {
            int bw = rw - 24;
            lv_obj_t *bg = ui_rect(row, 12, row_h - 8, bw, 3, 1, PAL.elevated);
            lv_obj_set_style_bg_opa(bg, 200, 0);
            int fw = bw * pct / 100;
            if (fw < 2) fw = 2;
            lv_obj_t *fg = ui_rect(row, 12, row_h - 8, fw, 3, 1, PAL.accent2);
            lv_obj_set_style_bg_opa(fg, 255, 0);
        }
        cy += row_h + gap;
    }
    lv_obj_update_layout(list);
    if (focus_row) lv_obj_scroll_to_view(focus_row, LV_ANIM_OFF);
    if (n == 0)
        ui_label(panel, "音频服务不可用", FONT_XS, PAL.text, x, y, w, 24);
}

static void network_clicked(lv_event_t *e)
{
    WifiClickCtx *ctx = lv_event_get_user_data(e);
    if (!ctx) return;
    app_control_connect(ctx->app, ctx->index);
}

static const char *volume_symbol(int vol, bool muted)
{
    if (muted || vol <= 0) return LV_SYMBOL_MUTE;
    if (vol < 50) return LV_SYMBOL_VOLUME_MID;
    return LV_SYMBOL_VOLUME_MAX;
}

static void volume_slider_drag(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (!app) return;
    lv_obj_t *hit = lv_event_get_target(e);
    lv_area_t a;
    lv_obj_get_coords(hit, &a);
    int knob = app->ui.control_volume_knob_size;
    int w = (a.x2 - a.x1) - knob;
    if (w <= 0) return;
    lv_indev_t *indev = lv_indev_active();
    if (!indev) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    int x = p.x - a.x1 - knob / 2;
    int val = (x * 100 + w / 2) / w;
    if (val < 0) val = 0;
    if (val > 100) val = 100;
    app_control_volume_set(app, val);
}

typedef enum { TUNE_FAN = 0, TUNE_CPU_MAX, TUNE_GPU_MAX } TuneKind;

typedef struct {
    App *app;
    TuneKind kind;
    int index;
    int vmin;
    int vmax;
    int value;
    int track_x;
    int track_w;
    int knob_size;
    lv_obj_t *fill;
    lv_obj_t *knob;
} TuneSliderCtx;

static void tune_ctx_free(lv_event_t *e)
{
    free(lv_event_get_user_data(e));
}

static void tune_refresh_async(void *p)
{
    App *app = p;
    if (!app || app->modal != MODAL_CONTROL || !app->ui.modal_panel) return;
    ui_refresh_control_modal(app);
}

static void tune_slider_update_visual(TuneSliderCtx *ctx, int value)
{
    if (!ctx) return;
    if (value < ctx->vmin) value = ctx->vmin;
    if (value > ctx->vmax) value = ctx->vmax;
    ctx->value = value;
    int span = ctx->vmax - ctx->vmin;
    int pct = span > 0 ? (value - ctx->vmin) * 100 / span : 0;
    int fill_w = ctx->track_w * pct / 100;
    int knob_x = ctx->track_x + fill_w - ctx->knob_size / 2;
    if (ctx->fill && lv_obj_is_valid(ctx->fill))
        lv_obj_set_width(ctx->fill, fill_w);
    if (ctx->knob && lv_obj_is_valid(ctx->knob))
        lv_obj_set_x(ctx->knob, knob_x);
}

static void tune_slider_apply(TuneSliderCtx *ctx)
{
    if (!ctx || !ctx->app) return;
    char err[160] = {0};
    App *app = ctx->app;
    bool ok = false;
    if (ctx->kind == TUNE_FAN) {
        ok = fan_set_percent(&app->fan, ctx->value, err, sizeof(err));
        if (ok && app->config.fan_persist) {
            app->config.fan_percent = ctx->value;
            config_save(&app->config);
        }
    } else if (ctx->kind == TUNE_CPU_MAX) {
        const PerfCluster *c = perf_cluster_at(&app->perf, ctx->index);
        if (c) ok = perf_set_cluster_max(&app->perf, ctx->index,
                                         c->freqs[ctx->value], err, sizeof(err));
        if (ok && app->config.freq_persist) app_save_tuning_config(app);
    } else if (ctx->kind == TUNE_GPU_MAX) {
        ok = gpu_set_max_freq(&app->gpu, ctx->value, err, sizeof(err));
        if (ok && app->config.freq_persist) app_save_tuning_config(app);
    }
    if (err[0]) ui_toast(app, err);
    lv_async_call(tune_refresh_async, app);
}

static void tune_slider_event(lv_event_t *e)
{
    TuneSliderCtx *ctx = lv_event_get_user_data(e);
    if (!ctx) return;
    lv_event_code_t code = lv_event_get_code(e);
    lv_obj_t *hit = lv_event_get_target(e);
    lv_area_t a;
    lv_obj_get_coords(hit, &a);
    lv_indev_t *indev = lv_indev_active();
    if (!indev) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    int w = a.x2 - a.x1 - ctx->knob_size;
    if (w <= 0) w = 1;
    int x = p.x - a.x1 - ctx->knob_size / 2;
    int val = ctx->vmin + (int)((long)(ctx->vmax - ctx->vmin) * x / w);
    tune_slider_update_visual(ctx, val);
    if (code == LV_EVENT_RELEASED) tune_slider_apply(ctx);
}

static void draw_tune_slider(App *app, lv_obj_t *parent, int x, int y, int w,
                             TuneKind kind, int index, int vmin, int vmax,
                             int value)
{
    int bar_h = 6;
    int knob = 18;
    if (value < vmin) value = vmin;
    if (value > vmax) value = vmax;
    int span = vmax - vmin;
    int pct = span > 0 ? (value - vmin) * 100 / span : 0;
    lv_obj_t *track = ui_rect(parent, x, y, w, bar_h, bar_h / 2, PAL.elevated);
    lv_obj_set_style_bg_opa(track, 235, 0);
    int fill_w = w * pct / 100;
    lv_obj_t *fill = ui_rect(parent, x, y, fill_w, bar_h, bar_h / 2, PAL.accent2);
    lv_obj_t *knob_obj = ui_rect(parent, x + fill_w - knob / 2,
                                 y + bar_h / 2 - knob / 2, knob, knob,
                                 knob / 2, 0xFFFFFF);
    lv_obj_set_style_bg_opa(knob_obj, 255, 0);
    lv_obj_set_style_shadow_width(knob_obj, 8, 0);
    lv_obj_set_style_shadow_color(knob_obj, lv_color_hex(0x000000), 0);
    lv_obj_set_style_shadow_opa(knob_obj, 80, 0);

    lv_obj_t *hit = ui_rect(parent, x - knob / 2, y - 10, w + knob, bar_h + 20,
                            16, 0x000000);
    lv_obj_set_style_bg_opa(hit, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(hit, LV_OBJ_FLAG_CLICKABLE);
    TuneSliderCtx *ctx = xmalloc(sizeof(*ctx));
    memset(ctx, 0, sizeof(*ctx));
    ctx->app = app;
    ctx->kind = kind;
    ctx->index = index;
    ctx->vmin = vmin;
    ctx->vmax = vmax;
    ctx->value = value;
    ctx->track_x = ui_scale_x(x);
    ctx->track_w = ui_scale_x(w);
    ctx->knob_size = ui_scale_x(knob);
    ctx->fill = fill;
    ctx->knob = knob_obj;
    lv_obj_add_event_cb(hit, tune_slider_event, LV_EVENT_PRESSED, ctx);
    lv_obj_add_event_cb(hit, tune_slider_event, LV_EVENT_PRESSING, ctx);
    lv_obj_add_event_cb(hit, tune_slider_event, LV_EVENT_RELEASED, ctx);
    lv_obj_add_event_cb(hit, tune_ctx_free, LV_EVENT_DELETE, ctx);
}

static void fan_toggle_clicked(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (!app) return;
    char err[160] = {0};
    if (app->fan.manual) {
        if (!fan_set_auto(&app->fan, err, sizeof(err)) && err[0]) ui_toast(app, err);
    } else {
        int pct = app->fan.percent >= 5 ? app->fan.percent : 30;
        if (!fan_set_percent(&app->fan, pct, err, sizeof(err)) && err[0])
            ui_toast(app, err);
    }
    if (app->config.fan_persist) {
        app->config.fan_percent = app->fan.percent;
        app->config.fan_auto = !app->fan.manual;
        config_save(&app->config);
    }
    ui_refresh_control_modal(app);
}

static void fan_persist_clicked(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (!app) return;
    app->config.fan_persist = !app->config.fan_persist;
    if (app->config.fan_persist) {
        app->config.fan_percent = app->fan.available ? app->fan.percent : 30;
        app->config.fan_auto = app->fan.available ? !app->fan.manual : false;
    }
    config_save(&app->config);
    ui_refresh_control_modal(app);
}

static void adv_toggle_clicked(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (!app) return;
    app->power_adv_open = !app->power_adv_open;
    app->adv_focus = -1;
    ui_refresh_control_modal(app);
}

static void tune_restore_clicked(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (!app) return;
    char err[160] = {0};
    bool ok = true;
    for (int i = 0; i < perf_cluster_count(&app->perf); i++)
        if (!perf_restore_cluster_max(&app->perf, i, err, sizeof(err))) ok = false;
    if (gpu_has_freq_control(&app->gpu))
        if (!gpu_restore_max_freq(&app->gpu, err, sizeof(err))) ok = false;
    if (!ok && err[0]) ui_toast(app, err);
    app->config.freq_limits[0] = '\0';
    if (app->config.freq_persist) app_save_tuning_config(app);
    else config_save(&app->config);
    ui_refresh_control_modal(app);
}

static void freq_persist_clicked(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (!app) return;
    app->config.freq_persist = !app->config.freq_persist;
    if (app->config.freq_persist) {
        app_save_tuning_config(app);
    } else {
        app->config.freq_limits[0] = '\0';
        config_save(&app->config);
    }
    ui_refresh_control_modal(app);
}

void ui_update_volume_modal(App *app)
{
    if (!app) return;
    int vol = app->sysvol.percent;
    if (vol < 0) vol = 0;
    if (vol > 100) vol = 100;
    bool muted = !app->sysvol.available || app->sysvol.muted || vol <= 0;
    if (app->ui.control_volume_icon) {
        lv_label_set_text(app->ui.control_volume_icon, volume_symbol(vol, muted));
        lv_obj_set_style_text_color(app->ui.control_volume_icon,
                                    lv_color_hex(PAL.text), 0);
    }
    if (app->ui.control_volume_value) {
        char buf[16];
        if (!app->sysvol.available) snprintf(buf, sizeof(buf), "--");
        else snprintf(buf, sizeof(buf), "%d%%", vol);
        lv_label_set_text(app->ui.control_volume_value, buf);
        lv_obj_set_style_text_color(app->ui.control_volume_value,
                                    lv_color_hex(PAL.text), 0);
    }
    if (app->ui.control_volume_bar) {
        int w = app->ui.control_volume_bar_full * vol / 100;
        lv_obj_set_width(app->ui.control_volume_bar, w);
    }
    if (app->ui.control_volume_slider) {
        int span = app->ui.control_volume_track_w - app->ui.control_volume_knob_size;
        if (span < 0) span = 0;
        int x = app->ui.control_volume_track_x + span * vol / 100;
        lv_obj_set_x(app->ui.control_volume_slider, x);
    }
}

static void brightness_slider_drag(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (!app) return;
    lv_obj_t *hit = lv_event_get_target(e);
    lv_area_t a;
    lv_obj_get_coords(hit, &a);
    int knob = app->ui.control_brightness_knob_size;
    int w = (a.x2 - a.x1) - knob;
    if (w <= 0) return;
    lv_indev_t *indev = lv_indev_active();
    if (!indev) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);
    int x = p.x - a.x1 - knob / 2;
    int val = (x * 100 + w / 2) / w;
    if (val < 1) val = 1;
    if (val > 100) val = 100;
    app_brightness_set(app, val);
}

void ui_update_brightness_modal(App *app)
{
    if (!app) return;
    int pct = system_brightness_get();
    if (pct < 0) pct = 0;
    if (app->ui.control_brightness_icon) {
        lv_label_set_text(app->ui.control_brightness_icon, LV_SYMBOL_EYE_OPEN);
    }
    if (app->ui.control_brightness_value) {
        char buf[16];
        if (system_brightness_available())
            snprintf(buf, sizeof(buf), "%d%%", pct);
        else
            snprintf(buf, sizeof(buf), "--");
        lv_label_set_text(app->ui.control_brightness_value, buf);
    }
    if (app->ui.control_brightness_bar) {
        int w = app->ui.control_brightness_bar_full * pct / 100;
        lv_obj_set_width(app->ui.control_brightness_bar, w);
    }
    if (app->ui.control_brightness_slider) {
        int span = app->ui.control_brightness_track_w -
                   app->ui.control_brightness_knob_size;
        if (span < 0) span = 0;
        int x = app->ui.control_brightness_track_x + span * pct / 100;
        lv_obj_set_x(app->ui.control_brightness_slider, x);
    }
}

static void overlay_clicked(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (!app) return;
    /* The click that opens the panel can also land on the freshly created
     * overlay. Ignore that first click so the control center stays open. */
    if (lv_tick_get() - app->control_opened_at < 300) return;
    app_close_modal(app);
}

static void panel_clicked(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
}

static void draw_brightness_strip(App *app, lv_obj_t *card, int y, int cw,
                                  int h, bool compact)
{
    int pct = system_brightness_get();
    if (pct < 0) pct = 0;
    int icon_h = ui_text_height(FONT_SM);
    int value_h = ui_text_height(FONT_XS);
    int row_h = icon_h > value_h ? icon_h : value_h;
    app->ui.control_brightness_icon =
        ui_label(card, LV_SYMBOL_EYE_OPEN, FONT_SM, PAL.text,
                 14, y + (row_h - icon_h) / 2, 24, icon_h);
    char pbuf[16];
    if (system_brightness_available()) snprintf(pbuf, sizeof(pbuf), "%d%%", pct);
    else snprintf(pbuf, sizeof(pbuf), "--");
    app->ui.control_brightness_value =
        ui_label(card, pbuf, FONT_XS, PAL.text, cw - 14 - 60,
                 y + (row_h - value_h) / 2, 60, value_h);
    lv_obj_set_style_text_align(app->ui.control_brightness_value,
                                LV_TEXT_ALIGN_RIGHT, 0);

    int track_x = 14;
    int track_w = cw - 28;
    if (track_w < 40) track_w = 40;
    int track_y = y + 20;
    int track_h = compact ? 4 : 6;
    int knob = compact ? 16 : 22;
    lv_obj_t *track = ui_rect(card, track_x, track_y, track_w, track_h,
                              track_h / 2, PAL.elevated);
    lv_obj_set_style_bg_opa(track, 235, 0);
    lv_obj_t *fill = ui_rect(card, track_x, track_y, track_w, track_h,
                             track_h / 2, PAL.accent2);
    lv_obj_t *knob_obj = ui_rect(card, track_x,
                                 track_y + track_h / 2 - knob / 2,
                                 knob, knob, knob / 2, 0xFFFFFF);
    lv_obj_set_style_bg_opa(knob_obj, 255, 0);
    lv_obj_set_style_shadow_width(knob_obj, compact ? 6 : 10, 0);
    lv_obj_set_style_shadow_color(knob_obj, lv_color_hex(0x000000), 0);
    lv_obj_set_style_shadow_opa(knob_obj, 90, 0);

    app->ui.control_brightness_bar = fill;
    app->ui.control_brightness_slider = knob_obj;
    app->ui.control_brightness_track_x = ui_scale_x(track_x);
    app->ui.control_brightness_track_w = ui_scale_x(track_w);
    app->ui.control_brightness_knob_size = ui_scale_x(knob);
    app->ui.control_brightness_bar_full = app->ui.control_brightness_track_w;

    int hit_h = h - 6;
    if (hit_h < 20) hit_h = 20;
    int hit_y = y + (h - hit_h) / 2;
    lv_obj_t *hit = ui_rect(card, track_x - knob / 2, hit_y,
                            track_w + knob, hit_h, hit_h / 2, 0x000000);
    lv_obj_set_style_bg_opa(hit, LV_OPA_TRANSP, 0);
    lv_obj_add_flag(hit, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(hit, brightness_slider_drag, LV_EVENT_PRESSED, app);
    lv_obj_add_event_cb(hit, brightness_slider_drag, LV_EVENT_PRESSING, app);
    (void)h;
    ui_update_brightness_modal(app);
}

static const char *battery_icon(int pct)
{
    if (pct >= 90) return LV_SYMBOL_BATTERY_FULL;
    if (pct >= 70) return LV_SYMBOL_BATTERY_3;
    if (pct >= 45) return LV_SYMBOL_BATTERY_2;
    if (pct >= 20) return LV_SYMBOL_BATTERY_1;
    return LV_SYMBOL_BATTERY_EMPTY;
}

static const char *battery_health_text(const char *raw)
{
    if (!raw || !*raw) return NULL;
    if (str_ieq(raw, "Good")) return "良好";
    if (str_ieq(raw, "Normal")) return "正常";
    if (str_ieq(raw, "Fair")) return "一般";
    if (str_ieq(raw, "Poor")) return "较差";
    if (str_ieq(raw, "Unknown")) return "未知";
    return raw;
}

typedef struct {
    App *app;
    int row;
} SectionClickCtx;

static void section_row_clicked(lv_event_t *e)
{
    SectionClickCtx *ctx = lv_event_get_user_data(e);
    if (!ctx || !ctx->app) return;
    app_control_open_section(ctx->app, ctx->row);
}

static void control_option_row(App *app, lv_obj_t *panel, int x, int y,
                               int w, int h, int row, bool power,
                               float cs, bool compact, bool tiny)
{
    bool selected = app->control_row == row;
    lv_obj_t *r = ui_rect(panel, x, y, w, h, 12,
                          selected ? PAL.accent : PAL.card);
    lv_obj_set_style_bg_opa(r, selected ? 65 : 45, 0);
    lv_obj_set_style_border_width(r, 0, 0);
    control_card_glow(app, r, false, cs * 0.8f);
    ui_glass_attach_kind(r, h / 2, false, GLASS_CARD);
    lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
    SectionClickCtx *ctx = xmalloc(sizeof(*ctx));
    ctx->app = app;
    ctx->row = row;
    lv_obj_add_event_cb(r, section_row_clicked, LV_EVENT_CLICKED, ctx);
    lv_obj_add_event_cb(r, ctx_free, LV_EVENT_DELETE, ctx);
    if (app->control_col == 0 && selected)
        ui_set_focus_ring(r, true, PAL.accent);

    int pad = 8;
    int pct = app->sys.battery;
    int vol = app->sysvol.percent;
    bool muted = !app->sysvol.available || app->sysvol.muted || vol <= 0;
    const char *sym = power ? (pct >= 0 ? battery_icon(pct) : LV_SYMBOL_CHARGE)
                            : volume_symbol(vol, muted);
    int badge_d = h - 20;
    if (badge_d < 22) badge_d = 22;
    if (badge_d > 34) badge_d = 34;
    int badge_y = (h - badge_d) / 2;
    uint32_t badge_col = power ? (pct >= 0 && app->sys.charging ? 0x30D158 : 0x8E8E93)
                               : 0x0A84FF;
    lv_obj_t *badge = control_badge(r, pad, badge_y, badge_d, badge_col);
    control_badge_icon(badge, sym);
    int title_x = pad + badge_d + 12;
    int chev_w = 14;
    int title_y = (h - 48) / 2;
    if (title_y < 6) title_y = 6;
    int sub_y = title_y + 24;
    ui_label(r, power ? "电源" : "音量", compact ? FONT_SM : FONT_MD, PAL.text,
             title_x, title_y, w - title_x - chev_w - pad, 22);
    ui_label(r, LV_SYMBOL_RIGHT, FONT_XS, selected ? PAL.accent2 : PAL.text,
             w - chev_w - pad, (h - 16) / 2, chev_w, 16);

    char sub[96];
    if (power) {
        if (pct < 0) snprintf(sub, sizeof(sub), "没有检测到电池");
        else snprintf(sub, sizeof(sub), "%d%%  %s", pct,
                      app->sys.charging ? "充电中" : "使用电池");
    } else {
        if (!app->sysvol.available) snprintf(sub, sizeof(sub), "不可用");
        else if (muted) snprintf(sub, sizeof(sub), "静音");
        else snprintf(sub, sizeof(sub), "%d%%", vol);
    }
    bool show_sub = h >= 50;
    lv_obj_t *value = ui_label(r, show_sub ? sub : "", FONT_SM,
                               selected ? PAL.text : PAL.text,
                               title_x, sub_y, w - title_x - pad - chev_w - 4, 24);
    lv_label_set_long_mode(value, LV_LABEL_LONG_DOT);
    (void)tiny;
}

static const char *const UI_GPAD_SHORT[5] = {
    "自动", "Steam Deck", "Switch Pro", "Xbox 360", "DualSense"
};

static void control_gamepad_row(App *app, lv_obj_t *panel, int x, int y,
                                int w, int h, float cs, bool compact,
                                bool tiny)
{
    bool selected = app->control_row == 4;
    lv_obj_t *r = ui_rect(panel, x, y, w, h, 12,
                          selected ? PAL.accent : PAL.card);
    lv_obj_set_style_bg_opa(r, selected ? 65 : 45, 0);
    lv_obj_set_style_border_width(r, 0, 0);
    control_card_glow(app, r, false, cs * 0.8f);
    ui_glass_attach_kind(r, h / 2, false, GLASS_CARD);
    lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
    SectionClickCtx *ctx = xmalloc(sizeof(*ctx));
    ctx->app = app;
    ctx->row = 4;
    lv_obj_add_event_cb(r, section_row_clicked, LV_EVENT_CLICKED, ctx);
    lv_obj_add_event_cb(r, ctx_free, LV_EVENT_DELETE, ctx);
    if (app->control_col == 0 && selected)
        ui_set_focus_ring(r, true, PAL.accent);

    int pad = 8;
    int chev_w = 14;
    int badge_d = h - 20;
    if (badge_d < 22) badge_d = 22;
    if (badge_d > 34) badge_d = 34;
    int badge_y = (h - badge_d) / 2;
    lv_obj_t *badge = control_badge(r, pad, badge_y, badge_d, 0xBF5AF2);
    control_badge_icon(badge, LV_SYMBOL_GPS);
    int title_x = pad + badge_d + 12;
    int title_y = (h - 48) / 2;
    if (title_y < 6) title_y = 6;
    int sub_y = title_y + 24;
    ui_label(r, "手柄", compact ? FONT_SM : FONT_MD, PAL.text,
             title_x, title_y, w - title_x - chev_w - pad, 22);
    ui_label(r, LV_SYMBOL_RIGHT, FONT_XS, selected ? PAL.accent2 : PAL.text,
             w - chev_w - pad, (h - 16) / 2, chev_w, 16);

    char sub[64];
    if (gamepad_profile_switching())
        snprintf(sub, sizeof(sub), "正在切换…");
    else {
        int cur = gamepad_profile_current_id();
        if (cur >= 0 && cur < 5)
            snprintf(sub, sizeof(sub), "%s", UI_GPAD_SHORT[cur]);
        else
            snprintf(sub, sizeof(sub), "未检测到");
    }
    bool show_sub = h >= 50;
    lv_obj_t *value = ui_label(r, show_sub ? sub : "", FONT_SM, PAL.text,
                               title_x, sub_y, w - title_x - chev_w - pad, 24);
    lv_label_set_long_mode(value, LV_LABEL_LONG_DOT);
    (void)tiny;
}

static void control_light_row(App *app, lv_obj_t *panel, int x, int y,
                              int w, int h, float cs, bool compact, bool tiny)
{
    bool selected = app->control_row == 5;
    lv_obj_t *r = ui_rect(panel, x, y, w, h, 12,
                          selected ? PAL.accent : PAL.card);
    lv_obj_set_style_bg_opa(r, selected ? 65 : 45, 0);
    lv_obj_set_style_border_width(r, 0, 0);
    control_card_glow(app, r, false, cs * 0.8f);
    ui_glass_attach_kind(r, h / 2, false, GLASS_CARD);
    lv_obj_add_flag(r, LV_OBJ_FLAG_CLICKABLE);
    SectionClickCtx *ctx = xmalloc(sizeof(*ctx));
    ctx->app = app;
    ctx->row = 5;
    lv_obj_add_event_cb(r, section_row_clicked, LV_EVENT_CLICKED, ctx);
    lv_obj_add_event_cb(r, ctx_free, LV_EVENT_DELETE, ctx);
    if (app->control_col == 0 && selected)
        ui_set_focus_ring(r, true, PAL.accent);

    int pad = 8;
    int chev_w = 14;
    int badge_d = h - 20;
    if (badge_d < 22) badge_d = 22;
    if (badge_d > 34) badge_d = 34;
    int badge_y = (h - badge_d) / 2;
    lv_obj_t *badge = control_badge(r, pad, badge_y, badge_d, 0x30D5C8);
    control_badge_icon(badge, LV_SYMBOL_EYE_OPEN);
    int title_x = pad + badge_d + 12;
    int title_y = (h - 48) / 2;
    if (title_y < 6) title_y = 6;
    int sub_y = title_y + 24;
    ui_label(r, "灯效", compact ? FONT_SM : FONT_MD, PAL.text,
             title_x, title_y, w - title_x - chev_w - pad, 22);
    ui_label(r, LV_SYMBOL_RIGHT, FONT_XS, selected ? PAL.accent2 : PAL.text,
             w - chev_w - pad, (h - 16) / 2, chev_w, 16);
    char sub[128] = "";
    if (!app->jl.supported) snprintf(sub, sizeof(sub), "不支持");
    else app_jl_mode_label(app, sub, sizeof(sub));
    bool show_sub = h >= 50;
    lv_obj_t *value = ui_label(r, show_sub ? sub : "", FONT_SM, PAL.text,
                               title_x, sub_y, w - title_x - chev_w - pad, 24);
    lv_label_set_long_mode(value, LV_LABEL_LONG_DOT);
    (void)tiny;
}

typedef struct {
    App *app;
    int kind;
    int value;
} LightClickCtx;

static void light_control_clicked(lv_event_t *e)
{
    LightClickCtx *ctx = lv_event_get_user_data(e);
    if (!ctx || !ctx->app) return;
    App *app = ctx->app;
    bool ok = true;
    if (!app->jl.supported) {
        ui_toast(app, "当前设备不支持摇杆灯");
        return;
    }
    if (ctx->kind == 0) {
        ok = app_jl_toggle_power(app, !app->jl.any_on);
    } else if (ctx->kind == 1) {
        ok = app_jl_adjust_brightness(app, ctx->value);
    } else if (ctx->kind == 2) {
        static const char *const colors[6] = {
            "#ffffff", "#ff0000", "#00ff00", "#0000ff", "#ffff00", "#2be0d8"
        };
        if (ctx->value >= 0 && ctx->value < 6)
            ok = app_jl_set_color(app, 0, colors[ctx->value]);
    } else if (ctx->kind == 3) {
        static const char *const effects[4] = {"rainbow", "breath", "chase", "fire"};
        if (ctx->value >= 0 && ctx->value < 4) {
            app_jl_set_effect_selection(app, effects[ctx->value]);
            ok = app_jl_apply_effect(app);
        }
    } else if (ctx->kind == 4) {
        app_open_joystick_light_settings(app);
        return;
    }
    if (!ok && app->jl.error[0]) ui_toast(app, app->jl.error);
    ui_refresh_control_modal(app);
}

static void light_click_ctx_free(lv_event_t *e)
{
    free(lv_event_get_user_data(e));
}

static lv_obj_t *light_clickable(App *app, lv_obj_t *parent, int x, int y,
                                 int w, int h, int radius, uint32_t col,
                                 int opa, int kind, int value)
{
    lv_obj_t *o = ui_rect(parent, x, y, w, h, radius, col);
    lv_obj_set_style_bg_opa(o, opa, 0);
    ui_glass_attach(o, radius, false);
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    LightClickCtx *ctx = xmalloc(sizeof(*ctx));
    ctx->app = app;
    ctx->kind = kind;
    ctx->value = value;
    lv_obj_add_event_cb(o, light_control_clicked, LV_EVENT_CLICKED, ctx);
    lv_obj_add_event_cb(o, light_click_ctx_free, LV_EVENT_DELETE, ctx);
    return o;
}

static void control_light_pane(App *app, lv_obj_t *panel, int x, int y,
                               int w, int h, bool compact)
{
    ui_label(panel, "摇杆灯", FONT_SM, PAL.text, x + 8, y + 4, w - 16, 22);
    if (!app->jl.supported) {
        ui_label_center(panel, "当前设备不支持摇杆灯", FONT_SM, PAL.text2,
                        x + 8, y + 44, w - 16, 40);
        return;
    }
    char st[160];
    app_jl_mode_label(app, st, sizeof(st));
    lv_obj_t *sl = ui_label(panel, st, FONT_XS, PAL.accent2,
                            x + 8, y + 26, w - 16, 20);
    lv_label_set_long_mode(sl, LV_LABEL_LONG_DOT);
    int cy = y + 58;
    int row_h = compact ? 38 : 44;
    int gap = compact ? 8 : 10;
    lv_obj_t *tg = light_clickable(app, panel, x + 8, cy, w - 16, row_h, 10,
                                   app->jl.any_on ? PAL.accent : PAL.card,
                                   app->jl.any_on ? 120 : 50, 0, 0);
    ui_label(tg, "摇杆灯开关", FONT_SM, PAL.text, 12, (row_h - 20) / 2,
             (w - 16) * 60 / 100, 20);
    ui_label_center(tg, app->jl.any_on ? "开启" : "关闭", FONT_SM,
                    app->jl.any_on ? PAL.text : PAL.text2,
                    (w - 16) * 60 / 100, (row_h - 20) / 2,
                    (w - 16) * 40 / 100 - 12, 20);
    cy += row_h + gap;

    lv_obj_t *minus = light_clickable(app, panel, x + 8, cy, 42, row_h, 10,
                                      PAL.card, 50, 1, -5);
    ui_label_center(minus, "-", FONT_MD, PAL.text, 0, 0, 42, row_h);
    char bbuf[32];
    snprintf(bbuf, sizeof(bbuf), "%d%%", app->config.jl_brightness);
    lv_obj_t *bl = ui_label_center(panel, bbuf, FONT_SM, PAL.text,
                                   x + 54, cy, w - 108, row_h);
    (void)bl;
    lv_obj_t *plus = light_clickable(app, panel, x + w - 50, cy, 42, row_h, 10,
                                     PAL.card, 50, 1, 5);
    ui_label_center(plus, "+", FONT_MD, PAL.text, 0, 0, 42, row_h);
    cy += row_h + gap + 4;

    ui_label(panel, "快捷颜色", FONT_XS, PAL.text2, x + 8, cy, w - 16, 18);
    cy += 22;
    static const uint32_t sw[6] = {
        0xffffff, 0xff0000, 0x00ff00, 0x0000ff, 0xffff00, 0x2be0d8
    };
    bool flat = theme_style()->layout_ui.flat_ui;
    int swgap = 8;
    int swcols = flat ? 3 : 6;
    int swd = (w - 16 - swgap * (swcols - 1)) / swcols;
    if (swd < 28) swd = 28;
    if (swd > 46) swd = 46;
    int swrows = (6 + swcols - 1) / swcols;
    for (int i = 0; i < 6; i++) {
        int rr = i / swcols, cc = i % swcols;
        lv_obj_t *c = light_clickable(app, panel,
                                      x + 8 + cc * (swd + swgap),
                                      cy + rr * (swd + swgap),
                                      swd, swd, swd / 2, sw[i], 255,
                                      2, i);
        lv_obj_set_style_border_width(c, 1, 0);
        lv_obj_set_style_border_color(c, lv_color_hex(PAL.border), 0);
    }
    cy += swrows * (swd + swgap) + 4;

    ui_label(panel, "快捷灯效", FONT_XS, PAL.text2, x + 8, cy, w - 16, 18);
    cy += 22;
    static const char *const names[4] = {"彩虹", "呼吸", "跑马灯", "火焰"};
    int ecols = flat ? 2 : 4;
    int bw = (w - 16 - gap * (ecols - 1)) / ecols;
    if (bw < 68) bw = 68;
    int erows = (4 + ecols - 1) / ecols;
    for (int i = 0; i < 4; i++) {
        int rr = i / ecols, cc = i % ecols;
        lv_obj_t *b = light_clickable(app, panel,
                                      x + 8 + cc * (bw + gap),
                                      cy + rr * (row_h + gap),
                                      bw, row_h, 10, PAL.card, 60, 3, i);
        ui_label_center(b, names[i], FONT_XS, PAL.text, 0, 0, bw, row_h);
    }
    cy += erows * (row_h + gap) + 4;

    lv_obj_t *more = light_clickable(app, panel, x + 8, cy, w - 16, row_h, 10,
                                     PAL.card, 55, 4, 0);
    ui_label(more, "更多灯效与预设", FONT_SM, PAL.text, 12,
             (row_h - 20) / 2, w - 100, 20);
    ui_label_center(more, "打开设置 >", FONT_XS, PAL.accent2,
                    w - 100, (row_h - 18) / 2, 78, 18);
}

typedef struct {
    App *app;
    int index;
} GamepadClickCtx;

static void gamepad_row_clicked(lv_event_t *e)
{
    GamepadClickCtx *ctx = lv_event_get_user_data(e);
    if (!ctx || !ctx->app) return;
    App *app = ctx->app;
    if (gamepad_profile_switching()) {
        ui_toast(app, "手柄预设正在切换中…");
        return;
    }
    if (gamepad_profile_begin_switch(ctx->index)) {
        ui_toast(app, "正在切换手柄预设…");
    } else {
        ui_toast(app, "无法启动 armdeck-gamepad-profile");
    }
    ui_refresh_control_modal(app);
}

static void control_gamepad_pane(App *app, lv_obj_t *panel, int x, int y,
                                 int w, int h, bool compact)
{
    bool show_desc = !compact && h >= 360;
    int top_h = 46;
    ui_label(panel, "手柄预设", FONT_SM, PAL.text, x + 8, y + 6, w - 16, 20);
    char cur[96];
    if (gamepad_profile_switching())
        snprintf(cur, sizeof(cur), "%s", tr("正在切换手柄预设…"));
    else {
        int id = gamepad_profile_current_id();
        const char *lbl = id >= 0 ? gamepad_profile_label(id)
                                  : tr("未检测到");
        if (i18n_language() == 1)
            snprintf(cur, sizeof(cur), "Current: %s", lbl);
        else
            snprintf(cur, sizeof(cur), "当前：%s", lbl);
    }
    lv_obj_t *cl = ui_label(panel, cur, FONT_XS, PAL.accent2,
                            x + 8, y + 26, w - 16, 18);
    lv_label_set_long_mode(cl, LV_LABEL_LONG_DOT);

    lv_obj_t *list = lv_obj_create(panel);
    lv_obj_remove_style_all(list);
    lv_obj_set_pos(list, ui_scale_x(x), ui_scale_y(y + top_h));
    lv_obj_set_size(list, ui_scale_x(w), ui_scale_y(h - top_h));
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    ui_scrollbar_style(list);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);

    int row_h = show_desc ? 54 : (compact ? 40 : 46);
    int gap = show_desc ? 8 : 6;
    int cur_id = gamepad_profile_current_id();
    int focus = app->control_focus;
    lv_obj_t *focus_row = NULL;
    for (int i = 0; i < 5; i++) {
        int ry = i * (row_h + gap);
        bool focused = app->control_col == 1 && focus == i;
        bool selected = cur_id == i;
        lv_obj_t *row = ui_rect(list, 0, ry, w - 4, row_h, 10,
                                focused ? PAL.accent : PAL.card);
        lv_obj_set_style_bg_opa(row, focused ? 58 : (selected ? 46 : 38), 0);
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_border_color(row,
            lv_color_hex(selected ? PAL.accent : PAL.border), 0);
        lv_obj_set_style_border_opa(row, focused ? 120 : (selected ? 90 : 40), 0);
        ui_glass_attach(row, 10, false);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        GamepadClickCtx *gctx = xmalloc(sizeof(*gctx));
        gctx->app = app;
        gctx->index = i;
        lv_obj_add_event_cb(row, gamepad_row_clicked, LV_EVENT_CLICKED, gctx);
        lv_obj_add_event_cb(row, ctx_free, LV_EVENT_DELETE, gctx);
        if (focused) {
            ui_set_focus_ring(row, true, PAL.accent);
            focus_row = row;
        }
        int bd = row_h >= 52 ? 34 : (row_h >= 44 ? 28 : 24);
        int bx = 10;
        int by = (row_h - bd) / 2;
        uik_pad_profile_badge(row, ui_scale_x(bx), ui_scale_y(by),
                              ui_scale_x(bd), i,
                              compact ? FONT_XS : FONT_SM);
        int tx = bx + bd + 10;
        int right = selected ? 34 : 14;
        if (selected) {
            ui_label(row, LV_SYMBOL_OK, FONT_XS, PAL.success,
                     w - 30, (row_h - 18) / 2, 18, 18);
        }
        bool show_d = show_desc;
        int ly = show_d ? 4 : (row_h - 20) / 2;
        lv_obj_t *lab = ui_label(row, gamepad_profile_label(i),
                                 compact ? FONT_XS : FONT_SM, PAL.text,
                                 tx, ly, w - tx - right, 20);
        lv_label_set_long_mode(lab, LV_LABEL_LONG_DOT);
        if (show_d) {
            lv_obj_t *ds = ui_label(row, gamepad_profile_desc(i),
                                    FONT_XS, PAL.text, tx, 26,
                                    w - tx - right, 18);
            lv_label_set_long_mode(ds, LV_LABEL_LONG_DOT);
        }
    }
    lv_obj_update_layout(list);
    if (focus_row) lv_obj_scroll_to_view(focus_row, LV_ANIM_OFF);
}

typedef struct {
    App *app;
    int mode;
    bool gpu;
} PowerClickCtx;

static void power_mode_clicked(lv_event_t *e)
{
    PowerClickCtx *ctx = lv_event_get_user_data(e);
    if (!ctx || !ctx->app) return;
    if (ctx->gpu) app_control_set_gpu(ctx->app, ctx->mode);
    else app_control_set_perf(ctx->app, ctx->mode);
}

static void power_ctx_free(lv_event_t *e)
{
    free(lv_event_get_user_data(e));
}

static void draw_power_module(App *app, lv_obj_t *card, int y, int cw,
                              int module_h, bool gpu, bool compact,
                              bool very_compact)
{
    const bool *modes = gpu ? app->gpu.modes : app->perf.modes;
    int count = gpu ? gpu_mode_count(&app->gpu) : perf_mode_count(&app->perf);
    if (count <= 0) return;
    bool active = app->control_row == 2 ?
        (app->power_row == (gpu ? 1 : 0)) :
        (app->power_module == (gpu ? 1 : 0));
    int title_h = (compact || very_compact) ? 18 : 20;
    lv_font_t *title_font = (compact || very_compact) ? FONT_SM : FONT_MD;
    uint32_t title_color = active ? PAL.accent2 : PAL.text;
    ui_label(card, gpu ? "GPU" : "CPU", title_font, title_color,
             14, y, 46, title_h);
    if (gpu && !very_compact) {
        ui_label(card, app->gpu.name[0] ? app->gpu.name : "GPU",
                 FONT_XS, PAL.text, 52, y + 1, cw - 160, title_h);
    }

    int row_y = y + title_h + ((compact || very_compact) ? 6 : 8);
    int pill_h = very_compact ? 22 : (compact ? 26 : 38);
    int gapw = 10;
    int avail = cw - 24;
    if (avail < count * 40) avail = count * 40;
    int bw = (avail - (count - 1) * gapw) / count;
    int max_bw = (compact || very_compact) ? 82 : 100;
    if (bw > max_bw) bw = max_bw;
    if (bw < 36) bw = 36;
    int total = count * bw + (count - 1) * gapw;
    int start_x = 12 + (avail - total) / 2;
    if (start_x < 8) start_x = 8;
    lv_font_t *pill_font = (compact || very_compact) ? FONT_SM : FONT_MD;
    for (int i = 0; i < count; i++) {
        int mode = gpu ? gpu_mode_at(&app->gpu, i) : perf_mode_at(&app->perf, i);
        if (mode < 0) continue;
        int current_mode = gpu ? app->gpu.mode : app->perf.mode;
        bool current = current_mode == mode;
        int px = start_x + i * (bw + gapw);
        lv_obj_t *btn = ui_rect(card, px, row_y, bw, pill_h, pill_h / 2,
                                current ? PAL.accent : PAL.surface);
        lv_obj_set_style_bg_opa(btn, current ? 55 : 80, 0);
        lv_obj_set_style_border_width(btn, 1, 0);
        lv_obj_set_style_border_color(btn,
            lv_color_hex(current ? PAL.accent : PAL.border), 0);
        lv_obj_set_style_border_opa(btn, current ? 235 : 160, 0);
        ui_glass_attach(btn, pill_h / 2, false);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        if (active && app->control_col == 1 && app->control_focus == i)
            ui_set_focus_ring(btn, true, PAL.accent2);
        ui_label_center(btn,
                        gpu ? gpu_mode_label(mode) : perf_mode_label(mode),
                        pill_font, current ? PAL.text : PAL.text,
                        0, (pill_h - 14) / 2, bw, 16);

        PowerClickCtx *ctx = xmalloc(sizeof(*ctx));
        ctx->app = app;
        ctx->mode = mode;
        ctx->gpu = gpu;
        lv_obj_add_event_cb(btn, power_mode_clicked, LV_EVENT_CLICKED, ctx);
        lv_obj_add_event_cb(btn, power_ctx_free, LV_EVENT_DELETE, ctx);
    }
    (void)modes;
}

static bool g_control_refresh = false;
static lv_obj_t *g_power_card = NULL;
static int g_power_scroll_y = 0;
static lv_obj_t *g_control_list = NULL;
static int g_control_list_scroll_y = 0;
static int g_control_list_radio = -1;

void ui_refresh_control_modal(App *app)
{
    if (!app) return;
    /* With the compositor overlay up, this panel is invisible.  Rebuilding it
     * (and baking its glass) would touch the page's glass layers and make the
     * bottom bar lose its material, so only push the state model. */
    if (g_control_overlay_active) {
        app_control_overlay_update(app);
        return;
    }
    if (!app->ui.modal || !app->ui.modal_panel) return;
    if (app->ui.modal_anim_target) {
        lv_anim_del(app->ui.modal_anim_target, NULL);
        app->ui.modal_anim_target = NULL;
    }
    if (g_power_card && lv_obj_is_valid(g_power_card))
        g_power_scroll_y = lv_obj_get_scroll_y(g_power_card);
    if (g_control_list && lv_obj_is_valid(g_control_list))
        g_control_list_scroll_y = lv_obj_get_scroll_y(g_control_list);
    g_power_card = NULL;
    g_control_list = NULL;
    lv_obj_t *old = app->ui.modal_panel;
    app->ui.modal_panel = NULL;
    ui_focus_clear();
    lv_obj_del(old);
    g_control_refresh = true;
    backdrop_set_modal_build(true);
    ui_build_modal_control(app);
    backdrop_set_modal_build(false);
    g_control_refresh = false;
    ui_set_draw_scale(1.0f);
    ui_glassify_pending();
    /* The new panel must already show its material in the very next frame;
     * deferring this to the live timer produced a dark flash on every row
     * change.  Hidden cached pages are skipped by the live pass now, so this
     * only renders the visible control centre and page. */
    backdrop_live_invalidate();
    backdrop_live_flush();
    if (app->modal == MODAL_CONTROL) {
        if (app->ui.modal)
            lv_obj_add_flag(app->ui.modal, LV_OBJ_FLAG_HIDDEN);
        app_control_overlay_update(app);
    }
}

void ui_build_modal_control(App *app)
{
    if (!g_control_refresh) {
        g_power_scroll_y = 0;
        g_power_card = NULL;
        g_control_list_scroll_y = 0;
        g_control_list_radio = -1;
        g_control_list = NULL;
    }
    UiLayout *L = &app->layout;
    app->ui.control_row_count = 0;
    app->ui.control_wifi_value = NULL;
    app->ui.control_battery_value = NULL;
    app->ui.control_volume_value = NULL;
    app->ui.control_volume_icon = NULL;
    app->ui.control_volume_bar = NULL;
    app->ui.control_volume_slider = NULL;
    app->ui.control_volume_bar_full = 0;
    app->ui.control_volume_track_x = 0;
    app->ui.control_volume_track_w = 0;
    app->ui.control_volume_knob_size = 0;
    app->ui.control_brightness_value = NULL;
    app->ui.control_brightness_icon = NULL;
    app->ui.control_brightness_bar = NULL;
    app->ui.control_brightness_slider = NULL;
    app->ui.control_brightness_bar_full = 0;
    app->ui.control_brightness_track_x = 0;
    app->ui.control_brightness_track_w = 0;
    app->ui.control_brightness_knob_size = 0;

    if (!g_control_refresh)
        lv_obj_add_event_cb(app->ui.modal, overlay_clicked, LV_EVENT_CLICKED, app);

    /* Keep the control card proportional to the rest of the UI.  At 720p the
     * scale is 1.0; larger displays grow the card, smaller ones shrink it. */
    float cs = (float)L->font_scale_x100 / 120.0f;
    if (cs < 0.70f) cs = 0.70f;
    if (cs > 1.80f) cs = 1.80f;

    /* Card size follows the viewport, not just the font scale: a 320x240
     * screen should get a small popup, while a 2K screen can grow larger. */
    float vscale = (float)L->w / 1280.0f;
    float vscale_h = (float)L->h / 720.0f;
    if (vscale_h < vscale) vscale = vscale_h;
    if (vscale < 0.65f) vscale = 0.65f;
    if (vscale > 1.75f) vscale = 1.75f;

    int base_w = 420, base_h = 340;
    if (app->control_view == STATUS_WIFI) { base_w = 620; base_h = 480; }
    if (app->control_view == STATUS_BATTERY) {
        base_w = 360;
        base_h = 320;
    }
    else if (app->control_view == STATUS_VOLUME) { base_w = 320; base_h = 240; }
    else if (app->control_view == STATUS_CLOCK) { base_w = 300; base_h = 200; }
    else if (app->control_view == STATUS_PAD) { base_w = 340; base_h = 240; }

    int max_w = L->w - L->pad * 2;
    int width_cap = (int)((float)L->w * 0.80f);
    if (max_w > width_cap) max_w = width_cap;
    int desired_w = (int)((float)base_w * vscale + 0.5f);
    int desired_h = (int)((float)base_h * vscale + 0.5f);
    int pw = ui_min(max_w, desired_w);
    if (pw < 230) pw = ui_min(max_w, 230);
    int py = L->top_y + L->top_h + 6;
    int avail_h = L->footer_y - py - 6;
    float hfrac = L->h <= 400 ? 0.90f : 0.96f;
    int height_cap = (int)((float)avail_h * hfrac);
    int screen_h_cap = (int)((float)L->h *
                             (app->control_view == STATUS_WIFI ? 0.70f : 0.60f));
    if (height_cap > screen_h_cap) height_cap = screen_h_cap;
    int base_ph = ui_min(avail_h, desired_h);
    if (base_ph > height_cap) base_ph = height_cap;
    int min_ph = ui_min(avail_h, 150);
    if (min_ph > height_cap) min_ph = height_cap;
    if (base_ph < min_ph) base_ph = min_ph;
    if (base_ph < 120) base_ph = 120;

    /* 先按实际文字行数测出需要的高度；只有内容变多才增加卡片高度。 */
    int measure_w = (int)((float)pw / cs + 0.5f);
    int measure_inner = ui_clamp(measure_w * 4 / 100, 12, 24);
    int measure_cw = measure_w - measure_inner * 2;
    int base_content_h = (int)((float)base_ph / cs + 0.5f);
    ui_set_draw_scale(cs);
    int need_content_h = control_required_content_h(app, measure_cw, base_content_h);
    int need_ph = (int)((float)need_content_h * cs + 0.5f);
    int ph = base_ph;
    if (need_ph > ph) ph = need_ph;
    if (ph > avail_h) ph = avail_h;

    int px = L->w - L->pad - pw;
    if (px < L->pad) px = L->pad;
    if (px + pw > L->w - L->pad) px = L->w - L->pad - pw;
    if (py < L->top_y + L->top_h) py = L->top_y + L->top_h;
    if (py + ph > L->footer_y - 2) ph = L->footer_y - 2 - py;
    if (ph < 120 && avail_h >= 120) ph = 120;
    /* The battery card has the most content (brightness + battery + CPU/GPU).
     * Let it use the free space below the top bar instead of a fixed height;
     * the card itself still scrolls if even that is not enough. */
    if (app->control_view == STATUS_BATTERY) {
        /* Use every pixel available below the top bar; scroll only if the
         * content is still taller than this. */
        int target = avail_h;
        if (target < 120) target = avail_h;
        if (ph < target) ph = target;
    }

    /* Control centre is a quick panel: anchor it under the status icons in
     * the top-right corner instead of centring it like a dialog. */
    {
        int fx, fy, fw, fh;
        ui_modal_free_rect(app, &fx, &fy, &fw, &fh);
        if (pw > fw) pw = fw;
        if (ph > fh) ph = fh;
        px = fx + fw - pw;
        py = fy;
    }

    /* 外层面板保持原始大小，不乘 cs；内部内容再按 cs 缩放。
     * Use the same baked liquid glass as other dialogs so the control centre
     * samples the page behind it instead of being an opaque sheet. */
    ui_set_draw_scale(1.0f);
    int ppx = ui_scale_x(px);
    int ppy = ui_scale_y(py);
    int ppw = ui_scale_x(pw);
    int pph = ui_scale_y(ph);
    int prad = ui_scale_y(ui_clamp((int)(30.0f * cs), 18, 46));
    /* Low tint keeps the panel a translucent liquid-glass sheet.  The old
     * 205/255 tint mixed 80 % of the very dark theme surface into it, which
     * made the control centre look like an opaque black card. */
    /* Match the bottom action bar: GLASS_BAR carries the bar's stronger
     * body, top sheen and directional rim instead of the flatter panel
     * material. */
    lv_obj_t *panel = backdrop_glass(app->ui.modal, ppx, ppy, ppw, pph,
                                     prad, PAL.is_light ? 60 : 40,
                                     GLASS_BAR);
    lv_obj_set_style_bg_opa(panel, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(panel, panel_clicked, LV_EVENT_CLICKED, NULL);
    app->ui.modal_panel = panel;
    if (!g_control_refresh) ui_fade_in_modal(app);

    /* 面板本身不使用 cs；内部内容除以 cs 后，缩放结果刚好铺满面板。 */
    ui_set_draw_scale(cs);
    int content_w = (int)((float)pw / cs + 0.5f);
    int content_h = (int)((float)ph / cs + 0.5f);
    bool tiny = content_h < 210;
    int inner = ui_clamp(content_w * 4 / 100, 12, 24);
    int cw = content_w - inner * 2;
    int header_h = tiny ? 26 : ui_clamp(content_h * 9 / 100, 32, 48);
    const char *heading = app->control_view == STATUS_BATTERY ? "电源" :
                          app->control_view == STATUS_VOLUME ? "音量" :
                          app->control_view == STATUS_CLOCK ? "时间" :
                          app->control_view == STATUS_PAD ? "手柄" : "控制中心";
    lv_font_t *hfont = tiny ? FONT_MD : (L->w < 600 ? FONT_LG : FONT_XL);
    while (hfont != FONT_XS && lv_font_get_line_height(hfont) > header_h - 2) {
        if (hfont == FONT_XL) hfont = FONT_LG;
        else if (hfont == FONT_LG) hfont = FONT_MD;
        else if (hfont == FONT_MD) hfont = FONT_SM;
        else hfont = FONT_XS;
    }
    int hline = lv_font_get_line_height(hfont);
    int title_y = (header_h - hline) / 2;
    if (title_y < 8) title_y = 8;
    ui_label(panel, heading, hfont, PAL.text, inner + 2, title_y, cw, hline + 2);

    if (app->control_view != STATUS_WIFI) {
        int card_y = header_h + 6;
        int card_h = content_h - card_y - 10;
        lv_obj_t *card = ui_rect(panel, inner, card_y, cw, card_h, 16, PAL.card);
        lv_obj_set_style_bg_opa(card, 90, 0);
        ui_glass_attach(card, 16, false);
        if (app->control_view == STATUS_BATTERY) {
            lv_obj_set_style_pad_all(card, 0, 0);
            lv_obj_set_scroll_dir(card, LV_DIR_VER);
            ui_scrollbar_style(card);
            lv_obj_add_flag(card, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
        }
        /* Right pane sits directly on the control panel, like settings. */
        if (app->control_view == STATUS_BATTERY) {
            int pct = app->sys.battery;
            bool has_cpu = app->perf.available;
            bool has_gpu = app->gpu.available;
            int modules = (has_cpu ? 1 : 0) + (has_gpu ? 1 : 0);
            bool compact;
            bool very_compact;
            if (modules >= 2) {
                very_compact = card_h < 260;
                compact = card_h < 380;
            } else {
                very_compact = card_h < 190;
                compact = card_h < 240;
            }
            int module_h = very_compact ? 30 : (compact ? 34 : 54);
            int module_gap = very_compact ? 2 : 4;
            int bright_h = very_compact ? 32 : (compact ? 36 : 44);
            int bright_gap = 2;
            int body_y = bright_h + bright_gap;
            int body_h = card_h - body_y;
            if (body_h < 40) body_h = 40;
            int footer_h = 0;
            int modules_total = modules > 0 ?
                modules * module_h + (modules - 1) * module_gap + 6 : 0;
            int hero_h = body_h - modules_total;
            if (hero_h < 0) hero_h = 0;

            int icon_size = very_compact ? 0 : (compact ? 30 : ui_clamp(card_h * 18 / 100, 36, 64));
            lv_font_t *icon_font = icon_size > 54 ? FONT_HERO : FONT_XXL;
            lv_font_t *big_font = very_compact ? FONT_LG : (compact ? FONT_XL : FONT_XXL);
            lv_font_t *state_font = (compact || very_compact) ? FONT_XS : FONT_SM;
            char state[128];
            if (pct < 0) snprintf(state, sizeof(state), "没有检测到电池");
            else snprintf(state, sizeof(state), "%s  /  %s",
                          app->sys.charging ? "充电中" : "使用电池",
                          pct <= 15 ? "电量偏低" : "电量正常");
            int health = app->sys.battery_health;
            char hbuf[96];
            uint32_t hcolor = PAL.text;
            if (health >= 0) {
                const char *raw = battery_health_text(app->sys.battery_health_label);
                if (raw && *raw)
                    snprintf(hbuf, sizeof(hbuf), "电池健康度  %d%%  /  %s", health, raw);
                else
                    snprintf(hbuf, sizeof(hbuf), "电池健康度  %d%%", health);
                hcolor = health >= 80 ? PAL.success : (health >= 60 ? PAL.warning : PAL.danger);
            } else {
                snprintf(hbuf, sizeof(hbuf), "电池健康度  未知");
            }

            int text_w = cw - 24;
            if (text_w < 40) text_w = 40;
            int h_icon = very_compact ? 0 : (compact ? 30 : icon_size + 6);
            int h_big = very_compact ? 26 : (compact ? 32 : 42);
            int h_state = control_text_height(state, state_font, text_w);
            int h_health = control_text_height(hbuf, FONT_XS, text_w);
            /* 极端缩放时只保留核心信息，避免多行文字叠在卡片底部。 */
            if (card_h < 84) {
                icon_size = 0;
                h_icon = 0;
                big_font = card_h < 58 ? FONT_SM : FONT_MD;
                h_big = ui_text_height(big_font);
                h_health = 0;
                if (card_h < 46) h_state = 0;
            }
            int gap2 = 1;
            int items = (h_icon > 0 ? 1 : 0) + 1 +
                        (h_state > 0 ? 1 : 0) + (h_health > 0 ? 1 : 0);
            int gaps = items > 1 ? items - 1 : 0;
            int stack = h_icon + h_big + h_state + h_health + gap2 * gaps;
            /* The card is vertically scrollable; keep all modules and let the
             * content extend below the viewport instead of hiding them. */
            if (hero_h < stack + 6) hero_h = stack + 6;
            int top = body_y + (hero_h - stack) / 2;
            if (top < body_y + 1) top = body_y + 1;

            if (icon_size > 0) {
                ui_label_center(card, pct >= 0 ? battery_icon(pct) : LV_SYMBOL_CHARGE,
                                icon_font, PAL.text, 0, top, cw, h_icon);
            }
            char big[64];
            if (pct >= 0) snprintf(big, sizeof(big), "%d%%", pct);
            else snprintf(big, sizeof(big), "AC / 未知");
            int y_cur = top + h_icon;
            if (h_icon > 0) y_cur += gap2;
            ui_label_center(card, big, big_font, PAL.text, 0, y_cur, cw, h_big);
            y_cur += h_big + gap2;
            if (h_state > 0) {
                ui_label_center(card, state, state_font, PAL.text,
                                (cw - text_w) / 2, y_cur, text_w, h_state);
                y_cur += h_state + gap2;
            }
            if (h_health > 0) {
                ui_label_center(card, hbuf, FONT_XS, hcolor,
                                (cw - text_w) / 2, y_cur, text_w, h_health);
            }

            if (modules > 0) {
                lv_obj_t *divider = ui_rect(card, 12, body_y + hero_h, cw - 24, 1, 0, PAL.border);
                lv_obj_set_style_bg_opa(divider, 190, 0);
                int my = body_y + hero_h + 4;
                if (has_cpu) {
                    draw_power_module(app, card, my, cw, module_h, false,
                                      compact || very_compact, very_compact);
                    my += module_h + (has_gpu ? module_gap : 0);
                }
                if (has_gpu) {
                    draw_power_module(app, card, my, cw, module_h, true,
                                      compact || very_compact, very_compact);
                }
                if (footer_h > 0) {
                    char hint[96];
                    ui_button_hint(app, hint, sizeof(hint), modules > 1 ?
                        "{A} 应用" :
                        "{A} 应用");
                    ui_label(card, hint, FONT_XS, PAL.text,
                             14, body_y + body_h - 36, cw - 28, 16);
                    const char *detail = (app->power_module == 1 && has_gpu) ?
                        app->gpu.detail : app->perf.detail;
                    if (!detail || !*detail) detail = "由系统驱动管理";
                    ui_label(card, detail, FONT_XS, PAL.text,
                             14, body_y + body_h - 18, cw - 28, 18);
                }
            }
            draw_brightness_strip(app, card, 2, cw, bright_h,
                                  compact || very_compact);
        } else if (app->control_view == STATUS_VOLUME) {
            int vol = app->sysvol.percent;
            bool muted = !app->sysvol.available || app->sysvol.muted || vol <= 0;
            bool compact = card_h < 180;
            bool ultra = card_h < 92;
            bool show_icon = card_h >= 72;
            bool show_hint = card_h >= 70;
            lv_font_t *big = ultra ? FONT_MD : (compact ? FONT_XL : FONT_XXL);
            int h_big = ui_text_height(big);
            int top = 0;
            app->ui.control_volume_icon = NULL;
            if (show_icon) {
                app->ui.control_volume_icon =
                    ui_label_center(card, volume_symbol(vol, muted), big,
                                    PAL.text, 0, top, cw, h_big);
                top += h_big + 2;
            }
            char pbuf[16];
            if (!app->sysvol.available) snprintf(pbuf, sizeof(pbuf), "--");
            else snprintf(pbuf, sizeof(pbuf), "%d%%", vol);
            app->ui.control_volume_value =
                ui_label_center(card, pbuf, big, PAL.text,
                                0, top, cw, h_big + 4);

            const char *hint = !app->sysvol.available ? "系统音量不可用（需要 PipeWire / wpctl）" :
                               "拖动滑块";
            int hint_h = show_hint ? control_text_height(hint, FONT_XS, cw - 8) : 0;
            int hint_y = show_hint ? card_h - hint_h - 4 : card_h;
            int value_bottom = top + h_big + 4;
            int track_w = cw - 48;
            int track_x = (cw - track_w) / 2;
            int track_y = card_h * 62 / 100;
            if (track_y < value_bottom + 8) track_y = value_bottom + 8;
            if (show_hint && track_y > hint_y - 24) track_y = hint_y - 24;
            if (track_y > card_h - 10) track_y = card_h - 10;
            if (track_y < value_bottom + 4) track_y = value_bottom + 4;
            int track_h = compact ? 4 : 6;
            int knob = compact ? 16 : 22;
            lv_obj_t *track = ui_rect(card, track_x, track_y, track_w, track_h,
                                      track_h / 2, PAL.elevated);
            lv_obj_set_style_bg_opa(track, 235, 0);
            lv_obj_t *fill = ui_rect(card, track_x, track_y, track_w, track_h,
                                     track_h / 2, PAL.accent2);
            lv_obj_t *knob_obj = ui_rect(card, track_x,
                                         track_y + track_h / 2 - knob / 2,
                                         knob, knob, knob / 2, 0xFFFFFF);
            lv_obj_set_style_bg_opa(knob_obj, 255, 0);
            lv_obj_set_style_shadow_width(knob_obj, compact ? 6 : 10, 0);
            lv_obj_set_style_shadow_color(knob_obj, lv_color_hex(0x000000), 0);
            lv_obj_set_style_shadow_opa(knob_obj, 90, 0);

            app->ui.control_volume_bar = fill;
            app->ui.control_volume_slider = knob_obj;
            app->ui.control_volume_track_x = ui_scale_x(track_x);
            app->ui.control_volume_track_w = ui_scale_x(track_w);
            app->ui.control_volume_knob_size = ui_scale_x(knob);
            app->ui.control_volume_bar_full = app->ui.control_volume_track_w;

            lv_obj_t *hit = ui_rect(card, track_x - knob / 2,
                                    track_y - (36 - track_h) / 2,
                                    track_w + knob, 36, 18, 0x000000);
            lv_obj_set_style_bg_opa(hit, LV_OPA_TRANSP, 0);
            lv_obj_add_flag(hit, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(hit, volume_slider_drag, LV_EVENT_PRESSED, app);
            lv_obj_add_event_cb(hit, volume_slider_drag, LV_EVENT_PRESSING, app);

            if (show_hint) {
                ui_label_center(card, hint, FONT_XS, PAL.text,
                                4, hint_y, cw - 8, hint_h);
            }
            ui_update_volume_modal(app);
        } else if (app->control_view == STATUS_CLOCK) {
            time_t now = time(NULL);
            struct tm tmv;
            localtime_r(&now, &tmv);
            char timebuf[32], datebuf[64];
            strftime(timebuf, sizeof(timebuf), "%H:%M", &tmv);
            strftime(datebuf, sizeof(datebuf), "%Y-%m-%d  %A", &tmv);
            bool ultra = card_h < 84;
            lv_font_t *time_font = ultra ? (card_h < 58 ? FONT_MD : FONT_LG) : FONT_HERO;
            lv_font_t *date_font = ultra ? FONT_XS : FONT_MD;
            bool show_date = card_h >= 52;
            bool show_local = card_h >= 76;
            int time_h = ui_text_height(time_font);
            int date_h = show_date ? control_text_height(datebuf, date_font, cw - 16) : 0;
            int local_h = show_local ? ui_text_height(FONT_XS) : 0;
            int total_h = time_h +
                          (show_date ? 4 + date_h : 0) +
                          (show_local ? 4 + local_h : 0);
            int top_y = (card_h - total_h) / 2;
            if (top_y < 4) top_y = 4;
            ui_label_center(card, timebuf, time_font, PAL.text, 0, top_y, cw, time_h);
            top_y += time_h;
            if (show_date) {
                top_y += 4;
                ui_label_center(card, datebuf, date_font, PAL.text, 8, top_y,
                                cw - 16, date_h);
                top_y += date_h;
            }
            if (show_local) {
                top_y += 4;
                ui_label_center(card, "本地时间", FONT_XS, PAL.text, 0, top_y,
                                cw, local_h);
            }
        } else {
            const char *name = backend_controller_name(&app->backend);
            int batt = backend_controller_battery(&app->backend);
            bool ultra = card_h < 84;
            bool show_labels = !ultra && card_h >= 120;
            bool show_hint = card_h >= 60;
            lv_font_t *name_font = ultra ? FONT_SM : (card_h >= 150 ? FONT_LG : FONT_MD);
            lv_font_t *line_font = ultra ? FONT_XS : (card_h >= 150 ? FONT_SM : FONT_XS);
            const char *disp_name = name && *name ? name : "未连接手柄";
            char line[160];
            if (batt >= 0) snprintf(line, sizeof(line), "已连接  /  手柄电量 %d%%", batt);
            else if (name && *name) snprintf(line, sizeof(line), "已连接");
            else snprintf(line, sizeof(line), "使用键盘操作");
            char labels[128];
            snprintf(labels, sizeof(labels), "%s / %s    %s / %s",
                     backend_shoulder_left_label(&app->backend),
                     backend_shoulder_right_label(&app->backend),
                     backend_trigger_left_label(&app->backend),
                     backend_trigger_right_label(&app->backend));
            char hint[64];
            ui_button_hint(app, hint, sizeof(hint), "{A} 确认  {B} 返回");
            int text_w = cw - 16;
            int name_h = control_text_height(disp_name, name_font, text_w);
            int line_h = control_text_height(line, line_font, text_w);
            int labels_h = show_labels ? control_text_height(labels, FONT_XS, text_w) : 0;
            int hint_h = show_hint ? control_text_height(hint, FONT_XS, text_w) : 0;
            int total_h = name_h + 4 + line_h +
                          (labels_h > 0 ? 4 + labels_h : 0);
            int body_h = card_h - (show_hint ? hint_h + 6 : 0);
            int top_y = (body_h - total_h) / 2;
            if (top_y < 4) top_y = 4;
            ui_label_center(card, disp_name, name_font, PAL.text,
                            8, top_y, text_w, name_h);
            top_y += name_h + 4;
            ui_label_center(card, line, line_font, PAL.text,
                            8, top_y, text_w, line_h);
            top_y += line_h;
            if (labels_h > 0) {
                top_y += 4;
                ui_label_center(card, labels, FONT_XS, PAL.text,
                                8, top_y, text_w, labels_h);
            }
            if (show_hint) {
                int hint_y = card_h - hint_h - 4;
                ui_label_center(card, hint, FONT_XS, PAL.text,
                                8, hint_y, text_w, hint_h);
            }
        }
        return;
    }

    int y = header_h;
    int side_w = ui_clamp(cw * 34 / 100, 116, 210);
    int gap = ui_clamp(cw * 2 / 100, 6, 12);
    int right_x = inner + side_w + gap;
    int right_w = cw - side_w - gap;
    if (right_w < 90) right_w = 90;
    bool compact = side_w < 150 || right_w < 260;
    char hintbuf[160];
    ui_button_hint(app, hintbuf, sizeof(hintbuf), compact
        ? "{A} 选择  {X} 开关  {Y} 扫描  {B} 返回"
        : "{A} 展开/连接    {X} 开关    {Y} 刷新    {B} 返回");
    const char *hint = hintbuf;
    int bottom_h = control_text_height(hint, FONT_XS, cw - 8) + 4;
    int area_bottom = content_h - bottom_h - 8;
    if (area_bottom < y + 40) area_bottom = y + 40;

    int row_gap = 12;
    int avail_rows = area_bottom - y;
    int radio_h = ui_clamp((avail_rows - row_gap * 5) / 6, 36, 96);
    int row_y = y;
    control_radio_row(app, panel, inner, row_y, side_w, radio_h, false,
                      cs, compact, tiny);
    row_y += radio_h + row_gap;
    control_radio_row(app, panel, inner, row_y, side_w, radio_h,
                      true, cs, compact, tiny);
    row_y += radio_h + row_gap;
    control_option_row(app, panel, inner, row_y, side_w, radio_h, 2,
                       true, cs, compact, tiny);
    row_y += radio_h + row_gap;
    control_option_row(app, panel, inner, row_y, side_w, radio_h, 3,
                       false, cs, compact, tiny);
    row_y += radio_h + row_gap;
    control_gamepad_row(app, panel, inner, row_y, side_w, radio_h,
                        cs, compact, tiny);
    row_y += radio_h + row_gap;
    control_light_row(app, panel, inner, row_y, side_w, radio_h,
                      cs, compact, tiny);

    /* no divider: the dialog is a transparent sheet */

    /* Power is an inline right-hand section, just like the Wi-Fi/Bluetooth
     * device list.  CPU, GPU and brightness all live here. */
    if (app->control_row == 2) {
        int ch = area_bottom - y;
        if (ch < 120) ch = 120;
        lv_obj_t *card = ui_rect(panel, right_x, y, right_w, ch, 12, PAL.card);
        lv_obj_set_style_bg_opa(card, 0, 0);
        lv_obj_set_style_border_width(card, 0, 0);
        lv_obj_set_style_pad_all(card, 0, 0);
        lv_obj_set_scroll_dir(card, LV_DIR_VER);
        ui_scrollbar_style(card);
        lv_obj_add_flag(card, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t *focus_obj = NULL;
        bool pcompact = right_w < 360 || ch < 300;
        bool pvery = ch < 240;
        bool has_cpu = app->perf.available;
        bool has_gpu = app->gpu.available;
        int py = 10;
        if (!has_cpu && !has_gpu) {
            ui_label_center(card, "当前平台未提供 CPU/GPU 性能调节",
                            FONT_XS, PAL.text, 8, 24, right_w - 16, 40);
            py = 72;
        } else {
            if (has_cpu) {
                draw_power_module(app, card, py, right_w, 0, false,
                                  pcompact, pvery);
                py += pcompact ? 60 : 74;
            }
            if (has_cpu && has_gpu) {
                lv_obj_t *div = ui_rect(card, 12, py - 8, right_w - 24, 1,
                                        0, PAL.text);
                lv_obj_set_style_bg_opa(div, 190, 0);
            }
            if (has_gpu) {
                draw_power_module(app, card, py, right_w, 0, true,
                                  pcompact, pvery);
                py += pcompact ? 60 : 74;
            }
        }
        lv_obj_t *div = ui_rect(card, 12, py - 6, right_w - 24, 1, 0, PAL.border);
        lv_obj_set_style_bg_opa(div, 190, 0);
        ui_label(card, "亮度", FONT_XS, PAL.text, 14, py + 2, right_w - 28, 18);
        draw_brightness_strip(app, card, py + 24, right_w, 44, pcompact);
        py += 70;

        /* Fan */
        lv_obj_t *divf = ui_rect(card, 12, py - 8, right_w - 24, 1, 0, PAL.border);
        lv_obj_set_style_bg_opa(divf, 190, 0);
        lv_obj_t *fan_head = ui_rect(card, 8, py, right_w - 16, 22, 9, 0x000000);
        lv_obj_set_style_bg_opa(fan_head, LV_OPA_TRANSP, 0);
        lv_obj_add_flag(fan_head, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(fan_head, fan_toggle_clicked, LV_EVENT_CLICKED, app);
        if (app->control_col == 1 && app->power_row == 2) {
            ui_set_focus_ring(fan_head, true, PAL.accent2);
            focus_obj = fan_head;
        }
        ui_label(card, "风扇", FONT_SM, PAL.text, 14, py + 1, 60, 20);
        char fan_s[64];
        if (!app->fan.available) snprintf(fan_s, sizeof(fan_s), "不可用");
        else if (!app->fan.manual) snprintf(fan_s, sizeof(fan_s), "自动");
        else snprintf(fan_s, sizeof(fan_s), "手动 %d%%", app->fan.percent);
        if (app->fan.temp_c > 0) {
            char t[32];
            snprintf(t, sizeof(t), "  %d°C", app->fan.temp_c);
            strncat(fan_s, t, sizeof(fan_s) - strlen(fan_s) - 1);
        }
        ui_label(card, fan_s, FONT_SM, PAL.text, 60, py + 1,
                 right_w - 150, 20);
        lv_obj_t *fan_mode = ui_rect(card, right_w - 84, py - 1, 76, 22, 11,
                                     app->fan.manual ? PAL.accent : PAL.elevated);
        lv_obj_set_style_bg_opa(fan_mode, 90, 0);
        lv_obj_set_style_border_width(fan_mode, 1, 0);
        lv_obj_set_style_border_color(fan_mode, lv_color_hex(
            app->fan.manual ? PAL.accent : PAL.border), 0);
        lv_obj_set_style_border_opa(fan_mode, 150, 0);
        ui_glass_attach(fan_mode, 11, false);
        lv_obj_add_flag(fan_mode, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(fan_mode, fan_toggle_clicked, LV_EVENT_CLICKED, app);
        ui_label_center(fan_mode, app->fan.manual ? "手动" : "自动",
                        FONT_XS, PAL.text, 0, 2, 76, 18);

        int fan_min = 5;
        int fan_val = app->fan.available ? app->fan.percent : 30;
        if (fan_val < fan_min) fan_val = fan_min;
        draw_tune_slider(app, card, 18, py + 30, right_w - 36,
                         TUNE_FAN, 0, fan_min, 100, fan_val);

        lv_obj_t *fan_persist = ui_rect(card, 14, py + 50, right_w - 28, 22, 9, 0x000000);
        lv_obj_set_style_bg_opa(fan_persist, LV_OPA_TRANSP, 0);
        lv_obj_add_flag(fan_persist, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(fan_persist, fan_persist_clicked, LV_EVENT_CLICKED, app);
        if (app->control_col == 1 && app->power_row == 3) {
            ui_set_focus_ring(fan_persist, true, PAL.accent2);
            focus_obj = fan_persist;
        }
        char fph[64];
        snprintf(fph, sizeof(fph), "持久化风扇: %s", app->config.fan_persist ? "开" : "关");
        ui_label(card, fph, FONT_SM, app->config.fan_persist ? PAL.accent2 : PAL.text,
                 14, py + 51, right_w - 28, 20);
        py += 78;

        /* Advanced frequency, collapsed by default. */
        lv_obj_t *adv_head = ui_rect(card, 8, py, right_w - 16, 22, 9, 0x000000);
        lv_obj_set_style_bg_opa(adv_head, LV_OPA_TRANSP, 0);
        lv_obj_add_flag(adv_head, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(adv_head, adv_toggle_clicked, LV_EVENT_CLICKED, app);
        if (app->control_col == 1 && app->power_row == 4 &&
            (!app->power_adv_open || app->adv_focus < 0)) {
            ui_set_focus_ring(adv_head, true, PAL.accent2);
            focus_obj = adv_head;
        }
        ui_label(card, "高级频率", FONT_SM, PAL.text, 14, py + 1, 110, 20);
        ui_label(card, app->power_adv_open ? LV_SYMBOL_UP : LV_SYMBOL_DOWN,
                 FONT_XS, PAL.text, right_w - 30, py + 2, 16, 16);
        py += 26;

        if (app->power_adv_open) {
            int ncpu = perf_cluster_count(&app->perf);
            int af = 0;
            for (int i = 0; i < ncpu; i++) {
                const PerfCluster *c = perf_cluster_at(&app->perf, i);
                if (!c || c->freq_count <= 0) continue;
                int vidx = 0;
                for (int k = 0; k < c->freq_count; k++)
                    if (c->freqs[k] <= c->max_freq) vidx = k;
                lv_obj_t *fr = ui_rect(card, 8, py - 2, right_w - 16, 46, 9, 0x000000);
                lv_obj_set_style_bg_opa(fr, LV_OPA_TRANSP, 0);
                if (app->control_col == 1 && app->power_row == 4 &&
                    app->adv_focus == af) {
                    ui_set_focus_ring(fr, true, PAL.accent2);
                    focus_obj = fr;
                }
                char lab[64];
                snprintf(lab, sizeof(lab), "%s  %ld MHz", c->label,
                         c->max_freq / 1000);
                ui_label(card, lab, FONT_SM, PAL.text, 14, py, right_w - 28, 20);
                draw_tune_slider(app, card, 18, py + 24, right_w - 36,
                                 TUNE_CPU_MAX, i, 0, c->freq_count - 1, vidx);
                py += 52;
                af++;
            }
            if (gpu_has_freq_control(&app->gpu)) {
                int gc = gpu_freq_count(&app->gpu);
                int gidx = gpu_freq_current_index(&app->gpu);
                lv_obj_t *fr = ui_rect(card, 8, py - 2, right_w - 16, 46, 9, 0x000000);
                lv_obj_set_style_bg_opa(fr, LV_OPA_TRANSP, 0);
                if (app->control_col == 1 && app->power_row == 4 &&
                    app->adv_focus == af) {
                    ui_set_focus_ring(fr, true, PAL.accent2);
                    focus_obj = fr;
                }
                char lab[64];
                if (gpu_freq_is_level(&app->gpu))
                    snprintf(lab, sizeof(lab),
                             i18n_language() == 1 ? "GPU max  Level %d/%d"
                                                  : "GPU 最高  档位 %d/%d",
                             gidx + 1, gc);
                else
                    snprintf(lab, sizeof(lab),
                             i18n_language() == 1 ? "GPU max  %ld MHz"
                                                  : "GPU 最高  %ld MHz",
                             gpu_freq_at(&app->gpu, gidx) / 1000000);
                ui_label(card, lab, FONT_SM, PAL.text, 14, py, right_w - 28, 20);
                draw_tune_slider(app, card, 18, py + 24, right_w - 36,
                                 TUNE_GPU_MAX, 0, 0, gc - 1, gidx);
                py += 52;
                af++;
            }
            lv_obj_t *rst = ui_rect(card, 14, py, (right_w - 36) / 2, 22, 11, PAL.elevated);
            lv_obj_set_style_bg_opa(rst, 70, 0);
            ui_glass_attach(rst, 11, false);
            lv_obj_add_flag(rst, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(rst, tune_restore_clicked, LV_EVENT_CLICKED, app);
            if (app->control_col == 1 && app->power_row == 4 &&
                app->adv_focus == af) {
                ui_set_focus_ring(rst, true, PAL.accent2);
                focus_obj = rst;
            }
            ui_label_center(rst, "恢复自动", FONT_XS, PAL.text, 0, 2,
                            (right_w - 36) / 2, 18);
            lv_obj_t *freqp = ui_rect(card, 14 + (right_w - 36) / 2 + 8, py,
                                      (right_w - 36) / 2, 22, 11, PAL.elevated);
            lv_obj_set_style_bg_opa(freqp, 70, 0);
            ui_glass_attach(freqp, 11, false);
            lv_obj_add_flag(freqp, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_add_event_cb(freqp, freq_persist_clicked, LV_EVENT_CLICKED, app);
            if (app->control_col == 1 && app->power_row == 4 &&
                app->adv_focus == af + 1) {
                ui_set_focus_ring(freqp, true, PAL.accent2);
                focus_obj = freqp;
            }
            char fpl[64];
            snprintf(fpl, sizeof(fpl), "持久化: %s", app->config.freq_persist ? "开" : "关");
            ui_label_center(freqp, fpl, FONT_XS,
                            app->config.freq_persist ? PAL.accent2 : PAL.text,
                            0, 2, (right_w - 36) / 2, 18);
            py += 30;
        }

        g_power_card = card;
        lv_obj_update_layout(card);
        /* When focus is driving the pane, let the focused row decide the
         * scroll position.  Restoring the previous scroll first made UP jump
         * to the bottom when the advanced-frequency section expanded. */
        if (!focus_obj)
            lv_obj_scroll_to_y(card, g_power_scroll_y, LV_ANIM_OFF);
        lv_obj_update_layout(card);
        if (focus_obj) lv_obj_scroll_to_view(focus_obj, LV_ANIM_OFF);
        lv_obj_update_layout(card);

        char phint[160];
        ui_button_hint(app, phint, sizeof(phint),
                       compact ? "{A} 应用  {B} 返回"
                               : "{A} 应用    {B} 返回");
        int hy = content_h - bottom_h - 2;
        ui_label_center(panel, phint, FONT_XS, PAL.text,
                        inner, hy, cw - 8, bottom_h);
        return;
    }

    if (app->control_row == 5) {
        control_light_pane(app, panel, right_x, y, right_w,
                           area_bottom - y, compact);
        char lhint[160];
        ui_button_hint(app, lhint, sizeof(lhint),
                       compact ? "{A} 切换  {B} 返回"
                               : "{A} 切换/确认    {B} 返回");
        int hy = content_h - bottom_h - 2;
        ui_label_center(panel, lhint, FONT_XS, PAL.text,
                        inner, hy, cw - 8, bottom_h);
        return;
    }

    if (app->control_row == 4) {
        control_gamepad_pane(app, panel, right_x, y, right_w,
                             area_bottom - y, compact);
        char ghint[160];
        ui_button_hint(app, ghint, sizeof(ghint),
                       compact ? "{A} 切换  {B} 返回"
                               : "{A} 切换手柄预设    {B} 返回");
        int hy = content_h - bottom_h - 2;
        ui_label_center(panel, ghint, FONT_XS, PAL.text,
                        inner, hy, cw - 8, bottom_h);
        return;
    }

    if (app->control_row == 3) {
        control_volume_pane(app, panel, right_x, y, right_w,
                            area_bottom - y, compact);
        char vhint[160];
        ui_button_hint(app, vhint, sizeof(vhint),
                       compact ? "{B} 返回"
                               : "{A} 切换/静音    {B} 返回");
        int hy = content_h - bottom_h - 2;
        ui_label_center(panel, vhint, FONT_XS, PAL.text,
                        inner, hy, cw - 8, bottom_h);
        return;
    }

    int section_h = tiny ? 16 : 20;
    lv_obj_t *list_focus_row = NULL;
    bool bt = app->control_radio == 1;
    if (app->control_expanded) {
        /* Very light layer behind the device list: keeps the text readable
         * over a busy wallpaper without turning the glass opaque. */
        lv_obj_t *lc = ui_rect(panel, right_x, y, right_w, area_bottom - y,
                               12, PAL.card);
        lv_obj_set_style_bg_opa(lc, 0, 0);
        lv_obj_set_style_border_width(lc, 0, 0);
    }
    int count = bt ? app->bt.count : app->wifi.count;
    char section[64];
    if (bt) snprintf(section, sizeof(section), "蓝牙设备  %d", count);
    else snprintf(section, sizeof(section), "可用网络  %d", count);
    int pane_pad = 8;
    int pane_top = y + 8;
    ui_label(panel, section, FONT_SM, PAL.text,
             right_x + pane_pad, pane_top,
             right_w - pane_pad * 2, section_h);

    if (!app->control_expanded) {
        ui_label(panel, "点击左侧的 Wi-Fi 或蓝牙查看扫描设备",
                 FONT_XS, PAL.text, right_x + pane_pad,
                 pane_top + section_h + 20, right_w - pane_pad * 2, 40);
    } else {
        int list_y = pane_top + section_h + 6;
        int list_h = area_bottom - list_y;
        if (list_h < 28) list_h = 28;
        int row_h = ui_clamp(list_h / 6, 34, 50);

        lv_obj_t *list = lv_obj_create(panel);
        lv_obj_remove_style_all(list);
        lv_obj_set_pos(list, ui_scale_x(right_x), ui_scale_y(list_y));
        lv_obj_set_size(list, ui_scale_x(right_w), ui_scale_y(list_h));
        lv_obj_set_style_pad_all(list, 0, 0);
        lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
        lv_obj_set_scroll_dir(list, LV_DIR_VER);
        ui_scrollbar_style(list);
        lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);

        if (count == 0) {
            const char *empty;
            if (bt) {
                if (!app->bt.available)
                    empty = app->bt.message[0] ? app->bt.message : "BlueZ 不可用";
                else if (bluetooth_scanning())
                    empty = "扫描中...";
                else if (!app->bt.enabled)
                    empty = "蓝牙已关闭";
                else
                    empty = "未发现设备，按 {Y} 重新扫描";
            } else {
                empty = app->wifi.available
                    ? (network_wifi_scanning() ? "扫描中..." :
                       !app->wifi.enabled ? "Wi-Fi 已关闭" :
                       (app->wifi.message[0] ? app->wifi.message :
                        "未发现网络，按 {Y} 重新扫描"))
                    : "NetworkManager 不可用";
            }
            char emptybuf[192];
            ui_button_hint(app, emptybuf, sizeof(emptybuf), empty);
            int empty_h = control_text_height(emptybuf, FONT_XS, right_w - 8);
            if (empty_h < 22) empty_h = 22;
            ui_label(list, emptybuf, FONT_XS, PAL.text,
                     pane_pad - 4, 6, right_w - pane_pad, empty_h);
        } else if (!bt) {
            int meta_w = compact ? 44 : 80;
            for (int i = 0; i < app->wifi.count; i++) {
                WifiNetwork *n = &app->wifi.items[i];
                int ry = i * row_h;
                int rh = row_h - 8;
                lv_obj_t *row = ui_rect(list, 0, ry, right_w - 4, rh, 9,
                                        n->active ? PAL.accent : PAL.card);
                lv_obj_set_style_bg_opa(row, n->active ? 42 : 66, 0);
                lv_obj_set_style_border_width(row, 1, 0);
                lv_obj_set_style_border_color(row,
                    lv_color_hex(n->active ? PAL.accent : PAL.border), 0);
                lv_obj_set_style_border_opa(row, n->active ? 130 : 50, 0);
                control_card_glow(app, row, n->active, cs * 0.65f);
                ui_glass_attach(row, 9, false);
                lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
                if (app->control_col == 1 && app->control_focus == i) {
                    ui_set_focus_ring(row, true, PAL.accent);
                    list_focus_row = row;
                }

                ui_label(row, LV_SYMBOL_WIFI, FONT_SM, PAL.text,
                         7, (rh - 20) / 2, 20, 20);
                int name_w = right_w - 26 - meta_w - 8;
                if (name_w < 24) name_w = 24;
                lv_obj_t *name = ui_label(row, n->ssid, FONT_SM, PAL.text,
                                          28, (rh - 20) / 2, name_w, 20);
                lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
                char meta[64];
                if (compact) {
                    snprintf(meta, sizeof(meta), "%d%%", n->signal);
                } else {
                    snprintf(meta, sizeof(meta), "%d%%%s%s", n->signal,
                             n->secure ? " 加密" : "",
                             n->active ? " 已连接" : "");
                }
                lv_obj_t *m = ui_label(row, meta, FONT_SM,
                                       n->active ? PAL.accent2 : PAL.text,
                                       right_w - meta_w - 6,
                                       (rh - 18) / 2, meta_w, 18);
                lv_obj_set_style_text_align(m, LV_TEXT_ALIGN_RIGHT, 0);

                WifiClickCtx *ctx = xmalloc(sizeof(*ctx));
                ctx->app = app;
                ctx->index = i;
                lv_obj_add_event_cb(row, network_clicked, LV_EVENT_CLICKED, ctx);
                lv_obj_add_event_cb(row, ctx_free, LV_EVENT_DELETE, ctx);
                if (app->ui.control_row_count < 64)
                    app->ui.control_rows[app->ui.control_row_count++] = row;
            }
        } else {
            int meta_w = compact ? 40 : 66;
            for (int i = 0; i < app->bt.count; i++) {
                BtDevice *d = &app->bt.items[i];
                int ry = i * row_h;
                int rh = row_h - 8;
                lv_obj_t *row = ui_rect(list, 0, ry, right_w - 4, rh, 9,
                                        d->connected ? PAL.accent : PAL.card);
                lv_obj_set_style_bg_opa(row, d->connected ? 42 : 66, 0);
                lv_obj_set_style_border_width(row, 1, 0);
                lv_obj_set_style_border_color(row,
                    lv_color_hex(d->connected ? PAL.accent : PAL.border), 0);
                lv_obj_set_style_border_opa(row, d->connected ? 130 : 50, 0);
                control_card_glow(app, row, d->connected, cs * 0.65f);
                ui_glass_attach(row, 9, false);
                lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
                if (app->control_col == 1 && app->control_focus == i) {
                    ui_set_focus_ring(row, true, PAL.accent);
                    list_focus_row = row;
                }

                ui_label(row, LV_SYMBOL_BLUETOOTH, FONT_SM, PAL.text,
                         7, (rh - 20) / 2, 20, 20);
                int name_w = right_w - 26 - meta_w - 8;
                if (name_w < 24) name_w = 24;
                const char *label = d->name[0] ? d->name :
                                   (d->address[0] ? d->address : "未知设备");
                lv_obj_t *name = ui_label(row, label, FONT_SM, PAL.text,
                                          28, (rh - 20) / 2, name_w, 20);
                lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
                const char *meta = d->connected ?
                    (compact ? "已连" : "已连接") :
                    (d->paired ? (compact ? "配对" : "已配对") : "");
                lv_obj_t *m = ui_label(row, meta, FONT_SM,
                                       d->connected ? PAL.accent2 : PAL.text,
                                       right_w - meta_w - 6,
                                       (row_h - 18) / 2, meta_w, 18);
                lv_obj_set_style_text_align(m, LV_TEXT_ALIGN_RIGHT, 0);

                BtClickCtx *ctx = xmalloc(sizeof(*ctx));
                ctx->app = app;
                ctx->index = i;
                lv_obj_add_event_cb(row, bt_clicked, LV_EVENT_CLICKED, ctx);
                lv_obj_add_event_cb(row, ctx_free, LV_EVENT_DELETE, ctx);
                if (app->ui.control_row_count < 64)
                    app->ui.control_rows[app->ui.control_row_count++] = row;
            }
        }
        if (g_control_list_radio != app->control_radio) {
            g_control_list_radio = app->control_radio;
            g_control_list_scroll_y = 0;
        }
        g_control_list = list;
        lv_obj_update_layout(list);
        if (!list_focus_row)
            lv_obj_scroll_to_y(list, g_control_list_scroll_y, LV_ANIM_OFF);
        lv_obj_update_layout(list);
        if (list_focus_row) lv_obj_scroll_to_view(list_focus_row, LV_ANIM_OFF);
        lv_obj_update_layout(list);
    }
    y = content_h - bottom_h - 2;
    /* 底部按键提示；网络面板不显示电量，避免底边与背景大卡片边框重叠。 */
    ui_label_center(panel, hint, FONT_XS, PAL.text,
                    inner, y, cw - 8, bottom_h);

}

// SPDX-License-Identifier: GPL-3.0-or-later
#include "app.h"
#include <unistd.h>
#include "layout.h"
#include "catalog.h"

bool g_embedded_page = false;

/* The outer display/layout size, captured outside embedded page builds.  The
 * About page runs inside ui_embed_panel(), which temporarily shrinks
 * app->backend.width and app->layout to the slot it is being drawn into;
 * using those values there reported the panel size instead of the screen. */
static int g_real_display_w, g_real_display_h;
static int g_real_layout_w, g_real_layout_h;
static bool g_layout_skip_fonts = false;
static bool g_embed_compact = false;
bool ui_embedded_compact(void) { return g_embed_compact; }
#include "i18n.h"
#include "theme.h"
#include "glass_backend.h"
#include "ui_glass_backdrop.h"
#include "external_osk.h"
#include "../present/present_glass.h"
#include "../present/present_page.h"

static void ui_modal_page_reset(void);
static void ui_modal_page_show(void);

static bool ui_layout_engine_active(const char *engine)
{
    const ThemeStyle *st = theme_style();
    if (!st) return false;
    const char *id = st->layout;
    /* Legacy Game Desktop presets also default home_engine to "switch" in
     * their INI/style defaults.  Only the dedicated switch_home / iisu_home
     * layouts own the Switch/iiSU pages; game_desktop keeps the classic
     * Game Desktop home and app library screens. */
    if (id && strcmp(id, "game_desktop") == 0) return false;
    if (id && strcmp(id, "switch_home") == 0)
        return strcmp(engine, "switch") == 0;
    if (id && strcmp(id, "iisu_home") == 0)
        return strcmp(engine, "iisu") == 0;
    const char *e = st->layout_ui.home_engine;
    if (e && *e) return strcmp(e, engine) == 0;
    return (!id || !*id) && strcmp(engine, "iisu") == 0;
}

static bool ui_layout_iisu_active(void)
{
    return ui_layout_engine_active("iisu");
}

static bool ui_layout_switch_active(void)
{
    return ui_layout_engine_active("switch");
}
#include "ui_glass_art.h"
#include "ui_glass_components.h"
#include "util.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>


static float g_sx = 1.0f;
static float g_sy = 1.0f;
static float g_base_x = 1.0f;
static float g_base_y = 1.0f;
static bool g_low_power = false;
static bool g_ui_building = false;
/* Content inset of the embedded page slot, in physical pixels.  Derived from
 * the theme's reference padding scaled by the panel's own size, so 16:9, 3:2
 * and 4:3 slots all get a proportional gutter instead of a fixed pixel value. */
static int g_embed_pad = 14;

int ui_embed_pad(void) { return g_embed_pad; }

static int embed_inset_for(int pw, int ph)
{
    if (pw < 2 || ph < 2) return g_embed_pad;
    const ShapeStyle *sh = &theme_style()->shape;
    int ref = sh->pad > 0 ? sh->pad : 28;
    float area = sqrtf((float)pw * (float)ph);
    int inset = (int)lroundf((float)ref * area / 1080.0f);
    /* Never below a hairline, never more than ~1/6 of the short side. */
    int lo = 6;
    int hi = ui_min(pw, ph) / 6;
    if (hi < lo) hi = lo;
    return ui_clamp(inset, lo, hi);
}
static struct {
    char title[96];
    char hints[256];
    int count;
    bool set;
} g_bar;


static int sxv(int v) { return (int)lroundf((float)v * g_sx * g_base_x); }
static int syv(int v) { return (int)lroundf((float)v * g_sy * g_base_y); }
static int ui_vx(int v) { return (int)lroundf((float)v / g_base_x); }
static int ui_vy(int v) { return (int)lroundf((float)v / g_base_y); }

static lv_obj_t *g_clock_label;
static lv_obj_t *g_controller_icon;
static bool g_controller_connected;
static lv_obj_t *g_wifi_label;
static lv_obj_t *g_bt_label;
static lv_obj_t *g_battery_label;
static lv_obj_t *g_battery_percent;
static lv_obj_t *g_volume_label;
static lv_obj_t *g_volume_percent;
static lv_obj_t *g_toast_obj;
static Screen g_toast_screen = (Screen)-1;
static uint32_t g_last_clock;

/* Set the framed status-bar clock without ever ellipsising it.  The label is
 * created inside a box sized from a fixed "00:00" sample, but a later tick can
 * change the glyph advance; letting the label track its own content (instead of
 * a fixed width) keeps "03:09" intact after a resize/rebuild. */
static void clock_label_set(lv_obj_t *label, const char *text)
{
    if (!label || !text) return;
    lv_label_set_text(label, text);
    lv_label_set_long_mode(label, LV_LABEL_LONG_CLIP);
    lv_obj_set_width(label, LV_SIZE_CONTENT);
    /* The width just changed: re-centre it in the clock box. */
    lv_obj_align(label, LV_ALIGN_CENTER, 0, 0);
}

static lv_obj_t *status_pad_icon(lv_obj_t *parent, int x, int y, int w, int h,
                                 bool connected);

/* ── Basic helpers ─────────────────────────────────────────────────────────── */

lv_obj_t *ui_obj(lv_obj_t *parent, int x, int y, int w, int h, int radius, uint32_t color)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    /* Decorative rectangles must not swallow taps from the clickable card,
     * row or button above them.  Interactive objects add CLICKABLE back. */
    lv_obj_remove_flag(o, LV_OBJ_FLAG_CLICKABLE);
    x = sxv(x); y = syv(y); w = sxv(w); h = syv(h);
    if (radius > 0) radius = (int)lroundf((float)radius *
        (g_sx * g_base_x + g_sy * g_base_y) * 0.5f);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_bg_color(o, lv_color_hex(color), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(o, radius, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

/* Deferred glassification.
 *
 * ui_rect() is also used for invisible hit areas, separators and wrappers that
 * callers make transparent right after creation.  Glass cannot be attached at
 * construction time: doing that turned every hit rect into an extra glass
 * layer (the stray boxes) and left black backgrounds on transparent hit
 * areas.  Queue the visible candidates and decide after the page is built,
 * when the final background opacity/style is known. */
typedef struct PendingGlass {
    lv_obj_t *obj;
    struct PendingGlass *next;
} PendingGlass;
static PendingGlass *g_pending_glass;
static lv_timer_t *g_glass_timer;

void ui_glassify_pending(void);

/* ui_rect objects can be deleted before the deferred pass runs (page rebuilds,
 * modal teardown, grid refresh).  Never keep a raw pointer alive without
 * knowing: on delete, clear the node so the pass skips it instead of calling
 * lv_obj_is_valid() on freed memory. */
static void pending_glass_deleted(lv_event_t *e)
{
    PendingGlass *p = lv_event_get_user_data(e);
    if (p) p->obj = NULL;
}

static void glass_timer_cb(lv_timer_t *t)
{
    if (t == g_glass_timer) g_glass_timer = NULL;
    lv_timer_delete(t);
    ui_glassify_pending();
}

static void queue_glass(lv_obj_t *o, int w, int h, int radius, uint32_t color)
{
    if (ui_flat_mode()) return;
    if (!o || color == 0x000000u || radius <= 0 || w < 12 || h < 12 ||
        w > 1500 || h > 800) {
        return;
    }
    PendingGlass *p = malloc(sizeof(*p));
    if (!p) return;
    p->obj = o;
    p->next = g_pending_glass;
    g_pending_glass = p;
    lv_obj_add_event_cb(o, pending_glass_deleted, LV_EVENT_DELETE, p);
    if (!g_glass_timer) {
        g_glass_timer = lv_timer_create(glass_timer_cb, 20, NULL);
        if (g_glass_timer) lv_timer_set_repeat_count(g_glass_timer, 1);
    }
}

void ui_glassify_pending(void)
{
    if (ui_flat_mode()) return;
    if (!g_pending_glass) return;
    int qn = 0;
    for (PendingGlass *q = g_pending_glass; q; q = q->next) qn++;
    PendingGlass *list = g_pending_glass;
    g_pending_glass = NULL;
    lv_obj_t *scr = lv_screen_active();
    int sw = scr ? lv_obj_get_width(scr) : 0;
    int sh = scr ? lv_obj_get_height(scr) : 0;
    if (scr) lv_obj_update_layout(scr);
    int made = 0;
    while (list) {
        PendingGlass *next = list->next;
        PendingGlass *p = list;
        lv_obj_t *o = p->obj;
        list = next;
        if (!o) { free(p); continue; }
        bool ok = true;
        if (!lv_obj_is_valid(o)) ok = false;
        if (ok && lv_obj_has_flag(o, LV_OBJ_FLAG_USER_1)) ok = false;
        if (ok && lv_obj_get_style_bg_opa(o, 0) == LV_OPA_TRANSP) ok = false;
        int w = ok ? lv_obj_get_width(o) : 0;
        int h = ok ? lv_obj_get_height(o) : 0;
        if (ok && (w < 12 || h < 12)) ok = false;
        /* Never turn a full-screen dim/overlay into a giant lens. */
        if (ok && sw > 0 && sh > 0 && w >= sw * 9 / 10 && h >= sh * 9 / 10)
            ok = false;
        int radius = ok ? lv_obj_get_style_radius(o, 0) : 0;
        if (ok && radius > 0) {
            lv_obj_add_flag(o, LV_OBJ_FLAG_USER_1);
            lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
            lv_obj_t *g = backdrop_liquid(o, 0, 0, w, h, radius, false);
            if (g) {
                made++;
                lv_obj_add_flag(g, LV_OBJ_FLAG_IGNORE_LAYOUT);
                lv_obj_remove_flag(g, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_remove_flag(g, LV_OBJ_FLAG_SCROLLABLE);
                lv_obj_move_to_index(g, 0);
                /* Draw the parent rim as a separate foreground child.  The
                 * parent border is hidden under the glass image, and the
                 * shader rim only lights the top/sides, which left rows with
                 * a missing bottom/right border. */
                int bw = lv_obj_get_style_border_width(o, 0);
                if (bw > 0) {
                    /* Use a neutral rim, not the blue border_focus colour;
                     * the latter produced a faint blue halo around cards. */
                    lv_color_t bcol = lv_color_hex(
                        PAL.is_light ? 0xFF60708A : 0xFFE4EAF2);
                    lv_opa_t bopa = lv_obj_get_style_border_opa(o, 0);
                    if (bopa < 170) bopa = 170;
                    lv_obj_t *rim = lv_obj_create(o);
                    lv_obj_remove_style_all(rim);
                    lv_obj_add_flag(rim, LV_OBJ_FLAG_IGNORE_LAYOUT);
                    lv_obj_remove_flag(rim, LV_OBJ_FLAG_CLICKABLE);
                    lv_obj_remove_flag(rim, LV_OBJ_FLAG_SCROLLABLE);
                    lv_obj_set_pos(rim, 1, 1);
                    lv_obj_set_size(rim, w - 2, h - 2);
                    lv_obj_set_style_bg_opa(rim, LV_OPA_TRANSP, 0);
                    lv_obj_set_style_radius(rim, radius, 0);
                    lv_obj_set_style_border_width(rim, bw, 0);
                    lv_obj_set_style_border_side(rim, LV_BORDER_SIDE_FULL, 0);
                    lv_obj_set_style_border_color(rim, bcol, 0);
                    lv_obj_set_style_border_opa(rim, bopa, 0);
                    lv_obj_move_foreground(rim);
                    /* Remove the parent's faint halo outside the glass. */
                    lv_obj_set_style_border_width(o, 0, 0);
                }
            } else {
                lv_obj_remove_flag(o, LV_OBJ_FLAG_USER_1);
            }
        }
        if (lv_obj_is_valid(o))
            lv_obj_remove_event_cb_with_user_data(o, pending_glass_deleted, p);
        free(p);
    }
    if (getenv("TAIJI_PROFILE_BUILD"))
        fprintf(stderr, "[glassq] queued=%d made=%d\n", qn, made);
}

void ui_add_rim_overlay(lv_obj_t *obj)
{
    if (!obj || !lv_obj_is_valid(obj)) return;
    int w = lv_obj_get_width(obj);
    int h = lv_obj_get_height(obj);
    if (w < 8 || h < 8) return;
    int r = lv_obj_get_style_radius(obj, 0);
    lv_obj_t *rim = lv_obj_create(obj);
    lv_obj_remove_style_all(rim);
    lv_obj_add_flag(rim, LV_OBJ_FLAG_IGNORE_LAYOUT);
    lv_obj_remove_flag(rim, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_pos(rim, 1, 1);
    lv_obj_set_size(rim, w - 2, h - 2);
    lv_obj_set_style_bg_opa(rim, LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(rim, r, 0);
    lv_obj_set_style_border_width(rim, 1, 0);
    lv_obj_set_style_border_side(rim, LV_BORDER_SIDE_FULL, 0);
    lv_obj_set_style_border_color(rim,
        lv_color_hex(PAL.is_light ? 0xFF60708A : 0xFFE4EAF2), 0);
    lv_obj_set_style_border_opa(rim, 190, 0);
    lv_obj_move_foreground(rim);
}

uint32_t ui_divider_color(void)
{
    uint32_t c = PAL.border;
    if (PAL.is_light) return c;
    int r = (int)((c >> 16) & 0xFF);
    int g = (int)((c >> 8) & 0xFF);
    int b = (int)(c & 0xFF);
    r += (255 - r) * 32 / 100;
    g += (255 - g) * 32 / 100;
    b += (255 - b) * 32 / 100;
    return 0xFF000000u | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)b;
}

lv_obj_t *ui_rect(lv_obj_t *parent, int x, int y, int w, int h, int radius, uint32_t color)
{
    /* Every 1px separator uses the same brighter neutral line colour. */
    if ((h <= 1 || w <= 1) && color == PAL.border)
        color = ui_divider_color();
    lv_obj_t *o = ui_obj(parent, x, y, w, h, radius, color);
    if (o) queue_glass(o, w, h, radius, color);
    return o;
}

lv_obj_t *ui_gradient(lv_obj_t *parent, int x, int y, int w, int h, int radius,
                      uint32_t top, uint32_t bottom)
{
    lv_obj_t *o = ui_obj(parent, x, y, w, h, radius, top);
    lv_obj_set_style_bg_grad_color(o, lv_color_hex(bottom), 0);
    lv_obj_set_style_bg_grad_dir(o, LV_GRAD_DIR_VER, 0);
    return o;
}

/* Label placed in the current virtual units (ui_scale_x/y).  Absolute-unit
 * dialogs lay their sheet out with the dialog base scale. */
lv_obj_t *ui_label_vu(lv_obj_t *parent, const char *text, lv_font_t *font,
                      uint32_t color, int x, int y, int w, int h)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, text ? text : "");
    if (font) lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_pos(l, ui_scale_x(x), ui_scale_y(y));
    lv_obj_set_size(l, w > 0 ? ui_scale_x(w) : 1, h > 0 ? ui_scale_y(h) : 1);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return l;
}

/* Label placed with literal widget units (no ui_scale_x/y).  Absolute-unit
 * dialogs size everything in physical pixels themselves. */
lv_obj_t *ui_label_raw(lv_obj_t *parent, const char *text, lv_font_t *font,
                       uint32_t color, int x, int y, int w, int h)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_label_set_text(l, text ? text : "");
    if (font) lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_pos(l, x, y);
    lv_obj_set_size(l, w > 0 ? w : 1, h > 0 ? h : 1);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
    return l;
}

lv_obj_t *ui_label(lv_obj_t *parent, const char *text, lv_font_t *font,
                   uint32_t color, int x, int y, int w, int h)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_remove_style_all(l);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_CLICKABLE);
    lv_label_set_text(l, text ? tr(text) : "");
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    /* The bundled CJK face is condensed; a small extra tracking keeps the
     * glyphs from visually merging at body sizes. */
    int tracking = 0;
    for (const char *tp = text; tp && *tp; tp++) {
        unsigned char c = (unsigned char)*tp;
        if (c >= 0xE4 && c <= 0xE9) { tracking = 2; break; }
    }
    lv_obj_set_style_text_letter_space(l, tracking, 0);
    lv_label_set_long_mode(l, LV_LABEL_LONG_WRAP);
    lv_obj_set_pos(l, sxv(x), syv(y));
    lv_obj_set_size(l, sxv(w), syv(h));
    return l;
}

lv_obj_t *ui_label_center(lv_obj_t *parent, const char *text, lv_font_t *font,
                          uint32_t color, int x, int y, int w, int h)
{
    lv_obj_t *l = ui_label(parent, text, font, color, x, y, w, h);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
    return l;
}

char *ui_img_src(const char *path)
{
    if (!path || !*path) return NULL;
    char *out = xmalloc(strlen(path) + 3);
    memcpy(out, "A:", 2);
    strcpy(out + 2, path);
    return out;
}

lv_obj_t *ui_image(lv_obj_t *parent, const char *path, int x, int y, int w, int h,
                   int radius, bool cover)
{
    lv_obj_t *wrap = ui_rect(parent, x, y, w, h, radius, PAL.card_soft);
    lv_obj_set_style_clip_corner(wrap, true, 0);
    lv_obj_remove_flag(wrap, LV_OBJ_FLAG_CLICKABLE);
    if (!path || !*path || !file_exists(path)) {
        return wrap;
    }
    char *src = ui_img_src(path);
    lv_obj_t *img = lv_image_create(wrap);
        lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_style_all(img);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_size(img, sxv(w), syv(h));
    lv_obj_center(img);
    lv_image_set_src(img, src);
    lv_image_set_inner_align(img, cover ? LV_IMAGE_ALIGN_COVER : LV_IMAGE_ALIGN_CONTAIN);
    free(src);
    return wrap;
}

lv_obj_t *ui_round_panel(lv_obj_t *parent, int x, int y, int w, int h, int radius, uint32_t color)
{
    return ui_rect(parent, x, y, w, h, radius, color);
}

/* 焦点描边随机取色：同一次运行里同一项颜色稳定，避免刷新时闪烁；
 * 重新启动后种子变化，配色也随之变化。 */
uint32_t ui_focus_accent(int index)
{
    static uint32_t seed;
    if (seed == 0)
        seed = (uint32_t)time(NULL) ^ ((uint32_t)clock() << 16) ^ 0x9E3779B9u;
    uint32_t x = seed + (uint32_t)index * 0x9E3779B9u;
    x ^= x >> 16;
    x *= 0x7FEB352Du;
    x ^= x >> 15;
    x *= 0x846CA68Bu;
    x ^= x >> 16;
    uint16_t hue = (uint16_t)(x % 360u);
    uint8_t sat = (uint8_t)(70u + ((x >> 9) % 21u));
    uint8_t val = (uint8_t)(88u + ((x >> 17) % 13u));
    return lv_color_to_u32(lv_color_hsv_to_rgb(hue, sat, val));
}


/* ── Rainbow focus border ───────────────────────────────────────────────────
 * Outline whose hue cycles over time.  The flowing (clockwise) variant needs
 * per-segment geometry that LVGL cannot express with a single border; this is
 * the stable approximation used until the presenter-level version lands. */
static struct App *g_ui_app;
/* While a scroll animation runs, upload the whole overlay so newly exposed
 * rows can never show a stale texture region. */
static uint32_t g_scroll_present_until;
bool ui_scroll_present_active(void)
{
    return g_scroll_present_until &&
           (int32_t)(lv_tick_get() - g_scroll_present_until) < 0;
}
/* The element that currently owns the focus frame.  Reported to the presenter
 * every frame so scrolling/resizing never leaves a stale ring. */
static lv_obj_t *g_focus_obj;
/* Page widget that owned the ring before a modal opened. */
static lv_obj_t *g_modal_return_focus;
static void restore_page_focus(App *app);

/* Dialogs drawn by the compositor layer (taiji-dialog): the in-app sheet is
 * only a state model and must not paint or bake glass. */
static bool modal_is_layer_drawn(const App *app, ModalKind m)
{
    (void)app;
    return m == MODAL_CONTROL || m == MODAL_APP || m == MODAL_POWER ||
           m == MODAL_CONFIRM || m == MODAL_CHOICE || m == MODAL_MENU ||
           m == MODAL_HELP || m == MODAL_EDITOR_HELP ||
           m == MODAL_SEARCH || m == MODAL_TEXT || m == MODAL_SCAN ||
           m == MODAL_DETAIL || m == MODAL_ROOTS || m == MODAL_MAPPING ||
           m == MODAL_SMB_SHARE;
}



static void ui_push_focus_rect(lv_obj_t *obj, bool on)
{
    if (!g_ui_app || !obj) return;
    if (on) {
        lv_area_t a;
        lv_obj_get_coords(obj, &a);
        int rad = lv_obj_get_style_radius(obj, 0);
        backend_set_focus_rect(&g_ui_app->backend, a.x1, a.y1,
                               a.x2 - a.x1 + 1, a.y2 - a.y1 + 1, rad, true);
    } else {
        backend_set_focus_rect(&g_ui_app->backend, 0, 0, 0, 0, 0, false);
    }
}

static void rainbow_exec_cb(void *var, int32_t v)
{
    lv_obj_t *o = (lv_obj_t *)var;
    if (!o || !lv_obj_is_valid(o)) return;
    if (g_ui_app && g_ui_app->config.reduce_motion) v = 0;
    lv_color_t c = lv_color_hsv_to_rgb((uint16_t)(v % 360), 90, 100);
    lv_obj_set_style_outline_color(o, c, 0);
    lv_obj_set_style_border_color(o, c, 0);
    lv_obj_invalidate(o);
}

static void rainbow_start(lv_obj_t *obj)
{
    lv_anim_del(obj, rainbow_exec_cb);
    if (g_ui_app && g_ui_app->config.reduce_motion) {
        rainbow_exec_cb(obj, 0);
        return;
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, obj);
    lv_anim_set_exec_cb(&a, rainbow_exec_cb);
    lv_anim_set_values(&a, 0, 359);
    lv_anim_set_duration(&a, 2400);
    lv_anim_set_repeat_count(&a, LV_ANIM_REPEAT_INFINITE);
    lv_anim_start(&a);
}

void ui_focus_clear(void)
{
    g_focus_obj = NULL;
}

void ui_modal_focus_drop(App *app)
{
    if (!g_modal_return_focus) return;
    /* The page is being rebuilt while a modal is open: the saved page focus
     * pointer is about to be freed.  Ask the modal-close path to rebuild the
     * page once the modal is gone so the ring comes back. */
    if (app && app->ui.modal) app->restore_focus_after_modal = true;
    g_modal_return_focus = NULL;
}

static bool focus_obj_hidden(lv_obj_t *o)
{
    /* g_focus_obj can briefly point at a deleted page element after a fast
     * partial rebuild (for example the store grid when its row layer is
     * recycled); never dereference a stale LVGL pointer here. */
    if (!o || !lv_obj_is_valid(o)) return true;
    while (o) {
        if (lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return true;
        o = lv_obj_get_parent(o);
    }
    return false;
}

bool ui_focus_ring_missing(void)
{
    return !(g_focus_obj && lv_obj_is_valid(g_focus_obj) &&
             !focus_obj_hidden(g_focus_obj));
}

bool ui_focus_return_available(void)
{
    /* The page is intentionally hidden while a modal is up, so do not treat
     * that as an invalid target: it is shown again before the ring returns. */
    return g_modal_return_focus != NULL && lv_obj_is_valid(g_modal_return_focus);
}

void ui_page_restore_live(void)
{
    /* An aborted overview/modal build can leave the glass system in "baking"
     * mode, which builds every liquid element as a flat dark rectangle. */
    backdrop_set_modal_build(false);
    present_set_page_live(true);
}

void ui_focus_forget_all(void)
{
    g_focus_obj = NULL;
    g_modal_return_focus = NULL;
}

void ui_focus_rearm(App *app)
{
    if (!app || app->modal != MODAL_NONE) return;
    if (g_focus_obj && lv_obj_is_valid(g_focus_obj) &&
        !focus_obj_hidden(g_focus_obj))
        return;
    if (g_modal_return_focus && lv_obj_is_valid(g_modal_return_focus) &&
        !focus_obj_hidden(g_modal_return_focus)) {
        ui_focus_rainbow_animate(g_modal_return_focus);
        g_modal_return_focus = NULL;
        return;
    }

    /* No valid ring target survived the overlay: rebuild the page so its
     * normal focus frame comes back instead of leaving a blank selection. */
    app_rebuild(app);
}

void ui_recover_control_overlay(struct App *app)
{
    if (!app) return;
    app->modal = MODAL_NONE;
    app->modal_closing = false;
    app->control_closing = false;
    ui_modal_page_show();
    present_set_page_live(true);
    ui_glass_snapshot_clear();
    ui_focus_rearm(app);
}

void ui_focus_rainbow_animate(lv_obj_t *obj)
{
    if (!obj || !lv_obj_is_valid(obj)) return;
    /* Avoid a redundant local style write: it invalidates the whole tile even
     * though the outline is already handled by the presenter ring. */
    if (lv_obj_get_style_outline_width(obj, 0) != 0)
        lv_obj_set_style_outline_width(obj, 0, 0);
    g_focus_obj = obj;
}

void ui_focus_rainbow(lv_obj_t *obj, bool focused, int width)
{
    if (!obj) return;
    if (lv_obj_get_style_outline_width(obj, 0) != 0)
        lv_obj_set_style_outline_width(obj, 0, 0);
    if (!focused) {
        if (g_focus_obj == obj) g_focus_obj = NULL;
        return;
    }
    g_focus_obj = obj;
}

void ui_set_focus_ring(lv_obj_t *obj, bool focused, uint32_t accent)
{
    (void)accent;
    if (g_control_overlay_active) return;
    ui_focus_rainbow(obj, focused, 3);
}

void ui_set_card_focus(lv_obj_t *obj, bool focused, uint32_t accent)
{
    (void)accent;
    if (!obj) return;
    /* The presenter draws the animated rainbow frame.  Do not also leave a
     * static 1 px theme border on every card: it reads as a blue outline. */
    lv_obj_set_style_border_width(obj, 0, 0);
    ui_focus_rainbow(obj, focused, 4);
}

/* Glass scrollbar: a thin white translucent capsule hugging the right inner
 * edge of the viewport, always shown while the content can scroll. */
void ui_scrollbar_style(lv_obj_t *obj)
{
    if (!obj) return;
    /* Same thin accent capsule as the control-centre Wi-Fi list. */
    lv_obj_set_scrollbar_mode(obj, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_width(obj, 5, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(obj, lv_color_hex(PAL.accent), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(obj, 200, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(obj, LV_RADIUS_CIRCLE, LV_PART_SCROLLBAR);
    lv_obj_set_style_border_width(obj, 0, LV_PART_SCROLLBAR);
    lv_obj_set_style_shadow_width(obj, 2, LV_PART_SCROLLBAR);
    lv_obj_set_style_shadow_color(obj, lv_color_hex(PAL.is_light ? 0x334155 : PAL.accent),
                                  LV_PART_SCROLLBAR);
    lv_obj_set_style_shadow_opa(obj, PAL.is_light ? 70 : 90, LV_PART_SCROLLBAR);
    lv_obj_set_style_shadow_offset_x(obj, 0, LV_PART_SCROLLBAR);
    lv_obj_set_style_shadow_offset_y(obj, 1, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(obj, 4, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_top(obj, 6, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_bottom(obj, 6, LV_PART_SCROLLBAR);
}

int ui_clip_viewport(int h, int pitch)
{
    if (h <= 0 || pitch <= 0 || h <= pitch) return h;
    /* Full pitches that still leave a 45 % sliver below them. */
    int full = (h - pitch * 45 / 100) / pitch;
    if (full < 1) return h;
    int clipped = full * pitch + pitch * 45 / 100;
    if (clipped > h) clipped = h;
    return clipped;
}

void ui_scroll_into_view(lv_obj_t *obj, bool allow_anim)
{
    if (!obj) return;
    /* Walk up to the nearest scrollable ancestor.  Some pages (e.g. the game
     * library) keep the focusable cover inside a clickable card, whose parent
     * is the scrolling grid; LVGL's scroll_to_view only inspects the direct
     * parent, so scrolling to the inner cover silently did nothing. */
    lv_obj_t *target = obj;
    lv_obj_t *parent = lv_obj_get_parent(target);
    while (parent && !lv_obj_has_flag(parent, LV_OBJ_FLAG_SCROLLABLE)) {
        target = parent;
        parent = lv_obj_get_parent(parent);
    }
    if (!parent) return;
    /* Resolve positions first: rows created in this build have not been laid
     * out yet, and scrolling with stale coordinates jumps the viewport. */
    lv_obj_update_layout(target);
    lv_area_t oa, pa;
    lv_obj_get_coords(target, &oa);
    lv_obj_get_coords(parent, &pa);
    if (oa.x1 >= pa.x1 && oa.x2 <= pa.x2 &&
        oa.y1 >= pa.y1 && oa.y2 <= pa.y2)
        return;
    (void)allow_anim;
    /* Long focus-driven lists must not animate: each animation frame
     * re-uploads the whole list viewport, which flashes on this compositor.
     * Step directly to the target row.  Page-level transitions still animate. */
    /* Upload the complete overlay for a short window after the step, so a
     * partial damage rect can never show one stale row for a frame. */
    g_scroll_present_until = lv_tick_get() + 120;
    lv_obj_scroll_to_view(target, LV_ANIM_OFF);
}

void ui_init(Ui *ui)
{
    memset(ui, 0, sizeof(*ui));
    g_clock_label = NULL;
    g_controller_icon = NULL;
    g_controller_connected = false;
    g_wifi_label = NULL;
    g_bt_label = NULL;
    g_battery_label = NULL;
    g_battery_percent = NULL;
    g_volume_label = NULL;
    g_volume_percent = NULL;
    g_toast_obj = NULL;
    g_toast_screen = (Screen)-1;
    ui_glass_status_reset();
}

int ui_clamp(int v, int lo, int hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

int ui_min(int a, int b) { return a < b ? a : b; }
int ui_scale_x(int v) { return sxv(v); }
void ui_set_draw_scale(float scale) { g_sx = scale; g_sy = scale; }
void ui_set_base_scale(float scale)
{
    if (scale <= 0.01f) return;
    g_base_x = scale;
    g_base_y = scale;
}
float ui_get_base_scale(void) { return g_base_x; }
void ui_real_display_size(int *w, int *h)
{
    if (w) *w = g_real_display_w;
    if (h) *h = g_real_display_h;
}
void ui_real_layout_size(int *w, int *h)
{
    if (w) *w = g_real_layout_w;
    if (h) *h = g_real_layout_h;
}
float ui_draw_scale(void) { return g_sx; }
bool ui_flat_mode(void)
{
    const ThemeStyle *st = theme_style();
    return st && (st->layout_ui.flat_ui ||
                  (st->layout[0] && strcmp(st->layout, "game_desktop") != 0 &&
                   st->layout_ui.page_flat));
}
int ui_scale_y(int v) { return syv(v); }
int ui_text_width(const char *text, size_t len, const lv_font_t *font,
                  int32_t letter_space)
{
    if (!text || !font) return 0;
    if (len == 0) len = strlen(text);
    char stack[512];
    char *buf = stack;
    if (len + 1 > sizeof(stack)) {
        buf = xmalloc(len + 1);
        if (!buf) return 0;
    }
    memcpy(buf, text, len);
    buf[len] = '\0';
    lv_point_t size;
    lv_text_get_size(&size, buf, font, letter_space, 0, LV_COORD_MAX,
                     LV_TEXT_FLAG_NONE);
    if (buf != stack) free(buf);
    return size.x;
}

int ui_text_height(lv_font_t *font) {
    return ui_unscale_y(lv_font_get_line_height(font)) + 2;
}
int ui_unscale_x(int v) { return ui_vx(v); }
int ui_unscale_y(int v) { return ui_vy(v); }

void ui_layout_update(App *app)
{
    UiLayout *L = &app->layout;
    int phys_w = app->backend.width > 0 ? app->backend.width : 1280;
    int phys_h = app->backend.height > 0 ? app->backend.height : 720;
    int ui_percent = app_effective_ui_scale(app);
    if (ui_percent < 100) ui_percent = 100;
    if (ui_percent > 300) ui_percent = 300;
    /* ui_percent is the internal design scale (150 = the 100 % preset), so
     * the user-facing maximum has to be converted before clamping.  Without
     * this the 125/150 % presets were silently pinned to 150 and nothing
     * changed on screen. */
    /* The internal design baseline is 150 %; the output scale baseline is
     * 100 %.  Keep the user-facing 300 % cap mapped to 450 % internally. */
    int ui_max = app_ui_scale_max(app) * 150 / 100;
    if (ui_max < 100) ui_max = 100;
    if (ui_percent > ui_max) ui_percent = ui_max;
    int w = (int)lroundf((float)phys_w * 100.0f / (float)ui_percent);
    int h = (int)lroundf((float)phys_h * 100.0f / (float)ui_percent);
    if (w < 160) w = 160;
    if (h < 120) h = 120;
    g_base_x = (float)phys_w / (float)w;
    g_base_y = (float)phys_h / (float)h;
    if (!g_embedded_page) {
        g_real_display_w = phys_w;
        g_real_display_h = phys_h;
        g_real_layout_w = w;
        g_real_layout_h = h;
    }
    L->w = w;
    L->h = h;
    L->pad = ui_clamp(ui_min(w, h) * 5 / 100, 10, 72);

    /* Fonts scale smoothly with the physical screen height (1080p reference
     * = 1.5), then the user UI scale is applied on top via g_base.  The old
     * coarse height buckets made 640p panels use almost 1080p-sized type. */
    float fs = 1.5f * (float)phys_h / 1080.0f;
    if (fs < 0.70f) fs = 0.70f;
    if (!g_layout_skip_fonts) {
        float old_font_scale = theme_current_scale();
        theme_set_scale(fs * (g_base_x + g_base_y) * 0.5f);
        float new_font_scale = theme_current_scale();
        if (old_font_scale > 0.0f &&
            (new_font_scale > old_font_scale + 0.001f ||
             new_font_scale < old_font_scale - 0.001f)) {
            /* FONT_* objects were recreated; page caches still hold widget
             * styles referencing the old fonts. */
            ui_invalidate_all();
        }
    }
    g_low_power = app->config.low_power;
    L->font_scale_x100 = (int)lroundf(fs * 100.0f);

    L->top_y = ui_clamp(h * 18 / 1000, 6, 28);
    L->top_h = ui_clamp(h * 68 / 1000, 34, 120);
    L->top_x = L->pad;
    L->top_w = w - L->pad * 2;
    L->nav_gap = ui_clamp(w * 8 / 1000, 6, 12);
    L->status_w = ui_clamp(w * 30 / 100, 130, 380);
    L->nav_w = 0; /* nav items size themselves from their text */

    L->footer_h = ui_clamp(h * 72 / 1000, 36, 120);
    L->footer_y = h - L->footer_h - ui_clamp(h * 22 / 1000, 4, 14);
    int extra = h > 720 ? (h - 720) * 55 / 100 : 0;
    L->footer_w = ui_min(w - L->pad * 2, 640 + extra);
    L->footer_x = (w - L->footer_w) / 2;

    L->content_y = L->top_y + L->top_h + ui_clamp(h * 12 / 1000, 4, 10);
    L->content_h = L->footer_y - L->content_y - ui_clamp(h * 8 / 1000, 4, 8);
    L->header_h = ui_clamp(h * 9 / 100, 40, 140);
    int header_min = ui_unscale_y(lv_font_get_line_height(FONT_XL) +
                                  lv_font_get_line_height(FONT_XS) + 14);
    if (L->header_h < header_min) L->header_h = header_min;

    /* Home platform grid */
    int cols = w < 600 ? 3 : (w < 1600 ? 4 : 5);
    int gap = ui_clamp(w * 12 / 1000, 6, 30);
    int card_w = (w - L->pad * 2 - gap * (cols - 1)) / cols;
    int rows = 2;
    if (L->content_h > card_w * 255 / 100) rows = 3;
    int card_h = (L->content_h - gap * (rows - 1)) / rows;
    if (card_h > card_w * 3 / 2) card_h = card_w * 3 / 2;
    if (card_h < card_w * 55 / 100) card_h = card_w * 55 / 100;
    L->home_cols = cols;
    L->home_rows = rows;
    L->home_gap = gap;
    L->home_card_w = card_w;
    L->home_card_h = card_h;
    L->home_page = cols * rows;

    /* Game grid */
    bool panel = (w >= 980) && app->config.show_cover_panel;
    L->panel_w = panel ? ui_clamp(w * 30 / 100, 260, 800) : 0;
    gap = ui_clamp(w * 10 / 1000, 4, 12);
    L->game_grid_x = L->pad;
    L->game_grid_y = L->content_y + L->header_h + gap;
    L->game_grid_w = w - L->pad * 2 - (panel ? L->panel_w + gap : 0);
    L->game_grid_h = L->footer_y - L->game_grid_y - gap;
    int min_card = w < 600 ? 64 : w < 900 ? 78 : w < 1400 ? 110 : 140;
    int gcols = ui_clamp(L->game_grid_w / (min_card + gap), 2, 8);
    L->game_title_h = ui_clamp(h * 45 / 1000, 20, 60);
    int grows;
    if (L->game_grid_h >= 3 * (70 + L->game_title_h + gap)) grows = 3;
    else if (L->game_grid_h >= 2 * (54 + L->game_title_h + gap)) grows = 2;
    else grows = 1;
    if (app->grid_columns >= 2 && app->grid_columns <= 8) gcols = app->grid_columns;
    L->game_cols = gcols;
    L->game_rows = grows;
    L->game_page = gcols * grows;
    L->panel_x = w - L->pad - L->panel_w;
    L->panel_y = L->content_y;
    L->panel_h = L->footer_y - L->content_y - 24;

    /* App launcher grid: no cover panel, large touch-friendly cards. */
    gap = ui_clamp(w * 12 / 1000, 6, 24);
    /* Embedded pages sit 6 px from the glass border; the window layout keeps
     * the normal padding. */
    int app_inset = g_embedded_page ? 6 : L->pad;
    L->app_inset = app_inset;
    L->app_grid_x = app_inset;
    /* The app screen already has a top-bar tab; do not repeat a large title. */
    bool compact_page = (phys_h < 720);
    L->app_cat_y = L->content_y + (compact_page ? 8 : 14);
    /* The compact category strip was taller than the 16:9 one relative to
     * the panel (64 px on a 640-high screen) and dominated the app page.
     * Keep it proportional and slightly slimmer on short panels. */
    L->app_cat_h = ui_clamp((int)((float)phys_h * (compact_page ? 0.075f : 0.072f)),
                            compact_page ? 30 : 40, 96);
    /* The grid viewport starts at the category bar and its content is padded
     * down by the bar height, so scrolled icons slide *under* the floating
     * category chips instead of being clipped at a hard edge. */
    L->app_grid_y = L->app_cat_y;
    L->app_grid_w = w - app_inset * 2;
    L->app_grid_h = L->footer_y - L->app_grid_y - gap;
    int app_min = w < 600 ? 92 : w < 900 ? 112 : w < 1400 ? 150 : 190;
    /* Reserve a slim right gutter for the scrollbar so it never overlaps the
     * rightmost column of app cards/icons. */
    int app_sb_gutter = ui_clamp((int)((float)w * 0.022f), 18, 36);
    int app_content_w = L->app_grid_w - app_sb_gutter;
    if (app_content_w < app_min + gap) app_content_w = L->app_grid_w;
    int acols = ui_clamp((app_content_w + gap) / (app_min + gap), 2, 6);
    /* Three rows, not two filled tiers: the viewport below is clipped to
     * 2.45 row pitches, so the third row peeks in and the page scrolls
     * instead of ending on a clean row with dead space underneath. */
    int arows = 3;
    if (L->app_grid_h < 3 * 70 + 2 * gap) arows = 2;
    if (L->app_grid_h < 2 * 70 + gap) arows = 1;
    L->app_cols = acols;
    L->app_rows = arows;
    L->app_page = acols * arows;
    L->app_card_w = (app_content_w - gap * (acols - 1)) / acols;
    /* Size the card so 2.45 rows fit the viewport: two complete rows and a
     * half-height third row are visible, which is the scroll hint. */
    /* Keep the same tile aspect on every panel.  Deriving the height from the
     * available grid height made 3:2/4:3 tiles much taller than 16:9 ones and
     * the app icons looked stretched inside them. */
    L->app_card_h = L->app_card_w * 116 / 100;
    if (L->app_card_h < 64) L->app_card_h = 64;

    /* Settings */
    L->rail_w = ui_clamp(w * 22 / 100, 96, 480);
    L->rail_x = L->pad;
    L->rail_y = L->content_y;
    L->rail_gap = L->content_h < 320 ? 2 : 4;
    L->rail_row_h = ui_clamp((L->content_h - 16 - L->rail_gap * 5) / 6, 20, 110);
    /* A scrolling rail must show whole rows: a half-row viewport clips CJK
     * glyphs in half.  Size the glass rail to an exact number of row pitches
     * (at least one row, at most the content height). */
    int rail_fit = (L->content_h - 16 + L->rail_gap) /
                   (L->rail_row_h + L->rail_gap);
    if (rail_fit < 1) rail_fit = 1;
    L->rail_h = 16 + rail_fit * L->rail_row_h + (rail_fit - 1) * L->rail_gap;
    L->settings_panel_x = L->pad + L->rail_w + gap;
    L->settings_panel_y = L->content_y;
    L->settings_panel_w = w - L->pad - L->settings_panel_x;
    L->settings_panel_h = L->content_h;
    L->settings_header_h = ui_clamp(h * 15 / 100, 64, 160);
    if (ui_percent > 100 && L->settings_header_h < 100) L->settings_header_h = 100;
    L->settings_row_h = ui_clamp((L->settings_panel_h - L->settings_header_h) / 7, 36, 92);
    L->settings_rows = ui_clamp((L->settings_panel_h - L->settings_header_h) / L->settings_row_h, 3, 8);
    if (getenv("TGD_LAYOUT_PROBE"))
        fprintf(stderr, "[layout] w=%d h=%d content_y=%d content_h=%d footer_y=%d "
                "rail_h=%d rail_row_h=%d settings_panel_h=%d settings_header_h=%d "
                "settings_row_h=%d game_grid_y=%d grid_h=%d grid_w=%d cols=%d rows=%d "
                "app_grid_y=%d app_grid_h=%d app_cols=%d app_rows=%d app_card_h=%d\n",
                w, h, L->content_y, L->content_h, L->footer_y, L->rail_h,
                L->rail_row_h, L->settings_panel_h, L->settings_header_h,
                L->settings_row_h, L->game_grid_y, L->game_grid_h,
                L->game_grid_w, L->game_cols, L->game_rows, L->app_grid_y,
                L->app_grid_h, L->app_cols, L->app_rows, L->app_card_h);
}

/* ── Background ───────────────────────────────────────────────────────────── */

void ui_screen_background(App *app, const char *cover_path, uint32_t accent)
{
    UiLayout *L = &app->layout;
    lv_obj_t *root = app->ui.root;

    /* With a compositor wallpaper layer the app must not paint an opaque
     * desktop of its own.  This also covers embedded pages: their slot stays
     * transparent so the glass content panel and the live wallpaper show
     * through. */
    if (backdrop_compositor_wallpaper()) {
        lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, 0);
        app->ui.bg_img = NULL;
        return;
    }

    if (g_embedded_page) {
        lv_obj_set_style_bg_color(root, lv_color_hex(PAL.bg), 0);
        lv_obj_set_style_bg_grad_color(root, lv_color_hex(PAL.bg_bottom), 0);
        lv_obj_set_style_bg_grad_dir(root, LV_GRAD_DIR_VER, 0);
        lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
        return;
    }
    lv_obj_set_style_bg_opa(root, LV_OPA_TRANSP, 0);

    if (!app->config.low_power) {
        int orb = ui_min(L->w, L->h);
        lv_obj_t *orb1 = ui_rect(root, -orb * 20 / 100, -orb * 25 / 100, orb * 72 / 100, orb * 72 / 100,
                                 LV_RADIUS_CIRCLE, accent);
        lv_obj_set_style_bg_opa(orb1, 16, 0);
        lv_obj_t *orb2 = ui_rect(root, L->w * 73 / 100, L->h * 36 / 100, orb * 64 / 100, orb * 64 / 100,
                                 LV_RADIUS_CIRCLE, PAL.accent2);
        lv_obj_set_style_bg_opa(orb2, 12, 0);
        lv_obj_t *orb3 = ui_rect(root, L->w * 52 / 100, -orb * 33 / 100, orb * 58 / 100, orb * 58 / 100,
                                 LV_RADIUS_CIRCLE, PAL.accent);
        lv_obj_set_style_bg_opa(orb3, 9, 0);
    }

    if (!app->config.low_power && cover_path && *cover_path && file_exists(cover_path)) {
        char *src = ui_img_src(cover_path);
        lv_obj_t *img = lv_image_create(root);
        lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_style_all(img);
        lv_obj_set_pos(img, 0, 0);
        lv_obj_set_size(img, ui_scale_x(L->w), ui_scale_y(L->h));
        lv_image_set_src(img, src);
        lv_image_set_inner_align(img, LV_IMAGE_ALIGN_COVER);
        lv_obj_set_style_image_opa(img, PAL.is_light ? 40 : 90, 0);
        free(src);
        app->ui.bg_img = img;
    } else {
        app->ui.bg_img = NULL;
    }

    lv_obj_t *dim = ui_rect(root, 0, 0, L->w, L->h, 0, PAL.is_light ? 0xFFF2F4F7 : 0xFF05070C);
    lv_obj_set_style_bg_opa(dim, PAL.is_light ? 210 : 168, 0);
}

/* ── Top navigation / status pill ─────────────────────────────────────────── */

static lv_obj_t *nav_item(App *app, lv_obj_t *parent, int x, const char *icon,
                          const char *label, Screen target);

/* Expanded navigation: only the current page shows its label. Width and label
 * fade are animated between the collapsed (icon-only) and expanded states. */
typedef struct {
    lv_obj_t *item;
    lv_obj_t *name;
    lv_obj_t *nav_scroll;
    int from_w;
    int to_w;
    int slot;
    int index;
} NavAnim;

static NavAnim *g_nav_anims[8];
static int g_nav_w[8];
static int g_nav_gap;
static int g_nav_max_w;
static int g_nav_build_index;
static Screen g_nav_prev_screen = (Screen)-1;
static Screen g_nav_from_screen = SCREEN_HOME;

static bool nav_target_is(Screen screen, Screen target)
{
    if (target == SCREEN_HOME)
        return screen == SCREEN_HOME || screen == SCREEN_GAMES ||
               screen == SCREEN_RECENT;
    if (target == SCREEN_FILES) return screen == SCREEN_FILES || screen == SCREEN_EDITOR;
    return screen == target;
}

static void nav_widths(const char *icon, const char *label, int *collapsed, int *expanded)
{
    lv_font_t *font = FONT_SM;
    int pad = 10, gap = 4;
    int icon_w = ui_unscale_x(ui_text_width(icon, (uint32_t)strlen(icon), font, 0));
    int name_w = ui_unscale_x(ui_text_width(label, (uint32_t)strlen(label), font, 0));
    int cw = pad * 2 + icon_w;
    int ew = pad * 2 + icon_w + gap + name_w + 4;
    if (cw < 36) cw = 36;
    if (ew < 46) ew = 46;
    if (collapsed) *collapsed = cw;
    if (expanded) *expanded = ew;
}

static void nav_fit_width(lv_obj_t *nav_scroll)
{
    if (!nav_scroll) return;
    int n = (int)lv_obj_get_child_count(nav_scroll);
    int total = 0;
    for (int i = 0; i < n && i < 8; i++) total += g_nav_w[i];
    if (n > 1) total += g_nav_gap * (n - 1);
    total += 6; /* border + a little breathing room so the last icon is not clipped */
    if (g_nav_max_w > 0 && total > g_nav_max_w) total = g_nav_max_w;
    if (total < 40) total = 40;
    lv_obj_set_width(nav_scroll, ui_scale_x(total));
}

static void nav_anim_exec(void *var, int32_t v)
{
    NavAnim *a = var;
    if (!a || !a->item) return;
    int w = a->from_w + (a->to_w - a->from_w) * v / 1000;
    lv_obj_set_width(a->item, ui_scale_x(w));
    if (a->index >= 0 && a->index < 8) g_nav_w[a->index] = w;
    if (a->name) {
        if (a->to_w > a->from_w) {
            lv_obj_clear_flag(a->name, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_text_opa(a->name, (lv_opa_t)(255 * v / 1000), 0);
        } else {
            /* Collapsing: drop the text immediately instead of letting the
             * clipped first glyph peek out beside the icon. */
            lv_obj_set_style_text_opa(a->name, 0, 0);
            lv_obj_add_flag(a->name, LV_OBJ_FLAG_HIDDEN);
        }
    }
    nav_fit_width(a->nav_scroll);
    if (a->nav_scroll) lv_obj_update_layout(a->nav_scroll);
    if (v >= 1000 && a->to_w > a->from_w && a->item)
        lv_obj_scroll_to_view(a->item, LV_ANIM_ON);
}

static void nav_anim_deleted(lv_anim_t *anim)
{
    NavAnim *a = anim ? (NavAnim *)anim->var : NULL;
    if (!a) return;
    if (a->slot >= 0 && a->slot < 8 && g_nav_anims[a->slot] == a)
        g_nav_anims[a->slot] = NULL;
    free(a);
}

static void nav_item_deleted(lv_event_t *e)
{
    lv_obj_t *item = lv_event_get_target(e);
    for (int i = 0; i < 8; i++) {
        NavAnim *a = g_nav_anims[i];
        if (a && a->item == item) lv_anim_delete(a, nav_anim_exec);
    }
}

static void nav_anim_start(NavAnim *a)
{
    lv_anim_t anim;
    lv_anim_init(&anim);
    lv_anim_set_var(&anim, a);
    lv_anim_set_values(&anim, 0, 1000);
    lv_anim_set_duration(&anim, theme_anim_ms(220));
    lv_anim_set_exec_cb(&anim, nav_anim_exec);
    lv_anim_set_path_cb(&anim, lv_anim_path_ease_out);
    lv_anim_set_deleted_cb(&anim, nav_anim_deleted);
    lv_anim_start(&anim);
}

typedef struct {
    App *app;
    Screen screen;
} NavCtx;

static void nav_click_cb(lv_event_t *e)
{
    NavCtx *ctx = lv_event_get_user_data(e);
    if (!ctx) return;
    if (ctx->app->files_pick != FILES_PICK_NONE &&
        ctx->screen != SCREEN_FILES)
        return;
    app_goto_screen(ctx->app, ctx->screen);
    audio_play(SND_NAV_STRONG);
}

static void free_ctx_cb(lv_event_t *e)
{
    free(lv_event_get_user_data(e));
}

static int nav_item_width(const char *icon, const char *label);

static lv_obj_t *nav_item(App *app, lv_obj_t *parent, int x, const char *icon,
                          const char *label, Screen target)
{
    UiLayout *L = &app->layout;
    (void)x;
    bool locked = app->files_pick != FILES_PICK_NONE && target != SCREEN_FILES;
    bool selected = !locked && nav_target_is(app->screen, target);
    bool was_selected = !locked && nav_target_is(g_nav_from_screen, target);
    int collapsed = 0, expanded = 0;
    nav_widths(icon, label, &collapsed, &expanded);
    int start_w = was_selected ? expanded : collapsed;
    int end_w = selected ? expanded : collapsed;
    int h = L->top_h - 4;
    lv_obj_t *item = ui_rect(parent, 0, 0, start_w, h, h / 2, PAL.surface);
    lv_obj_set_style_bg_opa(item, 0, 0);
    lv_obj_set_style_border_width(item, 0, 0);
    lv_obj_set_style_shadow_width(item, 0, 0);
    if (!locked) lv_obj_add_flag(item, LV_OBJ_FLAG_CLICKABLE);
    if (g_nav_build_index >= 0 && g_nav_build_index < 8)
        g_nav_w[g_nav_build_index] = start_w;

    lv_font_t *font = FONT_SM;
    int pad = 10, gap = 4;
    int icon_w = ui_unscale_x(ui_text_width(icon, (uint32_t)strlen(icon), font, 0));
    int name_w = ui_unscale_x(ui_text_width(label, (uint32_t)strlen(label), font, 0));
    int line_h = lv_font_get_line_height(font);
    int line_v = ui_unscale_y(line_h);
    int ty = (h - line_v) / 2;
    uint32_t fg = locked ? PAL.text3 : (selected ? PAL.accent : PAL.text2);

    lv_obj_t *ic = ui_label(item, icon, font, fg, pad, ty, icon_w + 2, line_v + 2);
    lv_obj_set_style_text_align(ic, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_t *nm = ui_label(item, label, font, fg, pad + icon_w + gap, ty,
                            name_w + 2, line_v + 2);
    lv_obj_set_style_text_align(nm, LV_TEXT_ALIGN_LEFT, 0);
    bool expanding = end_w > start_w;
    if (expanding) {
        lv_obj_set_style_text_opa(nm, 0, 0);
        lv_obj_add_flag(nm, LV_OBJ_FLAG_HIDDEN);
    } else if (was_selected) {
        lv_obj_set_style_text_opa(nm, 255, 0);
    } else {
        lv_obj_set_style_text_opa(nm, 0, 0);
        lv_obj_add_flag(nm, LV_OBJ_FLAG_HIDDEN);
    }
    if (locked) lv_obj_set_style_text_opa(ic, 120, 0);

    if (target == SCREEN_APPS || target == SCREEN_STORE) {
        int dot = ui_clamp(h * 22 / 100, 6, 11);
        int bx = pad + icon_w - dot + 2;
        lv_obj_t *badge = ui_rect(item, bx, 3, dot, dot, dot / 2, PAL.danger);
        lv_obj_set_style_border_width(badge, 1, 0);
        lv_obj_set_style_border_color(badge, lv_color_hex(PAL.surface), 0);
        lv_obj_set_style_border_opa(badge, 220, 0);
        lv_obj_set_style_shadow_width(badge, 6, 0);
        lv_obj_set_style_shadow_color(badge, lv_color_hex(PAL.danger), 0);
        lv_obj_set_style_shadow_opa(badge, 90, 0);
        lv_obj_add_flag(badge, LV_OBJ_FLAG_HIDDEN);
        if (target == SCREEN_APPS) app->ui.nav_app_badge = badge;
        else app->ui.nav_store_badge = badge;
    }

    lv_obj_set_user_data(item, (void *)(intptr_t)(target + 1));
    lv_obj_add_event_cb(item, nav_item_deleted, LV_EVENT_DELETE, NULL);
    if (!locked) {
        NavCtx *ctx = xmalloc(sizeof(*ctx));
        ctx->app = app;
        ctx->screen = target;
        lv_obj_add_event_cb(item, nav_click_cb, LV_EVENT_CLICKED, ctx);
        lv_obj_add_event_cb(item, free_ctx_cb, LV_EVENT_DELETE, ctx);
    }

    if (start_w != end_w && g_ui_app && g_ui_app->config.reduce_motion) {
        lv_obj_set_width(item, ui_scale_x(end_w));
        if (g_nav_build_index >= 0 && g_nav_build_index < 8)
            g_nav_w[g_nav_build_index] = end_w;
        if (expanding) {
            lv_obj_remove_flag(nm, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_text_opa(nm, 255, 0);
        }
        nav_fit_width(parent);
        lv_obj_update_layout(parent);
    } else if (start_w != end_w) {
        NavAnim *a = xmalloc(sizeof(*a));
        memset(a, 0, sizeof(*a));
        a->item = item;
        a->name = nm;
        a->nav_scroll = parent;
        a->from_w = start_w;
        a->to_w = end_w;
        a->slot = -1;
        a->index = g_nav_build_index;
        for (int i = 0; i < 8; i++) {
            if (!g_nav_anims[i]) { g_nav_anims[i] = a; a->slot = i; break; }
        }
        nav_anim_start(a);
    }
    return item;
}

static int nav_item_width(const char *icon, const char *label)
{
    int expanded = 0;
    nav_widths(icon, label, NULL, &expanded);
    return expanded;
}

static int nav_add(App *app, lv_obj_t *parent, int x, const char *icon,
                   const char *label, Screen target)
{
    int i = app->ui.nav_count;
    g_nav_build_index = i;
    app->ui.nav_items[i] = nav_item(app, parent, x, icon, label, target);
    app->ui.nav_screens[i] = target;
    app->ui.nav_count = i + 1;
    return nav_item_width(icon, label);
}

typedef struct {
    App *app;
    int kind;
} StatusClickCtx;

static void status_item_clicked(lv_event_t *e)
{
    StatusClickCtx *ctx = lv_event_get_user_data(e);
    if (!ctx) return;
    ctx->app->status_on_bar = false;
    ui_update_status_focus(ctx->app);
    app_open_control_center_view(ctx->app, ctx->kind);
}

/* The individual status items are narrow. If a touch lands in the padding
 * between them, route it to the nearest item instead of swallowing the tap. */
static void status_pill_clicked(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (!app || app->ui.status_item_count <= 0) return;
    lv_indev_t *indev = lv_indev_active();
    if (!indev) return;
    lv_point_t p;
    lv_indev_get_point(indev, &p);

    int best = 0;
    int best_dist = 0x7fffffff;
    for (int i = 0; i < app->ui.status_item_count; i++) {
        lv_obj_t *item = app->ui.status_items[i];
        if (!item) continue;
        lv_area_t a;
        lv_obj_get_coords(item, &a);
        int dx = p.x - (a.x1 + a.x2) / 2;
        int dy = p.y - (a.y1 + a.y2) / 2;
        int dist = dx * dx + dy * dy;
        if (dist < best_dist) {
            best_dist = dist;
            best = i;
        }
    }
    app->status_on_bar = false;
    ui_update_status_focus(app);
    app_open_control_center_view(app, app->ui.status_kinds[best]);
}

static void status_ctx_free(lv_event_t *e)
{
    free(lv_event_get_user_data(e));
}

void ui_topbar(App *app)
{
    if (g_embedded_page) return;
    UiLayout *L = &app->layout;
    lv_obj_t *bar = lv_obj_create(app->ui.root);
    lv_obj_remove_style_all(bar);
    lv_obj_set_pos(bar, ui_scale_x(L->top_x), ui_scale_y(L->top_y));
    lv_obj_set_size(bar, ui_scale_x(L->top_w), ui_scale_y(L->top_h));
    lv_obj_remove_flag(bar, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(bar, LV_OBJ_FLAG_FLOATING);

    lv_obj_t *nav_scroll = lv_obj_create(bar);
    lv_obj_remove_style_all(nav_scroll);
    lv_obj_set_pos(nav_scroll, 0, 2);
    lv_obj_set_size(nav_scroll, ui_scale_x(L->top_w), ui_scale_y(L->top_h - 4));
    lv_obj_set_style_pad_all(nav_scroll, 0, 0);
    /* One glass bar for the whole navigation; items themselves are flat. */
    lv_obj_set_style_bg_color(nav_scroll, lv_color_hex(PAL.surface), 0);
    lv_obj_set_style_bg_opa(nav_scroll, PAL.is_light ? 140 : 150, 0);
    lv_obj_set_style_radius(nav_scroll, ui_scale_y((L->top_h - 4) / 2), 0);
    lv_obj_set_style_border_width(nav_scroll, 1, 0);
    lv_obj_set_style_border_color(nav_scroll, lv_color_hex(PAL.border), 0);
    lv_obj_set_style_border_opa(nav_scroll, PAL.is_light ? 140 : 90, 0);
    lv_obj_set_scroll_dir(nav_scroll, LV_DIR_HOR);
    lv_obj_set_scrollbar_mode(nav_scroll, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(nav_scroll, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_flex_flow(nav_scroll, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(nav_scroll, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(nav_scroll, ui_scale_x(L->nav_gap), 0);
    app->ui.nav_scroll = nav_scroll;
    g_nav_from_screen = g_nav_prev_screen < 0 ? app->screen : g_nav_prev_screen;

    int x = 0;
    app->ui.nav_count = 0;
    app->ui.nav_app_badge = NULL;
    app->ui.nav_store_badge = NULL;
    x += nav_add(app, nav_scroll, x, LV_SYMBOL_DIRECTORY, "博物馆", SCREEN_HOME) + L->nav_gap;
    x += nav_add(app, nav_scroll, x, LV_SYMBOL_LIST, "应用", SCREEN_APPS) + L->nav_gap;
    x += nav_add(app, nav_scroll, x, LV_SYMBOL_DOWNLOAD, "商店", SCREEN_STORE) + L->nav_gap;
    x += nav_add(app, nav_scroll, x, LV_SYMBOL_FILE, "文件", SCREEN_FILES) + L->nav_gap;
    x += nav_add(app, nav_scroll, x, LV_SYMBOL_SETTINGS, "设置", SCREEN_SETTINGS) + L->nav_gap;
    /* 六个导航项固定存在，不再按可用性增删，避免任何索引错位。 */
    (void)x;
    g_nav_prev_screen = app->screen;

    int sh = L->top_h - 4;
    int sh2 = sh;
    lv_font_t *status_font = L->h <= 360 ? FONT_XS : (L->h <= 520 ? FONT_SM : FONT_MD);
    int line_h = lv_font_get_line_height(status_font);
    int touch_ext = ui_scale_x(ui_clamp(ui_unscale_y(line_h) * 50 / 100, 6, 20));
    int pad_x = ui_clamp(line_h * 42 / 100, 5, 18);
    int gap = ui_clamp(line_h * 30 / 100, 4, 16);
    int batt_gap = ui_clamp(line_h / 4, 2, 8);
    int edge = ui_clamp(line_h * 55 / 100, 4, 20);

    time_t tnow = time(NULL);
    struct tm tmv;
    localtime_r(&tnow, &tmv);
    char clock[16];
    strftime(clock, sizeof(clock), "%H:%M", &tmv);

    /* Measure the real labels so the pill always fits its contents. */
    int sym_wifi = ui_text_width(LV_SYMBOL_WIFI, (uint32_t)strlen(LV_SYMBOL_WIFI), status_font, 0);
    int sym_bt = ui_text_width(LV_SYMBOL_BLUETOOTH, (uint32_t)strlen(LV_SYMBOL_BLUETOOTH), status_font, 0);
    int bt_gap = ui_clamp(line_h * 18 / 100, 3, 10);
    int sym_batt = ui_text_width(LV_SYMBOL_BATTERY_FULL, (uint32_t)strlen(LV_SYMBOL_BATTERY_FULL), status_font, 0);
    int sym_vol = ui_text_width(LV_SYMBOL_VOLUME_MAX, (uint32_t)strlen(LV_SYMBOL_VOLUME_MAX), status_font, 0);
    int pct_w = ui_text_width("100%", 4, status_font, 0);
    bool show_volume_pct = L->w >= 400;
    int padv = ui_vx(pad_x);
    int gapv = ui_vx(gap);
    int bgapv = ui_vx(batt_gap);
    int sym_wifi_v = ui_vx(sym_wifi);
    int sym_bt_v = ui_vx(sym_bt);
    int sym_batt_v = ui_vx(sym_batt);
    int sym_vol_v = ui_vx(sym_vol);
    int pct_wv = ui_vx(pct_w);
    int wifi_w = ui_vx(sym_wifi + bt_gap + sym_bt + pad_x * 2);
    int battery_w = ui_vx(pad_x + sym_batt + batt_gap + pct_w + pad_x);
    int volume_w = ui_vx(pad_x + sym_vol +
                         (show_volume_pct ? batt_gap + pct_w : 0) + pad_x);
    int clock_w = ui_vx(ui_text_width("00:00", 5, status_font, 0) + pad_x * 2);
    int pad_w = 0, pad_icon_w = 0, pad_icon_h = 0;
    const char *pad = backend_controller_name(&app->backend);
    bool pad_connected = pad && *pad;
    bool show_pad = L->w >= 480;
    if (show_pad) {
        int icon_px_w = ui_clamp(line_h * 16 / 10, 20, 56);
        int icon_px_h = ui_clamp(line_h, 14, 36);
        pad_icon_w = ui_vx(icon_px_w);
        pad_icon_h = ui_vx(icon_px_h);
        pad_w = ui_vx(pad_x + icon_px_w + pad_x);
    }
    int min_w = ui_clamp(sh2 / 2, 22, 44);
    if (wifi_w < min_w) wifi_w = min_w;
    if (battery_w < min_w) battery_w = min_w;
    if (volume_w < min_w) volume_w = min_w;
    if (clock_w < min_w) clock_w = min_w;
    if (pad_w && pad_w < min_w) pad_w = min_w;
    int items = 4 + (pad_w ? 1 : 0);
    int total = wifi_w + battery_w + volume_w + clock_w + pad_w + gapv * (items - 1);
    int pill_w = total + edge * 2;
    if (pill_w > L->top_w) pill_w = L->top_w;

    lv_obj_t *status = ui_rect(bar, L->top_w - pill_w, 2, pill_w, sh2, sh2 / 2, PAL.surface);
    /* Glass pill: light themes need a lower alpha to stay visibly translucent. */
    lv_obj_set_style_bg_opa(status, PAL.is_light ? 115 : 150, 0);
    lv_obj_set_style_border_width(status, 1, 0);
    lv_obj_set_style_border_color(status, lv_color_hex(PAL.border_focus), 0);
    lv_obj_set_style_border_opa(status, 120, 0);
    lv_obj_set_style_shadow_width(status, 10, 0);
    lv_obj_set_style_shadow_color(status, lv_color_hex(PAL.accent), 0);
    lv_obj_set_style_shadow_opa(status, 28, 0);
    lv_obj_set_style_shadow_spread(status, 1, 0);
    lv_obj_add_flag(status, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(status, status_pill_clicked, LV_EVENT_CLICKED, app);

    int stx = ui_vx(edge);
    int text_h = ui_vy(lv_font_get_line_height(status_font));
    app->ui.status_item_count = 0;

    /* Wi-Fi */
    lv_obj_t *wifi = ui_rect(status, stx, 0, wifi_w, sh2, sh2 / 2, PAL.surface);
    lv_obj_set_style_bg_opa(wifi, 0, 0);
    lv_obj_set_style_border_width(wifi, 0, 0);
    lv_obj_add_flag(wifi, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(wifi, touch_ext);
    g_wifi_label = ui_label(wifi, LV_SYMBOL_WIFI, status_font, PAL.text3,
                            padv, (sh2 - text_h) / 2,
                            sym_wifi_v, text_h + 2);
    g_bt_label = ui_label(wifi, LV_SYMBOL_BLUETOOTH, status_font, PAL.text3,
                          padv + sym_wifi_v + ui_vx(bt_gap),
                          (sh2 - text_h) / 2, sym_bt_v, text_h + 2);
    app->ui.status_items[app->ui.status_item_count] = wifi;
    app->ui.status_kinds[app->ui.status_item_count++] = STATUS_WIFI;
    StatusClickCtx *wctx = xmalloc(sizeof(*wctx));
    wctx->app = app; wctx->kind = STATUS_WIFI;
    lv_obj_add_event_cb(wifi, status_item_clicked, LV_EVENT_CLICKED, wctx);
    lv_obj_add_event_cb(wifi, status_ctx_free, LV_EVENT_DELETE, wctx);
    stx += wifi_w + gapv;

    /* Battery */
    lv_obj_t *battery = ui_rect(status, stx, 0, battery_w, sh2, sh2 / 2, PAL.surface);
    lv_obj_set_style_bg_opa(battery, 0, 0);
    lv_obj_set_style_border_width(battery, 0, 0);
    lv_obj_add_flag(battery, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(battery, touch_ext);
    int bi = sym_batt_v;
    int pct_x = padv + bi + bgapv;
    g_battery_label = ui_label(battery, LV_SYMBOL_BATTERY_FULL, status_font, PAL.text2,
                               padv, (sh2 - text_h) / 2, bi, text_h + 2);
    g_battery_percent = ui_label(battery, "--", status_font, PAL.text2,
                                 pct_x, (sh2 - text_h) / 2,
                                 pct_wv, text_h + 2);
    lv_obj_set_style_text_align(g_battery_percent, LV_TEXT_ALIGN_RIGHT, 0);
    app->ui.status_items[app->ui.status_item_count] = battery;
    app->ui.status_kinds[app->ui.status_item_count++] = STATUS_BATTERY;
    StatusClickCtx *bctx = xmalloc(sizeof(*bctx));
    bctx->app = app; bctx->kind = STATUS_BATTERY;
    lv_obj_add_event_cb(battery, status_item_clicked, LV_EVENT_CLICKED, bctx);
    lv_obj_add_event_cb(battery, status_ctx_free, LV_EVENT_DELETE, bctx);
    stx += battery_w + gapv;

    /* Volume */
    lv_obj_t *volume = ui_rect(status, stx, 0, volume_w, sh2, sh2 / 2, PAL.surface);
    lv_obj_set_style_bg_opa(volume, 0, 0);
    lv_obj_set_style_border_width(volume, 0, 0);
    lv_obj_add_flag(volume, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(volume, touch_ext);
    g_volume_label = ui_label(volume, LV_SYMBOL_VOLUME_MAX, status_font, PAL.text2,
                              padv, (sh2 - text_h) / 2, sym_vol_v, text_h + 2);
    if (show_volume_pct) {
        g_volume_percent = ui_label(volume, "--", status_font, PAL.text2,
                                    padv + sym_vol_v + bgapv,
                                    (sh2 - text_h) / 2,
                                    pct_wv,
                                    text_h + 2);
        lv_obj_set_style_text_align(g_volume_percent, LV_TEXT_ALIGN_RIGHT, 0);
    } else {
        g_volume_percent = NULL;
    }
    app->ui.status_items[app->ui.status_item_count] = volume;
    app->ui.status_kinds[app->ui.status_item_count++] = STATUS_VOLUME;
    StatusClickCtx *vctx = xmalloc(sizeof(*vctx));
    vctx->app = app; vctx->kind = STATUS_VOLUME;
    lv_obj_add_event_cb(volume, status_item_clicked, LV_EVENT_CLICKED, vctx);
    lv_obj_add_event_cb(volume, status_ctx_free, LV_EVENT_DELETE, vctx);
    stx += volume_w + gapv;

    /* Clock */
    lv_obj_t *clock_box = ui_rect(status, stx, 0, clock_w, sh2, sh2 / 2, PAL.surface);
    lv_obj_set_style_bg_opa(clock_box, 0, 0);
    lv_obj_set_style_border_width(clock_box, 0, 0);
    lv_obj_add_flag(clock_box, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(clock_box, touch_ext);
    g_clock_label = ui_label_center(clock_box, clock, status_font,
                                    PAL.text, 0, (sh2 - text_h) / 2, clock_w, text_h + 2);
    clock_label_set(g_clock_label, clock);
    app->ui.status_items[app->ui.status_item_count] = clock_box;
    app->ui.status_kinds[app->ui.status_item_count++] = STATUS_CLOCK;
    StatusClickCtx *cctx = xmalloc(sizeof(*cctx));
    cctx->app = app; cctx->kind = STATUS_CLOCK;
    lv_obj_add_event_cb(clock_box, status_item_clicked, LV_EVENT_CLICKED, cctx);
    lv_obj_add_event_cb(clock_box, status_ctx_free, LV_EVENT_DELETE, cctx);
    stx += clock_w + gapv;

    /* Controller / keyboard */
    if (pad_w > 0) {
        lv_obj_t *padbox = ui_rect(status, stx, 0, pad_w, sh2, sh2 / 2, PAL.surface);
        lv_obj_set_style_bg_opa(padbox, 0, 0);
        lv_obj_set_style_border_width(padbox, 0, 0);
        lv_obj_add_flag(padbox, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_ext_click_area(padbox, touch_ext);
        g_controller_icon = status_pad_icon(padbox, padv, (sh2 - pad_icon_h) / 2,
                                            pad_icon_w, pad_icon_h, pad_connected);
        app->ui.status_items[app->ui.status_item_count] = padbox;
        app->ui.status_kinds[app->ui.status_item_count++] = STATUS_PAD;
        StatusClickCtx *pctx = xmalloc(sizeof(*pctx));
        pctx->app = app; pctx->kind = STATUS_PAD;
        lv_obj_add_event_cb(padbox, status_item_clicked, LV_EVENT_CLICKED, pctx);
        lv_obj_add_event_cb(padbox, status_ctx_free, LV_EVENT_DELETE, pctx);
        stx += pad_w + gapv;
    } else {
        g_controller_icon = NULL;
    }

    g_nav_gap = L->nav_gap;
    g_nav_max_w = L->top_w - pill_w - L->nav_gap;
    if (g_nav_max_w < 80) g_nav_max_w = 80;
    nav_fit_width(nav_scroll);
    lv_obj_update_layout(nav_scroll);

    app->ui.topbar = bar;
    ui_update_status(app);
    ui_update_status_focus(app);
    ui_update_nav_focus(app);
    ui_update_app_badge(app);
    ui_update_store_badge(app);
}

/* ── Status bar controller / keyboard icon ────────────────────────────────── */

static void status_pad_icon_apply(lv_obj_t *img, bool connected)
{
    if (!img) return;
    char *path = asset_path(connected ? "images/status_gamepad.png"
                                      : "images/status_keyboard.png");
    if (!path) return;
    char *src = ui_img_src(path);
    lv_image_set_src(img, src);
    free(src);
    free(path);
    lv_obj_set_style_image_recolor(img,
        lv_color_hex(connected ? PAL.success : PAL.text2), 0);
    lv_obj_set_style_image_recolor_opa(img, LV_OPA_COVER, 0);
    g_controller_connected = connected;
}

static lv_obj_t *status_pad_icon(lv_obj_t *parent, int x, int y, int w, int h,
                                 bool connected)
{
    lv_obj_t *img = lv_image_create(parent);
        lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_style_all(img);
    lv_obj_set_pos(img, sxv(x), syv(y));
    lv_obj_set_size(img, sxv(w), syv(h));
    lv_image_set_inner_align(img, LV_IMAGE_ALIGN_CONTAIN);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
    status_pad_icon_apply(img, connected);
    return img;
}

/* ── Footer action pill ───────────────────────────────────────────────────── */

void ui_button_hint(App *app, char *out, size_t out_size, const char *fmt)
{
    if (!out || out_size == 0) return;
    char tbuf[512];
    const char *p = fmt ? fmt : "";
    if (*p) {
        const char *tf = tr(p);
        snprintf(tbuf, sizeof(tbuf), "%s", tf ? tf : p);
        p = tbuf;
    }
    size_t w = 0;
    while (*p && w + 1 < out_size) {
        const char *label = NULL;
        size_t token_len = 0;
        if (strncmp(p, "{A}", 3) == 0) {
            label = backend_button_confirm_label(&app->backend); token_len = 3;
        } else if (strncmp(p, "{B}", 3) == 0) {
            label = backend_button_cancel_label(&app->backend); token_len = 3;
        } else if (strncmp(p, "{X}", 3) == 0) {
            label = backend_button_west_label(&app->backend); token_len = 3;
        } else if (strncmp(p, "{Y}", 3) == 0) {
            label = backend_button_north_label(&app->backend); token_len = 3;
        } else if (strncmp(p, "{START}", 7) == 0) {
            label = backend_start_label(&app->backend); token_len = 7;
        } else if (strncmp(p, "{BACK}", 6) == 0) {
            label = backend_back_label(&app->backend); token_len = 6;
        } else if (strncmp(p, "{GUIDE}", 7) == 0) {
            label = backend_guide_label(&app->backend); token_len = 7;
        } else if (strncmp(p, "{L1}", 4) == 0) {
            label = backend_shoulder_left_label(&app->backend); token_len = 4;
        } else if (strncmp(p, "{R1}", 4) == 0) {
            label = backend_shoulder_right_label(&app->backend); token_len = 4;
        } else if (strncmp(p, "{L2}", 4) == 0) {
            label = backend_trigger_left_label(&app->backend); token_len = 4;
        } else if (strncmp(p, "{R2}", 4) == 0) {
            label = backend_trigger_right_label(&app->backend); token_len = 4;
        }
        if (label) {
            size_t len = strlen(label);
            if (w + len >= out_size) len = out_size - 1 - w;
            memcpy(out + w, label, len);
            w += len;
            p += token_len;
        } else {
            out[w++] = *p++;
        }
    }
    out[w] = '\0';
}

static const char *footer_button_hint(App *app, const char *src,
                                      char *buf, size_t buf_size)
{
    if (!src || !*src) return src ? src : "";
    const char *label = NULL;
    if (src[1] == ' ' || src[1] == '\0') {
        if (src[0] == 'A') label = backend_button_confirm_label(&app->backend);
        else if (src[0] == 'B') label = backend_button_cancel_label(&app->backend);
        else if (src[0] == 'X') label = backend_button_west_label(&app->backend);
        else if (src[0] == 'Y') label = backend_button_north_label(&app->backend);
    }
    if (label) {
        snprintf(buf, buf_size, "%s%s", label, src + 1);
        return buf;
    }
    if (strncmp(src, "Start", 5) == 0 && (src[5] == ' ' || src[5] == '\0')) {
        snprintf(buf, buf_size, "%s%s", backend_start_label(&app->backend), src + 5);
        return buf;
    }
    if (strncmp(src, "Back", 4) == 0 && (src[4] == ' ' || src[4] == '\0')) {
        snprintf(buf, buf_size, "%s%s", backend_back_label(&app->backend), src + 4);
        return buf;
    }
    if (strncmp(src, "Select", 6) == 0 && (src[6] == ' ' || src[6] == '\0')) {
        snprintf(buf, buf_size, "%s%s", backend_back_label(&app->backend), src + 6);
        return buf;
    }
    if (strncmp(src, "Guide", 5) == 0 && (src[5] == ' ' || src[5] == '\0')) {
        snprintf(buf, buf_size, "%s%s", backend_guide_label(&app->backend), src + 5);
        return buf;
    }
    return src;
}

/* One count format for every page.  The first build (ui_footer_pill /
 * ui_comp_bar_content) and later live updates (ui_footer_update) share this
 * suffix table, so the text never changes format when a count is refreshed. */
static const char *footer_count_suffix(const App *app)
{
    if (!app) return "项";
    switch (app->screen) {
        case SCREEN_APPS: return "个应用";
        case SCREEN_OVERVIEW: return "个任务";
        case SCREEN_EDITOR: return "行";
        case SCREEN_STORE: return "个应用";
        case SCREEN_GALLERY: return "张截图";
        case SCREEN_FILES:
            if (app->files_panel == FILES_PANEL_CONNECT) return "台服务器";
            if (app->files_panel == FILES_PANEL_MANAGE) return "项共享";
            return "个文件";
        default: return "个游戏";
    }
}

/* Write a count into an action-bar label.  The shared bar allocates a fixed
 * slice for it, so grow the label when a longer suffix ("个应用") would
 * otherwise be dotted away, keeping the same 16 px right inset. */
static void footer_count_label_set(lv_obj_t *label, const App *app, int count)
{
    if (!label || count < 0) return;
    char buf[48];
    snprintf(buf, sizeof(buf), "%d %s", count, tr(footer_count_suffix(app)));
    lv_label_set_text(label, buf);

    lv_obj_t *parent = lv_obj_get_parent(label);
    int pw = parent ? lv_obj_get_width(parent) : 0;
    /* Only the shared action bar (ui_draw_bottom_bar) gives the count its own
     * slice.  Inside the standalone pill's chip, keep the chip geometry. */
    if (!parent || parent != app->ui.footer || pw <= 0) return;
    const lv_font_t *font = lv_obj_get_style_text_font(label, 0);
    if (!font) return;
    int ls = (int)lv_obj_get_style_text_letter_space(label, 0);
    int need = ui_text_width(buf, 0, font, ls) + 14;
    int w = need;
    if (w > pw - 24) w = pw - 24;
    if (w < 24) w = 24;
    lv_obj_set_width(label, w);
    lv_obj_set_x(label, pw - w - 16);
}

/* Append one hint segment without ever cutting a UTF-8 sequence in half.  The
 * old fixed snprintf chain silently dropped the tail of an overlong bar. */
static void hints_append(char *dst, size_t cap, size_t *used, const char *part)
{
    if (!dst || !used || !part || !*part) return;
    size_t n = strlen(part);
    size_t sep = *used ? 2 : 0;
    if (*used + sep + n + 1 > cap) return;
    if (sep) {
        dst[(*used)++] = ' ';
        dst[(*used)++] = ' ';
    }
    memcpy(dst + *used, part, n);
    *used += n;
    dst[*used] = '\0';
}

void ui_footer_pill(App *app, const char *title, int count,
                    const char *a, const char *b, const char *x, const char *y)
{
    /* Central controller-hint mapping: every page passes semantic A/B/X/Y
     * strings and the connected family (or TAIJI_PAD_KIND override) decides
     * the glyph.  Applies to the embedded shared bar as well. */
    char ba[96], bb[96], bx[96], by[96];
    if (!b || !*b) b = "B 返回";
    /* Translate the semantic hint first, then substitute the connected
     * controller's glyphs.  Doing it the other way round broke English
     * translations for PlayStation symbols and Switch +/-.  tr() returns
     * shared static buffers, so copy each translated hint before translating
     * the next one. */
    char sa[128], sb[128], sx[128], sy[128];
    snprintf(sa, sizeof(sa), "%s", tr(a));
    snprintf(sb, sizeof(sb), "%s", tr(b));
    snprintf(sx, sizeof(sx), "%s", tr(x));
    snprintf(sy, sizeof(sy), "%s", tr(y));
    a = footer_button_hint(app, sa, ba, sizeof(ba));
    b = footer_button_hint(app, sb, bb, sizeof(bb));
    x = footer_button_hint(app, sx, bx, sizeof(bx));
    y = footer_button_hint(app, sy, by, sizeof(by));
    if (g_embedded_page ||
        (ui_flat_mode() && app && app->screen == SCREEN_OVERVIEW)) {
        /* Remember what this page wants and let ui_build draw the bar at the
         * window bottom (same place as the home action bar). */
        snprintf(g_bar.title, sizeof(g_bar.title), "%s", title ? title : "");
        size_t used = 0;
        g_bar.hints[0] = '\0';
        const char *hparts[4] = { a, x, y, b };
        for (int i = 0; i < 4; i++)
            hints_append(g_bar.hints, sizeof(g_bar.hints), &used, hparts[i]);
        g_bar.count = count;
        g_bar.set = true;
        return;
    }
    UiLayout *L = &app->layout;
    lv_obj_t *root = app->ui.root;
    int fw = L->footer_w;
    int fh = L->footer_h;
    lv_obj_t *pill = ui_rect(root, L->footer_x, L->footer_y, fw, fh, fh / 2,
                             PAL.is_light ? 0xFFFFFFFF : 0xFF05070C);
    lv_obj_set_style_bg_opa(pill, PAL.is_light ? 140 : 175, 0);
    lv_obj_set_style_border_width(pill, 1, 0);
    lv_obj_set_style_border_color(pill, lv_color_hex(PAL.is_light ? PAL.border : PAL.border_focus), 0);
    lv_obj_set_style_border_opa(pill, PAL.is_light ? 140 : 55, 0);
    app->ui.footer = pill;

    lv_font_t *title_font = L->h < 520 ? FONT_XS : FONT_SM;
    int title_h = ui_text_height(title_font);
    int ty = (fh - title_h) / 2;
    if (ty < 0) ty = 0;
    int title_w = fw * 36 / 100;
    lv_obj_t *name = ui_label(pill, title ? title : "", title_font,
                              PAL.text, 10, ty, title_w, title_h);
    lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
    app->ui.footer_title_label = name;
    int chip_w = 0;
    if (count > 0) {
        chip_w = fw * 17 / 100;
        if (chip_w < 56) chip_w = 56;
        int count_h = ui_text_height(FONT_XS);
        int chip_h = ui_clamp(fh * 36 / 100, count_h + 6, 40);
        if (chip_h > fh - 4) chip_h = fh - 4;
        if (chip_h < count_h) chip_h = count_h;
        lv_obj_t *chip = ui_rect(pill, 10 + title_w, (fh - chip_h) / 2,
                                 chip_w, chip_h, chip_h / 2, PAL.accent);
        lv_obj_set_style_bg_opa(chip, 35, 0);
        char cbuf[32];
        snprintf(cbuf, sizeof(cbuf), "%d %s", count, footer_count_suffix(app));
        lv_obj_t *cl = ui_label_center(chip, cbuf, FONT_XS,
                                       PAL.is_light ? PAL.accent : PAL.accent2,
                                       0, (chip_h - count_h) / 2, chip_w, count_h);
        app->ui.footer_count_label = cl;
    }

    char hints[256] = "";
    size_t hints_used = 0;
    const char *parts[4] = { a, b, x, y };
    for (int i = 0; i < 4; i++) {
        if (!parts[i] || !*parts[i]) continue;
        if (fw < 500 && i >= 2) continue;
        hints_append(hints, sizeof(hints), &hints_used, parts[i]);
    }
    int hint_h = ui_text_height(FONT_XS);
    int hy = (fh - hint_h) / 2;
    if (hy < 0) hy = 0;
    /* A pill without a title/count is a pure hint bar: centre the group. */
    const bool centre = (!title || !*title) && count < 0;
    int hx = centre ? 8 : 10 + title_w + chip_w + 8;
    int hw = centre ? fw - hx * 2 : fw - hx - 12;
    lv_obj_t *h = ui_label(pill, hints, FONT_XS, PAL.text2, hx, hy, hw, hint_h);
    lv_obj_set_style_text_align(h, centre ? LV_TEXT_ALIGN_CENTER
                                          : LV_TEXT_ALIGN_RIGHT, 0);
    /* The bar is one line tall; wrap would render the overflow clipped
     * mid-glyph, so make an overlong hint set end in an ellipsis. */
    lv_label_set_long_mode(h, LV_LABEL_LONG_DOT);
}


/* ── View assembly ────────────────────────────────────────────────────────── */

static void ui_root_gesture(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (!app || app->modal != MODAL_NONE) return;
    lv_indev_t *indev = lv_indev_active();
    lv_dir_t dir = indev ? lv_indev_get_gesture_dir(indev) : LV_DIR_NONE;
    if (dir != LV_DIR_LEFT && dir != LV_DIR_RIGHT) return;
    if (indev) lv_indev_wait_release(indev);
    /* Switch app pages handle their own touch swipes (including vertical
     * swipes in the full-screen app wall). */
    if (app->screen == SCREEN_APPS && ui_layout_switch_active()) return;

    switch (app->screen) {
        case SCREEN_HOME:
        case SCREEN_GAMES:
        case SCREEN_FAVORITES:
        case SCREEN_RECENT:
        case SCREEN_APPS:
            /* Swipe left = next page/category, swipe right = previous.
             * Do not rebuild the screen from inside the gesture callback:
             * the root object is deleted by app_rebuild().  iiSU home uses
             * horizontal swipes to flip its icon grid pages instead of
             * cycling platforms (L/R shoulders still cycle platforms). */
            if (app->screen == SCREEN_HOME) {
                const ThemeStyle *st = theme_style();
                bool iisu_home =
                    (st && strcmp(st->layout_ui.home_engine, "iisu") == 0) ||
                    (st && strcmp(st->layout, "iisu_home") == 0);
                if (iisu_home) {
                    /* iiSU home follows the finger interactively in the
                     * layout plugin; don't fire a second page flip here. */
                    return;
                }
            }
            app->pending_input_action = dir == LV_DIR_LEFT ? IN_RB : IN_LB;
            break;
        default:
            break;
    }
}

/* Embed an old page builder inside the shared frame's glass content slot.
 * The builder runs verbatim (same callbacks/state); only the layout viewport
 * is swapped, so functionality is unchanged. */
void ui_embed_page(App *app, lv_obj_t *panel, void (*build)(App *app))
{
    if (!app || !panel || !build) return;
    lv_obj_update_layout(panel);
    int pw = lv_obj_get_width(panel);
    int ph = lv_obj_get_height(panel);
    if (pw < 64 || ph < 64) return;
    /* Secondary panels inside a page must sit 20 px from the content panel's
     * left edge on a 1080p screen and 10 px on a 640x480 handheld.  The
     * builders place their rails at x=0 (relative to this inset), so this is
     * the one place that owns the gap. */
    /* One inset for every embedded page: panels must not hug the glass
     * border.  Physical pixels, Shared with the rails that snap themselves. */
    bool flat = ui_flat_mode();
    g_embed_pad = flat ? 0 : embed_inset_for(pw, ph);
    int pad = g_embed_pad;
    /* Symmetric gutter: the top, bottom, left and right distance from the
     * glass border are all `pad`.  The child shadows draw into that gutter. */
    int shadow_room = flat ? 0 : ui_clamp(pad, 10, 30);
    lv_obj_t *inner = lv_obj_create(panel);
    lv_obj_remove_style_all(inner);
    lv_obj_set_pos(inner, pad, pad);
    lv_obj_set_size(inner, pw - pad * 2, ph - pad * 2);
    lv_obj_set_style_bg_opa(inner, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(inner, LV_OBJ_FLAG_SCROLLABLE);
    /* Let rail shadows breathe: overflow alone is not enough — a child's
     * shadow is clipped to the parent's coords + ext draw size, so widen the
     * transparent slot's ext draw area explicitly. */
    lv_obj_add_flag(inner, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    lv_obj_set_ext_draw_size(inner, shadow_room + 4);

    UiLayout saved = app->layout;
    lv_obj_t *saved_root = app->ui.root;
    int bw = app->backend.width, bh = app->backend.height;

    /* Recompute the app layout for the panel's physical viewport. The old
     * builders then use ui_scale_x/ui_scale_y as usual and fit the slot. */
    app->ui.root = inner;
    app->backend.width = pw - pad * 2;
    app->backend.height = ph - pad * 2;
    g_layout_skip_fonts = true;
    g_embedded_page = true;
    ui_layout_update(app);
    g_layout_skip_fonts = false;
    if (flat) app->layout.pad = 0;
    app->layout.top_y = 0;
    app->layout.top_h = 0;
    app->layout.content_y = 0;
    app->layout.content_h = app->layout.h;
    /* The action bar now lives outside the content panel (window bottom), so
     * embedded pages use the whole slot.  Keep a small inset above the panel
     * border so rails and lists never sit flush against it. */
    {
        /* The inner slot is already inset from the panel by g_embed_pad, so
         * content fills it completely: every column then ends on one line. */
        app->layout.footer_h = 0;
        app->layout.footer_y = app->layout.h;
        app->layout.footer_x = 0;
        app->layout.footer_w = app->layout.w;
    }

    /* ui_layout_update() sized the scrolling viewers against the full-page
     * footer.  Embedded pages have no footer, so stretch them to the content
     * slot: otherwise every list leaves a dead band at the bottom. */
    {
        UiLayout *E = &app->layout;
        int agap = ui_clamp(E->w * 12 / 1000, 6, 24);
        /* app_cat_y was computed from the window's content_y before it was
         * zeroed above; rebuild the vertical stack from the slot top. */
        E->app_cat_y = (app->backend.height < 720) ? 8 : 14;
        E->app_grid_y = E->app_cat_y;
        E->app_grid_h = E->footer_y - E->app_grid_y - agap;
        if (E->app_grid_h < 60) E->app_grid_h = 60;
        E->app_card_h = E->app_card_w * 116 / 100;
        if (E->app_card_h < 64) E->app_card_h = 64;
        int ggap = ui_clamp(E->w * 10 / 1000, 4, 12);
        E->game_grid_h = E->footer_y - E->game_grid_y - ggap;
        if (E->game_grid_h < 60) E->game_grid_h = 60;
        E->settings_panel_y = 0;
        E->settings_panel_h = E->footer_y - E->settings_panel_y;
        E->rail_y = 0;
        E->rail_h = E->footer_y - E->rail_y;
        if (E->panel_h > 0) E->panel_h = E->footer_y - E->panel_y - 24;
    }

    g_embed_compact = (ph - pad * 2) < 720;
    build(app);
    g_embedded_page = false;
    g_embed_compact = false;

    /* Keep the embedded column metrics: input navigation must step by the
     * same number of columns the page actually renders, otherwise up/down
     * jumps around. */
    int ecols = app->layout.app_cols;
    int epage = app->layout.app_page;
    int erows = app->layout.app_rows;
    int gcols = app->layout.game_cols;
    int gpage = app->layout.game_page;
    int grows = app->layout.game_rows;
    app->backend.width = bw;
    app->backend.height = bh;
    ui_layout_update(app);     /* restore global draw scale */
    app->layout = saved;
    app->layout.app_cols = ecols;
    app->layout.app_page = epage;
    app->layout.app_rows = erows;
    app->layout.game_cols = gcols;
    app->layout.game_page = gpage;
    app->layout.game_rows = grows;
    app->ui.root = saved_root;
}

static void embed_games_current(App *a)
{
    ui_build_games(a, a && a->collection_id[0] ? a->collection_id : "all");
}
static void embed_games_fav(App *a) { ui_build_games(a, "favorites"); }
static void embed_games_recent(App *a) { ui_build_games(a, "recent"); }


/* ── Bottom action bar ─────────────────────────────────────────────────────
 * One shared definition for the home screen and every framed page: the bar is
 * drawn in the theme's "bar" slot (physical pixels), so its rectangle never
 * changes when switching pages, and its contents come from the shared
 * ui_comp_bar_content() component. */
static void ui_draw_bottom_bar(App *app)
{
    if (!g_bar.set) return;
    UiLayout *L = &app->layout;
    int W = app->backend.width > 0 ? app->backend.width : ui_scale_x(L->w);
    int H = app->backend.height > 0 ? app->backend.height : ui_scale_y(L->h);
    if (theme_style()->layout_ui.hide_bottom_bar) {
        /* Layout pages have no bottom action bar; the page header
         * carries the key hints instead. */
        if (app->ui.flat_hint_label &&
            lv_obj_is_valid(app->ui.flat_hint_label) && g_bar.hints[0])
            lv_label_set_text(app->ui.flat_hint_label, g_bar.hints);
        return;
    }
    int x = ui_scale_x(L->pad);
    int w = ui_scale_x(L->w) - x * 2;
    int h = ui_clamp((int)((float)H * 0.080f), 40, 96);
    int y = H - h - (int)((float)H * 0.022f);
    /* Use exactly the same rectangle the 游戏库 home bar resolved.  The home
     * is the reference for the bar's length/position on every page. */
    int hx = 0, hy = 0, hw = 0, hh = 0;
    ui_glass_bar_rect(&hx, &hy, &hw, &hh);
    if (hw > 100 && hh > 20 && hx >= 0 && hy >= 0 &&
        hx + hw <= W + 8 && hy + hh <= H + 8) {
        x = hx; y = hy; w = hw; h = hh;
    } else {
        const ThemeStyle *ts = theme_style();
        for (int i = 0; i < ts->slot_count; i++) {
            const ThemeSlot *sl = &ts->slots[i];
            if (!sl->valid || sl->is_auto || sl->hidden) continue;
            if (strcmp(sl->name, "bar") != 0) continue;
            int wx = (int)(sl->x * (float)W);
            int wy = (int)(sl->y * (float)H);
            int ww = (int)(sl->w * (float)W);
            int wh = (int)(sl->h * (float)H);
            if (ww > 100 && wh > 20) { x = wx; y = wy; w = ww; h = wh; }
            break;
        }
    }
    if (w < 200 || h < 20) return;

    /* Parent to the page root, not the screen: a bottom bar left on the
     * screen survived page switches and drew its text over the next page. */
    lv_obj_t *bar = backdrop_glass(app->ui.root, x, y, w, h, h / 2, 40,
                                   GLASS_BAR);
    if (!bar) return;
    app->ui.footer = bar;

    UiCompBarContent bc = {
        .controller = backend_controller_name(&app->backend),
        .left = g_bar.hints,
        .title = g_bar.title,
        .primary_key = NULL,
        .primary_text = NULL,
        .count = g_bar.count,
    };
    ui_comp_bar_content(bar, &bc, &app->ui.footer_title_label,
                        &app->ui.footer_count_label);
    /* ui_comp_bar_content only knows a generic "%d 项" placeholder.  Replace it
     * immediately with the same page-specific text ui_footer_update() uses, so
     * the first frame and every later refresh read identically. */
    if (g_bar.count > 0)
        footer_count_label_set(app->ui.footer_count_label, app, g_bar.count);

}

static Screen g_last_built_screen = (Screen)-1;

/* ── persistent page views ────────────────────────────────────────────────
 * Each top-level screen is built once and kept alive as a hidden child of the
 * screen object.  Navigating back only swaps visibility and restores the
 * widget/state block, so no rebuild and no glass re-bake is needed.  Any
 * non-navigation rebuild (a state change) throws the cached views away, so a
 * page can never show stale data. */
#define PAGE_CACHE_SLOTS 16
/* Keep at most a few full page widget trees alive.  Each cached page keeps its
 * card widgets, icons and image cache references; warming all pages at idle
 * reached ~300 MB RSS, so build pages on demand and evict old ones. */
#define PAGE_CACHE_KEEP 3

typedef struct {
    bool valid;
    uint32_t stamp;
    lv_obj_t *root;
    Ui ui;
    lv_obj_t *clock, *controller, *wifi, *bt, *batt, *battpct, *vol,
             *volpct, *toast, *focus;
    UiGlassStatusRefs glass_status;
    bool picker;   /* Files page cached while in directory-picker mode */
} PageCache;
static PageCache g_page_cache[PAGE_CACHE_SLOTS];
static uint32_t g_page_cache_clock;
static lv_obj_t *g_cur_root;
/* The setup wizard is not page-cached.  Remember its root so leaving setup
 * can delete it instead of leaving the last wizard screen visible under the
 * transparent home page. */
static lv_obj_t *g_oobe_root;

/* The page cache restores whole widget trees and overwrites g_focus_obj
 * with the cached page's target.  A page rebuild while a dialog is open
 * (e.g. saving an app setting) must not take the dialog's ring away. */
static lv_obj_t *g_dialog_ring_obj;

static bool obj_under_root(lv_obj_t *obj, lv_obj_t *root)
{
    while (obj) {
        if (obj == root) return true;
        obj = lv_obj_get_parent(obj);
    }
    return false;
}

/* Toasts are global transient overlays parented to lv_layer_top(), never to a
 * cached page root.  Keeping them out of page roots prevents a stale toast
 * from coming back when a cached page is restored, keeps page snapshots free
 * of toast pixels, and lets the toast survive a same-screen rebuild. */
static void ui_clear_toast_obj(void)
{
    if (g_toast_obj && lv_obj_is_valid(g_toast_obj))
        lv_obj_del(g_toast_obj);
    g_toast_obj = NULL;
}

static bool ui_toast_live(const App *app)
{
    return app && app->toast_text[0] &&
           (int32_t)(app->toast_until - lv_tick_get()) > 0;
}

bool ui_toast_active(const App *app)
{
    if (g_toast_obj && lv_obj_is_valid(g_toast_obj)) return true;
    return ui_toast_live(app);
}

void ui_toast_clear(App *app)
{
    ui_clear_toast_obj();
    g_toast_screen = (Screen)-1;
    if (app) {
        app->toast_text[0] = '\0';
        app->toast_until = 0;
    }
}

static void page_cache_trim(int keep_screen);

static void page_cache_save(App *app)
{
    int s = (int)app->screen;
    if (s < 0 || s >= PAGE_CACHE_SLOTS || !app->ui.root) return;
    PageCache *p = &g_page_cache[s];
    p->valid = true;
    p->stamp = ++g_page_cache_clock;
    p->picker = (app->screen == SCREEN_FILES &&
                 app->files_pick != FILES_PICK_NONE);
    p->root = app->ui.root;
    p->ui = app->ui;
    p->clock = g_clock_label;
    p->controller = g_controller_icon;
    p->wifi = g_wifi_label;
    p->bt = g_bt_label;
    p->batt = g_battery_label;
    p->battpct = g_battery_percent;
    p->vol = g_volume_label;
    p->volpct = g_volume_percent;
    p->toast = NULL;
    p->focus = g_focus_obj;
    ui_glass_status_get(&p->glass_status);
    p->ui.modal = NULL;
    p->ui.modal_panel = NULL;
    p->ui.modal_input = NULL;
    p->ui.modal_scroll = NULL;
    p->ui.modal_anim_target = NULL;
    p->ui.keyboard = NULL;
    p->ui.modal_list_count = 0;
    p->ui.mapping_label = NULL;
    p->ui.app_edit_list = NULL;
    memset(p->ui.app_edit_rows, 0, sizeof(p->ui.app_edit_rows));
    memset(p->ui.app_edit_values, 0, sizeof(p->ui.app_edit_values));
    p->ui.app_edit_row_count = 0;
    p->ui.control_volume_value = NULL;
    p->ui.control_volume_icon = NULL;
    p->ui.control_volume_bar = NULL;
    p->ui.control_volume_slider = NULL;
    p->ui.control_brightness_value = NULL;
    p->ui.control_brightness_icon = NULL;
    p->ui.control_brightness_bar = NULL;
    p->ui.control_brightness_slider = NULL;
    page_cache_trim(s);
}

static void page_cache_restore(App *app, PageCache *p)
{
    p->stamp = ++g_page_cache_clock;
    app->ui = p->ui;
    g_clock_label = p->clock;
    g_controller_icon = p->controller;
    g_wifi_label = p->wifi;
    g_bt_label = p->bt;
    g_battery_label = p->batt;
    g_battery_percent = p->battpct;
    g_volume_label = p->vol;
    g_volume_percent = p->volpct;
    g_focus_obj = p->focus;
    ui_glass_status_set(&p->glass_status);
    lv_obj_clear_flag(p->root, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(p->root);
    g_cur_root = p->root;
    if (app->screen == SCREEN_HOME ||
        ((app->screen == SCREEN_GAMES || app->screen == SCREEN_APPS ||
          app->screen == SCREEN_FAVORITES ||
          app->screen == SCREEN_GALLERY) && ui_layout_iisu_active()) ||
        (app->screen == SCREEN_APPS && ui_layout_switch_active())) {
        const LayoutPlugin *plugin = layout_find(theme_style()->layout);
        if (plugin && plugin->resume) plugin->resume(app);
    } else {
        ui_glass_home_side_sync(app);
    }
    /* Cached pages keep their own status widgets; refresh them right away so
     * battery/charging/percent state never lags or flickers when switching
     * pages in the sidebar. */
    ui_glass_status_tick(app);
}

void ui_resume_current_page(App *app)
{
    if (!app || app->ui_suspended) return;
    /* A deferred close (multitask close helper) switches app->screen before
     * the rebuilt page exists.  The widgets still belong to the previous
     * screen, so the layout plugin must not touch them. */
    if (app->screen != g_last_built_screen) return;
    if (app->screen == SCREEN_HOME ||
        ((app->screen == SCREEN_GAMES || app->screen == SCREEN_APPS ||
          app->screen == SCREEN_FAVORITES ||
          app->screen == SCREEN_GALLERY) && ui_layout_iisu_active()) ||
        (app->screen == SCREEN_APPS && ui_layout_switch_active())) {
        const LayoutPlugin *plugin = layout_find(theme_style()->layout);
        if (plugin && plugin->resume) plugin->resume(app);
    }
    ui_glass_home_side_sync(app);
}

bool ui_page_cached(int screen)
{
    if (screen < 0 || screen >= PAGE_CACHE_SLOTS || !g_page_cache[screen].valid ||
        !g_page_cache[screen].root || !lv_obj_is_valid(g_page_cache[screen].root))
        return false;
    /* A cached picker variant is not a usable normal Files page. */
    if (screen == SCREEN_FILES && g_page_cache[screen].picker) return false;
    return true;
}

static void page_cache_drop_all(void);
static void page_cache_drop_screen(int s);

static void page_cache_trim(int keep_screen)
{
    for (;;) {
        int count = 0, victim = -1;
        uint32_t oldest = UINT32_MAX;
        for (int i = 0; i < PAGE_CACHE_SLOTS; i++) {
            PageCache *p = &g_page_cache[i];
            if (!p->valid || !p->root || !lv_obj_is_valid(p->root)) continue;
            count++;
            if (i == keep_screen) continue;
            if (p->stamp < oldest) { oldest = p->stamp; victim = i; }
        }
        if (count <= PAGE_CACHE_KEEP || victim < 0) break;
        page_cache_drop_screen(victim);
    }
}

static void page_cache_drop_screen(int s)
{
    if (s < 0 || s >= PAGE_CACHE_SLOTS) return;
    PageCache *p = &g_page_cache[s];
    if (p->valid && p->root && lv_obj_is_valid(p->root)) {
        if (s == (int)g_last_built_screen) g_last_built_screen = (Screen)-1;
        if (g_toast_obj && obj_under_root(g_toast_obj, p->root))
            g_toast_obj = NULL;
        if (g_focus_obj && obj_under_root(g_focus_obj, p->root))
            g_focus_obj = NULL;
        if (g_cur_root == p->root) {
            g_focus_obj = NULL;
            g_cur_root = NULL;
        }
        lv_obj_delete(p->root);
    }
    memset(p, 0, sizeof(*p));
}

void ui_invalidate_all(void)
{
    page_cache_drop_all();
}

void ui_discard_current_root(struct App *app)
{
    if (!app) return;
    ui_toast_clear(app);
    g_focus_obj = NULL;
    g_modal_return_focus = NULL;
    if (app->ui.root && lv_obj_is_valid(app->ui.root)) {
        if (g_cur_root == app->ui.root) g_cur_root = NULL;
        g_last_built_screen = (Screen)-1;
        lv_obj_del(app->ui.root);
    }
    app->ui.root = NULL;
}

static void page_cache_drop_all(void)
{
    g_last_built_screen = (Screen)-1;
    g_focus_obj = NULL;
    for (int i = 0; i < PAGE_CACHE_SLOTS; i++) {
        PageCache *p = &g_page_cache[i];
        if (p->valid && p->root && lv_obj_is_valid(p->root))
            lv_obj_delete(p->root);
        memset(p, 0, sizeof(*p));
    }
    g_cur_root = NULL;
    ui_glass_status_reset();
}

/* Called on every exit from ui_build().  A page change must repaint and
 * re-upload the whole surface: the new page's glass cards are translucent at
 * their antialiased edges, so any stale pixels left by the previous page would
 * show through as ghosted/faded cards.  One full redraw per switch is cheap. */
static void ui_finish_build(App *app)
{
    int64_t t0 = lv_tick_get();
    ui_glassify_pending();
    int64_t t1 = lv_tick_get();
    /* Render the new chrome now, before the page is presented.  Deferring the
     * first GPU pass made a fresh page show its baked fallback for a moment,
     * which read as a flash back to the old style. */
    backdrop_live_flush();
    int64_t t2 = lv_tick_get();
    if (getenv("TAIJI_PROFILE_BUILD"))
        fprintf(stderr, "[perf] finish glass=%lldms flush=%lldms\n",
                (long long)(t1 - t0), (long long)(t2 - t1));
    /* Presenter glass has no per-card canvas covering old pixels, so clear
     * the software framebuffer once after each page build.  Doing it per
     * frame would be wasteful; page builds are the only place stale pixels
     * from the previous page/prebuild can survive. */
    if (app && backdrop_presenter_glass_active() && app->backend.framebuffer &&
        app->backend.width > 0 && app->backend.height > 0) {
        size_t bytes = (size_t)app->backend.width *
                       (size_t)app->backend.height * 4u;
        memset(app->backend.framebuffer, 0, bytes);
        if (lv_screen_active()) lv_obj_invalidate(lv_screen_active());
    }
    g_ui_building = false;
    if (!app) return;
    ui_glass_home_side_sync(app);
    if (app->screen != g_last_built_screen) {
        g_last_built_screen = app->screen;
        if (lv_screen_active()) lv_obj_invalidate(lv_screen_active());
        backend_request_full_redraw(&app->backend);
    }
}

void ui_build(App *app)
{
    g_ui_app = app;
    /* The iiSU GPU grid overlay belongs to the home screen only.  Cached
     * home pages keep their tile lists/textures alive, but the presenter
     * overlay must be hidden while another screen (overview, library, etc.)
     * is visible, otherwise it paints the old home grid over that page. */
    if (!((app->screen == SCREEN_GAMES || app->screen == SCREEN_FAVORITES) &&
          ui_layout_iisu_active()))
        present_page_slide_clear();
    /* 记住时区列表的滚动位置：整页重建后仍从原位置继续，
     * 只有焦点真正到达可视区边缘时才滚动。 */
    if (app->oobe && app->ui.oobe_tz_list)
        app->oobe_tz_scroll = lv_obj_get_scroll_y(app->ui.oobe_tz_list);
    if (app->oobe && app->ui.oobe_content)
        app->oobe_content_scroll = lv_obj_get_scroll_y(app->ui.oobe_content);

    /* A toast belongs to the page context where it was raised.  Switching
     * screens dismisses it instead of carrying the old page's message over
     * the content library (and never leaves it behind there). */
    if (app->toast_text[0] &&
        (g_toast_screen != app->screen || !ui_toast_live(app)))
        ui_toast_clear(app);
    bool toast_live = app->toast_text[0] &&
                      app->toast_until > lv_tick_get();
    bool picker_files = app->screen == SCREEN_FILES &&
                        app->files_pick != FILES_PICK_NONE;
    bool reuse = app->ui_reuse && !app->oobe && !picker_files &&
                 app->modal == MODAL_NONE && !toast_live;
    app->ui_reuse = false;
    if (reuse) {
        int s = (int)app->screen;
        if (s < 0 || s >= PAGE_CACHE_SLOTS || !g_page_cache[s].valid ||
            !lv_obj_is_valid(g_page_cache[s].root) ||
            g_page_cache[s].picker != picker_files) {
            reuse = false;
        }
    }
    if (reuse) {
        int s = (int)app->screen;
        if (s >= 0 && s < PAGE_CACHE_SLOTS && g_page_cache[s].valid &&
            g_page_cache[s].picker == picker_files) {
            ui_clear_toast_obj();
            /* Exactly one page root may be visible.  Tracking a single
             * g_cur_root was not enough: a preview/build path could leave a
             * second root visible and its text then bled over the new page. */
            for (int i = 0; i < PAGE_CACHE_SLOTS; i++) {
                if (i == s || !g_page_cache[i].valid) continue;
                lv_obj_t *r = g_page_cache[i].root;
                if (r && lv_obj_is_valid(r))
                    lv_obj_add_flag(r, LV_OBJ_FLAG_HIDDEN);
            }
            page_cache_restore(app, &g_page_cache[s]);
            g_ui_building = false;
            /* Restoring a cached page does not rebuild it, so pixels left by
             * the page/prebuild it replaced can survive in transparent areas.
             * Clear the software buffer and repaint once. */
            if (backdrop_presenter_glass_active() && app->backend.framebuffer &&
                app->backend.width > 0 && app->backend.height > 0) {
                size_t bytes = (size_t)app->backend.width *
                               (size_t)app->backend.height * 4u;
                memset(app->backend.framebuffer, 0, bytes);
            }
            if (lv_screen_active()) lv_obj_invalidate(lv_screen_active());
            backend_request_full_redraw(&app->backend);
            /* The cached page's glass canvases were already rendered when it
             * was built.  Running a synchronous live-glass pass here blocked
             * input for every focus step, which is what made the frame trail
             * the selection. */
            if (toast_live)
                ui_toast(app, app->toast_text);
            g_last_built_screen = app->screen;
            return;
        }
    }

    g_ui_building = true;
    ui_clear_toast_obj();
    int64_t p0 = lv_tick_get();
    if (app->ui.modal) {
        app->modal = MODAL_NONE;
        app->modal_closing = false;
        ui_set_input_active(false);
        ui_close_modal_visual(app);
    }
    ui_modal_focus_drop(app);
    g_modal_return_focus = NULL;
    ui_glass_snapshot_clear();
    /* Every widget is about to be recreated: drop the cached focus target so
     * the presenter never samples a freed object. */
    g_focus_obj = NULL;
    g_bar.set = false;
    lv_obj_t *scr = lv_screen_active();
    if (!reuse) {
        /* A state change rebuilds this page.  Other pages stay cached; global
         * changes (theme, resolution, library) call ui_invalidate_all(). */
        page_cache_drop_screen((int)app->screen);
        /* The previously visible root is still one of the cached pages.  It
         * must be hidden now: a transparent new page (the overview, or the
         * home page after an overview trip) otherwise lets the old page's
         * dim stage and labels bleed through the new glass. */
        for (int i = 0; i < PAGE_CACHE_SLOTS; i++) {
            if (!g_page_cache[i].valid || !g_page_cache[i].root) continue;
            lv_obj_t *r = g_page_cache[i].root;
            if (lv_obj_is_valid(r)) lv_obj_add_flag(r, LV_OBJ_FLAG_HIDDEN);
        }
    } else {
        /* Navigating to a page that was never built: hide every cached root,
         * then build the new one as the only visible page. */
        for (int i = 0; i < PAGE_CACHE_SLOTS; i++) {
            if (!g_page_cache[i].valid) continue;
            lv_obj_t *r = g_page_cache[i].root;
            if (r && lv_obj_is_valid(r))
                lv_obj_add_flag(r, LV_OBJ_FLAG_HIDDEN);
        }
    }
    ui_glass_home_preview_reset();
    g_sx = 1.0f;
    g_sy = 1.0f;
    app->ui = (Ui){0};
    ui_modal_page_reset();
    g_clock_label = NULL;
    g_controller_icon = NULL;
    g_controller_connected = false;
    g_wifi_label = NULL;
    g_bt_label = NULL;
    g_battery_label = NULL;
    g_battery_percent = NULL;
    g_volume_label = NULL;
    g_volume_percent = NULL;
    ui_layout_update(app);
    int64_t p1 = lv_tick_get();

    /* The overview is full-screen: the previous page's cached root must not
     * stay visible under it, or its header/footer text bleeds through the
     * overview background. */
    if ((int)app->screen == SCREEN_OVERVIEW) {
        for (int i = 0; i < PAGE_CACHE_SLOTS; i++) {
            if (!g_page_cache[i].valid) continue;
            lv_obj_t *r = g_page_cache[i].root;
            if (r && lv_obj_is_valid(r))
                lv_obj_add_flag(r, LV_OBJ_FLAG_HIDDEN);
        }
    }

    /* The setup wizard rebuilds on every step.  Each build creates a fresh
     * transparent root, so without dropping the previous one its labels stay
     * visible under the new step.  Its root is not page-cached, so leaving
     * setup must delete it explicitly; otherwise the final wizard screen keeps
     * showing through the transparent home page. */
    if (app->oobe) {
        if (app->files_pick == FILES_PICK_NONE) {
            lv_obj_clean(scr);
            g_oobe_root = NULL;
        }
    } else if (g_oobe_root) {
        if (lv_obj_is_valid(g_oobe_root)) lv_obj_del(g_oobe_root);
        g_oobe_root = NULL;
    }

    lv_obj_t *root = lv_obj_create(scr);
    lv_obj_remove_style_all(root);
    lv_obj_set_pos(root, 0, 0);
    lv_obj_set_size(root, ui_scale_x(app->layout.w), ui_scale_y(app->layout.h));
    lv_obj_remove_flag(root, LV_OBJ_FLAG_SCROLLABLE);
    /* Let horizontal swipes reach the root on non-scrollable pages. */
    lv_obj_remove_flag(root, LV_OBJ_FLAG_GESTURE_BUBBLE);
    lv_obj_add_event_cb(root, ui_root_gesture, LV_EVENT_GESTURE, app);
    app->ui.root = root;
    if (app->oobe) g_oobe_root = root;
    int64_t p2 = lv_tick_get();

    /* A full rebuild recreates every widget: drop cached OOBE clock labels so
     * the periodic tick never touches freed objects. */
    app->ui.oobe_big_clock = NULL;
    app->ui.oobe_big_date = NULL;
    app->ui.oobe_big_zone[0] = '\0';
    app->ui.oobe_date_label = NULL;
    app->ui.oobe_clock_count = 0;
    app->ui.oobe_content = NULL;
    app->ui.oobe_focus_obj = NULL;
    app->ui.oobe_tz_list = NULL;

    if (app->oobe && app->files_pick == FILES_PICK_NONE) {
        ui_build_oobe(app);
        if (app->modal != MODAL_NONE) ui_build_modal(app);
        if (toast_live)
            ui_toast(app, app->toast_text);
        ui_finish_build(app);
        return;
    }

    switch (app->screen) {
        case SCREEN_GAMES: {
            const LayoutPlugin *plugin = layout_find(theme_style()->layout);
            if (ui_layout_iisu_active() && plugin && plugin->build) {
                plugin->build(app, app->ui.root);
                break;
            }
            const char *cid = app->collection_id[0] ? app->collection_id : "all";
            const char *title = "全部游戏";
            if (strcmp(cid, "all") != 0 && strcmp(cid, "favorites") != 0 &&
                strcmp(cid, "recent") != 0) {
                Platform *p = library_find_platform(&app->library, cid);
                if (p && p->name && p->name[0]) title = p->name;
                else if (p && p->id && p->id[0]) title = catalog_zh_name(p->id);
                else if (app->collection_name[0]) title = app->collection_name;
            }
            lv_obj_t *c = ui_page_frame(app, title);
            ui_embed_page(app, c, embed_games_current);
            break;
        }
        case SCREEN_FAVORITES: {
            const LayoutPlugin *plugin = layout_find(theme_style()->layout);
            if (ui_layout_iisu_active() && plugin && plugin->build) {
                plugin->build(app, app->ui.root);
                break;
            }
            lv_obj_t *c = ui_page_frame(app, "收藏");
            ui_embed_page(app, c, embed_games_fav);
            break;
        }
        case SCREEN_RECENT: {
            lv_obj_t *c = ui_page_frame(app, "最近");
            ui_embed_page(app, c, embed_games_recent);
            break;
        }
        case SCREEN_APPS: {
            const LayoutPlugin *plugin = layout_find(theme_style()->layout);
            if ((ui_layout_iisu_active() || ui_layout_switch_active()) &&
                plugin && plugin->build) {
                plugin->build(app, app->ui.root);
                break;
            }
            lv_obj_t *c = ui_page_frame(app, "应用库");
            ui_embed_page(app, c, ui_build_apps);
            break;
        }
        case SCREEN_SETTINGS: {
            const LayoutPlugin *plugin = layout_find(theme_style()->layout);
            if (plugin && plugin->settings_build) {
                plugin->settings_build(app, app->ui.root);
            } else {
                lv_obj_t *c = ui_page_frame(app, "设置");
                ui_embed_page(app, c, ui_build_settings);
            }
            break;
        }
        case SCREEN_STORE: {
            lv_obj_t *c = ui_page_frame(app, "应用商店");
            ui_embed_page(app, c, ui_build_store);
            break;
        }
        case SCREEN_FILES: {
            lv_obj_t *c = ui_page_frame(app, "文件管理");
            ui_embed_page(app, c, ui_build_files);
            break;
        }
        case SCREEN_EDITOR: {
            lv_obj_t *c = ui_page_frame(app, "编辑");
            ui_embed_page(app, c, ui_build_editor);
            break;
        }
        case SCREEN_OVERVIEW: {
            if (ui_overview_frame(app)) ui_build_overview(app);
            break;
        }
        case SCREEN_HOME: {
            const LayoutPlugin *plugin = layout_find(theme_style()->layout);
            if (plugin && plugin->build) plugin->build(app, app->ui.root);
            else ui_build_glass_home(app);
            break;
        }
        case SCREEN_GALLERY: {
            const LayoutPlugin *plugin = layout_find(theme_style()->layout);
            if (ui_layout_iisu_active() && plugin && plugin->build) {
                plugin->build(app, app->ui.root);
                break;
            }
            ui_build_gallery(app);
            break;
        }
        default:
            ui_build_glass_home(app);
            break;
    }

    /* Persistent bottom bar: drawn on the root at the home bar's slot so it
     * stays put whatever page is showing. */
    int64_t p3 = lv_tick_get();
    if (app->screen != SCREEN_HOME && !app->shot_preview_active)
        ui_draw_bottom_bar(app);
    if (app->screen == SCREEN_GALLERY) gallery_raise_overlays();
    int64_t p4 = lv_tick_get();
    if (getenv("TAIJI_PROFILE_BUILD"))
        fprintf(stderr, "[perf] ui clean=%lld layout=%lld root=%lld build=%lld bar=%lldms\n",
                (long long)(p1-p0), (long long)(p1-p0), (long long)(p2-p1),
                (long long)(p3-p2), (long long)(p4-p3));
    if (app->modal != MODAL_NONE) ui_build_modal(app);
    g_cur_root = app->ui.root;
    /* Save before creating the transient toast widget so cached pages never
     * contain a toast child whose lifetime is shorter than the cache. */
    if (app->modal == MODAL_NONE && !app->shot_preview_active)
        page_cache_save(app);
    if (toast_live) {
        ui_toast(app, app->toast_text);
    }
    ui_finish_build(app);
}

void ui_update(App *app)
{
    /* Never let a page update touch widgets that were built for another
     * screen (or were already dropped by ui_invalidate_all): a deferred
     * overview close switches app->screen before the replacement page is
     * rebuilt, and the layout plugin still holds pointers into the old
     * page's widgets. */
    if (!app || app->screen != g_last_built_screen) return;
    switch (app->screen) {
        case SCREEN_GAMES:
            if (ui_layout_iisu_active()) {
                const LayoutPlugin *plugin = layout_find(theme_style()->layout);
                if (plugin && plugin->update) plugin->update(app);
                break;
            }
            ui_update_games(app);
            break;
        case SCREEN_FAVORITES:
            if (ui_layout_iisu_active()) {
                const LayoutPlugin *plugin = layout_find(theme_style()->layout);
                if (plugin && plugin->update) plugin->update(app);
                break;
            }
            ui_update_games(app);
            break;
        case SCREEN_RECENT:
            ui_update_games(app);
            break;
        case SCREEN_APPS:
            if (ui_layout_iisu_active() || ui_layout_switch_active()) {
                const LayoutPlugin *plugin = layout_find(theme_style()->layout);
                if (plugin && plugin->update) plugin->update(app);
                break;
            }
            ui_update_apps(app);
            break;
        case SCREEN_SETTINGS:
            ui_update_settings(app);
            break;
        case SCREEN_FILES:
            ui_update_files(app);
            break;
        case SCREEN_OVERVIEW:
            break;
        case SCREEN_GALLERY:
            gallery_tick(app);
            if (ui_layout_iisu_active()) {
                const LayoutPlugin *plugin = layout_find(theme_style()->layout);
                if (plugin && plugin->update) plugin->update(app);
            }
            break;
        default:
            break;
    }
}

void ui_apply_theme_to_screen(App *app)
{
    app_rebuild(app);
}

/* ── Toast ────────────────────────────────────────────────────────────────── */

void ui_toast(App *app, const char *text)
{
    char tmp[512];
    if (text && *text) snprintf(tmp, sizeof(tmp), "%s", tr(text));
    else snprintf(tmp, sizeof(tmp), "%s", app->toast_text);
    if (!tmp[0]) {
        fprintf(stderr, "[toast] empty text, skipped\n");
        return;
    }
    if (lock_screen_is_active(app) || lock_screen_ui_visible(app)) {
        /* The lock screen owns lv_layer_top(); never float a toast above it
         * or keep it alive while ui_tick() is short-circuited by the lock. */
        ui_toast_clear(app);
        return;
    }
    bool same = app->toast_until > lv_tick_get() && strcmp(tmp, app->toast_text) == 0;
    snprintf(app->toast_text, sizeof(app->toast_text), "%s", tmp);
    if (!same) app->toast_until = lv_tick_get() + 3200;
    g_toast_screen = app->screen;
    if (g_toast_obj) {
        if (lv_obj_is_valid(g_toast_obj))
            lv_obj_del(g_toast_obj);
        g_toast_obj = NULL;
    }
    UiLayout *L = &app->layout;
    int tw = ui_min(L->w - L->pad * 2, 500);
    int th = ui_clamp(L->h * 6 / 100, 34, 44);
    /* Parent to the always-on-top layer, not the page root: the iiSU game
     * library's GPU grid overlay covers the content panel, and a toast in the
     * page root was either clipped by that overlay or baked into its cached
     * panel snapshot (leaving the text behind after the toast expired). */
    lv_obj_t *layer = lv_layer_top();
    if (!layer) layer = app->ui.root;
    lv_obj_t *t = ui_obj(layer, (L->w - tw) / 2, L->footer_y - th - 14,
                         tw, th, th / 2, PAL.surface);
    lv_obj_set_style_bg_opa(t, 235, 0);
    lv_obj_set_style_border_width(t, 1, 0);
    lv_obj_set_style_border_color(t, lv_color_hex(PAL.border_focus), 0);
    lv_obj_set_style_border_opa(t, 100, 0);
    lv_obj_set_style_shadow_width(t, 20, 0);
    lv_obj_set_style_shadow_color(t, lv_color_hex(0xFF000000), 0);
    lv_obj_set_style_shadow_opa(t, 90, 0);
    ui_label_center(t, tmp, FONT_SM, PAL.text, 14, (th - 18) / 2, tw - 28, th - 8);
    fprintf(stderr, "[toast] len=%u shown obj=yes\n", (unsigned)strlen(tmp));
    g_toast_obj = t;
    lv_obj_move_foreground(t);
}

static void fade_exec(void *var, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

typedef struct {
    App *app;
    lv_obj_t *overlay;
    lv_obj_t *panel;
    int modal;
} FadeCtx;

#define MODAL_HIDDEN_MAX 256
/* Track hidden page children by index, never by raw pointer: a background
 * page rebuild can free them while the two-pass dialog renderer still holds
 * the old array, and lv_obj_is_valid() on freed memory segfaults. */
static lv_obj_t *g_modal_hidden_root;
static int g_modal_hidden_idx[MODAL_HIDDEN_MAX];
static int g_modal_hidden_n;

/* While a dialog is open the app page is hidden so the presenter can draw the
 * dialog glass against the wallpaper in real time.  Otherwise the page text
 * sits on top of the glass and causes the old ghosting. */
static void ui_modal_page_hide(App *app)
{
    if (!app || !app->ui.root) return;
    if (g_modal_hidden_n > 0 && g_modal_hidden_root != app->ui.root) {
        /* Page rebuilt: the old indices are meaningless. */
        g_modal_hidden_n = 0;
    }
    g_modal_hidden_root = app->ui.root;
    uint32_t n = lv_obj_get_child_count(app->ui.root);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *c = lv_obj_get_child(app->ui.root, (int32_t)i);
        if (!c || c == app->ui.modal) continue;
        if (lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN)) continue;
        lv_obj_add_flag(c, LV_OBJ_FLAG_HIDDEN);
        if (g_modal_hidden_n < MODAL_HIDDEN_MAX)
            g_modal_hidden_idx[g_modal_hidden_n++] = (int)i;
    }
}

static void ui_modal_page_visible(bool visible)
{
    lv_obj_t *root = g_ui_app ? g_ui_app->ui.root : NULL;
    if (!root || root != g_modal_hidden_root) {
        /* The page was rebuilt while the dialog was up; the old indices no
         * longer describe it.  Forget them instead of touching freed
         * objects. */
        g_modal_hidden_n = 0;
        g_modal_hidden_root = NULL;
        return;
    }
    uint32_t n = lv_obj_get_child_count(root);
    lv_obj_t *modal = g_ui_app ? g_ui_app->ui.modal : NULL;
    for (int i = 0; i < g_modal_hidden_n; i++) {
        int idx = g_modal_hidden_idx[i];
        if (idx < 0 || (uint32_t)idx >= n) continue;
        lv_obj_t *c = lv_obj_get_child(root, idx);
        if (!c || c == modal) continue;
        if (visible) lv_obj_remove_flag(c, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(c, LV_OBJ_FLAG_HIDDEN);
    }
    /* Keep the hidden-index list while the modal is open: the two-pass
     * dialog renderer toggles the page visible for the capture pass and
     * hidden again for the modal pass.  Clearing it on the visible pass made
     * the next hide a no-op, leaving the sharp page drawn over the modal. */
}

static void ui_modal_page_show(void)
{
    ui_modal_page_visible(true);
    g_modal_hidden_n = 0;
}

static void ui_modal_children_visible(App *app, bool visible)
{
    if (!app || !app->ui.modal) return;
    uint32_t n = lv_obj_get_child_count(app->ui.modal);
    for (uint32_t i = 0; i < n; i++) {
        lv_obj_t *c = lv_obj_get_child(app->ui.modal, (int32_t)i);
        if (!c) continue;
        if (visible) lv_obj_remove_flag(c, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(c, LV_OBJ_FLAG_HIDDEN);
    }
}

/* Two-pass dialog rendering: odd frames draw the live page (with its glass)
 * into the page texture without presenting; even frames draw the dialog over
 * that texture and present.  This keeps dynamic page content live behind the
 * glass instead of freezing a frame. */
void ui_modal_render_tick(App *app)
{
    static int toggle;
    if (!app || !app->ui.modal || app->modal == MODAL_NONE) {
        toggle = 0;
        present_set_page_pass(false);
        return;
    }
    /* A baked dialog (the app editor) already carries the frozen page in each
     * glass surface.  Alternating a live-page pass underneath it made every
     * selection step flash the whole screen, so those dialogs draw only the
     * dialog pass. */
    if (modal_is_layer_drawn(app, app->modal)) {
        /* Layer dialogs (menu/choice/confirm/…) are painted by taiji-dialog
         * over the live page.  The in-app two-pass toggle below alternately
         * un-hid the hidden state-model panel (its children then leaked out
         * below the sheet as a protruding border) and flashed the page every
         * frame.  Let the layer render on its own. */
        toggle = 0;
        present_set_page_pass(false);
        return;
    }
    bool single_pass = app->modal == MODAL_APP;
    if (!single_pass && !app->modal_closing && (toggle++ & 1) == 0) {
        ui_modal_page_visible(true);
        ui_modal_children_visible(app, false);
        present_set_page_pass(true);
        if (lv_screen_active()) lv_obj_invalidate(lv_screen_active());
        backend_request_full_redraw(&app->backend);
        lv_refr_now(NULL);
        backend_present(&app->backend);
    }
    ui_modal_page_visible(false);
    ui_modal_children_visible(app, true);
    present_set_page_pass(false);
    if (lv_screen_active()) lv_obj_invalidate(lv_screen_active());
    backend_request_full_redraw(&app->backend);
}

static void ui_modal_page_reset(void)
{
    g_modal_hidden_n = 0;
    g_modal_hidden_root = NULL;
}

static void fade_out_done(lv_anim_t *a)
{
    FadeCtx *ctx = lv_anim_get_user_data(a);
    if (!ctx) return;
    App *app = ctx->app;
    if (app->ui.modal == ctx->overlay) {
        lv_obj_del(ctx->overlay);
        app->ui.modal = NULL;
    }
    if (app->ui.modal_anim_target == ctx->panel)
        app->ui.modal_anim_target = NULL;
    /* The focused widget usually lives inside the deleted overlay.  LVGL's
     * lv_obj_is_valid() dereferences the pointer, so a stale focus object
     * crashes the next ui_tick(). */
    g_focus_obj = NULL;
    app->ui.modal_panel = NULL;
    app->ui.modal_input = NULL;
    app->ui.modal_list_count = 0;
    app->ui.keyboard = NULL;
    if (app->ui.control_volume_value) {
        app->ui.control_volume_value = NULL;
        app->ui.control_volume_icon = NULL;
        app->ui.control_volume_bar = NULL;
        app->ui.control_volume_slider = NULL;
    }
    app->ui.control_brightness_value = NULL;
    app->ui.control_brightness_icon = NULL;
    app->ui.control_brightness_bar = NULL;
    app->ui.control_brightness_slider = NULL;
    app->ui.app_edit_list = NULL;
    memset(app->ui.app_edit_rows, 0, sizeof(app->ui.app_edit_rows));
    memset(app->ui.app_edit_values, 0, sizeof(app->ui.app_edit_values));
    app->ui.app_edit_row_count = 0;
    for (int i = 0; i < 5; i++) {
        app->ui.oobe_date_boxes[i] = NULL;
        app->ui.oobe_date_values[i] = NULL;
    }
    app->control_closing = false;
    app->modal_closing = false;
    if (app->modal == ctx->modal) app->modal = MODAL_NONE;
    /* The editor and power menu are drawn by the taiji-dialog layer; drop
     * the layer together with the model. */
    if (modal_is_layer_drawn(app, ctx->modal) && ctx->modal != MODAL_CONTROL)
        dialog_overlay_send("hide");
    ui_modal_page_show();
    ui_glass_snapshot_clear();
    present_set_page_live(true);
    restore_page_focus(app);
    free(ctx);
}

void ui_fade_in_modal(App *app)
{
    if (!app->ui.modal) return;
    if (app->config.reduce_motion) return;
    /* Only the card fades.  The full-screen dim layer appears immediately so
     * the whole desktop does not blink on every status-bar click. */
    lv_obj_t *target = app->ui.modal_panel ? app->ui.modal_panel : app->ui.modal;
    /* Mode 0 is never set on a modal sheet (only the background body's
     * bg_opa uses it), so a local style override is safe here. */
    if (modal_is_layer_drawn(app, app->modal)) return;
    app->ui.modal_anim_target = target;
    lv_obj_set_style_opa(target, 0, 0);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, target);
    lv_anim_set_exec_cb(&a, fade_exec);
    lv_anim_set_values(&a, 0, 255);
    lv_anim_set_duration(&a, theme_anim_ms(180));
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

static void restore_page_focus(App *app)
{
    /* The lock screen overlay is still on lv_layer_top and holds labels using
     * the current font objects.  Rebuilding the page here (e.g. after closing
     * the power menu over the lock screen) can recreate FONT_* and leave the
     * lock UI pointing at freed fonts.  Keep the underlying page untouched
     * while locked; the lock overlay owns the visible surface anyway. */
    if (app && lock_screen_is_active(app)) {
        g_modal_return_focus = NULL;
        return;
    }
    if (app && app->home_refresh_pending) {
        app->home_refresh_pending = false;
        g_modal_return_focus = NULL;
        app_rebuild(app);
        return;
    }
    if (g_modal_return_focus && lv_obj_is_valid(g_modal_return_focus) &&
        !focus_obj_hidden(g_modal_return_focus)) {
        ui_focus_rainbow_animate(g_modal_return_focus);
        g_modal_return_focus = NULL;
        return;
    }
    g_modal_return_focus = NULL;
    if (app) app_rebuild(app);
}

void ui_fade_out_modal(App *app)
{
    /* Layer dialogs have no in-app fade: hide the compositor layer right
     * away.  Waiting for the fade callback loses the "hide" datagram when the
     * caller rebuilds the page (which is what left the delete-confirm sheet
     * on screen after the app was deleted). */
    if (app->ui.modal && modal_is_layer_drawn(app, app->modal)) {
        taiji_debug_log("fade_out layer modal=%d hide_ok=%d", (int)app->modal,
                        dialog_overlay_send("hide") ? 1 : 0);
        app->modal = MODAL_NONE;
        app->modal_closing = false;
        app->control_closing = false;
        ui_close_modal_visual(app);
        ui_modal_page_show();
        ui_glass_snapshot_clear();
        present_set_page_live(true);
        restore_page_focus(app);
        return;
    }
    if (!app->ui.modal) {
        /* The overlay-backed control centre has no in-app modal widget, so
         * the fade path below never runs.  Still give the page its focus
         * frame back (or rebuild it when the saved target is gone). */
        app->modal = MODAL_NONE;
        app->modal_closing = false;
        app->control_closing = false;
        ui_modal_page_show();
        ui_glass_snapshot_clear();
        present_set_page_live(true);
        restore_page_focus(app);
        return;
    }
    if (app->config.reduce_motion) {
        app->modal = MODAL_NONE;
        app->modal_closing = false;
        app->control_closing = false;
        ui_close_modal_visual(app);
        ui_modal_page_show();
        ui_glass_snapshot_clear();
        present_set_page_live(true);
        restore_page_focus(app);
        return;
    }
    FadeCtx *ctx = xmalloc(sizeof(*ctx));
    ctx->app = app;
    ctx->overlay = app->ui.modal;
    ctx->panel = app->ui.modal_panel ? app->ui.modal_panel : app->ui.modal;
    ctx->modal = app->modal;
    app->ui.modal_anim_target = ctx->panel;
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, ctx->panel);
    lv_anim_set_exec_cb(&a, fade_exec);
    lv_anim_set_values(&a, 255, 0);
    lv_anim_set_duration(&a, theme_anim_ms(160));
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in);
    lv_anim_set_user_data(&a, ctx);
    lv_anim_set_completed_cb(&a, fade_out_done);
    lv_anim_start(&a);
}

static const char *battery_symbol(int pct)
{
    if (pct >= 90) return LV_SYMBOL_BATTERY_FULL;
    if (pct >= 70) return LV_SYMBOL_BATTERY_3;
    if (pct >= 45) return LV_SYMBOL_BATTERY_2;
    if (pct >= 20) return LV_SYMBOL_BATTERY_1;
    return LV_SYMBOL_BATTERY_EMPTY;
}

void ui_update_status_focus(App *app)
{
    int n = app->ui.status_item_count;
    for (int i = 0; i < n; i++) {
        lv_obj_t *item = app->ui.status_items[i];
        if (!item) continue;
        bool focused = app->status_on_bar && i == app->status_focus;
        /* Use the same focus ring as the rest of the UI.  The ring is drawn
         * with an outline instead of a border: a border is part of the
         * object's content box, so the 4px stroke pushed the icon and the
         * percentage 4px right/down and made the ring look off-centre.
         * outline_pad = -4 keeps the stroke exactly where the old border was,
         * inside the item bounds, without moving the children.  Geometry is
         * constant and only opacity animates, so moving between items does
         * not trigger a repaint flash. */
        lv_obj_set_style_bg_opa(item, 0, 0);
        lv_obj_set_style_border_width(item, 0, 0);
        lv_obj_set_style_outline_width(item, 0, 0);
        lv_obj_set_style_shadow_width(item, 0, 0);
        if (focused) ui_focus_rainbow_animate(item);
    }
}

static bool nav_is_selected(App *app, int index)
{
    if (index < 0 || index >= app->ui.nav_count) return false;
    lv_obj_t *item = app->ui.nav_items[index];
    if (!item) return false;
    intptr_t v = (intptr_t)lv_obj_get_user_data(item);
    if (v <= 0) return false;
    Screen target = (Screen)(v - 1);
    if (target == SCREEN_HOME)
        return app->screen == SCREEN_HOME || app->screen == SCREEN_GAMES ||
               app->screen == SCREEN_RECENT;
    if (target == SCREEN_FILES && app->screen == SCREEN_EDITOR) return true;
    return app->screen == target;
}

void ui_update_nav_focus(App *app)
{
    for (int i = 0; i < app->ui.nav_count; i++) {
        lv_obj_t *item = app->ui.nav_items[i];
        if (!item) continue;
        bool locked = app->files_pick != FILES_PICK_NONE &&
                      app->ui.nav_screens[i] != SCREEN_FILES;
        if (locked) {
            lv_obj_clear_flag(item, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_t *l = lv_obj_get_child(item, 0);
            if (l) {
                lv_obj_set_style_text_color(l, lv_color_hex(PAL.text3), 0);
                lv_obj_set_style_text_opa(l, 120, 0);
            }
            continue;
        }
        bool focused = app->nav_on_bar && i == app->nav_focus;
        /* The bar itself is the only surface: items stay flat, focus adds a
         * thin inset ring instead of turning the item into its own button. */
        lv_obj_set_style_bg_opa(item, 0, 0);
        lv_obj_set_style_border_width(item, 0, 0);
        lv_obj_set_style_shadow_width(item, 0, 0);
        lv_obj_set_style_outline_width(item, 0, 0);
        if (focused) ui_focus_rainbow_animate(item);
    }
    int target = -1;
    if (app->nav_on_bar) target = app->nav_focus;
    if (target < 0) {
        for (int i = 0; i < app->ui.nav_count; i++) {
            if (nav_is_selected(app, i)) { target = i; break; }
        }
    }
    if (target >= 0 && target < app->ui.nav_count && app->ui.nav_items[target])
        lv_obj_scroll_to_view(app->ui.nav_items[target], LV_ANIM_ON);
}

void ui_update_app_badge(App *app)
{
    if (!app || !app->ui.nav_app_badge) return;
    if (app->app_badge) {
        lv_obj_clear_flag(app->ui.nav_app_badge, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(app->ui.nav_app_badge);
    } else {
        lv_obj_add_flag(app->ui.nav_app_badge, LV_OBJ_FLAG_HIDDEN);
    }
}

void ui_update_store_badge(App *app)
{
    if (!app || !app->ui.nav_store_badge) return;
    if (app->store_update_count > 0) {
        lv_obj_clear_flag(app->ui.nav_store_badge, LV_OBJ_FLAG_HIDDEN);
        lv_obj_move_foreground(app->ui.nav_store_badge);
    } else {
        lv_obj_add_flag(app->ui.nav_store_badge, LV_OBJ_FLAG_HIDDEN);
    }
}

void ui_update_status(App *app)
{
    if (!app) return;
    if (g_clock_label) {
        time_t t = time(NULL);
        struct tm tmv;
        char clock[16];
        if (localtime_r(&t, &tmv) && strftime(clock, sizeof(clock), "%H:%M", &tmv))
            clock_label_set(g_clock_label, clock);
    }
    if (g_wifi_label) {
        uint32_t c = app->sys.wifi == 1 ? PAL.success : PAL.icon_dim;
        lv_obj_set_style_text_color(g_wifi_label, lv_color_hex(c), 0);
        lv_obj_set_style_text_opa(g_wifi_label, app->sys.wifi < 0 ? 140 : 255, 0);
    }
    if (g_bt_label) {
        bool bt_connected = false;
        for (int i = 0; i < app->bt.count; i++) {
            if (app->bt.items[i].connected) { bt_connected = true; break; }
        }
        uint32_t c = bt_connected ? PAL.success : PAL.icon_dim;
        lv_obj_set_style_text_color(g_bt_label, lv_color_hex(c), 0);
        lv_obj_set_style_text_opa(g_bt_label, app->bt.available ? 255 : 120, 0);
    }
    if (g_volume_label) {
        int vol = app->sysvol.percent;
        bool muted = !app->sysvol.available || app->sysvol.muted || vol <= 0;
        const char *sym = muted ? LV_SYMBOL_MUTE :
                          (vol < 50 ? LV_SYMBOL_VOLUME_MID : LV_SYMBOL_VOLUME_MAX);
        uint32_t c = muted ? PAL.icon_dim : PAL.text2;
        lv_label_set_text(g_volume_label, sym);
        lv_obj_set_style_text_color(g_volume_label, lv_color_hex(c), 0);
        if (g_volume_percent) {
            char buf[16];
            if (!app->sysvol.available) snprintf(buf, sizeof(buf), "--");
            else if (app->layout.w < 400) snprintf(buf, sizeof(buf), "%d", vol);
            else snprintf(buf, sizeof(buf), "%d%%", vol);
            lv_label_set_text(g_volume_percent, buf);
            lv_obj_set_style_text_color(g_volume_percent,
                                        lv_color_hex(PAL.text), 0);
        }
    }
    if (g_battery_label && g_battery_percent) {
        if (app->sys.battery < 0) {
            lv_label_set_text(g_battery_label, LV_SYMBOL_POWER);
            lv_obj_set_style_text_color(g_battery_label,
                                        lv_color_hex(PAL.icon_dim), 0);
            lv_label_set_text(g_battery_percent, "AC");
            lv_obj_set_style_text_color(g_battery_percent,
                                        lv_color_hex(PAL.text), 0);
        } else {
            uint32_t c = app->sys.battery <= 15 ? PAL.danger :
                         (app->sys.charging ? PAL.success : PAL.text2);
            lv_label_set_text(g_battery_label, battery_symbol(app->sys.battery));
            lv_obj_set_style_text_color(g_battery_label, lv_color_hex(c), 0);
            char buf[16];
            if (app->layout.w < 400) snprintf(buf, sizeof(buf), "%d", app->sys.battery);
            else snprintf(buf, sizeof(buf), "%d%%", app->sys.battery);
            lv_label_set_text(g_battery_percent, buf);
            lv_obj_set_style_text_color(g_battery_percent, lv_color_hex(c), 0);
        }
    }
    ui_glass_status_tick(app);
}

static bool focus_obj_visible_in_clip(lv_obj_t *o)
{
    return ui_obj_fully_visible_in_clip(o);
}

/* True when the whole widget rect is on screen and inside every ancestor
 * that clips (until one has OVERFLOW_VISIBLE).  Shared with the scroll
 * helpers of absolute-unit dialogs. */
bool ui_obj_fully_visible_in_clip(lv_obj_t *o)
{
    if (!o || !lv_obj_is_valid(o) || lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN))
        return false;
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    lv_obj_t *scr = lv_screen_active();
    if (scr) {
        lv_area_t sa;
        lv_obj_get_coords(scr, &sa);
        if (a.x1 < sa.x1 || a.y1 < sa.y1 || a.x2 > sa.x2 || a.y2 > sa.y2)
            return false;
    }
    lv_obj_t *p = lv_obj_get_parent(o);
    while (p) {
        if (!lv_obj_has_flag(p, LV_OBJ_FLAG_OVERFLOW_VISIBLE)) {
            lv_area_t pa;
            lv_obj_get_coords(p, &pa);
            if (a.x1 < pa.x1 || a.y1 < pa.y1 || a.x2 > pa.x2 || a.y2 > pa.y2)
                return false;
        }
        p = lv_obj_get_parent(p);
    }
    return true;
}

void ui_tick(App *app)
{
    if (app && app->toast_text[0] &&
        (g_toast_screen != app->screen || !ui_toast_live(app))) {
        ui_toast_clear(app);
    }
    if (app && lock_screen_ui_visible(app)) {
        lock_screen_tick(app);
        /* The unlock animation may have completed in this tick; only skip the
         * normal page tick if the lock overlay is still actually visible. */
        if (lock_screen_ui_visible(app)) {
            backend_set_focus_rect(&app->backend, 0, 0, 0, 0, 0, false);
            return;
        }
    }
    if (app && lock_screen_is_active(app))
        lock_screen_tick(app);
    /* Expire/dismiss the toast before the layout plugin's update pass runs:
     * the iiSU grid tick takes a panel snapshot, and a toast widget that is
     * about to be deleted must already be gone (and invalidated) so its pixels
     * are never baked into the cached grid background. */
    if (app) {
        uint32_t now = lv_tick_get();
        if (app->toast_text[0] &&
            (g_toast_screen != app->screen || !ui_toast_live(app))) {
            ui_toast_clear(app);
        } else if (app->toast_until && now > app->toast_until) {
            ui_toast_clear(app);
        }
    }
    backdrop_push_glass();
    {
        static uint32_t last_status;
        if (lv_tick_get() - last_status > 1000) {
            last_status = lv_tick_get();
            ui_glass_status_tick(app);
        }
    }
    if (app->pending_input_action) {
        int action = app->pending_input_action;
        app->pending_input_action = 0;
        app_input(app, (InputAction)action, NULL);
    }
    if (app && app->screen == g_last_built_screen &&
        (app->screen == SCREEN_HOME ||
         ((app->screen == SCREEN_GAMES || app->screen == SCREEN_APPS ||
           app->screen == SCREEN_FAVORITES ||
           app->screen == SCREEN_GALLERY) &&
          ui_layout_iisu_active()) ||
         (app->screen == SCREEN_APPS && ui_layout_switch_active()))) {
        const LayoutPlugin *plugin = layout_find(theme_style()->layout);
        if (plugin && plugin->update) plugin->update(app);
    }
    if (g_ui_app && app == g_ui_app) {
        /* A modal owns focus: never let the page behind it steal the ring.
         * Opening the control centre while the sidebar had focus used to
         * repaint the ring on the sidebar behind the panel. */
        bool modal_owns_focus = app->modal != MODAL_NONE || app->ui.modal != NULL;
        /* While previewing pages from the main menu the frame stays on the
         * menu entry, not on the page content. */
        if (!modal_owns_focus && app->status_on_bar && app->ui.status_item_count > 0) {
            int f = app->status_focus;
            if (f < 0) f = 0;
            if (f >= app->ui.status_item_count) f = app->ui.status_item_count - 1;
            lv_obj_t *item = app->ui.status_items[f];
            if (item && lv_obj_is_valid(item)) g_focus_obj = item;
        }
        if (!modal_owns_focus && app->menu_bar_focus) {
            lv_obj_t *side = ui_glass_side_focus_obj();
            if (side) g_focus_obj = side;
            if (getenv("TGD_RING_DEBUG")) {
                static int n2;
                if ((n2++ % 60) == 0)
                    fprintf(stderr, "[tick] menu=1 side=%p\n", (void *)side);
            }
        }
        if (app->modal != MODAL_NONE && g_focus_obj &&
            lv_obj_is_valid(g_focus_obj) && !focus_obj_hidden(g_focus_obj))
            g_dialog_ring_obj = g_focus_obj;
        if (app->modal != MODAL_NONE && g_dialog_ring_obj &&
            lv_obj_is_valid(g_dialog_ring_obj) &&
            !focus_obj_hidden(g_dialog_ring_obj))
            g_focus_obj = g_dialog_ring_obj;
        /* The app editor draws its focus ring on the page canvas itself:
         * every other page child is hidden, the dialog sits on top and its
         * rows are valid ring targets.  Let the presenter ring follow the
         * selected row instead of hiding it with every other modal. */
        bool app_editor_ring = app->modal == MODAL_APP;
        if (app_editor_ring) {
            lv_obj_t *row = NULL;
            if (app->ui.modal_panel) {
                int r2 = app->app_edit_row;
                int rn = app->ui.app_edit_row_count > 0
                             ? app->ui.app_edit_row_count : 12;
                if (r2 < 0) r2 = 0;
                if (r2 >= rn) r2 = rn - 1;
                if (r2 >= 0 && r2 < 14)
                    row = app->ui.app_edit_rows[r2];
            }
            if (row && lv_obj_is_valid(row) && !focus_obj_hidden(row))
                g_focus_obj = row;
        }
        /* A modal/popup owns the screen; the rainbow focus frame is painted
         * by the backend presenter above the app surface, so it would cut
         * across the dialog.  Hide it while any other modal is open; the
         * app editor explicitly uses it (the avatar picker composites its
         * own ring into the dialog pixels). */
        if (g_focus_obj && lv_obj_is_valid(g_focus_obj) &&
            !focus_obj_hidden(g_focus_obj) &&
            focus_obj_visible_in_clip(g_focus_obj) &&
            (!modal_owns_focus || app_editor_ring)) {
            lv_area_t a;
            lv_obj_get_coords(g_focus_obj, &a);
            if (a.x2 > a.x1 + 4 && a.y2 > a.y1 + 4)
                {
                    int rad2 = lv_obj_get_style_radius(g_focus_obj, 0);
                    backend_set_focus_rect(&app->backend, a.x1, a.y1,
                                           a.x2 - a.x1 + 1, a.y2 - a.y1 + 1, rad2, true);
                }
            else
                backend_set_focus_rect(&app->backend, 0, 0, 0, 0, 0, false);
        } else {
            backend_set_focus_rect(&app->backend, 0, 0, 0, 0, 0, false);
        }
    }
    if (app->pending_overview_focus >= 0) {
        int focus = app->pending_overview_focus;
        app->pending_overview_focus = -1;
        if (app->screen == SCREEN_OVERVIEW) {
            app->overview_focus = focus;
            ui_build_overview_focus(app);
        }
    }
    if (app->pending_overview_activate >= 0) {
        int index = app->pending_overview_activate;
        app->pending_overview_activate = -1;
        if (app->screen == SCREEN_OVERVIEW)
            app_activate_task(app, index);
    }
    if (app->pending_overview_close) {
        app->pending_overview_close = false;
        if (app->screen == SCREEN_OVERVIEW)
            app_close_overview(app);
    }
    if (app->overview_close_pending >= 0) {
        int idx = app->overview_close_pending;
        app->overview_close_pending = -1;
        if (app->screen == SCREEN_OVERVIEW) app_close_task(app, idx);
    }
    uint32_t now = lv_tick_get();
    if (g_clock_label) {
        if (now - g_last_clock > 15000) {
            g_last_clock = now;
            time_t t = time(NULL);
            struct tm tmv;
            char clock[16];
            if (localtime_r(&t, &tmv) &&
                strftime(clock, sizeof(clock), "%H:%M", &tmv))
                clock_label_set(g_clock_label, clock);
        }
    }
    if (g_controller_icon) {
        const char *pad = backend_controller_name(&app->backend);
        bool connected = pad && *pad;
        if (connected != g_controller_connected)
            status_pad_icon_apply(g_controller_icon, connected);
    }
}

static bool g_external_osk_mode;

void ui_set_external_osk_mode(bool enabled)
{
    g_external_osk_mode = enabled;
}

void ui_set_input_active(bool active)
{
    /* When the standalone keyboard is installed, Taiji's own fields are
     * driven over the private socket.  Do not create an SDL text-input
     * context, otherwise Sway also activates the Wayland input method and
     * the same characters reach the field twice. */
    if (g_external_osk_mode) {
        backend_text_input(false);
        return;
    }
    backend_text_input(active);
}

/* ── Modal shell ──────────────────────────────────────────────────────────── */



static void modal_panel_stop(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
}

void ui_modal_click_stop(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
}

/* The sheet is the overlay's direct child; a tap on the sheet body must not
 * reach the overlay's dismiss handler. */
void ui_modal_sheet_click_stop(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
}

static void modal_overlay_clicked(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (!app) return;
    switch (app->modal) {
        case MODAL_TEXT:
        case MODAL_SEARCH:
        case MODAL_SCAN:
        case MODAL_MAPPING:
        case MODAL_OOBE_DATE:
            return;
        default:
            break;
    }
    audio_play(SND_BACK);
    app_close_modal(app);
}

void ui_close_modal_visual(App *app)
{
    /* Make sure every dismissal path (including rebuilds) retracts the
     * external keyboard; leaving it on top of the next screen was a bug. */
    external_osk_hide(app);
    if (app->ui.modal_anim_target) {
        lv_anim_del(app->ui.modal_anim_target, NULL);
        app->ui.modal_anim_target = NULL;
    }
    app->modal_closing = false;
    app->control_closing = false;
    bool control = app->modal == MODAL_CONTROL;
    if (app->ui.modal) {
        lv_obj_del(app->ui.modal);
        app->ui.modal = NULL;
    }
    if (!control) g_focus_obj = NULL;
    app->ui.modal_panel = NULL;
    app->ui.modal_scroll = NULL;
    app->ui.keyboard = NULL;
    app->ime_visible = false;
    app->ui.modal_list_count = 0;
    app->ui.modal_input = NULL;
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
    app->ui.app_edit_list = NULL;
    memset(app->ui.app_edit_rows, 0, sizeof(app->ui.app_edit_rows));
    memset(app->ui.app_edit_values, 0, sizeof(app->ui.app_edit_values));
    app->ui.app_edit_row_count = 0;
    app->ui.control_brightness_bar_full = 0;
    app->ui.control_brightness_track_x = 0;
    app->ui.control_brightness_track_w = 0;
    app->ui.control_brightness_knob_size = 0;
}

static void modal_fonts_begin(float scale);
static void modal_fonts_end(void);

static void ui_build_modal_body(App *app)
{
    switch (app->modal) {
        case MODAL_SEARCH: ui_build_modal_search(app); break;
        case MODAL_DETAIL: ui_build_modal_detail(app); break;
        case MODAL_TEXT: ui_build_modal_text(app); break;
        case MODAL_CONFIRM: ui_build_modal_confirm(app); break;
        case MODAL_CHOICE: ui_build_modal_choice(app); break;
        case MODAL_MENU: ui_build_modal_menu(app); break;
        case MODAL_ROOTS: ui_build_modal_roots(app); break;
        case MODAL_MAPPING: ui_build_modal_mapping(app); break;
        case MODAL_HELP: ui_build_modal_help(app); break;
        case MODAL_EDITOR_HELP: ui_build_modal_editor_help(app); break;
        case MODAL_SCAN: ui_build_modal_scan(app); break;
        case MODAL_APP: ui_build_modal_app(app); break;
        case MODAL_CONTROL: ui_build_modal_control(app); break;
        case MODAL_POWER: ui_build_modal_power(app); break;
        case MODAL_GAMEPAD: ui_build_modal_gamepad(app); break;
        case MODAL_SMB_SHARE: ui_build_modal_smb_share(app); break;
        case MODAL_OOBE_DATE: ui_build_modal_oobe_date(app); break;
        default: break;
    }
}

static bool modal_has_text(lv_obj_t *o)
{
    if (!o) return false;
    if (lv_obj_check_type(o, &lv_label_class)) {
        const char *t = lv_label_get_text(o);
        if (t && *t) return true;
    }
    uint32_t n = lv_obj_get_child_count(o);
    for (uint32_t i = 0; i < n; i++)
        if (modal_has_text(lv_obj_get_child(o, (int32_t)i))) return true;
    return false;
}

void ui_build_modal(App *app)
{
    /* The control centre is drawn by a separate layer-shell client.  Every
     * in-app modal (power menu, text input, confirm, choice, …) owns the
     * screen, so retract that layer before building anything else.  Coming
     * back to MODAL_CONTROL re-shows it in the update at the bottom. */
    if (app->modal != MODAL_CONTROL && g_control_overlay_active)
        app_control_overlay_hide();
    /* Mark the whole modal construction, including the outer panel created
     * below, so its glass keeps a real canvas.  Presenter glass samples the
     * wallpaper, not the page behind, so a presenter-drawn modal panel would
     * let the page content show through/over it. */
    backdrop_set_modal_build(true);
    /* A modal owns the screen: remember which page widget had the ring so it
     * can be restored when the dialog is dismissed. */
    /* The page may already be hidden at this point (the modal owns the
     * screen), so do not reject the saved widget as "hidden" here; the close
     * path checks visibility again after the page is shown. */
    if (app->ui.modal == NULL) g_modal_return_focus = g_focus_obj;
    g_focus_obj = NULL;
    if (app->ui.modal == NULL) {
        if (modal_is_layer_drawn(app, app->modal)) {
            /* The control centre and the app editor are separate compositor
             * layers (taiji-control / taiji-dialog).  The page must stay
             * untouched: do not capture a page texture and do not hide the
             * page.  The compositor blurs the live scene behind the overlay
             * instead, which is what makes the sheet frost the page content
             * rather than just the wallpaper. */
        } else {
            /* In-app dialogs: capture first (GPU page backdrop + bake
             * fallback), then hide the page so their glass does not take
             * page text from the live UI layer. */
            backdrop_modal_page_texture(true);
            present_set_page_live(false);
            if (!backdrop_presenter_glass_active())
                ui_glass_snapshot_begin();
            ui_modal_page_hide(app);
        }
    }
    ui_close_modal_visual(app);
    UiLayout *L = &app->layout;
    g_sx = 1.0f;
    g_sy = 1.0f;
    lv_obj_t *overlay = lv_obj_create(app->ui.root);
    lv_obj_remove_style_all(overlay);
    lv_obj_set_pos(overlay, 0, 0);
    lv_obj_set_size(overlay, ui_scale_x(L->w), ui_scale_y(L->h));
    /* No full-screen dim behind dialogs: the glass panel carries the
     * separation, and dimming the desktop looked muddy.  The overlay stays
     * clickable/transparent so tapping outside still closes the dialog. */
    /* Keep the overlay transparent: the dialog glass is drawn by the
     * presenter underneath and the page is hidden while the dialog is up. */
    lv_obj_set_style_bg_opa(overlay, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(overlay, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(overlay, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(overlay, modal_overlay_clicked, LV_EVENT_CLICKED, app);
    app->ui.modal = overlay;
    app->ui.modal_scroll = NULL;
    lv_obj_move_foreground(overlay);

    if (app->modal == MODAL_CONFIRM && !app->modal_title[0] && !app->modal_body[0]) {
        fprintf(stderr, "[modal] confirm without text\n");
        snprintf(app->modal_title, sizeof(app->modal_title), "确认操作");
        snprintf(app->modal_body, sizeof(app->modal_body), "确定要执行此操作吗？");
    }
    /* The control centre is drawn by taiji-control.  Its in-app modal is
     * only a transparent full-screen click catcher: tapping outside the
     * panel closes the control centre instead of reaching the page below. */
    if (app->modal != MODAL_CONTROL)
        ui_build_modal_body(app);
    g_sx = 1.0f;
    g_sy = 1.0f;
    modal_fonts_end();
    if (app->ui.modal_panel) {
        lv_obj_update_layout(app->ui.modal_panel);
        int used = 0;
        uint32_t nn = lv_obj_get_child_count(app->ui.modal_panel);
        for (uint32_t i = 0; i < nn; i++) {
            lv_obj_t *c = lv_obj_get_child(app->ui.modal_panel, (int32_t)i);
            lv_area_t a; lv_obj_get_coords(c, &a);
            if (a.y2 > used) used = a.y2;
        }
        lv_area_t pa; lv_obj_get_coords(app->ui.modal_panel, &pa);
        int pw = lv_obj_get_width(app->ui.modal_panel);
        int ph = lv_obj_get_height(app->ui.modal_panel);
        fprintf(stderr, "[modal] type=%d panel=%dx%d used_h=%d dead=%d\n",
                (int)app->modal, pw, ph, used - pa.y1, ph - (used - pa.y1));
    }
    if (app->ui.modal_panel && !modal_has_text(app->ui.modal_panel)) {
        fprintf(stderr, "[modal] empty body type=%d\n", (int)app->modal);
        lv_obj_del(overlay);
        app->ui.modal = NULL;
        app->ui.modal_panel = NULL;
        app->modal = MODAL_NONE;
        backdrop_set_modal_build(false);
        return;
    }
    g_sx = 1.0f;
    g_sy = 1.0f;
    if (app->modal == MODAL_TEXT || app->modal == MODAL_SEARCH)
        ui_ime_show(app);
    /* Modal builders are often called outside ui_build(); process the
     * deferred glass queue here so control-centre rows/cards do not stay as
     * flat dark-blue rectangles next to liquid-glass siblings. */
    bool layer_sheet = modal_is_layer_drawn(app, app->modal) &&
                       app->modal != MODAL_CONTROL;
    if (app->ui.modal_panel) {
        if (layer_sheet) {
            /* Painted by taiji-dialog/taiji-control.  Hide the in-app sheet
             * (and skip its rim child: LVGL still traverses children of a
             * hidden container, which left a second border visible). */
            lv_obj_add_flag(app->ui.modal_panel, LV_OBJ_FLAG_HIDDEN);
        } else {
            ui_add_rim_overlay(app->ui.modal_panel);
            /* The rim must outline the sheet, whatever rows/labels were added
             * after it was built. */
            lv_obj_move_foreground(lv_obj_get_child(app->ui.modal_panel, -1));
        }
    }
    ui_glassify_pending();
    backdrop_live_flush();
    if (app->modal != MODAL_CONTROL) ui_fade_in_modal(app);
    /* Record where the dialog lives so the page-hide pass never touches it,
     * then hide every other page child: otherwise the presenter draws the
     * page grid on top of the dialog glass. */
    app->ui.modal_child_index = -1;
    if (app->ui.modal && app->ui.root) {
        uint32_t n = lv_obj_get_child_count(app->ui.root);
        for (uint32_t i = 0; i < n; i++) {
            if (lv_obj_get_child(app->ui.root, (int32_t)i) == app->ui.modal) {
                app->ui.modal_child_index = (int)i;
                break;
            }
        }
    }
    if (!modal_is_layer_drawn(app, app->modal))
        ui_modal_page_hide(app);
    if (app->ui.modal) lv_obj_move_foreground(app->ui.modal);
    backdrop_set_modal_build(false);
    /* The page was hidden and the dialog is a new full-screen layer: force
     * the whole framebuffer through, otherwise the presenter overlay keeps
     * stale page pixels and the dialog never appears. */
    if (app->modal == MODAL_APP && getenv("TAIJI_MODAL_DEBUG")) {
        int n = 0;
        for (uint32_t i = 0; i < lv_obj_get_child_count(app->ui.modal_panel); i++) {
            lv_obj_t *c = lv_obj_get_child(app->ui.modal_panel, (int32_t)i);
            lv_area_t ca; lv_obj_get_coords(c, &ca);
            fprintf(stderr, "[modal] child %d %s at %d,%d %dx%d opa=%d vis=%d\n",
                    n++, lv_obj_check_type(c, &lv_label_class) ? "label" :
                    (c == app->ui.app_edit_list ? "list" : "obj"),
                    (int)ca.x1, (int)ca.y1, lv_obj_get_width(c),
                    lv_obj_get_height(c),
                    (int)lv_obj_get_style_opa(c, 0),
                    lv_obj_has_flag(c, LV_OBJ_FLAG_HIDDEN) ? 0 : 1);
        }
        fprintf(stderr, "[modal] overlay child count=%d page_live_dbg\n",
                (int)lv_obj_get_child_count(app->ui.modal));
    }
    if (app->modal == MODAL_CONTROL) {
        /* The visual control centre is a compositor layer (taiji-control).
         * Keep the transparent in-app overlay on top as a click catcher so a
         * tap outside the panel dismisses the control centre. */
        if (!g_control_overlay_active) {
            ui_focus_clear();
            backend_set_focus_rect(&app->backend, 0, 0, 0, 0, 0, false);
        }
        app_control_overlay_update(app);
    }
    (void)layer_sheet;
    if (lv_screen_active()) lv_obj_invalidate(lv_screen_active());
    backend_request_full_redraw(&app->backend);
}

void ui_refresh_modal(App *app)
{
    if (!app->ui.modal || !app->ui.modal_panel) {
        ui_build_modal(app);
        return;
    }
    if (app->modal == MODAL_CONTROL) {
        ui_refresh_control_modal(app);
        return;
    }
    if (app->ui.modal_anim_target) {
        lv_anim_del(app->ui.modal_anim_target, NULL);
        app->ui.modal_anim_target = NULL;
    }
    /* Drop the presenter ring before the old rows are freed.  Otherwise the
     * ring keeps drawing the deleted row's rect for a frame, which looks like
     * a blue selection flash during a modal scroll. */
    ui_focus_clear();
    lv_obj_t *old = app->ui.modal_panel;
    app->ui.modal_panel = NULL;
    app->ui.modal_scroll = NULL;
    lv_obj_del(old);
    g_sx = 1.0f;
    g_sy = 1.0f;
    /* Scrolling a modal rebuilds its panel through this path, outside
     * ui_build_modal().  Mark it as a modal build too, or the recreated
     * surfaces fall back to presenter glass and the page behind shows over
     * the dialog. */
    backdrop_set_modal_build(true);
    ui_build_modal_body(app);
    /* Flush deferred glassification while the modal flag is still set, or
     * the rows would be created later as ordinary wallpaper glass. */
    ui_glassify_pending();
    backdrop_set_modal_build(false);
    g_sx = 1.0f;
    g_sy = 1.0f;
    modal_fonts_end();
    /* Layer-drawn dialogs (menu/choice/confirm/help/…) are painted by the
     * taiji-dialog compositor client.  ui_refresh_modal() rebuilds the
     * in-app state model on focus changes, so hide the freshly built sheet
     * here too; otherwise the in-app rim/glass stays visible behind the
     * layer dialog and shows up as a second overlapping border. */
    if (modal_is_layer_drawn(app, app->modal) && app->modal != MODAL_CONTROL) {
        if (app->ui.modal_panel)
            lv_obj_add_flag(app->ui.modal_panel, LV_OBJ_FLAG_HIDDEN);
    }
    if ((app->modal == MODAL_TEXT || app->modal == MODAL_SEARCH) &&
        app->ui.keyboard && app->ime_visible)
        ui_ime_raise(app);
}

/* Shared helpers for modal builders. */
static lv_font_t *saved_fonts[7];
static bool fonts_saved = false;

static void modal_fonts_begin(float scale)
{
    if (fonts_saved) return;
    lv_font_t *cur[7] = {FONT_XS, FONT_SM, FONT_MD, FONT_LG, FONT_XL, FONT_XXL, FONT_HERO};
    for (int i = 0; i < 7; i++) saved_fonts[i] = cur[i];
    fonts_saved = true;
    if (scale < 0.98f) {
        if (scale < 0.48f) {
            /* 320x240-class screens: positions shrink faster than readable
             * fonts, so keep every modal label on the smallest face. */
            FONT_SM = cur[0];
            FONT_MD = cur[0];
            FONT_LG = cur[0];
            FONT_XL = cur[0];
            FONT_XXL = cur[1];
            FONT_HERO = cur[2];
        } else if (scale < 0.62f) {
            /* Two steps down for 480x320-class screens. */
            FONT_SM = cur[0];
            FONT_MD = cur[0];
            FONT_LG = cur[1];
            FONT_XL = cur[2];
            FONT_XXL = cur[3];
            FONT_HERO = cur[4];
        } else {
            FONT_SM = cur[0];
            FONT_MD = cur[1];
            FONT_LG = cur[2];
            FONT_XL = cur[3];
            FONT_XXL = cur[4];
            FONT_HERO = cur[5];
        }
    }
}

static void modal_fonts_end(void)
{
    if (!fonts_saved) return;
    FONT_XS = saved_fonts[0];
    FONT_SM = saved_fonts[1];
    FONT_MD = saved_fonts[2];
    FONT_LG = saved_fonts[3];
    FONT_XL = saved_fonts[4];
    FONT_XXL = saved_fonts[5];
    FONT_HERO = saved_fonts[6];
    fonts_saved = false;
}

/* Test aid: simulate another aspect ratio without touching the compositor.
 * TAIJI_MODAL_TEST_SIZE=WxH replaces the free area for dialog sizing so the
 * layout-derived geometry can be verified for 3:2 / 4:3 outputs. */
static void modal_test_free_rect(int *x, int *y, int *w, int *h)
{
    const char *e = getenv("TAIJI_MODAL_TEST_SIZE");
    if (!e || !*e) return;
    int tw = 0, th = 0;
    if (sscanf(e, "%dx%d", &tw, &th) != 2 || tw < 200 || th < 200) return;
    /* The simulated free area is a virtual box with fixed 16 px margins on
     * the simulated output; ui_modal_panel() maps it back into the real
     * layout box before drawing. */
    if (x) *x = 16;
    if (y) *y = 16;
    if (w) *w = tw - 32;
    if (h) *h = th - 32;
}

/* The real free area of this output (between the top bar and the action
 * bar).  Split out so the aspect test can scale a simulated free area into
 * it. */
static void real_free_rect(struct App *app, int *x, int *y, int *w, int *h)
{
    UiLayout *L = &app->layout;
    int m = L->pad;
    int fx = m;
    int fw = L->w - m * 2;
    /* Free area is between the persistent top/status bar and the bottom
     * action bar, not the raw window rect.  This keeps every dialog centred
     * with equal margins instead of drifting toward the bottom bar. */
    int ftop = L->top_y + L->top_h;
    int fbottom = L->footer_y > 0 ? L->footer_y : L->h;
    if (fbottom < ftop + 160) {
        ftop = m;
        fbottom = L->footer_y > 0 ? L->footer_y : L->h;
    } else {
        ftop += 8;
        fbottom -= 8;
    }
    int fy = ftop;
    int fhh = fbottom - ftop;
    if (fw < 80) { fx = 0; fw = L->w; }
    if (fhh < 80) { fy = 0; fhh = L->footer_y > 0 ? L->footer_y : L->h; }
    if (x) *x = fx;
    if (y) *y = fy;
    if (w) *w = fw;
    if (h) *h = fhh;
}

/* Public: the free area the dialogs are sized against (after any test
 * override).  ui_modal_panel() fits every sheet to this box. */
void ui_modal_free_rect(struct App *app, int *x, int *y, int *w, int *h)
{
    real_free_rect(app, x, y, w, h);
    modal_test_free_rect(x, y, w, h);
}

/* Fit a requested w x h sheet into the dialog free area.  Shared by the
 * canvas-only ui_modal_panel() and the absolute-unit appx editor, so every
 * dialog derives its size from the layout (16:9, 3:2, 4:3) the same way. */
typedef struct {
    int fx, fy, fw, fh;     /* free rect, layout units */
    float scale;            /* fit factor (capped) */
    int aw, ah;             /* virtual sheet size after the caps */
    int px, py;             /* virtual position inside the free rect */
} ModalFit;

static ModalFit modal_fit(App *app, int w, int h, bool wide)
{
    ModalFit f;
    ui_modal_free_rect(app, &f.fx, &f.fy, &f.fw, &f.fh);
    /* TAIJI_MODAL_TEST_SIZE reports a virtual free box (16,16,W-32,H-32).
     * Map it proportionally into the real layout box so the simulated
     * 3:2 / 4:3 fit is visible on this 16:9 device as well. */
    const char *te = getenv("TAIJI_MODAL_TEST_SIZE");
    int tw = 0, th = 0;
    if (te && *te && sscanf(te, "%dx%d", &tw, &th) == 2 &&
        tw > 200 && th > 200) {
        int rx, ry, rw, rh;
        real_free_rect(app, &rx, &ry, &rw, &rh);
        f.fw = (int)((long)f.fw * rw / (tw - 32));
        f.fh = (int)((long)f.fh * rh / (th - 32));
        f.fx = rx + (rw - f.fw) / 2;
        f.fy = ry + (rh - f.fh) / 2;
    }
    bool list_dialog = app->modal == MODAL_HELP || app->modal == MODAL_CHOICE ||
                       app->modal == MODAL_MAPPING ||
                       app->modal == MODAL_CONTROL || app->modal == MODAL_APP ||
                       wide;
    int maxw = (int)((float)f.fw * (list_dialog ? 0.92f : 0.76f));
    /* Dialogs never fill the whole free area: keep breathing room on every
     * side and scroll internally if their content is taller. */
    int maxh = (int)((float)f.fh * 0.84f);
    /* Fit the requested aspect ratio: shrink the short-side fit, then apply
     * the width/height caps on the long side only.  Scaling both sides by the
     * capped dimension (instead of rescaling once) produced a 1.42 wide /
     * 4:5 sheet for the editor instead of the requested 59:78. */
    float sw = (float)f.fw / (float)w;
    float sh = (float)f.fh / (float)h;
    float scale = sw < sh ? sw : sh;
    if (scale > 1.25f) scale = 1.25f;
    float awf = (float)w * scale;
    float ahf = (float)h * scale;
    if (awf > (float)maxw) {
        scale *= (float)maxw / awf;
        awf = (float)maxw;
        ahf = (float)h * scale;
    }
    if (ahf > (float)maxh) {
        scale *= (float)maxh / ahf;
        awf = (float)w * scale;
        ahf = (float)maxh;
    }
    if (scale < 0.10f) scale = 0.10f;
    f.scale = scale;
    f.aw = (int)lroundf(awf);
    f.ah = (int)lroundf(ahf);
    if (f.aw < 2) f.aw = 2;
    if (f.ah < 2) f.ah = 2;
    f.px = f.fx + (f.fw - f.aw) / 2;
    f.py = f.fy + (f.fh - f.ah) / 2;
    return f;
}

static lv_obj_t *ui_modal_add_sheet(App *app, ModalFit fit, int aw);

lv_obj_t *ui_modal_panel(struct App *app, int w, int h)
{
    ModalFit fit = modal_fit(app, w, h, false);
    return ui_modal_add_sheet(app, fit, fit.aw);
}

static lv_obj_t *ui_modal_add_sheet(App *app, ModalFit fit, int aw)
{
    /* The free rect/px/py/aw/ah are in layout units; children are placed with
     * g_sx=scale on top of the physical base scale.  Convert the panel itself
     * to physical pixels too, otherwise at output scale 1.0 (1920x1080) the
     * panel sits up-left at virtual coordinates while its content is scaled,
     * which clips the last row and looks off-centre. */
    float scale = fit.scale;
    int ppx = (int)lroundf((float)fit.px * g_base_x);
    int ppy = (int)lroundf((float)fit.py * g_base_y);
    int paw = (int)lroundf((float)aw * g_base_x);
    int pah = (int)lroundf((float)fit.ah * g_base_y);
    g_sx = 1.0f;
    g_sy = 1.0f;
    lv_obj_t *panel;
    if (modal_is_layer_drawn(app, app->modal) && app->modal != MODAL_CONTROL) {
        /* This sheet is only an input/state model for dialogs painted by
         * taiji-dialog/taiji-control.  Do not create any in-app glass
         * surface here: even hidden surfaces could still leave a stale
         * presenter quad/border around the layer dialog. */
        panel = lv_obj_create(app->ui.modal);
        lv_obj_remove_style_all(panel);
        lv_obj_set_pos(panel, ppx, ppy);
        lv_obj_set_size(panel, paw, pah);
        lv_obj_set_style_bg_opa(panel, LV_OPA_TRANSP, 0);
        lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(panel, LV_OBJ_FLAG_HIDDEN);
    } else {
        panel = backdrop_glass(app->ui.modal, ppx, ppy, paw, pah,
                               (int)lroundf(24.0f * g_base_y),
                               PAL.is_light ? 135 : 112, GLASS_PANEL);
    }
    if (!panel) return NULL;
    /* One glass canvas per sheet: the rows are inset panels, not new copies
     * of the sheet's frosted page capture.  Without this every row bakes the
     * same frozen page image into its own rect, so the milky body turns into
     * an opaque photo strip and hides the two-line labels underneath it. */
    lv_obj_add_flag(panel, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    /* Readability: the glass samples the page, so keep a translucent theme
     * base under the baked image instead of showing the page at full strength. */
    lv_obj_set_style_bg_opa(panel, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    /* A capped sheet lets its content overflow instead of clipping it.  A
     * scrollable panel clipped the children to its rect and carried its own
     * glass canvas along with the scroll, so list dialogs scroll their inner
     * list (sized against the capped height) and never the panel. */
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
    g_sx = scale;
    g_sy = scale;
    modal_fonts_begin(scale);
    lv_obj_add_flag(panel, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(panel, modal_panel_stop, LV_EVENT_CLICKED, NULL);
    /* Every dialog (including the app editor) now draws its content inside
     * this single library sheet, so a tap on the sheet body must not fall
     * through to the overlay's dismiss handler. */
    lv_obj_add_event_cb(panel, ui_modal_sheet_click_stop, LV_EVENT_CLICKED,
                        NULL);
    app->ui.modal_panel = panel;
    /* Children are placed with g_sx/g_sy = scale on top of the base scale;
     * the editor needs the same factor to size its list in virtual units. */
    app->ui.modal_scale = scale;
    app->ui.modal_panel_w = aw;
    app->ui.modal_panel_h = fit.ah;
    fprintf(stderr, "[modal] type=%d panel=%dx%d\n", (int)app->modal,
            (int)lv_obj_get_width(panel), (int)lv_obj_get_height(panel));
    return panel;
}

/* Absolute-unit dialogs (the app editor): the caller creates its own glass
 * sheet inside ui_modal_panel()'s canvas, so it can build rows with the
 * glass components and size them in physical pixels.  begin_editor() fits
 * and centres the sheet like ui_modal_panel() and publishes the fit, and
 * build_done() adds the rim and flushes the queued glass. */
/* Absolute-unit dialogs (the app editor).  begin_editor() fits the sheet into
 * the free area exactly like ui_modal_panel(), creates it from the library
 * glass and then switches the draw scale to `fit`, so the caller can build
 * rows with ui_comp_row() in physical pixels.  No transform hacks: LVGL
 * scales children by its own tree transform, so the sheet must not also get
 * a transform scale (the double scale was the "content in one quarter" and
 * one of the crash sources). */
float ui_modal_begin_editor(App *app, lv_obj_t *panel, int w, int h)
{
    /* The sheet itself comes from ui_modal_panel() (one library glass
     * surface).  This only publishes the fitted design size so the editor
     * lays its rows out in the same units as every other dialog. */
    (void)panel;
    (void)w;
    (void)h;
    return 1.0f;
}

void ui_modal_build_done(App *app, lv_obj_t *panel)
{
    g_sx = 1.0f;
    g_sy = 1.0f;
    if (panel) {
        ui_add_rim_overlay(panel);
        lv_obj_move_foreground(lv_obj_get_child(panel, -1));
    }
    /* Dialog rows/components create their own glass surfaces; flush them
     * while the modal-build flag is set so they bake from the frozen page
     * capture instead of falling back to plain wallpaper glass. */
    ui_glassify_pending();
    backdrop_set_modal_build(false);
    modal_fonts_end();
    if (lv_screen_active()) lv_obj_invalidate(lv_screen_active());
    backend_request_full_redraw(&app->backend);
}

void ui_draw_spinner_overlay(struct App *app, const char *title, const char *detail)
{
    if (app->ui.modal) return;
    lv_obj_t *overlay = lv_obj_create(app->ui.root);
    lv_obj_remove_style_all(overlay);
    UiLayout *L = &app->layout;
    lv_obj_set_size(overlay, ui_scale_x(L->w), ui_scale_y(L->h));
    lv_obj_set_style_bg_color(overlay, lv_color_hex(PAL.overlay & 0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(overlay, (PAL.overlay >> 24) ? (PAL.overlay >> 24) : 160, 0);
    app->ui.modal = overlay;
    int fx, fy, fw, fh;
    ui_modal_free_rect(app, &fx, &fy, &fw, &fh);
    int pw = ui_min(fw, 400);
    int ph = ui_min(fh, 160);
    lv_obj_t *panel = ui_rect(overlay, fx + (fw - pw) / 2, fy + (fh - ph) / 2,
                              pw, ph, 24, PAL.surface);
    ui_label_center(panel, title, FONT_LG, PAL.text, 20, ph / 4, pw - 40, 30);
    ui_label_center(panel, detail, FONT_SM, PAL.text2, 20, ph / 2 + 10, pw - 40, 24);
    lv_refr_now(NULL);
}

void ui_footer_update(App *app, const char *title, int count)
{
    if (!app) return;
    if (app->ui.footer && !theme_style()->layout_ui.hide_bottom_bar)
        ui_comp_bar_glow(app->ui.footer, title && title[0]);
    if (theme_style()->layout_ui.hide_bottom_bar && app->ui.flat_hint_label &&
        lv_obj_is_valid(app->ui.flat_hint_label) && g_bar.hints[0])
        lv_label_set_text(app->ui.flat_hint_label, g_bar.hints);
    if (app->ui.footer_title_label) {
        lv_label_set_text(app->ui.footer_title_label, title ? title : "");
    }
    if (app->ui.footer_count_label) {
        footer_count_label_set(app->ui.footer_count_label, app, count);
    }
}

/* UTF-8 decode used by the font metric probe. */
static uint32_t probe_next_cp(const char **p)
{
    const unsigned char *s = (const unsigned char *)*p;
    if (!s || !*s) return 0;
    uint32_t cp;
    int n;
    if (s[0] < 0x80) { cp = s[0]; n = 1; }
    else if ((s[0] & 0xE0) == 0xC0) { cp = s[0] & 0x1F; n = 2; }
    else if ((s[0] & 0xF0) == 0xE0) { cp = s[0] & 0x0F; n = 3; }
    else if ((s[0] & 0xF8) == 0xF0) { cp = s[0] & 0x07; n = 4; }
    else { *p = (const char *)(s + 1); return 0xFFFD; }
    for (int i = 1; i < n; i++) {
        if ((s[i] & 0xC0) != 0x80) { *p = (const char *)(s + i); return 0xFFFD; }
        cp = (cp << 6) | (s[i] & 0x3F);
    }
    *p = (const char *)(s + n);
    return cp;
}

/* TGD_FONT_PROBE=2: numeric glyph metric table for one line.  Prints the same
 * values the text layout uses, so an advance/bitmap mismatch cannot hide. */
void ui_font_probe_table(App *app, lv_font_t *font, const char *sample)
{
    (void)app;
    if (!font || !sample) return;
    int letter_space = 0;
    int acc = 0;
    int sum_adv = 0;
    int i = 0;
    const char *p = sample;
    fprintf(stderr, "[font-probe2] font=%p line_h=%d sample=\"%s\"\n",
            (void *)font, (int)lv_font_get_line_height(font), sample);
    for (;;) {
        uint32_t cp = probe_next_cp(&p);
        if (!cp) break;
        const char *next_p = p;
        uint32_t next = probe_next_cp(&next_p);
        lv_font_glyph_dsc_t g;
        memset(&g, 0, sizeof(g));
        bool ok = lv_font_get_glyph_dsc(font, &g, cp, next);
        fprintf(stderr,
                "[font-probe2] %2d U+%04X box_w=%u adv_w=%u ofs_x=%d ofs_y=%d "
                "acc=%d%s\n",
                i, (unsigned)cp, ok ? (unsigned)g.box_w : 0,
                ok ? (unsigned)g.adv_w : 0, ok ? (int)g.ofs_x : 0,
                ok ? (int)g.ofs_y : 0, acc, ok ? "" : " (missing)");
        acc += ok ? (int)g.adv_w : 0;
        sum_adv += ok ? (int)g.adv_w : 0;
        i++;
    }
    lv_point_t sz;
    lv_txt_get_size(&sz, sample, font, letter_space, 0, LV_COORD_MAX,
                    LV_TEXT_FLAG_NONE);
    fprintf(stderr,
            "[font-probe2] glyphs=%d sum_adv_w=%d txt_w=%d letter_space=%d "
            "line_h=%d\n", i, sum_adv, (int)sz.x, letter_space,
            (int)lv_font_get_line_height(font));
}

/* ── font probe (TGD_FONT_PROBE=1) ───────────────────────────────────────────
 * Draws one CJK sample per type size on a blank screen with a pixel ruler and
 * logs the metrics that decide whether a label can render its text without
 * clipping or overlap.  Kept as an env-only diagnostic; it never runs in a
 * normal session. */
void ui_build_font_probe(App *app)
{
    static const char *const names[5] = {"XS", "SM", "MD", "LG", "XL"};
    lv_font_t *fonts[5] = {FONT_XS, FONT_SM, FONT_MD, FONT_LG, FONT_XL};
    const char *sample = "这是一个玻璃面板中的文本编辑区";

    /* Every widget is about to be recreated: drop the cached focus target so
     * the presenter never samples a freed object. */
    g_focus_obj = NULL;
    g_bar.set = false;
    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);
    lv_obj_set_style_bg_color(scr, lv_color_hex(0xFF000000), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);

    int W = app->backend.width > 0 ? app->backend.width : 1920;
    int H = app->backend.height > 0 ? app->backend.height : 1080;
    float ds = (float)ui_scale_x(1000) / 1000.0f;

    /* Pixel ruler: minor ticks every 10 px, major every 100 px. */
    for (int x = 0; x <= W; x += 10) {
        bool major = (x % 100) == 0;
        lv_obj_t *tick = lv_obj_create(scr);
        lv_obj_remove_style_all(tick);
        lv_obj_set_pos(tick, x, major ? 26 : 32);
        lv_obj_set_size(tick, 1, major ? 14 : 6);
        lv_obj_set_style_bg_color(tick, lv_color_hex(major ? 0xFFFFFFFF : 0xFF7A8496), 0);
        lv_obj_set_style_bg_opa(tick, LV_OPA_COVER, 0);
        if (major && x > 0 && x < W - 20) {
            char buf[16];
            snprintf(buf, sizeof(buf), "%d", x);
            lv_obj_t *n = lv_label_create(scr);
            lv_obj_remove_style_all(n);
            lv_label_set_text(n, buf);
            lv_obj_set_style_text_font(n, FONT_XS, 0);
            lv_obj_set_style_text_color(n, lv_color_hex(0xFF7A8496), 0);
            lv_obj_set_pos(n, x + 2, 4);
        }
        /* Light vertical guide every 100 px through the sample rows. */
        if (major) {
            lv_obj_t *g = lv_obj_create(scr);
            lv_obj_remove_style_all(g);
            lv_obj_set_pos(g, x, 48);
            lv_obj_set_size(g, 1, H - 60);
            lv_obj_set_style_bg_color(g, lv_color_hex(0xFF202838), 0);
            lv_obj_set_style_bg_opa(g, LV_OPA_COVER, 0);
        }
    }

    int y = 64;
    for (int i = 0; i < 5; i++) {
        lv_font_t *f = fonts[i];
        if (!f) continue;
        lv_point_t sz;
        lv_txt_get_size(&sz, sample, f, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
        int lh = lv_font_get_line_height(f);
        int row_h = lh + 34;

        lv_obj_t *sep = lv_obj_create(scr);
        lv_obj_remove_style_all(sep);
        lv_obj_set_pos(sep, 0, y);
        lv_obj_set_size(sep, W, 1);
        lv_obj_set_style_bg_color(sep, lv_color_hex(0xFF202838), 0);
        lv_obj_set_style_bg_opa(sep, LV_OPA_COVER, 0);

        char tag[64];
        snprintf(tag, sizeof(tag), "FONT_%s  line_h=%d  txt_w=%d  scale=%.3f",
                 names[i], lh, (int)sz.x, ds);
        lv_obj_t *tl = lv_label_create(scr);
        lv_obj_remove_style_all(tl);
        lv_label_set_text(tl, tag);
        lv_obj_set_style_text_font(tl, FONT_XS, 0);
        lv_obj_set_style_text_color(tl, lv_color_hex(0xFFFFC857), 0);
        lv_obj_set_pos(tl, 12, y + 4);

        lv_obj_t *l = lv_label_create(scr);
        lv_obj_remove_style_all(l);
        lv_label_set_text(l, sample);
        lv_obj_set_style_text_font(l, f, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(0xFFE6EDF5), 0);
        lv_obj_set_style_text_letter_space(l, 0, 0);
        lv_label_set_long_mode(l, LV_LABEL_LONG_CLIP);
        lv_obj_set_pos(l, 20, y + 24);
        lv_obj_set_size(l, (int)sz.x, lh + 2);
        lv_obj_update_layout(l);

        /* Marker at the measured text width: the last glyph must end here. */
        lv_obj_t *end = lv_obj_create(scr);
        lv_obj_remove_style_all(end);
        lv_obj_set_pos(end, 20 + (int)sz.x, y + 22);
        lv_obj_set_size(end, 2, lh + 6);
        lv_obj_set_style_bg_color(end, lv_color_hex(0xFF32E082), 0);
        lv_obj_set_style_bg_opa(end, LV_OPA_COVER, 0);

        fprintf(stderr,
                "[font-probe] %-2s line_h=%d txt_w=%d label_w=%d label_h=%d "
                "draw_scale=%.3f sample_pos=20,%d\n",
                names[i], lh, (int)sz.x,
                (int)lv_obj_get_width(l), (int)lv_obj_get_height(l),
                ds, y + 24);
        y += row_h;
    }
    fprintf(stderr, "[font-probe] viewport=%dx%d probe_done\n", W, H);
    lv_refr_now(NULL);
    app->backend.needs_present = true;
    backend_present(&app->backend);
}

void ui_splash(App *app, const char *message)
{
    /* Every widget is about to be recreated: drop the cached focus target so
     * the presenter never samples a freed object. */
    g_focus_obj = NULL;
    g_bar.set = false;
    lv_obj_t *scr = lv_screen_active();
    lv_obj_clean(scr);
    ui_layout_update(app);
    UiLayout *L = &app->layout;
    lv_obj_t *root = lv_obj_create(scr);
    lv_obj_remove_style_all(root);
    lv_obj_set_size(root, ui_scale_x(L->w), ui_scale_y(L->h));
    lv_obj_set_style_bg_color(root, lv_color_hex(0xFF05070C), 0);
    lv_obj_set_style_bg_grad_color(root, lv_color_hex(0xFF101625), 0);
    lv_obj_set_style_bg_grad_dir(root, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
    char *img_path = asset_path("images/splash.jpg");
    if (!app->config.low_power && L->w <= 1600 && file_exists(img_path)) {
        char *src = ui_img_src(img_path);
        lv_obj_t *img = lv_image_create(root);
        lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_style_all(img);
        lv_obj_set_size(img, ui_scale_x(L->w), ui_scale_y(L->h));
        lv_image_set_src(img, src);
        lv_image_set_inner_align(img, LV_IMAGE_ALIGN_COVER);
        lv_obj_set_style_image_opa(img, 90, 0);
        free(src);
        lv_obj_t *dim = ui_rect(root, 0, 0, L->w, L->h, 0, 0x05070C);
        lv_obj_set_style_bg_opa(dim, 175, 0);
    }
    free(img_path);
    int cy = L->h * 33 / 100;
    ui_label_center(root, "太极", FONT_HERO, 0xFFFFFFFF, 0, cy, L->w, 80);
    ui_label_center(root, "TAIJI  /  NOVARETRO DESKTOP", FONT_SM, 0x99FFFFFF, 0, cy + 82, L->w, 24);
    ui_label_center(root, message ? message : "正在准备游戏库...", FONT_MD, PAL.accent2, 0, cy + 150, L->w, 28);
    lv_obj_t *spinner = lv_spinner_create(root);
    int spinner_s = ui_scale_x(34);
    lv_obj_set_size(spinner, spinner_s, spinner_s);
    lv_obj_set_pos(spinner, ui_scale_x(L->w / 2 - 17), ui_scale_y(cy + 200));
    lv_obj_set_style_arc_color(spinner, lv_color_hex(PAL.accent), LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(spinner, 3, LV_PART_INDICATOR);
    app->ui.root = root;
    lv_refr_now(NULL);
    app->backend.needs_present = true;
    backend_present(&app->backend);
}

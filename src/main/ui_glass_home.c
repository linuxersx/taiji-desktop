// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Game desktop layout: sidebar / header / cover grid / platform chips /
 * action bar. All geometry is derived from the current W x H; the 2048x1152
 * mock only defines the proportions.
 */
#include "app.h"
#include "ui.h"
#include "layout_home_util.h"
#include "theme.h"
#include "ui_glass_backdrop.h"
#include "ui_glass_art.h"
#include "ui_glass_components.h"
#include "i18n.h"
#include "util.h"

#include <math.h>
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <sys/stat.h>

/* The ported app's theme exposes FONT_*; keep the prototype's short names. */
#define F_XS FONT_XS
#define F_SM FONT_SM
#define F_MD FONT_MD
#define F_LG FONT_LG
#define F_XL FONT_XL
#define F_XXL FONT_XXL
#define F_HERO FONT_HERO
#define F_HDR FONT_MD

static const char *SIDE_LABELS[] = {
    "游戏库", "应用库", "收藏", "截图", "应用商店", "文件管理", "设置",
};
#define SIDE_COUNT ((int)(sizeof(SIDE_LABELS) / sizeof(SIDE_LABELS[0])))

static const int SIDE_ICONS[] = {
    ICON_HOME, ICON_BAG, ICON_HEART, ICON_CAMERA, ICON_BAG, ICON_FOLDER, ICON_GEAR,
};

static int W, H;
static float FS; /* one ui scale for fonts, icons and small paddings */
static bool COMPACT;
static lv_obj_t *ROOT;

static App *g_app;
/* The active main-menu entry (for the focus frame while previewing pages). */
static lv_obj_t *g_side_focus_obj;
/* Last resolved action-bar rect (theme slot), shared with the framed pages. */
static int g_bar_rect[4];
static const char *g_frame_title;
static int text_width(lv_obj_t *parent, const char *text, const lv_font_t *font);
static int text_width_ls(const char *text, const lv_font_t *font, int ls);
void ui_glass_home_activate_side(App *app, int index);

static int g_bg_w = -1, g_bg_h = -1;
static uint32_t g_last_bg, g_last_bgb;
static char g_last_theme_wp[1024];
static int g_cover_w = -1, g_cover_h = -1;
static int g_home_cover_w = -1, g_home_cover_h = -1;
static bool g_art_home_mode = false;

static int px(float v) { return (int)(v + 0.5f); }
static int clamp_i(int v, int a, int b) { return v < a ? a : (v > b ? b : v); }
static int min_i(int a, int b) { return a < b ? a : b; }
static float clamp_f(float v, float a, float b) { return v < a ? a : (v > b ? b : v); }

/* ───────────────────────── object helpers ───────────────────────── */

static lv_obj_t *plain(lv_obj_t *parent, int x, int y, int w, int h, int r, uint32_t c)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_pos(o, x, y);
    lv_obj_set_size(o, w, h);
    lv_obj_set_style_radius(o, r, 0);
    lv_obj_set_style_bg_color(o, lv_color_hex(c), 0);
    lv_obj_set_style_bg_opa(o, LV_OPA_COVER, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE);
    return o;
}

static lv_obj_t *circle(lv_obj_t *parent, int x, int y, int d, uint32_t c)
{
    return plain(parent, x, y, d, d, d / 2, c);
}

static lv_obj_t *label_raw(lv_obj_t *parent, const char *text,
                           const lv_font_t *font, uint32_t color, lv_opa_t opa,
                           int x, int y, int w, int h, lv_text_align_t align,
                           int ls)
{
    lv_obj_t *l = lv_label_create(parent);
    lv_obj_remove_style_all(l);
    lv_label_set_text(l, text ? tr(text) : "");
    lv_obj_set_style_text_font(l, font, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(color), 0);
    lv_obj_set_style_text_opa(l, opa, 0);
    lv_obj_set_style_text_align(l, align, 0);
    lv_obj_set_style_text_letter_space(l, ls, 0);
    int lh = font ? font->line_height : h;
    if (h > lh && lh > 0) {
        y += (h - lh) / 2;
        h = lh;
    }
    lv_obj_set_pos(l, x, y);
    lv_obj_set_size(l, w, h);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_remove_flag(l, LV_OBJ_FLAG_SCROLLABLE);
    return l;
}

/* Crisp duplicate of white text over the photo: no blur, just a 1-2px
 * offset copy in dark translucent ink. */
static void text_shadow(lv_obj_t *parent, const char *text,
                        const lv_font_t *font, int x, int y, int w, int h,
                        lv_text_align_t align, int ls, int dy)
{
    lv_obj_t *sh = label_raw(parent, text, font, 0xFF1B2A45, 90, x, y + dy, w, h,
                             align, ls);
    lv_obj_add_flag(sh, LV_OBJ_FLAG_IGNORE_LAYOUT);
}

static void icon_look(lv_obj_t *img, uint32_t color, lv_opa_t opa,
                      bool recolor);
static lv_obj_t *icon_shadowed(lv_obj_t *parent, int x, int y, int size,
                               int id, uint32_t color, lv_opa_t opa,
                               bool recolor);

/* ── adaptive label colour (vibrancy) ─────────────────────────────── */

typedef struct {
    uint32_t color;
    bool light_text;
    bool shadow;
    uint32_t sh_color;
    lv_opa_t sh_opa;
} LabelStyle;

static float srgb_rel(int v)
{
    float c = (float)v / 255.0f;
    return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
}

static float col_rel(uint32_t c)
{
    return 0.2126f * srgb_rel((int)((c >> 16) & 0xFF)) +
           0.7152f * srgb_rel((int)((c >> 8) & 0xFF)) +
           0.0722f * srgb_rel((int)(c & 0xFF));
}

static float contrast_ratio(float a, float b)
{
    float hi = a > b ? a : b;
    float lo = a > b ? b : a;
    return (hi + 0.05f) / (lo + 0.05f);
}

static LabelStyle style_for_luma(int luma)
{
    LabelStyle st;
    /* Text colour comes from the active palette (dark ink on 纸白, light ink
     * on the dark presets); the wallpaper itself is generated from PAL too,
     * so PAL.text always contrasts. */
    const uint32_t DARK = PAL.text;
    const uint32_t WHITE = PAL.text;
    float bg = srgb_rel(luma);
    float rd = col_rel(DARK);
    float rw = col_rel(WHITE);
    float cd = contrast_ratio(bg, rd);
    float cw = contrast_ratio(bg, rw);
    bool dark;
    if (luma >= 150) dark = true;
    else if (luma < 100) dark = false;
    else dark = cd >= cw;
    st.color = dark ? DARK : WHITE;
    st.light_text = !dark;
    st.shadow = !dark || luma < 150;
    st.sh_color = PAL.is_light ? 0xFFFFFFFF : 0xFF000000;
    st.sh_opa = dark ? 80 : 90;
    return st;
}

static lv_obj_t *adaptive_label(lv_obj_t *parent, const char *text,
                                const lv_font_t *font, int x, int y, int w,
                                int h, lv_text_align_t align, int ls,
                                int luma, lv_opa_t opa)
{
    LabelStyle st = style_for_luma(luma);
    if (st.shadow) {
        lv_obj_t *sh = label_raw(parent, text, font, st.sh_color, st.sh_opa,
                                 x, y + 1, w, h, align, ls);
        /* Flex rows (platform chips) would otherwise put the shadow copy in
         * the flow next to the real label. */
        lv_obj_add_flag(sh, LV_OBJ_FLAG_IGNORE_LAYOUT);
    }
    return label_raw(parent, text, font, st.color, opa, x, y, w, h, align, ls);
}

static void adaptive_icon(lv_obj_t *parent, int x, int y, int size, int id,
                          int luma)
{
    LabelStyle st = style_for_luma(luma);
    if (st.light_text) {
        icon_shadowed(parent, x, y, size, id, 0xFFFFFFFF, 255, false);
    } else {
        lv_obj_t *im = art_icon(parent, size, id);
        if (im) {
            lv_obj_set_pos(im, x, y);
            icon_look(im, 0xFF1E2C47, 255, true);
        }
    }
}

static lv_obj_t *glass(lv_obj_t *parent, int x, int y, int w, int h, int r,
                       int tint, int kind)
{
    return backdrop_glass(parent, x, y, w, h, r, tint, kind);
}

static void icon_look(lv_obj_t *img, uint32_t color, lv_opa_t opa, bool recolor)
{
    lv_obj_set_style_image_opa(img, opa, 0);
    if (recolor) {
        lv_obj_set_style_image_recolor(img, lv_color_hex(color), 0);
        lv_obj_set_style_image_recolor_opa(img, LV_OPA_COVER, 0);
    }
}

/* Icon with a soft dark drop shadow underneath. */
static lv_obj_t *icon_shadowed(lv_obj_t *parent, int x, int y, int size, int id,
                               uint32_t color, lv_opa_t opa, bool recolor)
{
    lv_obj_t *sh = art_icon(parent, size, id);
    if (sh) {
        lv_obj_set_pos(sh, x, y + (int)(FS + 0.5f));
        lv_obj_set_style_image_recolor(sh, lv_color_hex(0xFF1A2740), 0);
        lv_obj_set_style_image_recolor_opa(sh, LV_OPA_COVER, 0);
        lv_obj_set_style_image_opa(sh, 70, 0);
    }
    lv_obj_t *img = art_icon(parent, size, id);
    if (!img) return NULL;
    lv_obj_set_pos(img, x, y);
    icon_look(img, color, opa, recolor);
    return img;
}

/* ───────────────────────── layout metrics ───────────────────────── */

typedef struct {
    int pad;
    int side_x, side_w, side_top, side_h, side_r;
    int item_x, item_w, item_h, item_pitch, item_first_y, item_r;
    int main_x, main_w;
    int header_y, header_h;
    int grid_y, card_w, card_h, card_gap, card_r;
    int caption_gap, caption_h, row_pitch;
    int bar_x, bar_y, bar_w, bar_h, bar_r;
    int chip_y, chip_h;
    int cols, rows;
} Layout;

static Layout L;

/* Independent component rectangles. A theme can move each one; auto slots
 * take the largest remaining free area. */
typedef struct { int x, y, w, h; bool hidden; SlotAnchor anchor; } Rect;
static Rect R_title, R_search, R_status, R_sidebar, R_grid, R_chips, R_bar;
/* Status cluster labels/icons, kept for the once-a-second refresh. */
static lv_obj_t *g_st_clock, *g_st_batt;
static lv_obj_t *g_st_wifi_icon, *g_st_bt_icon, *g_st_batt_icon;
static lv_obj_t *g_st_batt_fill;
static int g_st_batt_fill_maxw;
static lv_obj_t *g_st_batt_bolt;
static lv_obj_t *g_st_wifi_slash, *g_st_bt_slash;
static lv_obj_t *g_st_volume_icon, *g_st_volume_label;
static int g_st_volume_value = -1;
static int g_st_luma = 200;
static Rect R_def_title, R_def_search, R_def_status, R_def_sidebar,
    R_def_grid, R_def_chips, R_def_bar;

static void compute_layout(void)
{
    const ThemeStyle *ts = theme_style();
    const ShapeStyle *sh = &ts->shape;

    float zoom = 1.0f;
    if (g_app) {
        zoom = (float)app_effective_ui_scale(g_app) / 150.0f;
        if (zoom < 0.60f) zoom = 0.60f;
        if (zoom > 2.0f) zoom = 2.0f;
    }
    /* Element sizes are the 100 % design multiplied by the user zoom.  W/H
     * stay the physical panel size, so the layout reflows into fewer columns
     * instead of the zoom being cancelled by a shrunken logical surface. */
#define Z(v) clamp_i((int)lroundf((float)(v) * zoom), 1, 100000)
    float base_sc = fmaxf((float)H / 1080.0f, 0.25f);
    float sc = base_sc * zoom;

    /* Content must not change with the display aspect ratio or size: the
     * same title, labelled sidebar, status readouts and chips are shown on
     * 4:3, 3:2 and 16:9 panels; only their pixel sizes adapt.  Keep the
     * structural layout on one path and scale the metrics below instead. */
    COMPACT = false;
    if (W < ts->responsive.min_width) W = ts->responsive.min_width;
    if (H < ts->responsive.min_height) H = ts->responsive.min_height;

    L.pad = clamp_i((int)lroundf(sh->pad * sc), COMPACT ? 6 : 10, 72);
    L.side_r = clamp_i((int)(sh->radius_panel * (float)H), 8, 40);
    L.main_x = L.pad;
    L.main_w = W - L.pad * 2;
    L.header_y = L.pad;
    L.header_h = Z(clamp_i(px(H * 0.0760f), COMPACT ? 28 : 34, 84));
    L.grid_y = L.pad + L.header_h + Z(clamp_i(px(H * 0.0300f), 4, 34));
    L.card_r = clamp_i((int)(sh->radius_panel * (float)H), 6, 30);

    L.bar_h = COMPACT ? Z(clamp_i(px(H * 0.090f), 34, 64))
                      : Z(clamp_i(px(H * 0.0747f), 44, 112));
    if (ts->comp.bar_h > 0.001f)
        L.bar_h = Z(clamp_i(px(H * ts->comp.bar_h), 30, 160));
    L.bar_y = H - L.bar_h - Z(clamp_i(px(H * 0.0208f), 3, 22));
    L.bar_x = L.pad;
    L.bar_w = W - 2 * L.pad;
    L.bar_r = (int)((float)L.bar_h * sh->radius_pill);

    L.chip_h = COMPACT ? Z(clamp_i(px(H * 0.030f), 14, 26))
                       : Z(clamp_i(px(H * 0.0260f), 14, 34));
    if (ts->comp.chip_h > 0.001f)
        L.chip_h = Z(clamp_i(px(H * ts->comp.chip_h), 12, 56));
    /* The chip rail uses F_SM; on 3:2/4:3 screens that font was taller than
     * the old height and the labels were clipped at the bottom. */
    if (FONT_SM) {
        int fh = lv_font_get_line_height(FONT_SM) + 2;
        if (fh > L.chip_h) L.chip_h = fh;
    }
    /* Breathing room between the content band and the bottom bar: the glass
     * panel's drop shadow is ~26 px and used to be covered by the bar. */
    L.chip_y = L.bar_y - L.chip_h - Z(clamp_i(px(H * 0.0280f), 6, 40));

    /* Sidebar: icon rail in the compact tier, labelled panel otherwise. */
    if (COMPACT) {
        L.side_x = L.pad;
        L.side_w = Z(clamp_i((int)(0.10f * (float)H), 44, 72));
        L.side_top = L.pad;
        L.side_h = H - L.pad * 2;
        L.item_h = L.side_w - clamp_i(L.pad, 4, 12);
        L.item_x = L.side_x + (L.side_w - L.item_h) / 2;
        L.item_w = L.item_h;
        L.item_first_y = L.side_top + clamp_i(L.pad, 4, 12);
        L.item_pitch = L.item_h + Z(clamp_i(px(H * 0.012f), 3, 10));
    } else {
        L.side_x = L.pad;
        L.side_w = Z(clamp_i((int)((float)W * sh->sidebar_ratio),
                             sh->sidebar_min_px, sh->sidebar_max_px));
        L.side_top = L.grid_y;
        L.side_h = (L.chip_y + L.chip_h) - L.grid_y;
        L.item_h = Z(clamp_i(px(H * 0.0781f), 56, 96));
        if (ts->comp.item_h > 0.001f)
            L.item_h = Z(clamp_i(px(H * ts->comp.item_h), 36, 140));
        L.item_x = L.side_x + px(L.side_w * 0.0759f);
        L.item_w = px(L.side_w * 0.8481f);
        L.item_first_y = L.side_top + px((float)L.side_h * 0.06f);
        /* Keep the exact 100 % gap between entries.  When the zoomed entries
         * no longer fit, the rail scrolls; the spacing is never compressed. */
        {
            int item_h0 = clamp_i(px(H * 0.0781f), 56, 96);
            if (ts->comp.item_h > 0.001f)
                item_h0 = clamp_i(px(H * ts->comp.item_h), 36, 140);
            int pad0 = clamp_i((int)lroundf(sh->pad * base_sc),
                               COMPACT ? 6 : 10, 72);
            int header0 = clamp_i(px(H * 0.0760f), COMPACT ? 28 : 34, 84);
            int grid0 = pad0 + header0 + clamp_i(px(H * 0.0300f), 4, 34);
            int barh0 = COMPACT ? clamp_i(px(H * 0.090f), 34, 64)
                                : clamp_i(px(H * 0.0747f), 44, 112);
            if (ts->comp.bar_h > 0.001f)
                barh0 = clamp_i(px(H * ts->comp.bar_h), 30, 160);
            int bary0 = H - barh0 - clamp_i(px(H * 0.0208f), 3, 22);
            int chiph0 = COMPACT ? clamp_i(px(H * 0.030f), 14, 26)
                                 : clamp_i(px(H * 0.0260f), 14, 34);
            if (ts->comp.chip_h > 0.001f)
                chiph0 = clamp_i(px(H * ts->comp.chip_h), 12, 56);
            int chipy0 = bary0 - chiph0 - clamp_i(px(H * 0.0120f), 2, 14);
            int sideh0 = (chipy0 + chiph0) - grid0;
            int span0 = sideh0 - 2 * px((float)sideh0 * 0.06f) - item_h0;
            int gap0 = SIDE_COUNT > 1 ? span0 / (SIDE_COUNT - 1) - item_h0 : 0;
            if (gap0 < 0) gap0 = 0;
            L.item_pitch = L.item_h + (int)lroundf((float)gap0 * zoom);
            if (L.item_pitch < L.item_h) L.item_pitch = L.item_h;
        }
    }
    L.item_r = L.item_h / 2;
    L.main_x = L.side_x + L.side_w + clamp_i(L.pad / 2, 4, 24);
    L.main_w = W - L.pad - L.main_x;
    if (L.main_w < 80) L.main_w = 80;

    int gap = Z(clamp_i(sh->gap * base_sc, 4, 28));
    if (ts->comp.gap > 0.1f)
        gap = Z(clamp_i((int)(ts->comp.gap * base_sc), 2, 64));
    int min_card = Z(clamp_i((int)(sh->min_card_px * base_sc), 56, 220));
    int cols = (L.main_w + gap) / (min_card + gap);
    /* Aspect handling: 16:9 keeps 5 columns, 3:2 uses 4 and 4:3 uses 3 so
     * cards stay readable instead of shrinking into truncated titles. */
    int max_cols = COMPACT ? 3 : 4;
    if (W < 1700 && max_cols > 4) max_cols = 4;
    if (W < 1200 && max_cols > 3) max_cols = 3;
    if (W < 800 && max_cols > 2) max_cols = 2;
    if (cols < 1) cols = 1;
    if (cols > max_cols) cols = max_cols;
    if (ts->comp.cols > 0) {
        cols = clamp_i(ts->comp.cols, 1, 10);
        if (cols > max_cols) cols = max_cols;
    }
    /* Zoom eats columns: 100 % -> 5, 125 % -> 4, 150 % -> 3.  The cards then
     * grow with the space and their text stays proportional. */
    {
        int zc = (int)lroundf((float)max_cols / zoom);
        if (zc < 1) zc = 1;
        if (cols > zc) cols = zc;
    }
    L.cols = cols;
    L.card_gap = gap;
    L.card_w = (L.main_w - L.card_gap * (cols - 1)) / cols;
    L.card_h = (int)((float)L.card_w * sh->card_aspect);
    L.caption_gap = COMPACT ? Z(2) : Z(clamp_i(px(H * 0.0156f), 3, 18));
    L.caption_h = COMPACT ? Z(clamp_i(px(H * 0.040f), 14, 26))
                          : Z(clamp_i(px(H * 0.0260f), 14, 32));
    if (ts->comp.caption_scale > 0.05f)
        L.caption_h = clamp_i((int)((float)L.caption_h * ts->comp.caption_scale), 10, 120);
    if (ts->comp.caption_lines > 1)
        L.caption_h = clamp_i(L.caption_h * ts->comp.caption_lines, 10, 180);
    L.row_pitch = L.card_h + L.caption_gap + L.caption_h +
                  Z(clamp_i(px(H * 0.0252f), 2, 32));

    int avail = L.chip_y - L.grid_y - Z(clamp_i(px(H * 0.012f), 2, 14));
    int rows = L.row_pitch > 0 ? (avail + L.caption_gap) / L.row_pitch : 1;
    if (rows < 1) rows = 1;
    L.rows = rows;
#undef Z
}

/* ───────────────────────── home sections ───────────────────────── */

static int *g_home_fixed = NULL;
static int g_home_fixed_n = 0, g_home_fixed_cap = 0;
static int *g_home_all = NULL;
static int g_home_all_n = 0, g_home_all_cap = 0;
static int g_home_cols = 4;
static int g_home_grid_scroll_row = 0;
static int g_home_fixed_page_start = 0;
static const Game *g_home_all_src = NULL;
static int g_home_all_src_n = -1;

#define HOME_VISIBLE_CARD_MAX 64
static lv_obj_t *g_home_cards_obj[HOME_VISIBLE_CARD_MAX];
static int g_home_cards_sec[HOME_VISIBLE_CARD_MAX];
static int g_home_cards_idx[HOME_VISIBLE_CARD_MAX];
static int g_home_cards_n = 0;
static lv_obj_t *g_home_bar_title = NULL;

static int home_game_cmp(const void *pa, const void *pb)
{
    int ia = *(const int *)pa, ib = *(const int *)pb;
    if (!g_app || ia < 0 || ib < 0 ||
        ia >= g_app->library.game_count || ib >= g_app->library.game_count)
        return ia - ib;
    const Game *a = &g_app->library.games[ia];
    const Game *b = &g_app->library.games[ib];
    /* Home order: most recently played first (pinned games are partitioned
     * into their own leading section by home_sections_prepare). */
    if (a->last_played != b->last_played)
        return a->last_played > b->last_played ? -1 : 1;
    if (a->play_count != b->play_count)
        return a->play_count > b->play_count ? -1 : 1;
    const char *sa = a->sort_name && a->sort_name[0] ? a->sort_name : a->name;
    const char *sb = b->sort_name && b->sort_name[0] ? b->sort_name : b->name;
    return strcoll(sa ? sa : "", sb ? sb : "");
}

static void home_idx_reserve(int **arr, int *cap, int need)
{
    if (need <= *cap) return;
    int next = *cap ? *cap : 64;
    while (next < need) next *= 2;
    *arr = xrealloc(*arr, (size_t)next * sizeof(int));
    *cap = next;
}

static void home_sections_prepare(App *app)
{
    if (!app) return;
    int total = app->library.game_count;
    g_home_fixed_n = 0;
    home_idx_reserve(&g_home_fixed, &g_home_fixed_cap, total);
    for (int i = 0; i < total; i++) {
        Game *g = &app->library.games[i];
        if (g->fixed) g_home_fixed[g_home_fixed_n++] = i;
    }
    if (g_home_fixed_n > 1)
        qsort(g_home_fixed, (size_t)g_home_fixed_n, sizeof(int), home_game_cmp);
    /* The all-games order only changes when the library array is replaced. */
    if (g_home_all_src != app->library.games || g_home_all_src_n != total) {
        g_home_all_src = app->library.games;
        g_home_all_src_n = total;
        g_home_all_n = 0;
        home_idx_reserve(&g_home_all, &g_home_all_cap, total);
        for (int i = 0; i < total; i++) g_home_all[g_home_all_n++] = i;
        if (g_home_all_n > 1)
            qsort(g_home_all, (size_t)g_home_all_n, sizeof(int), home_game_cmp);
    }
}

int ui_glass_home_section_count(App *app, int section)
{
    if (!app) return 0;
    return section == 0 ? g_home_fixed_n : g_home_all_n;
}

int ui_glass_home_section_cols(App *app, int section)
{
    (void)app;
    (void)section;
    return 4;
}

Game *ui_glass_home_section_game(App *app, int section, int vis)
{
    if (!app || vis < 0) return NULL;
    int gi = -1;
    if (section == 0) {
        if (vis >= g_home_fixed_n) return NULL;
        gi = g_home_fixed[vis];
    } else {
        if (vis >= g_home_all_n) return NULL;
        gi = g_home_all[vis];
    }
    if (gi < 0 || gi >= app->library.game_count) return NULL;
    return &app->library.games[gi];
}

/* ───────────────────────── game model ───────────────────────── */

/* The platform filter follows App.desk_platform: 0 = all, 1..N = the
 * library platform at that index - 1 (the LB/RB convention in app.c). */
static int platform_filter(App *app)
{
    if (!app) return -1;
    int dp = app->desk_platform;
    if (dp <= 0 || dp > app->library.platform_count) return -1;
    return dp - 1;
}

static bool game_visible(App *app, int i)
{
    if (!app || i < 0 || i >= app->library.game_count) return false;
    int pf = platform_filter(app);
    if (pf < 0) return true;
    const char *pid = app->library.platforms[pf].id;
    const char *gid = app->library.games[i].platform_id;
    return pid && gid && strcmp(pid, gid) == 0;
}

static int visible_count_for(App *app)
{
    if (!app) return 0;
    if (app->desk_home)
        return ui_glass_home_section_count(app, app->home_section);
    int n = 0;
    for (int i = 0; i < app->library.game_count; ++i)
        if (game_visible(app, i)) n++;
    return n;
}

static int visible_count(void)
{
    return visible_count_for(g_app);
}

static Game *visible_game(App *app, int vis)
{
    if (!app || vis < 0) return NULL;
    if (app->desk_home)
        return ui_glass_home_section_game(app, app->home_section, vis);
    int n = 0;
    for (int i = 0; i < app->library.game_count; ++i) {
        if (!game_visible(app, i)) continue;
        if (n == vis) return &app->library.games[i];
        n++;
    }
    return NULL;
}

static int visible_index_to_game(App *app, int vis)
{
    Game *g = visible_game(app, vis);
    if (!g) return -1;
    return (int)(g - app->library.games);
}

static int game_to_visible_index(App *app, int gi)
{
    if (!app || gi < 0 || gi >= app->library.game_count) return -1;
    int n = 0;
    for (int i = 0; i < app->library.game_count; ++i) {
        if (!game_visible(app, i)) continue;
        if (i == gi) return n;
        n++;
    }
    return -1;
}

static int platform_index_of(const char *id)
{
    if (!g_app || !id) return -1;
    for (int i = 0; i < g_app->library.platform_count; ++i) {
        const char *pid = g_app->library.platforms[i].id;
        if (pid && strcmp(pid, id) == 0) return i;
    }
    return -1;
}

static const char *platform_display(const char *id)
{
    if (!id || !*id) return "";
    if (g_app) {
        for (int i = 0; i < g_app->library.platform_count; ++i) {
            Platform *p = &g_app->library.platforms[i];
            if (p->id && strcmp(p->id, id) == 0) {
                if (p->name && p->name[0]) return p->name;
                if (p->short_name && p->short_name[0]) return p->short_name;
                break;
            }
        }
    }
    return id;
}

static const char *platform_chip_label(const char *id)
{
    if (!id || !*id) return "";
    if (g_app) {
        for (int i = 0; i < g_app->library.platform_count; ++i) {
            Platform *p = &g_app->library.platforms[i];
            if (p->id && strcmp(p->id, id) == 0) {
                if (p->short_name && p->short_name[0]) return p->short_name;
                if (p->name && p->name[0]) return p->name;
                break;
            }
        }
    }
    return id;
}

static const char *game_name(const Game *g)
{
    return (g && g->name && g->name[0]) ? g->name : "未命名";
}

/* ───────────────────────── interactions ───────────────────────── */

static void rebuild_async_cb(void *arg)
{
    (void)arg;
    if (g_app) app_rebuild(g_app);
}

static void schedule_rebuild(void)
{
    lv_async_call(rebuild_async_cb, NULL);
}

static void on_card_clicked(lv_event_t *e)
{
    int i = (int)(intptr_t)lv_event_get_user_data(e);
    if (!g_app || i < 0 || i >= g_app->library.game_count) return;
    int vis = game_to_visible_index(g_app, i);
    if (vis >= 0) g_app->home_focus = vis;
    g_app->desk_on_side = false;
    /* Launch directly; rebuilding here would also delete the launch toast
     * that app_launch_game() just posted. */
    app_launch_game(g_app, &g_app->library.games[i]);
}

static void on_side_clicked(lv_event_t *e)
{
    int index = (int)(intptr_t)lv_event_get_user_data(e);
    ui_glass_home_activate_side(g_app, index);
    /* Touch has no D-pad focus hand-off: claim the focus frame for the entry
     * that was tapped so the rainbow ring is visible immediately.  The next
     * tap/click inside the page reports its own widget and takes it back. */
    if (g_app) {
        g_app->menu_bar_focus = false;
        ui_focus_rainbow_animate(ui_glass_side_focus_obj());
    }
}

static void on_chip_clicked(lv_event_t *e)
{
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (!g_app) return;
    g_app->desk_on_side = false;
    g_app->home_focus = 0;
    if (idx < 0) {
        g_app->desk_home = true;
        g_app->home_section = 0;
        home_sections_prepare(g_app);
    } else {
        g_app->desk_home = false;
        int pf = platform_filter(g_app);
        g_app->desk_platform = (pf == idx) ? 0 : idx + 1;
    }
    schedule_rebuild();
}


/* ───────────────────────── component slots ───────────────────────── */

static void legacy_avatar_metrics(int *d, int *gap)
{
    int ad = clamp_i((int)(L.header_h * 0.82f), 28, 72);
    int ag = clamp_i(L.pad / 3, 4, 14);
    if (ad > L.header_h) ad = L.header_h;
    if (d) *d = ad;
    if (gap) *gap = ag;
}

static void legacy_draw_avatar(App *app)
{
    int d = 40, gap = 8;
    legacy_avatar_metrics(&d, &gap);
    int x = W - L.pad - d;
    int y = L.header_y + (L.header_h - d) / 2;
    lh_avatar_badge(app, ROOT, x, y, d, PAL.accent, PAL.accent2);
}

static void legacy_sync_wallpaper_state(App *app)
{
    static char applied[PATH_MAX];
    const char *wp = app && app->config.wallpaper_path &&
                     app->config.wallpaper_path[0]
                         ? app->config.wallpaper_path : "";
    if (wp[0] && file_exists(wp)) {
        if (strcmp(applied, wp) != 0) {
            backdrop_set_wallpaper_file(wp);
            snprintf(applied, sizeof(applied), "%s", wp);
        }
    } else if (applied[0]) {
        backdrop_clear_wallpaper_file();
        applied[0] = '\0';
    }
}

static void legacy_draw_custom_wallpaper(App *app)
{
    const char *wp = app && app->config.wallpaper_path &&
                     app->config.wallpaper_path[0]
                         ? app->config.wallpaper_path : "";
    if (wp[0] && file_exists(wp))
        lh_draw_wallpaper(app, ROOT, W, H, app->config.bg_dim, false);
}

static void rect_defaults(void)
{
    int gap = clamp_i(L.pad / 2, 4, 24);
    bool boost_status = (W >= 900 && H < 800);
    int title_w = text_width_ls("TAIJI GAME DESKTOP", F_LG,
                                px(theme_style()->type.title_tracking * FS)) +
                  px(10.0f);
    if (title_w < (int)((float)W * 0.18f)) title_w = (int)((float)W * 0.18f);
    float title_cap = boost_status ? 0.30f : 0.34f;
    if (title_w > (int)((float)W * title_cap))
        title_w = (int)((float)W * title_cap);
    /* Wide enough for the complete readout (clock, Wi-Fi, Bluetooth, volume
     * and battery percentages) on 4:3 / 3:2 panels; the search slot yields
     * the space.  Content is identical across aspect ratios. */
    int status_w = (int)((float)W * (boost_status ? 0.42f : 0.34f));
    int ad = 40, ag = 8;
    legacy_avatar_metrics(&ad, &ag);
    R_def_title = (Rect){L.pad, L.header_y, title_w, L.header_h, false};
    R_def_search = (Rect){L.pad + title_w + gap, L.header_y,
                          W - L.pad - ad - ag - status_w - gap -
                              (L.pad + title_w + gap),
                          L.header_h, false};
    R_def_status = (Rect){W - L.pad - ad - ag - status_w, L.header_y, status_w,
                          L.header_h, false, SLOT_ANCHOR_RIGHT};
    R_def_sidebar = (Rect){L.side_x, L.side_top, L.side_w, L.side_h, false};
    R_def_grid = (Rect){L.main_x, L.grid_y, L.main_w,
                        L.chip_y - L.grid_y, false};
    R_def_chips = (Rect){L.main_x, L.chip_y, L.main_w, L.chip_h, false};
    R_def_bar = (Rect){L.bar_x, L.bar_y, L.bar_w, L.bar_h, false};
}

static Rect *component_rect(const char *name)
{
    if (strcmp(name, "title") == 0) return &R_title;
    if (strcmp(name, "search") == 0) return &R_search;
    if (strcmp(name, "status") == 0) return &R_status;
    if (strcmp(name, "sidebar") == 0) return &R_sidebar;
    if (strcmp(name, "grid") == 0) return &R_grid;
    if (strcmp(name, "chips") == 0) return &R_chips;
    if (strcmp(name, "bar") == 0) return &R_bar;
    return NULL;
}

static void reset_components(void)
{
    R_title = R_def_title;
    R_search = R_def_search;
    R_status = R_def_status;
    R_sidebar = R_def_sidebar;
    R_grid = R_def_grid;
    R_chips = R_def_chips;
    R_bar = R_def_bar;
}

static bool rect_overlaps(Rect a, Rect b)
{
    if (a.hidden || b.hidden) return false;
    int x1 = a.x > b.x ? a.x : b.x;
    int y1 = a.y > b.y ? a.y : b.y;
    int x2 = (a.x + a.w) < (b.x + b.w) ? (a.x + a.w) : (b.x + b.w);
    int y2 = (a.y + a.h) < (b.y + b.h) ? (a.y + a.h) : (b.y + b.h);
    return (x2 - x1) > 4 && (y2 - y1) > 4;
}

static bool any_overlap(const char *why)
{
    Rect *v[] = {&R_title, &R_search, &R_status, &R_sidebar, &R_grid,
                 &R_chips, &R_bar};
    const char *names[] = {"title", "search", "status", "sidebar", "grid",
                           "chips", "bar"};
    for (size_t i = 0; i < 7; i++) {
        for (size_t j = i + 1; j < 7; j++) {
            if (rect_overlaps(*v[i], *v[j])) {
                fprintf(stderr, "[layout] %s: %s overlaps %s; using default\n",
                        why, names[i], names[j]);
                return true;
            }
        }
    }
    return false;
}

/* Largest axis-aligned free rectangle, cell-based (robust for arbitrary
 * component arrangements). 8 px cells are plenty for a 640x480 minimum. */
static void largest_free_rect(const Rect *blocked, int n, Rect *out)
{
    const int cell = 8;
    int cols = (W + cell - 1) / cell;
    int rows = (H + cell - 1) / cell;
    if (cols <= 0 || rows <= 0) { *out = (Rect){0, 0, 0, 0, false}; return; }
    unsigned char *freec = malloc((size_t)cols * (size_t)rows);
    if (!freec) { *out = (Rect){0, 0, 0, 0, false}; return; }
    memset(freec, 1, (size_t)cols * (size_t)rows);
    for (int b = 0; b < n; b++) {
        if (blocked[b].hidden) continue;
        int x0 = blocked[b].x / cell, x1 = (blocked[b].x + blocked[b].w) / cell;
        int y0 = blocked[b].y / cell, y1 = (blocked[b].y + blocked[b].h) / cell;
        for (int y = y0; y <= y1 && y < rows; y++)
            for (int x = x0; x <= x1 && x < cols; x++)
                if (x >= 0 && y >= 0) freec[y * cols + x] = 0;
    }
    int *height = calloc((size_t)cols, sizeof(int));
    int best = 0, bx = 0, by = 0, bw = 0, bh = 0;
    for (int y = 0; y < rows; y++) {
        for (int x = 0; x < cols; x++)
            height[x] = freec[y * cols + x] ? height[x] + 1 : 0;
        for (int x = 0; x < cols; x++) {
            int h = height[x];
            int minh = h;
            for (int k = x; k >= 0 && height[k] > 0; k--) {
                if (height[k] < minh) minh = height[k];
                int area = minh * (x - k + 1);
                if (area > best) {
                    best = area;
                    /* convert cells to px */
                    bx = k * cell;
                    bw = (x - k + 1) * cell;
                    bh = minh * cell;
                    by = (y - minh + 1) * cell;
                }
            }
        }
    }
    free(height);
    free(freec);
    if (best == 0) { *out = (Rect){0, 0, 0, 0, false}; return; }
    if (bx + bw > W) bw = W - bx;
    if (by + bh > H) bh = H - by;
    *out = (Rect){bx, by, bw, bh, false};
}

static void slot_to_rect(const ThemeSlot *s, Rect *r)
{
    int x = (int)(s->x * (float)W);
    int y = (int)(s->y * (float)H);
    int w = s->w > 0 ? (int)(s->w * (float)W) : r->w;
    int h = s->h > 0 ? (int)(s->h * (float)H) : r->h;
    int minw = s->min_w > 0 ? s->min_w : s->min_px;
    int maxw = s->max_w > 0 ? s->max_w : s->max_px;
    if (minw > 0 && w < minw) w = minw;
    if (maxw > 0 && w > maxw) w = maxw;
    if (s->min_h > 0 && h < s->min_h) h = s->min_h;
    if (s->max_h > 0 && h > s->max_h) h = s->max_h;
    if (s->w > 0) {
        int boxw = (int)(s->w * (float)W);
        if (s->anchor == SLOT_ANCHOR_CENTER) x += (boxw - w) / 2;
        else if (s->anchor == SLOT_ANCHOR_RIGHT) x += boxw - w;
    }
    if (s->h > 0) {
        int boxh = (int)(s->h * (float)H);
        if (s->valign == SLOT_VALIGN_MIDDLE) y += (boxh - h) / 2;
        else if (s->valign == SLOT_VALIGN_BOTTOM) y += boxh - h;
    }
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x + w > W) w = W - x;
    if (y + h > H) h = H - y;
    r->x = x; r->y = y; r->w = w; r->h = h;
    r->hidden = false;
    r->anchor = s->anchor;
}

static void compute_cards(void)
{
    const ThemeStyle *ts = theme_style();

    float zoom = 1.0f;
    if (g_app) {
        zoom = (float)app_effective_ui_scale(g_app) / 150.0f;
        if (zoom < 0.60f) zoom = 0.60f;
        if (zoom > 2.0f) zoom = 2.0f;
    }
#define CZ(v) clamp_i((int)lroundf((float)(v) * zoom), 1, 100000)
    float base_sc = fmaxf((float)H / 1080.0f, 0.25f);
    int gap = CZ(clamp_i(ts->shape.gap * (int)lroundf(base_sc * 100.0f) / 100, 4, 28));
    int min_card = CZ(clamp_i((int)(ts->shape.min_card_px * base_sc), 56, 220));
    int grid_w = L.main_w > 64 ? L.main_w : 64;
    int cols = (grid_w + gap) / (min_card + gap);
    int max_cols = COMPACT ? 3 : 4;
    if (W < 1700 && max_cols > 4) max_cols = 4;
    if (W < 1200 && max_cols > 3) max_cols = 3;
    if (W < 800 && max_cols > 2) max_cols = 2;
    if (cols < 1) cols = 1;
    if (cols > max_cols) cols = max_cols;
    if (ts->comp.cols > 0) {
        cols = clamp_i(ts->comp.cols, 1, 10);
        if (cols > max_cols) cols = max_cols;
    }
    /* Zoom eats columns: 100 % -> 5, 125 % -> 4, 150 % -> 3.  The cards then
     * grow with the space and their text stays proportional. */
    {
        int zc = (int)lroundf((float)max_cols / zoom);
        if (zc < 1) zc = 1;
        if (cols > zc) cols = zc;
    }
    L.cols = cols;
    L.card_gap = gap;
    L.card_w = (grid_w - L.card_gap * (cols - 1)) / cols;
    L.card_h = (int)((float)L.card_w * ts->shape.card_aspect);
    L.caption_gap = COMPACT ? CZ(2) : CZ(clamp_i(px(H * 0.0156f), 3, 18));
    L.caption_h = COMPACT ? CZ(clamp_i(px(H * 0.040f), 14, 26))
                          : CZ(clamp_i(px(H * 0.0260f), 14, 32));
    if (ts->comp.caption_scale > 0.05f)
        L.caption_h = clamp_i((int)((float)L.caption_h * ts->comp.caption_scale), 10, 160);
    if (ts->comp.caption_lines > 1)
        L.caption_h = clamp_i(L.caption_h * ts->comp.caption_lines, 10, 240);
    if (FONT_SM && lv_font_get_line_height(FONT_SM) > L.caption_h)
        L.caption_h = lv_font_get_line_height(FONT_SM);
    L.row_pitch = L.card_h + L.caption_gap + L.caption_h +
                  CZ(clamp_i(px(H * 0.0252f), 2, 32));
    int grid_bottom = R_chips.hidden ? (L.bar_y - L.pad) : L.chip_y;
    int avail = grid_bottom - L.grid_y - CZ(clamp_i(px(H * 0.012f), 2, 14));
    int rows = L.row_pitch > 0 ? (avail + L.caption_gap) / L.row_pitch : 1;
    if (rows < 1) rows = 1;
    L.rows = rows;
#undef CZ
}

static void compute_sidebar_items(void)
{
    const ThemeStyle *ts = theme_style();
    const ShapeStyle *sh = &ts->shape;
    float zoom = 1.0f;
    if (g_app) {
        zoom = (float)app_effective_ui_scale(g_app) / 150.0f;
        if (zoom < 0.60f) zoom = 0.60f;
        if (zoom > 2.0f) zoom = 2.0f;
    }
    if (COMPACT) {
        int pad = clamp_i(L.pad, 4, 12);
        int avail = L.side_h - 2 * pad;
        int pitch = avail / SIDE_COUNT;
        if (pitch < 16) pitch = 16;
        L.item_h = L.side_w - pad;
        if (L.item_h > pitch - 3) L.item_h = pitch - 3;
        if (L.item_h < 18) L.item_h = 18;
        L.item_x = L.side_x + (L.side_w - L.item_h) / 2;
        L.item_w = L.item_h;
        L.item_first_y = L.side_top + pad;
        L.item_pitch = pitch;
    } else {
        /* The rail uses the 100 % entry height and gap, both multiplied by
         * the zoom.  If that no longer fits, the rail scrolls; the spacing is
         * never compressed to squeeze the entries in. */
        int item_h0 = clamp_i(px(H * 0.0781f), 44, 96);
        L.item_h = clamp_i((int)lroundf((float)item_h0 * zoom), 1, 100000);
        L.item_x = L.side_x + px(L.side_w * 0.0759f);
        L.item_w = px(L.side_w * 0.8481f);
        int pad = px((float)L.side_h * 0.06f);
        L.item_first_y = L.side_top + pad;

        float base_sc = fmaxf((float)H / 1080.0f, 0.25f);
        int pad0 = clamp_i((int)lroundf(sh->pad * base_sc),
                           COMPACT ? 6 : 10, 72);
        int header0 = clamp_i(px(H * 0.0760f), COMPACT ? 28 : 34, 84);
        int grid0 = pad0 + header0 + clamp_i(px(H * 0.0300f), 4, 34);
        int barh0 = COMPACT ? clamp_i(px(H * 0.090f), 34, 64)
                            : clamp_i(px(H * 0.0747f), 44, 112);
        if (ts->comp.bar_h > 0.001f)
            barh0 = clamp_i(px(H * ts->comp.bar_h), 30, 160);
        int bary0 = H - barh0 - clamp_i(px(H * 0.0208f), 3, 22);
        int chiph0 = COMPACT ? clamp_i(px(H * 0.030f), 14, 26)
                             : clamp_i(px(H * 0.0260f), 14, 34);
        if (ts->comp.chip_h > 0.001f)
            chiph0 = clamp_i(px(H * ts->comp.chip_h), 12, 56);
        int chipy0 = bary0 - chiph0 - clamp_i(px(H * 0.0120f), 2, 14);
        int sideh0 = (chipy0 + chiph0) - grid0;
        int span0 = sideh0 - 2 * px((float)sideh0 * 0.06f) - item_h0;
        int gap0 = SIDE_COUNT > 1 ? span0 / (SIDE_COUNT - 1) - item_h0 : 0;
        if (gap0 < 0) gap0 = 0;
        L.item_pitch = L.item_h + (int)lroundf((float)gap0 * zoom);
        if (L.item_pitch < L.item_h) L.item_pitch = L.item_h;
    }
    L.item_r = L.item_h / 2;
}

static void resolve_components(void)
{
    const ThemeStyle *ts = theme_style();
    rect_defaults();
    reset_components();

    /* Compact defaults: rail sidebar, no title, status without connection
     * text (build_status handles it), no chip row. */
    if (COMPACT) {
        R_title.hidden = true;
        R_chips.hidden = true;
        int rail = clamp_i((int)(0.10f * (float)H), 44, 72);
        R_sidebar = (Rect){L.pad, L.pad, rail, H - 2 * L.pad, false};
        int ad = 40, ag = 8;
        legacy_avatar_metrics(&ad, &ag);
        int csw = (int)((float)W * 0.24f);
        int csx = W - L.pad - ad - ag - csw;
        if (csx < 0) csx = 0;
        R_status = (Rect){csx, L.header_y, csw, L.header_h, false};
        R_search = (Rect){R_sidebar.x + R_sidebar.w + clamp_i(L.pad / 2, 4, 18),
                          L.header_y,
                          R_status.x - clamp_i(L.pad / 2, 4, 18) -
                              (R_sidebar.x + R_sidebar.w + clamp_i(L.pad / 2, 4, 18)),
                          L.header_h, false};
    }

    ThemeSlot eff[THEME_MAX_SLOTS * 2];
    int n = 0;
    for (int i = 0; i < ts->slot_count && n < THEME_MAX_SLOTS * 2; i++)
        eff[n++] = ts->slots[i];
    if (COMPACT && ts->slot_compact_count > 0) {
        for (int i = 0; i < ts->slot_compact_count; i++) {
            int replaced = 0;
            for (int j = 0; j < n; j++) {
                if (strcmp(eff[j].name, ts->slots_compact[i].name) == 0) {
                    eff[j] = ts->slots_compact[i];
                    replaced = 1;
                    break;
                }
            }
            if (!replaced && n < THEME_MAX_SLOTS * 2) eff[n++] = ts->slots_compact[i];
        }
    }
    if (n == 0) {
        /* No slot configuration = classic auto layout. */
        compute_sidebar_items();
        return;
    }

    const char *auto_name[THEME_MAX_SLOTS * 2];
    int auto_count = 0;
    Rect blocked[THEME_MAX_SLOTS * 2];
    int nb = 0;
    bool used = false;
    for (int i = 0; i < n; i++) {
        Rect *r = component_rect(eff[i].name);
        if (!r) continue;
        used = true;
        if (eff[i].hidden) {
            r->hidden = true;
            continue;
        }
        if (eff[i].is_auto) {
            auto_name[auto_count++] = eff[i].name;
            continue;
        }
        slot_to_rect(&eff[i], r);
        if (COMPACT && r == &R_sidebar) {
            int rail = clamp_i(r->w, 44, 72);
            r->x += (r->w - rail) / 2;
            r->w = rail;
        }
        blocked[nb++] = *r;
    }
    if (!used) return;

    for (int i = 0; i < auto_count; i++) {
        Rect free_r;
        largest_free_rect(blocked, nb, &free_r);
        Rect *r = component_rect(auto_name[i]);
        if (!r || free_r.w <= 0 || free_r.h <= 0) continue;
        *r = free_r;
        blocked[nb++] = free_r;
    }

    /* Keep every status readout (clock, Wi-Fi, Bluetooth, volume %, battery
     * %) whatever the aspect ratio.  Narrow 3:2/4:3 panels used to hide the
     * percentages because the theme's status slot was sized for 16:9; give
     * the cluster a minimum width and take it from the search slot instead. */
    if (!R_status.hidden) {
        int gap = clamp_i(L.pad / 2, 4, 24);
        int status_min = (int)((float)W *
            ((W >= 900 && H < 800) ? 0.42f : 0.34f));
        if (status_min > W / 2) status_min = W / 2;
        if (R_status.w < status_min) {
            int ad = 40, ag = 8;
            legacy_avatar_metrics(&ad, &ag);
            int new_x = W - (int)L.pad - ad - ag - status_min;
            if (new_x < 0) new_x = 0;
            R_status.x = new_x;
            R_status.w = status_min;
            if (!R_search.hidden && R_search.x + R_search.w > new_x - gap) {
                R_search.w = new_x - gap - R_search.x;
                if (R_search.w < 80) R_search.w = 80;
            }
        }
    }

    if (any_overlap(COMPACT ? "compact slots" : "slots")) {
        reset_components();
        if (COMPACT) {
            R_title.hidden = true;
            R_chips.hidden = true;
            int rail = clamp_i((int)(0.10f * (float)H), 44, 72);
            R_sidebar = (Rect){L.pad, L.pad, rail, H - 2 * L.pad, false};
        }
        return;
    }

    /* Sync legacy metrics used by the card/sidebar/bar builders. */
    L.side_x = R_sidebar.x; L.side_top = R_sidebar.y;
    L.side_w = R_sidebar.w; L.side_h = R_sidebar.h;
    L.main_x = R_grid.x; L.grid_y = R_grid.y; L.main_w = R_grid.w;
    if (!R_chips.hidden) {
        L.chip_y = R_chips.y; L.chip_h = R_chips.h;
    } else {
        L.chip_y = R_grid.y + R_grid.h; L.chip_h = 0;
    }
    L.bar_x = R_bar.x; L.bar_y = R_bar.y; L.bar_w = R_bar.w; L.bar_h = R_bar.h;
    g_bar_rect[0] = L.bar_x; g_bar_rect[1] = L.bar_y;
    g_bar_rect[2] = L.bar_w; g_bar_rect[3] = L.bar_h;
    compute_sidebar_items();
    L.header_y = R_search.hidden ? R_status.y : R_search.y;
    L.header_h = R_search.hidden ? R_status.h : R_search.h;
}

void ui_glass_bar_rect(int *x, int *y, int *w, int *h)
{
    if (x) *x = g_bar_rect[0];
    if (y) *y = g_bar_rect[1];
    if (w) *w = g_bar_rect[2];
    if (h) *h = g_bar_rect[3];
}

lv_obj_t *ui_glass_side_focus_obj(void)
{
    if (g_side_focus_obj && !lv_obj_is_valid(g_side_focus_obj))
        g_side_focus_obj = NULL;
    return g_side_focus_obj;
}

/* Re-point the cached main-menu focus frame after a page is restored from the
 * page cache or rebuilt; the old page's rail widgets may already be deleted. */
void ui_glass_home_side_sync(App *app)
{
    if (!app) return;
    g_side_focus_obj = NULL;
    if (app->desk_side < 0 || app->desk_side >= app->ui.desk_side_count) return;
    lv_obj_t *it = app->ui.desk_side[app->desk_side];
    if (it && lv_obj_is_valid(it)) g_side_focus_obj = it;
}

int ui_glass_home_side_count(void)
{
    return SIDE_COUNT;
}

/* Move the menu focus frame immediately without rebuilding the page.  The
 * controller preview used to call app_goto_screen() on every UP/DOWN, which
 * rebuilt the whole page before the highlight moved; that read as lag. */
/* Cached page previews.  Moving the main-menu highlight shows a cached
 * content snapshot instead of rebuilding the whole page; the real page is
 * built only when the user confirms. */
typedef struct {
    uint32_t *px;
    lv_image_dsc_t dsc;
    int x, y, w, h;
} PagePreview;
static PagePreview g_previews[16];
static lv_obj_t *g_preview_overlay;

static void preview_path(int idx, char *out, size_t n)
{
    const char *home = getenv("HOME");
    if (!home || !*home) home = "/tmp";
    snprintf(out, n, "%s/.cache/taiji/previews/%d.raw", home, idx);
}

static void preview_save(int idx, const PagePreview *p)
{
    if (!p || !p->px || p->w <= 0 || p->h <= 0) return;
    char path[512], dir[512];
    snprintf(dir, sizeof(dir), "%s/.cache/taiji/previews",
             getenv("HOME") && *getenv("HOME") ? getenv("HOME") : "/tmp");
    mkdir(dir, 0755);
    preview_path(idx, path, sizeof(path));
    FILE *f = fopen(path, "wb");
    if (!f) return;
    uint32_t hdr[5] = {0x31504a54u, (uint32_t)p->w, (uint32_t)p->h,
                       (uint32_t)p->x, (uint32_t)p->y};
    fwrite(hdr, sizeof(hdr), 1, f);
    fwrite(p->px, (size_t)p->w * p->h * 4u, 1, f);
    fclose(f);
}

static bool preview_load(int idx)
{
    char path[512];
    preview_path(idx, path, sizeof(path));
    FILE *f = fopen(path, "rb");
    if (!f) return false;
    uint32_t hdr[5];
    if (fread(hdr, sizeof(hdr), 1, f) != 1 || hdr[0] != 0x31504a54u ||
        hdr[1] < 40 || hdr[2] < 40 || hdr[1] > 4096 || hdr[2] > 4096) {
        fclose(f);
        return false;
    }
    PagePreview *p = &g_previews[idx];
    size_t bytes = (size_t)hdr[1] * hdr[2] * 4u;
    uint32_t *px = malloc(bytes);
    if (!px || fread(px, bytes, 1, f) != 1) {
        free(px);
        fclose(f);
        return false;
    }
    fclose(f);
    free(p->px);
    p->px = px;
    p->w = (int)hdr[1]; p->h = (int)hdr[2];
    p->x = (int)hdr[3]; p->y = (int)hdr[4];
    memset(&p->dsc, 0, sizeof(p->dsc));
    p->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    p->dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
    p->dsc.header.w = (uint32_t)p->w;
    p->dsc.header.h = (uint32_t)p->h;
    p->dsc.header.stride = (uint32_t)(p->w * 4);
    p->dsc.data = (const uint8_t *)px;
    p->dsc.data_size = (uint32_t)bytes;
    return true;
}

static int side_screen_for(int index)
{
    switch (index) {
        case 0: return SCREEN_HOME;
        case 1: return SCREEN_APPS;
        case 2: return SCREEN_FAVORITES;
        case 3: return SCREEN_GALLERY;
        case 4: return SCREEN_STORE;
        case 5: return SCREEN_FILES;
        case 6: return SCREEN_SETTINGS;
        default: return -1;
    }
}

/* Pre-generate the menu previews in the background, one page at a time and
 * only when the user has been idle.  The temporary build and the restore to
 * Home happen inside a single timer callback, before LVGL renders a frame, so
 * the intermediate page is never shown.  Previews are also written to disk
 * and loaded on the next start, making later switches instant. */
static lv_timer_t *g_prefetch_timer;
static uint32_t g_activity_tick;
static bool g_prefetch_loaded;

void ui_glass_home_note_activity(void)
{
    g_activity_tick = lv_tick_get();
}

static void preview_load_all(void)
{
    for (int i = 1; i < SIDE_COUNT; i++) {
        int idx = side_screen_for(i);
        if (idx >= 0 && idx < 16 && !g_previews[idx].px) preview_load(idx);
    }
}

static void prefetch_timer_cb(lv_timer_t *t)
{
    (void)t;
    App *app = g_app;
    if (!app || app->oobe || app->modal != MODAL_NONE) return;
    if (lock_screen_is_active(app)) return;
    if (app->screen != SCREEN_HOME || app->desk_on_side) return;
    if (lv_tick_get() - g_activity_tick < 1500) return;

    if (!g_prefetch_loaded) {
        preview_load_all();
        g_prefetch_loaded = true;
    }
    for (int i = 1; i < SIDE_COUNT; i++) {
        int idx = side_screen_for(i);
        if (idx < 0 || idx >= 16 || g_previews[idx].px) continue;
        Screen saved_screen = app->screen;
        bool saved_side = app->desk_on_side;
        int saved_desk_side = app->desk_side;
        bool saved_desk_home = app->desk_home;
        int saved_home_focus = app->home_focus;
        bool saved_menu_focus = app->menu_bar_focus;
        app->screen = (Screen)idx;
        app->desk_on_side = false;
        app_rebuild(app);
        app->screen = saved_screen;
        app->desk_on_side = saved_side;
        app->desk_side = saved_desk_side;
        app->desk_home = saved_desk_home;
        app->home_focus = saved_home_focus;
        app->menu_bar_focus = saved_menu_focus;
        app_rebuild(app);
        g_activity_tick = lv_tick_get();
        return;
    }
}

/* A full rebuild deletes every screen-level child, including the preview
 * overlay.  Forget the pointer before anything else can sample it; keeping a
 * freed pointer and calling lv_obj_is_valid() on it later can segfault. */
void ui_glass_home_preview_reset(void)
{
    g_preview_overlay = NULL;
    backdrop_preview_region(0, 0, 0, 0);
}

bool ui_glass_home_preview_needed(int screen)
{
    return screen >= 0 && screen < 16 && !g_previews[screen].px;
}

int ui_glass_home_side_screen(int index)
{
    return side_screen_for(index);
}

void ui_glass_home_preview_hide(void)
{
    if (g_preview_overlay && lv_obj_is_valid(g_preview_overlay))
        lv_obj_add_flag(g_preview_overlay, LV_OBJ_FLAG_HIDDEN);
    backdrop_preview_region(0, 0, 0, 0);
}

void ui_glass_home_preview_capture(App *app)
{
    if (!app || app->modal != MODAL_NONE || !app->ui.root) return;
    ui_glass_home_preview_hide();
    int idx = (int)app->screen;
    if (idx < 0 || idx >= 16) return;
    int top = L.side_top > 0 ? L.side_top : L.grid_y;
    int x = ui_scale_x(L.main_x);
    int y = ui_scale_y(top);
    int w = ui_scale_x(L.main_w);
    int bottom = L.bar_y > 0 ? L.bar_y : H - L.pad;
    int h = ui_scale_y(bottom - top);
    if (w < 40 || h < 40) return;
    lv_draw_buf_t *db = lv_snapshot_take(lv_screen_active(),
                                         LV_COLOR_FORMAT_ARGB8888);
    if (!db) return;
    int sw = (int)db->header.w, sh = (int)db->header.h;
    int stride = (int)db->header.stride;
    if (x < 0) { w += x; x = 0; }
    if (y < 0) { h += y; y = 0; }
    if (x + w > sw) w = sw - x;
    if (y + h > sh) h = sh - y;
    if (w < 40 || h < 40) { lv_draw_buf_destroy(db); return; }
    size_t bytes = (size_t)w * (size_t)h * 4u;
    uint32_t *px = malloc(bytes);
    if (!px) { lv_draw_buf_destroy(db); return; }
    const uint8_t *src = db->data;
    for (int row = 0; row < h; row++) {
        memcpy(px + (size_t)row * w,
               src + (size_t)(y + row) * stride + (size_t)x * 4u,
               (size_t)w * 4u);
    }
    lv_draw_buf_destroy(db);
    /* The transparent window leaves the page background at alpha 0 so the
     * compositor wallpaper shows through.  A preview is shown over Home, so
     * flatten it against the same wallpaper first; otherwise Home's cards
     * ghost through the gaps of the page being previewed. */
    for (int row = 0; row < h; row++) {
        for (int col = 0; col < w; col++) {
            uint32_t *p = &px[(size_t)row * w + col];
            uint8_t a = (uint8_t)(*p >> 24);
            if (a == 255) continue;
            uint8_t wr, wg, wb;
            backdrop_wallpaper_rgb(x + col, y + row, &wr, &wg, &wb);
            uint32_t sr = (*p >> 16) & 0xFF, sg = (*p >> 8) & 0xFF,
                     sb = *p & 0xFF;
            sr = (sr * a + wr * (255u - a)) / 255u;
            sg = (sg * a + wg * (255u - a)) / 255u;
            sb = (sb * a + wb * (255u - a)) / 255u;
            *p = 0xFF000000u | (sr << 16) | (sg << 8) | sb;
        }
    }
    PagePreview *p = &g_previews[idx];
    free(p->px);
    p->px = px;
    p->x = x; p->y = y; p->w = w; p->h = h;
    memset(&p->dsc, 0, sizeof(p->dsc));
    p->dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    p->dsc.header.cf = LV_COLOR_FORMAT_ARGB8888;
    p->dsc.header.w = (uint32_t)w;
    p->dsc.header.h = (uint32_t)h;
    p->dsc.header.stride = (uint32_t)(w * 4);
    p->dsc.data = (const uint8_t *)px;
    p->dsc.data_size = (uint32_t)bytes;
    preview_save(idx, p);
}

static void ui_glass_home_preview_show(int index)
{
    if (!g_app || !g_app->ui.root) return;
    int idx = side_screen_for(index);
    if (idx >= 0 && idx < 16 && !g_previews[idx].px)
        preview_load(idx);
    if (idx < 0 || idx >= 16 || !g_previews[idx].px) {
        ui_glass_home_preview_hide();
        return;
    }
    PagePreview *p = &g_previews[idx];
    if (!g_preview_overlay || !lv_obj_is_valid(g_preview_overlay)) {
        /* Parent to the screen, not the page root: the page root's glass
         * cards are raised by the GPU chrome, so an overlay inside it can be
         * drawn under them.  A screen-level child stays on top. */
        g_preview_overlay = lv_image_create(lv_screen_active());
        lv_obj_remove_style_all(g_preview_overlay);
        lv_obj_add_flag(g_preview_overlay, LV_OBJ_FLAG_IGNORE_LAYOUT);
        lv_obj_clear_flag(g_preview_overlay, LV_OBJ_FLAG_CLICKABLE |
                                              LV_OBJ_FLAG_SCROLLABLE);
    }
    lv_image_set_src(g_preview_overlay, &p->dsc);
    lv_obj_set_pos(g_preview_overlay, p->x, p->y);
    lv_obj_set_size(g_preview_overlay, p->w, p->h);
    lv_obj_clear_flag(g_preview_overlay, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(g_preview_overlay);
    backdrop_preview_region(p->x, p->y, p->w, p->h);
}

void ui_glass_home_side_focus(int index)
{
    if (!g_app || index < 0 || index >= g_app->ui.desk_side_count) return;
    lv_obj_t *it = g_app->ui.desk_side[index];
    if (!it || !lv_obj_is_valid(it)) { g_side_focus_obj = NULL; return; }
    g_side_focus_obj = it;
    ui_focus_rainbow_animate(it);
    lv_obj_invalidate(it);
}

void ui_glass_home_activate_side(App *app, int index)
{
    if (!app || index < 0 || index >= SIDE_COUNT) return;
    ui_glass_home_preview_hide();
    app->desk_side = index;
    app->desk_on_side = true;
    /* Every entry opens the in-app page.  The legacy desktop launcher would
     * spawn the external taiji-store / taiji-files binaries, which are not
     * part of this build ("商店未安装"). */
    switch (index) {
        case 0: app_goto_screen(app, SCREEN_HOME); break;      /* 游戏库 */
        case 1: app_goto_screen(app, SCREEN_APPS); break;      /* 应用库 */
        case 2: app_goto_screen(app, SCREEN_FAVORITES); break; /* 收藏 */
        case 3: app_goto_screen(app, SCREEN_GALLERY); break;   /* 截图 */
        case 4: app_goto_screen(app, SCREEN_STORE); break;     /* 应用商店 */
        case 5: app_goto_screen(app, SCREEN_FILES); break;     /* 文件管理 */
        case 6: app_goto_screen(app, SCREEN_SETTINGS); break;  /* 设置 */
        default: break;
    }
}

/* ───────────────────────── sidebar ───────────────────────── */

static void build_sidebar(void)
{
    g_side_focus_obj = NULL;
    glass(ROOT, L.side_x, L.side_top, L.side_w, L.side_h, L.side_r, 36,
          GLASS_PANEL);
    /* The rail scrolls when the UI scale makes all entries taller than the
     * panel; at 100 % everything fits and no scrollbar appears. */
    lv_obj_t *rail = lv_obj_create(ROOT);
    lv_obj_remove_style_all(rail);
    lv_obj_set_pos(rail, L.side_x, L.side_top);
    lv_obj_set_size(rail, L.side_w, L.side_h);
    lv_obj_set_style_bg_opa(rail, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(rail, 0, 0);
    lv_obj_set_scroll_dir(rail, LV_DIR_VER);
    ui_scrollbar_style(rail);
    lv_obj_add_flag(rail, LV_OBJ_FLAG_SCROLLABLE);

    int icon_sz = px((float)L.item_h * 0.32f);
    for (int i = 0; i < SIDE_COUNT; ++i) {
        bool on = (i == g_app->desk_side);
        int y = (L.item_first_y - L.side_top) + i * L.item_pitch;
        int x = L.item_x - L.side_x;
        /* Neutral fill: the selected entry is marked by the rainbow frame
         * only, not by a colour change of the button. */
        lv_obj_t *it = backdrop_liquid(rail, x, y, L.item_w, L.item_h,
                                       L.item_r, false);
        if (on) {
            g_side_focus_obj = it;
            /* The focus frame is reported by the page that owns the focus, not
             * by the sidebar; HOME reports it itself at the end of its build. */
        }
        lv_obj_add_flag(it, LV_OBJ_FLAG_CLICKABLE);
        if (g_app->ui.desk_side_count < 8)
            g_app->ui.desk_side[g_app->ui.desk_side_count++] = it;
        lv_obj_add_event_cb(it, on_side_clicked, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);

        int ix = COMPACT ? (L.item_w - icon_sz) / 2
                         : px((float)L.item_w * 0.135f);
        int iy = (L.item_h - icon_sz) / 2;
        int lum = backdrop_surface_luma(it);
        adaptive_icon(it, ix, iy, icon_sz, SIDE_ICONS[i], lum);

        if (!COMPACT) {
            int lx = px((float)L.item_w * 0.285f);
            const lv_font_t *lf = L.side_w < 220 ? F_SM : F_MD;
            adaptive_label(it, SIDE_LABELS[i], lf, lx, 0,
                           L.item_w - lx - px(10.0f), L.item_h,
                           LV_TEXT_ALIGN_LEFT, 0, lum, 255);
        }
    }
    if (g_side_focus_obj) {
        lv_obj_update_layout(rail);
        ui_scroll_into_view(g_side_focus_obj, false);
    }
}

/* ───────────────────────── header ───────────────────────── */

static int text_width(lv_obj_t *parent, const char *text,
                      const lv_font_t *font)
{
    (void)parent;
    lv_obj_t *probe = lv_label_create(lv_screen_active());
    lv_obj_remove_style_all(probe);
    lv_obj_set_style_text_font(probe, font, 0);
    lv_label_set_text(probe, text ? tr(text) : "");
    lv_obj_update_layout(probe);
    int w = lv_obj_get_width(probe);
    lv_obj_delete(probe);
    return w;
}

static int text_width_ls(const char *text, const lv_font_t *font, int ls)
{
    lv_point_t sz = {0, 0};
    lv_txt_get_size(&sz, text, font, ls, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    return sz.x;
}

static lv_obj_t *hspacer(lv_obj_t *parent, int w)
{
    lv_obj_t *o = lv_obj_create(parent);
    lv_obj_remove_style_all(o);
    lv_obj_set_size(o, w, 1);
    lv_obj_set_style_bg_opa(o, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(o, LV_OBJ_FLAG_SCROLLABLE |
                          LV_OBJ_FLAG_CLICKABLE);
    return o;
}

static void on_status_clicked(lv_event_t *e);

static void status_bind_tap(lv_obj_t *o, App *app)
{
    if (!o || !app) return;
    lv_obj_add_flag(o, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(o, on_status_clicked, LV_EVENT_CLICKED, app);
}

static void status_add(App *app, lv_obj_t *o, int kind)
{
    if (!app || !o) return;
    if (app->ui.status_item_count >= 5) return;
    app->ui.status_items[app->ui.status_item_count] = o;
    app->ui.status_kinds[app->ui.status_item_count] = kind;
    app->ui.status_item_count++;
    status_bind_tap(o, app);
}

static void on_status_clicked(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (!app) return;
    lv_obj_t *target = lv_event_get_target(e);
    int kind = STATUS_WIFI;
    for (int i = 0; i < app->ui.status_item_count; i++) {
        if (app->ui.status_items[i] == target) {
            kind = app->ui.status_kinds[i];
            break;
        }
    }
    app->status_on_bar = false;
    if (kind == STATUS_BATTERY || kind == STATUS_VOLUME)
        app_open_control_center_view(app, kind);
    else
        app_open_control_center(app);
    audio_play(SND_NAV_STRONG);
}

static void on_search_tap(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (!app) return;
    app->modal = MODAL_SEARCH;
    app->search_buf[0] = '\0';
    app->search_focus = 0;
    ui_set_input_active(true);
    ui_build_modal(app);
    audio_play(SND_NAV_STRONG);
}

static lv_obj_t *status_text(lv_obj_t *parent, const char *text,
                             const lv_font_t *font, int luma)
{
    int tw = text_width(parent, text, font) + 2;
    lv_obj_t *w = lv_obj_create(parent);
    lv_obj_remove_style_all(w);
    lv_obj_set_size(w, tw, L.header_h);
    lv_obj_set_style_bg_opa(w, LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(w, 8, 0);
    lv_obj_remove_flag(w, LV_OBJ_FLAG_SCROLLABLE);
    LabelStyle st = style_for_luma(luma);
    if (st.shadow)
        label_raw(w, text, font, st.sh_color, st.sh_opa, 0, px(1.0f * FS), tw,
                  L.header_h, LV_TEXT_ALIGN_LEFT, 0);
    label_raw(w, text, font, st.color, 255, 0, 0, tw, L.header_h,
              LV_TEXT_ALIGN_LEFT, 0);
    return w;
}

static lv_obj_t *status_icon(lv_obj_t *parent, int size, int id, int luma,
                             lv_obj_t **out_img, lv_obj_t **out_slash)
{
    lv_obj_t *w = lv_obj_create(parent);
    lv_obj_remove_style_all(w);
    lv_obj_set_size(w, size + 2, L.header_h);
    lv_obj_set_style_bg_opa(w, LV_OPA_TRANSP, 0);
    lv_obj_set_style_radius(w, 8, 0);
    lv_obj_remove_flag(w, LV_OBJ_FLAG_SCROLLABLE);
    int y = (L.header_h - size) / 2;
    LabelStyle st = style_for_luma(luma);
    uint32_t base = st.light_text ? st.color : 0xFF1E2C47;
    if (st.light_text) {
        lv_obj_t *sh = art_icon(w, size, id);
        if (sh) {
            lv_obj_set_pos(sh, 0, y + px(1.0f * FS));
            lv_obj_set_style_image_recolor(sh, lv_color_hex(0xFF000000), 0);
            lv_obj_set_style_image_recolor_opa(sh, LV_OPA_COVER, 0);
            lv_obj_set_style_image_opa(sh, 90, 0);
        }
    }
    lv_obj_t *im = art_icon(w, size, id);
    if (im) {
        lv_obj_set_pos(im, 0, y);
        icon_look(im, base, 255, true);
    }
    lv_obj_t *slash = NULL;
    if (out_slash) {
        slash = art_icon(w, size, ICON_SLASH);
        if (slash) {
            lv_obj_set_pos(slash, 0, y);
            icon_look(slash, base, 255, true);
        }
        *out_slash = slash;
    }
    if (out_img) *out_img = im;
    return w;
}

static uint32_t status_base_color(void)
{
    LabelStyle st = style_for_luma(g_st_luma);
    return st.light_text ? st.color : 0xFF1E2C47;
}

static bool status_bt_connected(const App *app)
{
    if (!app) return false;
    for (int i = 0; i < app->bt.count; i++)
        if (app->bt.items[i].connected) return true;
    return false;
}

static void status_set_slash(lv_obj_t *slash, bool off)
{
    if (!slash || !lv_obj_is_valid(slash)) return;
    if (off) lv_obj_remove_flag(slash, LV_OBJ_FLAG_HIDDEN);
    else lv_obj_add_flag(slash, LV_OBJ_FLAG_HIDDEN);
}

static void status_apply_colors(App *app)
{
    if (!app) return;
    uint32_t base = status_base_color();
    uint32_t dim = PAL.icon_dim;
    lv_opa_t wifi_opa = app->sys.wifi < 0 ? 140 : 255;
    uint32_t wifi_c = app->sys.wifi == 1 ? base : dim;
    if (g_st_wifi_icon && lv_obj_is_valid(g_st_wifi_icon)) {
        icon_look(g_st_wifi_icon, wifi_c, wifi_opa, true);
    }
    if (g_st_wifi_slash && lv_obj_is_valid(g_st_wifi_slash)) {
        icon_look(g_st_wifi_slash, wifi_c, wifi_opa, true);
        status_set_slash(g_st_wifi_slash, !app->wifi.enabled);
    }
    uint32_t bt_c = status_bt_connected(app) ? base : dim;
    if (g_st_bt_icon && lv_obj_is_valid(g_st_bt_icon)) {
        icon_look(g_st_bt_icon, bt_c, app->bt.available ? 255 : 120, true);
    }
    if (g_st_bt_slash && lv_obj_is_valid(g_st_bt_slash)) {
        icon_look(g_st_bt_slash, bt_c, app->bt.available ? 255 : 120, true);
        status_set_slash(g_st_bt_slash, !app->bt.enabled);
    }
    int vol = app->sysvol.percent;
    bool vol_muted = !app->sysvol.available || app->sysvol.muted || vol <= 0;
    uint32_t vol_c = vol_muted ? dim : base;
    if (g_st_volume_icon && lv_obj_is_valid(g_st_volume_icon)) {
        icon_look(g_st_volume_icon, vol_c, app->sysvol.available ? 255 : 120, true);
    }
    if (g_st_volume_label && lv_obj_is_valid(g_st_volume_label)) {
        int val = vol_muted ? 0 : vol;
        if (val != g_st_volume_value) {
            char buf[16];
            g_st_volume_value = val;
            if (!app->sysvol.available) snprintf(buf, sizeof(buf), "--");
            else snprintf(buf, sizeof(buf), "%d%%", val);
            lv_label_set_text(g_st_volume_label, buf);
        }
        lv_obj_set_style_text_color(g_st_volume_label,
                                    lv_color_hex(PAL.text), 0);
    }
    if (g_st_batt_icon && lv_obj_is_valid(g_st_batt_icon)) {
        bool full = app->sys.full || app->sys.battery >= 100;
        bool charging = app->sys.plugged && !full;
        uint32_t c = full ? PAL.success : base;
        lv_opa_t opa = app->sys.battery < 0 ? 140 : 255;
        icon_look(g_st_batt_icon, c, opa, true);
        if (g_st_batt_fill && lv_obj_is_valid(g_st_batt_fill)) {
            int pct = app->sys.battery;
            if (pct < 0) pct = 0;
            if (pct > 100) pct = 100;
            lv_obj_set_style_bg_color(g_st_batt_fill, lv_color_hex(c), 0);
            lv_obj_set_style_bg_opa(g_st_batt_fill, opa, 0);
            int fw = (g_st_batt_fill_maxw * pct + 50) / 100;
            if (pct > 0 && fw < 2) fw = 2;
            if (fw <= 0) {
                lv_obj_add_flag(g_st_batt_fill, LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_obj_remove_flag(g_st_batt_fill, LV_OBJ_FLAG_HIDDEN);
                lv_obj_set_width(g_st_batt_fill, fw);
            }
        }
        if (g_st_batt_bolt && lv_obj_is_valid(g_st_batt_bolt)) {
            bool hidden = lv_obj_has_flag(g_st_batt_bolt, LV_OBJ_FLAG_HIDDEN);
            if (charging) {
                if (hidden)
                    lv_obj_remove_flag(g_st_batt_bolt, LV_OBJ_FLAG_HIDDEN);
                icon_look(g_st_batt_bolt, PAL.success, opa, true);
            } else if (!hidden) {
                lv_obj_add_flag(g_st_batt_bolt, LV_OBJ_FLAG_HIDDEN);
            }
        }
    }
}

static void build_title(Rect r)
{
    if (r.hidden || r.w < 24) return;
    const ThemeStyle *ts = theme_style();
    int title_ls = px(ts->type.title_tracking * FS);
    const char *title = (g_frame_title && *g_frame_title)
                            ? tr(g_frame_title) : "TAIJI GAME DESKTOP";
    bool compact = (H < 800);
    const lv_font_t *font = compact ? F_MD : F_LG;
    int tw = text_width_ls(title, font, title_ls);
    if (tw > r.w) { font = compact ? F_SM : F_MD; tw = text_width_ls(title, font, title_ls); }
    if (tw > r.w) { font = F_SM; tw = text_width_ls(title, font, title_ls); }
    int x = r.x, w = tw < r.w ? tw : r.w;
    if (r.anchor == SLOT_ANCHOR_CENTER) x = r.x + (r.w - w) / 2;
    else if (r.anchor == SLOT_ANCHOR_RIGHT) x = r.x + r.w - w;
    int lum = backdrop_luma_at(x, r.y, w + 2, r.h, true);
    adaptive_label(ROOT, title, font, x, r.y, w, r.h,
                   r.anchor == SLOT_ANCHOR_CENTER ? LV_TEXT_ALIGN_CENTER
                   : r.anchor == SLOT_ANCHOR_RIGHT ? LV_TEXT_ALIGN_RIGHT
                                                   : LV_TEXT_ALIGN_LEFT,
                   title_ls, lum, 255);
}

static void build_search(Rect r)
{
    if (r.hidden || r.w < 24) return;
    int ph = min_i(r.h, clamp_i(px(H * 0.062f), 26, 60));
    int py = r.y + (r.h - ph) / 2;
    lv_obj_t *search = glass(ROOT, r.x, py, r.w, ph, ph / 2, 64, GLASS_PILL);
    int mag = clamp_i(px(H * 0.022f), 11, 22);
    int inset = px((float)ph * 0.36f);
    int sl = backdrop_surface_luma(search);
    adaptive_icon(search, inset, (ph - mag) / 2, mag, ICON_SEARCH, sl);
    adaptive_label(search, "搜索游戏", F_MD, inset + mag + px(12.0f), 0,
                   r.w - inset - mag - px(20.0f), ph,
                   LV_TEXT_ALIGN_LEFT, 0, sl, 255);
    lv_obj_add_flag(search, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(search, on_search_tap, LV_EVENT_CLICKED, g_app);
}

void ui_glass_status_reset(void)
{
    g_st_clock = g_st_batt = NULL;
    g_st_wifi_icon = g_st_bt_icon = g_st_batt_icon = NULL;
    g_st_batt_fill = NULL;
    g_st_batt_fill_maxw = 0;
    g_st_batt_bolt = NULL;
    g_st_wifi_slash = g_st_bt_slash = NULL;
    g_st_volume_icon = g_st_volume_label = NULL;
    g_st_volume_value = -1;
}

void ui_glass_status_get(UiGlassStatusRefs *out)
{
    if (!out) return;
    out->clock = g_st_clock;
    out->batt = g_st_batt;
    out->wifi_icon = g_st_wifi_icon;
    out->bt_icon = g_st_bt_icon;
    out->batt_icon = g_st_batt_icon;
    out->batt_fill = g_st_batt_fill;
    out->batt_fill_maxw = g_st_batt_fill_maxw;
    out->batt_bolt = g_st_batt_bolt;
    out->wifi_slash = g_st_wifi_slash;
    out->bt_slash = g_st_bt_slash;
    out->volume_icon = g_st_volume_icon;
    out->volume_label = g_st_volume_label;
    out->volume_value = g_st_volume_value;
}

void ui_glass_status_set(const UiGlassStatusRefs *in)
{
    if (!in) return;
    g_st_clock = in->clock;
    g_st_batt = in->batt;
    g_st_wifi_icon = in->wifi_icon;
    g_st_bt_icon = in->bt_icon;
    g_st_batt_icon = in->batt_icon;
    g_st_batt_fill = in->batt_fill;
    g_st_batt_fill_maxw = in->batt_fill_maxw;
    g_st_batt_bolt = in->batt_bolt;
    g_st_wifi_slash = in->wifi_slash;
    g_st_bt_slash = in->bt_slash;
    g_st_volume_icon = in->volume_icon;
    g_st_volume_label = in->volume_label;
    g_st_volume_value = in->volume_value;
}

static void build_status(Rect r)
{
    ui_glass_status_reset();
    if (r.hidden || r.w < 24) return;

    char clock_s[16] = "--:--";
    time_t t = time(NULL);
    struct tm tmv;
    if (localtime_r(&t, &tmv)) strftime(clock_s, sizeof(clock_s), "%H:%M", &tmv);

    const SystemStatus *sys = &g_app->sys;
    char batt_s[16] = "--";
    if (sys->battery >= 0 && sys->battery <= 100)
        snprintf(batt_s, sizeof(batt_s), "%d%%", sys->battery);

    /* Status glyphs sit next to a full-height clock label; keep them at a
     * similar optical size (and let them grow with the UI zoom). */
    bool boost_status = (W >= 900 && H < 800);
    int icon_sz = clamp_i((int)lroundf((float)px(H * 0.040f) * FS), 20, 78);
    if (boost_status) icon_sz = clamp_i(icon_sz * 5 / 4, 25, 100);
    int gi = clamp_i(px(W * 0.0060f), 2, 10);
    int gg = clamp_i(px(W * 0.0180f), 4, 22);
    /* The readout font shrinks before any item is removed: 4:3/3:2 panels
     * must show exactly the same clock, icons and percentages as 16:9. */
    lv_font_t *sf = boost_status ? FONT_MD : F_HDR;
    int tw_clock, tw_batt, tw_vol;
    bool show_batt_pct = true;
    bool show_vol_pct = true;
    int iw = icon_sz + 2;
    /* Status icon scale rule: Wi-Fi / Bluetooth / volume all use icon_sz;
     * battery is the same baseline plus 16.  Scale the whole cluster only by
     * changing icon_sz so their relative sizes stay stable. */
    int batt_sz = icon_sz + 16;
    int batt_iw = batt_sz + 2;
    int vol_w;
#define ST_MEASURE() do { \
        tw_clock = text_width(ROOT, "88:88", sf) + 2; \
        tw_batt = show_batt_pct ? text_width(ROOT, "100%", sf) + 2 : 0; \
        tw_vol = text_width(ROOT, "100%", sf) + 2; \
        vol_w = iw + (show_vol_pct ? gi + tw_vol : 0); \
    } while (0)
    ST_MEASURE();
    const ComponentStyle *cs = &theme_style()->comp;

    /* Shrink the gaps until clock + Wi-Fi + Bluetooth + volume + battery fit. */
#define ST_NEED() ((cs->status_clock ? tw_clock : 0) + \
    (cs->status_wifi ? ((cs->status_clock ? gg : 0) + iw + gi + iw) : 0) + \
    (cs->status_volume ? (((cs->status_clock || cs->status_wifi) ? gg : 0) + vol_w) : 0) + \
    (cs->status_battery ? (((cs->status_clock || cs->status_wifi || cs->status_volume) ? gg : 0) + \
                           batt_iw + (show_batt_pct ? gi + tw_batt : 0)) : 0))
    int need = ST_NEED();
    if (need > r.w && FONT_SM) {
        sf = FONT_SM;
        ST_MEASURE();
        need = ST_NEED();
    }
    if (need > r.w && FONT_XS) {
        sf = FONT_XS;
        ST_MEASURE();
        need = ST_NEED();
    }
    while (need > r.w && gg > 3) {
        gg--;
        need = ST_NEED();
    }
    while (need > r.w && gi > 1) {
        gi--;
        need = ST_NEED();
    }
    /* The cluster is right-anchored and clipped by its slot.  On a narrow
     * 3:2 panel (960 px) the fixed icon size made it wider than the slot and
     * cut the first clock digit ("0:19" instead of "20:19").  Shrink the
     * glyphs a little before dropping any readout. */
    while (need > r.w && icon_sz > 20) {
        icon_sz -= 2;
        iw = icon_sz + 2;
        batt_sz = icon_sz + 16;
        batt_iw = batt_sz + 2;
        vol_w = iw + (show_vol_pct ? gi + tw_vol : 0);
        need = ST_NEED();
    }
    if (need > r.w) {
        /* Last resort: keep clock + all icons, drop the redundant percentages
         * (battery % is already gated by the slot width). */
        show_vol_pct = false;
        vol_w = iw;
        need = ST_NEED();
    }
    if (need > r.w) {
        show_batt_pct = false;
        tw_batt = 0;
        need = ST_NEED();
    }
#undef ST_NEED

    lv_obj_t *st = lv_obj_create(ROOT);
    lv_obj_remove_style_all(st);
    lv_obj_set_pos(st, r.x, r.y);
    lv_obj_set_size(st, r.w, r.h);
    lv_obj_set_style_bg_opa(st, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(st, LV_FLEX_FLOW_ROW);
    /* The status cluster always hugs the window's right edge, whatever the
     * theme's slot anchor says. */
    bool align_right = r.anchor == SLOT_ANCHOR_RIGHT ||
                       (r.x + r.w / 2 > W / 2);
    lv_obj_set_flex_align(st,
                          r.anchor == SLOT_ANCHOR_CENTER && !align_right
                              ? LV_FLEX_ALIGN_CENTER
                              : align_right ? LV_FLEX_ALIGN_END
                                            : LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(st, 0, 0);
    lv_obj_remove_flag(st, LV_OBJ_FLAG_SCROLLABLE);
    status_bind_tap(st, g_app);

    int stl = backdrop_luma_at(r.x, r.y, r.w, r.h, true);
    g_st_luma = stl;
    if (cs->status_clock) {
        lv_obj_t *w = status_text(st, clock_s, sf, stl);
        status_add(g_app, w, STATUS_CLOCK);
        g_st_clock = lv_obj_get_child(w, -1);
    }
    if (cs->status_wifi) {
        if (cs->status_clock) hspacer(st, gg);
        lv_obj_t *w = status_icon(st, icon_sz, ICON_WIFI, stl,
                                  &g_st_wifi_icon, &g_st_wifi_slash);
        status_add(g_app, w, STATUS_WIFI);
        hspacer(st, gi);
        lv_obj_t *b = status_icon(st, icon_sz, ICON_BLUETOOTH, stl,
                                  &g_st_bt_icon, &g_st_bt_slash);
        status_add(g_app, b, STATUS_WIFI);
    }
    if (cs->status_volume) {
        if (cs->status_clock || cs->status_wifi) hspacer(st, gg);
        char vol_s[16];
        int vol = g_app->sysvol.percent;
        bool muted = !g_app->sysvol.available || g_app->sysvol.muted || vol <= 0;
        if (!g_app->sysvol.available) snprintf(vol_s, sizeof(vol_s), "--");
        else snprintf(vol_s, sizeof(vol_s), "%d%%", muted ? 0 : vol);
        lv_obj_t *vw = lv_obj_create(st);
        lv_obj_remove_style_all(vw);
        lv_obj_set_size(vw, vol_w, L.header_h);
        lv_obj_set_style_bg_opa(vw, LV_OPA_TRANSP, 0);
        lv_obj_remove_flag(vw, LV_OBJ_FLAG_SCROLLABLE | LV_OBJ_FLAG_CLICKABLE);
        status_icon(vw, icon_sz, ICON_SPEAKER, stl, &g_st_volume_icon, NULL);
        LabelStyle vst = style_for_luma(stl);
        int vline = lv_font_get_line_height(sf);
        int vy = (L.header_h - vline) / 2;
        if (show_vol_pct) {
            if (vst.shadow) {
                label_raw(vw, vol_s, sf, vst.sh_color, vst.sh_opa,
                          iw + gi, vy + px(1.0f * FS), tw_vol, vline,
                          LV_TEXT_ALIGN_LEFT, 0);
            }
            g_st_volume_label = label_raw(vw, vol_s, sf, vst.color, 255,
                                          iw + gi, vy, tw_vol, vline,
                                          LV_TEXT_ALIGN_LEFT, 0);
        } else {
            g_st_volume_label = NULL;
        }
        status_add(g_app, vw, STATUS_VOLUME);
    }
    if (cs->status_battery) {
        if (cs->status_clock || cs->status_wifi || cs->status_volume)
            hspacer(st, gg);
        lv_obj_t *w = status_icon(st, batt_sz, ICON_BATTERY, stl,
                                  &g_st_batt_icon, NULL);
        if (w) {
            int fy = (L.header_h - batt_sz) / 2 +
                     (int)lroundf((float)batt_sz * 10.4f / 24.0f);
            int fx = (int)lroundf((float)batt_sz * 4.8f / 24.0f);
            int fw = (int)lroundf((float)batt_sz * 11.2f / 24.0f);
            int fh = (int)lroundf((float)batt_sz * 4.2f / 24.0f);
            int fr = (int)lroundf((float)batt_sz * 1.0f / 24.0f);
            if (fw < 2) fw = 2;
            if (fh < 2) fh = 2;
            if (fr < 1) fr = 1;
            g_st_batt_fill = lv_obj_create(w);
            if (g_st_batt_fill) {
                lv_obj_remove_style_all(g_st_batt_fill);
                lv_obj_remove_flag(g_st_batt_fill,
                                   LV_OBJ_FLAG_SCROLLABLE |
                                   LV_OBJ_FLAG_CLICKABLE);
                lv_obj_set_pos(g_st_batt_fill, fx, fy);
                lv_obj_set_size(g_st_batt_fill, fw, fh);
                lv_obj_set_style_radius(g_st_batt_fill, fr, 0);
                lv_obj_set_style_bg_opa(g_st_batt_fill, 255, 0);
                lv_obj_set_style_border_width(g_st_batt_fill, 0, 0);
                g_st_batt_fill_maxw = fw;
            }
            int bolt_y = (L.header_h - batt_sz) / 2;
            g_st_batt_bolt = art_icon(w, batt_sz, ICON_BOLT);
            if (g_st_batt_bolt) {
                lv_obj_set_pos(g_st_batt_bolt, 0, bolt_y);
                lv_obj_add_flag(g_st_batt_bolt, LV_OBJ_FLAG_HIDDEN);
                lv_obj_remove_flag(g_st_batt_bolt,
                                   LV_OBJ_FLAG_CLICKABLE |
                                   LV_OBJ_FLAG_SCROLLABLE);
            }
        }
        status_add(g_app, w, STATUS_BATTERY);
        if (show_batt_pct) {
            hspacer(st, gi);
            lv_obj_t *bw = status_text(st, batt_s, sf, stl);
            status_bind_tap(bw, g_app);
            g_st_batt = lv_obj_get_child(bw, -1);
        }
    }
    status_apply_colors(g_app);
}

void ui_glass_status_tick(App *app)
{
    if (!app) return;
    char clock_s[16] = "--:--";
    time_t t = time(NULL);
    struct tm tmv;
    if (localtime_r(&t, &tmv)) strftime(clock_s, sizeof(clock_s), "%H:%M", &tmv);
    if (g_st_clock && lv_obj_is_valid(g_st_clock)) {
        lv_label_set_text(g_st_clock, clock_s);
        /* Self-heal a container measured with an older font/scale: only
         * widen, so the right-aligned flex row keeps its position. */
        lv_obj_t *holder = lv_obj_get_parent(g_st_clock);
        if (holder && lv_obj_is_valid(holder)) {
            lv_font_t *cf = (lv_font_t *)lv_obj_get_style_text_font(g_st_clock, 0);
        if (!cf) cf = F_HDR;
        int need = text_width(holder, clock_s, cf) + 2;
            if (lv_obj_get_width(holder) < need) lv_obj_set_width(holder, need);
            if (lv_obj_get_width(g_st_clock) < need)
                lv_obj_set_width(g_st_clock, need);
        }
    }
    if (g_st_batt && lv_obj_is_valid(g_st_batt)) {
        char batt_s[16] = "--";
        if (app->sys.battery >= 0 && app->sys.battery <= 100)
            snprintf(batt_s, sizeof(batt_s), "%d%%", app->sys.battery);
        lv_label_set_text(g_st_batt, batt_s);
        /* 99% -> 100% grows the string by one glyph; widen the holder so the
         * text is never clipped by the width measured at build time. */
        lv_obj_t *holder = lv_obj_get_parent(g_st_batt);
        if (holder && lv_obj_is_valid(holder)) {
            lv_font_t *bf = (lv_font_t *)lv_obj_get_style_text_font(g_st_batt, 0);
            if (!bf) bf = F_HDR;
            int need = text_width(holder, batt_s, bf) + 2;
            if (lv_obj_get_width(holder) < need)
                lv_obj_set_width(holder, need);
            if (lv_obj_get_width(g_st_batt) < need)
                lv_obj_set_width(g_st_batt, need);
        }
    }
    status_apply_colors(app);
}

/* ───────────────────────── cards ───────────────────────── */

/* The desktop home is laid out in physical pixels (W/H already include the
 * panel scale), unlike the framed pages which use the virtual layout and the
 * ui_image()/ui_rect() scaling helpers.  Creating cover images through
 * ui_image() here applied the base scale a second time, making the bitmap
 * larger than its card so the right/bottom of the box art was clipped. */
static bool draw_home_cover(lv_obj_t *parent, const char *path,
                            int x, int y, int w, int h)
{
    if (!path || !*path || !file_exists(path)) return false;
    char *src = ui_img_src(path);
    if (!src) return false;
    lv_obj_t *img = lv_image_create(parent);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_remove_style_all(img);
    lv_obj_set_pos(img, x, y);
    lv_obj_set_size(img, w, h);
    lv_image_set_src(img, src);
    lv_image_set_inner_align(img, LV_IMAGE_ALIGN_CONTAIN);
    free(src);
    return true;
}

static float home_cover_aspect(Game *g);

static lv_obj_t *draw_home_card(Game *game, int gi, int cell_x, int cell_w,
                                int row_y, int row_h, bool focused)
{
    if (!game) return NULL;
    const char *name = game_name(game);
    float ar = home_cover_aspect(game);
    int w = (int)lroundf((float)row_h * ar);
    int h = row_h;
    if (w > cell_w) {
        w = cell_w;
        h = (int)lroundf((float)w / (ar > 0.01f ? ar : 1.0f));
    }
    if (w < 1) w = 1;
    if (h < 1) h = 1;
    int x = cell_x + (cell_w - w) / 2;
    int y = row_y + (row_h - h) / 2;
    int radius = clamp_i(px((float)h * 0.065f), 12, 28);
    lv_obj_t *c = lv_obj_create(ROOT);
    lv_obj_remove_style_all(c);
    lv_obj_set_pos(c, x, y);
    lv_obj_set_size(c, w, h);
    lv_obj_set_style_radius(c, radius, 0);
    lv_obj_set_style_clip_corner(c, true, 0);
    lv_obj_set_style_bg_color(c, lv_color_hex(0xFF101827), 0);
    lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
    lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(c, on_card_clicked, LV_EVENT_CLICKED,
                        (void *)(intptr_t)gi);
    lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_border_width(c, 0, 0);
    lv_obj_set_style_shadow_width(c, px(H * 0.016f), 0);
    lv_obj_set_style_shadow_offset_y(c, px(H * 0.006f), 0);
    lv_obj_set_style_shadow_color(c, lv_color_hex(0xFF1C2C47), 0);
    lv_obj_set_style_shadow_opa(c, focused ? 115 : 95, 0);

    if (!draw_home_cover(c, game_cover_path(game), 0, 0, w, h))
        art_cover(c, 0, 0, w, h, gi % 8);

    /* Big-cover home style: one centered title line under each cover.
     * Pinned games carry a small lock icon right after their title. */
    int lh1 = lv_font_get_line_height(F_SM);
    int cap_y = row_y + row_h + px(7.0f);
    int lum = backdrop_luma_at(cell_x, cap_y, cell_w, lh1 + 4, true);
    if (game->fixed) {
        int isz = clamp_i(px((float)lh1 * 0.78f), 12, 26);
        int gap = px(4.0f);
        const char *trname = tr(name);
        int tw = text_width(ROOT, trname, F_SM);
        int max_tw = cell_w - isz - gap - px(6.0f);
        if (max_tw < 20) max_tw = 20;
        if (tw > max_tw) tw = max_tw;
        int total = tw + gap + isz;
        int tx = cell_x + (cell_w - total) / 2;
        if (tx < cell_x) tx = cell_x;
        adaptive_label(ROOT, name, F_SM, tx, cap_y, tw, lh1 + 2,
                       LV_TEXT_ALIGN_CENTER, 0, lum, 255);
        int iy = cap_y + (lh1 - isz) / 2;
        adaptive_icon(ROOT, tx + tw + gap, iy, isz, ICON_LOCK, lum);
    } else {
        adaptive_label(ROOT, name, F_SM, cell_x, cap_y, cell_w, lh1 + 2,
                       LV_TEXT_ALIGN_CENTER, 0, lum, 255);
    }
    if (focused) ui_report_focus_widget(c);
    return c;
}

static float home_cover_aspect(Game *g)
{
    if (g && g->cover_aspect > 0.01f)
        return clamp_f(g->cover_aspect, 0.55f, 1.85f);
    float ar = (float)L.card_w / (float)(L.card_h > 0 ? L.card_h : 1);
    if (g && g->cover_path && g->cover_path[0] && file_exists(g->cover_path)) {
        char *src = ui_img_src(g->cover_path);
        lv_image_header_t hdr;
        if (src && lv_image_decoder_get_info(src, &hdr) == LV_RESULT_OK &&
            hdr.w > 0 && hdr.h > 0)
            ar = (float)hdr.w / (float)hdr.h;
        free(src);
    }
    ar = clamp_f(ar, 0.55f, 1.85f);
    if (g) g->cover_aspect = ar;
    return ar;
}

static void draw_home_grid_row(int sec, int start_index, int n, int y, int ch,
                               int cell_w, int col_gap)
{
    if (n <= 0) return;
    if (n > 16) n = 16;
    for (int i = 0; i < n; i++) {
        int gi = start_index + i;
        Game *g = ui_glass_home_section_game(g_app, sec, gi);
        if (!g) break;
        int lib_index = (int)(g - g_app->library.games);
        int cell_x = L.main_x + i * (cell_w + col_gap);
        bool focused = (g_app->home_section == sec &&
                        g_app->home_focus == gi);
        lv_obj_t *card = draw_home_card(g, lib_index, cell_x, cell_w, y, ch,
                                        focused);
        if (card && g_home_cards_n < HOME_VISIBLE_CARD_MAX) {
            int n = g_home_cards_n++;
            g_home_cards_obj[n] = card;
            g_home_cards_sec[n] = sec;
            g_home_cards_idx[n] = gi;
        }
    }
}

static void build_home_sections(void)
{
    bool compact = (H < 800);
    lv_font_t *empty_font = compact ? F_LG : F_XL;
    int min_gap = clamp_i(px(W * 0.012f), 10, 32);
    g_home_cards_n = 0;
    int fixed_count = ui_glass_home_section_count(g_app, 0);
    int all_count = ui_glass_home_section_count(g_app, 1);
    const int cols = 4;
    g_home_cols = cols;

    int cap_h = lv_font_get_line_height(F_SM) + px(10.0f);
    int row_gap = px(H * 0.016f);
    int avail_h = L.chip_y - L.grid_y - px(H * 0.010f);

    if (fixed_count == 0 && all_count == 0) {
        int eh = lv_font_get_line_height(empty_font) + 8;
        adaptive_label(ROOT, "还没有游戏", empty_font, L.main_x,
                       L.grid_y + (avail_h - eh) / 2, L.main_w, eh,
                       LV_TEXT_ALIGN_CENTER, 0, 200, 255);
        return;
    }

    int show_fixed = fixed_count > 0;
    int fixed_rows = show_fixed ? 1 : 0;
    int total_all_rows = all_count > 0 ? (all_count + cols - 1) / cols : 0;
    /* Pinned games live in the first row of the same scrollable grid as the
     * rest of the library: they scroll away with the content and are never
     * drawn as a separate sticky row. */
    int total_rows = fixed_rows + total_all_rows;
    int view_rows = total_rows > 2 ? 2 : total_rows;
    if (view_rows < 1) view_rows = 1;
    int base_h = view_rows > 1 ? (view_rows - 1) * row_gap : 0;
    int ch = (avail_h - base_h - view_rows * cap_h) / view_rows;
    if (ch < 80) ch = 80;
    int cell_w = (L.main_w - (cols - 1) * min_gap) / cols;
    if (cell_w < 40) cell_w = 40;
    if (ch > cell_w) ch = cell_w;

    if (ch != g_home_cover_h) {
        art_cover_cache_reset();
        g_home_cover_w = ch;
        g_home_cover_h = ch;
    }

    int focus_row = 0;
    if (show_fixed && g_app->home_section == 0)
        focus_row = 0;
    else if (g_app->home_section == 1)
        focus_row = fixed_rows + g_app->home_focus / cols;
    int max_scroll = total_rows > view_rows ? total_rows - view_rows : 0;
    if (focus_row < g_home_grid_scroll_row)
        g_home_grid_scroll_row = focus_row;
    else if (focus_row >= g_home_grid_scroll_row + view_rows)
        g_home_grid_scroll_row = focus_row - view_rows + 1;
    if (g_home_grid_scroll_row < 0) g_home_grid_scroll_row = 0;
    if (g_home_grid_scroll_row > max_scroll)
        g_home_grid_scroll_row = max_scroll;

    for (int vr = 0; vr < view_rows; vr++) {
        int content_row = g_home_grid_scroll_row + vr;
        if (content_row >= total_rows) break;
        int ry = L.grid_y + vr * (ch + cap_h + row_gap);
        if (show_fixed && content_row == 0) {
            if (g_app->home_section == 0) {
                int focus_fixed = g_app->home_focus;
                g_home_fixed_page_start = (focus_fixed / cols) * cols;
            }
            int max_start = ((fixed_count + cols - 1) / cols - 1) * cols;
            if (max_start < 0) max_start = 0;
            if (g_home_fixed_page_start > max_start)
                g_home_fixed_page_start = max_start;
            int n = fixed_count - g_home_fixed_page_start;
            if (n > cols) n = cols;
            draw_home_grid_row(0, g_home_fixed_page_start, n, ry, ch,
                               cell_w, min_gap);
        } else {
            int all_row = content_row - fixed_rows;
            int start = all_row * cols;
            if (start >= all_count) break;
            int n = all_count - start;
            if (n > cols) n = cols;
            draw_home_grid_row(1, start, n, ry, ch, cell_w, min_gap);
        }
    }
}

static void build_cards(void)
{
    if (g_app->desk_home) {
        build_home_sections();
        return;
    }
    int count = visible_count();
    int per_page = L.cols * L.rows;
    if (per_page < 1) per_page = 1;
    int focus_vis = g_app->home_focus;
    if (focus_vis < 0) focus_vis = 0;
    if (focus_vis >= count) focus_vis = count > 0 ? count - 1 : 0;
    int first = (focus_vis / per_page) * per_page;
    int last = min_i(first + per_page, count);
    int focus_game = visible_index_to_game(g_app, focus_vis);
    int cap_y_off = L.caption_gap;

    for (int vis = first; vis < last; ++vis) {
        int i = visible_index_to_game(g_app, vis);
        if (i < 0) continue;
        Game *game = &g_app->library.games[i];
        const char *name = game_name(game);
        const char *plat = platform_display(game->platform_id);
        int slot = vis - first;
        int col = slot % L.cols;
        int row = slot / L.cols;

        int x = L.main_x + col * (L.card_w + L.card_gap);
        int y = L.grid_y + row * L.row_pitch;

        lv_obj_t *c = lv_obj_create(ROOT);
        lv_obj_remove_style_all(c);
        lv_obj_set_pos(c, x, y);
        lv_obj_set_size(c, L.card_w, L.card_h);
        lv_obj_set_style_radius(c, L.card_r, 0);
        lv_obj_set_style_clip_corner(c, true, 0);
        lv_obj_set_style_bg_color(c, lv_color_hex(0xFF101827), 0);
        lv_obj_set_style_bg_opa(c, LV_OPA_COVER, 0);
        lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(c, on_card_clicked, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);
        lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);

        bool sel = (i == focus_game);
        /* The animated rainbow frame is the only focus indicator.  A static
         * accent border + white inner rim here made the selected card look
         * like it had an old blue outline. */
        lv_obj_set_style_border_width(c, 0, 0);
        lv_obj_set_style_shadow_width(c, px(H * 0.022f), 0);
        lv_obj_set_style_shadow_offset_y(c, px(H * 0.0075f), 0);
        lv_obj_set_style_shadow_color(c, lv_color_hex(0xFF1C2C47), 0);
        lv_obj_set_style_shadow_opa(c, sel ? 115 : 100, 0);

        /* Real cover when the scanner found one; otherwise the cached
         * generated art (8 variants keep every page inside the art cache). */
        if (!draw_home_cover(c, game_cover_path(game), 0, 0, L.card_w, L.card_h))
            art_cover(c, 0, 0, L.card_w, L.card_h, i % 8);

        /* Same content layout for every card.  Selecting a card only adds
         * the animated focus frame; it must not enlarge/relocate the title
         * and subtitle toward the bottom. */
        {
            int lh1 = lv_font_get_line_height(F_XL);
            int lh2 = plat[0] ? lv_font_get_line_height(F_XS) : 0;
            int ty = px((float)L.card_h * 0.300f);
            label_raw(c, name, F_XL, 0xFFFFFFFF, 255, px(12.0f), ty,
                      L.card_w - px(24.0f), lh1,
                      LV_TEXT_ALIGN_CENTER, px(2.0f * FS));
            if (plat[0])
                label_raw(c, plat, F_XS, 0xFFFFFFFF, 200, px(12.0f),
                          ty + lh1 + px(3.0f * FS),
                          L.card_w - px(24.0f), lh2,
                          LV_TEXT_ALIGN_CENTER, 0);
        }
        if (sel) ui_report_focus_widget(c);

        int cy = y + L.card_h + cap_y_off;
        int cl = backdrop_luma_at(x, cy, L.card_w, L.caption_h, true);
        adaptive_label(ROOT, name, F_SM, x, cy,
                       L.card_w, L.caption_h,
                       LV_TEXT_ALIGN_CENTER, 0, cl, 255);
    }
}

/* ───────────────────────── platform chips ───────────────────────── */

static void build_chips(void)
{
    int active = platform_filter(g_app);
    if (active < 0) {
        Game *fg = visible_game(g_app, g_app->home_focus);
        if (fg) active = platform_index_of(fg->platform_id);
    }

    int nplat = g_app->library.platform_count;
    int gap = px(W * 0.0150f);
    int dot = clamp_i(px(8.0f * FS), 5, 12);
    int dot_gap = px(H * 0.0069f);

    /* If every platform cannot fit, let the chip rail scroll horizontally
     * instead of spilling over the sidebar. */
    int total = text_width(ROOT, "主页", F_SM) + px(6.0f);
    if (g_app->desk_home) total += dot + dot_gap;
    for (int i = 0; i < nplat; ++i) {
        const char *label = platform_chip_label(g_app->library.platforms[i].id);
        total += text_width(ROOT, label, F_SM) + px(6.0f);
        if (!g_app->desk_home && i == active) total += dot + dot_gap;
        total += gap;
    }
    bool overflow = total > L.main_w;

    int chl = backdrop_luma_at(L.main_x, L.chip_y, L.main_w, L.chip_h, true);
    lv_obj_t *row = lv_obj_create(ROOT);
    lv_obj_remove_style_all(row);
    lv_obj_set_pos(row, L.main_x, L.chip_y);
    lv_obj_set_size(row, L.main_w, L.chip_h);
    lv_obj_set_style_bg_opa(row, LV_OPA_TRANSP, 0);
    lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(row,
                          overflow ? LV_FLEX_ALIGN_START : LV_FLEX_ALIGN_END,
                          LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(row, gap, 0);
    if (overflow) {
        lv_obj_add_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_scroll_dir(row, LV_DIR_HOR);
        lv_obj_set_scrollbar_mode(row, LV_SCROLLBAR_MODE_OFF);
    } else {
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    }

    for (int k = 0; k <= nplat; ++k) {
        int idx = k - 1;
        bool on = idx < 0 ? g_app->desk_home :
                  (!g_app->desk_home && idx == active);
        const char *label = idx < 0 ? "主页" :
                            platform_chip_label(g_app->library.platforms[idx].id);
        lv_obj_t *chip = lv_obj_create(row);
        lv_obj_remove_style_all(chip);
        lv_obj_set_style_bg_opa(chip, LV_OPA_TRANSP, 0);
        lv_obj_set_size(chip, LV_SIZE_CONTENT, L.chip_h);
        lv_obj_set_flex_flow(chip, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(chip, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_set_style_pad_column(chip, dot_gap, 0);
        lv_obj_add_flag(chip, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(chip, on_chip_clicked, LV_EVENT_CLICKED,
                            (void *)(intptr_t)idx);
        lv_obj_remove_flag(chip, LV_OBJ_FLAG_SCROLLABLE);

        if (on) {
            lv_obj_t *d = circle(chip, 0, 0, dot, PAL.accent);
            lv_obj_remove_flag(d, LV_OBJ_FLAG_CLICKABLE);
        }

        int tw = text_width(row, label, F_SM) + px(6.0f);
        adaptive_label(chip, label, F_SM, 0, 0, tw, L.chip_h,
                       LV_TEXT_ALIGN_LEFT, 0, chl, 255);
    }
}

/* ───────────────────────── action bar ───────────────────────── */

static void on_bar_primary_clicked(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (!app) return;
    Game *game = visible_game(app, app->home_focus);
    if (!game) return;
    app_launch_game(app, game);
    audio_play(SND_ENTER);
}

static void build_action_bar(void)
{
    Game *game = visible_game(g_app, g_app->home_focus);
    const char *title = game ? game_name(game) : "";
    const char *plat = game ? platform_display(game->platform_id) : "";

    lv_obj_t *bar = glass(ROOT, L.bar_x, L.bar_y, L.bar_w, L.bar_h,
                          L.bar_r, 40, GLASS_BAR);

    /* Contents come from the shared component so the home bar and the bar on
     * every framed page are byte-for-byte the same layout. */
    const char *ctrl = backend_controller_name(&g_app->backend);
    UiCompBarContent bc = {
        .controller = ctrl,
        .left = (ctrl && *ctrl) ? ctrl : plat,
        .title = title,
        .primary_key = backend_button_confirm_label(&g_app->backend),
        .primary_text = "启动",
        .count = 0,
        .on_primary = on_bar_primary_clicked,
        .primary_user_data = g_app,
    };
    g_home_bar_title = NULL;
    ui_comp_bar_content(bar, &bc, &g_home_bar_title, NULL);
}

lv_obj_t *ui_glass_chip(lv_obj_t *parent, int x, int y, int w, int h, bool active)
{
    /* Every chip/button uses the liquid material, not only the sidebar. */
    lv_obj_t *c = backdrop_liquid(parent, ui_scale_x(x), ui_scale_y(y),
                                  ui_scale_x(w), ui_scale_y(h),
                                  ui_scale_y(h / 2), active);
    if (!c) return NULL;
    /* Inactive chips carry only the baked/shader rim.  A flat 1px border on
     * every side made them read as outlined buttons instead of Dock glass;
     * the accent border is kept solely as the focus indicator. */
    lv_obj_set_style_border_width(c, 0, 0);
    lv_obj_set_style_shadow_width(c, 0, 0);
    if (active && !ui_flat_mode()) {
        lv_obj_set_style_border_width(c, 2, 0);
        lv_obj_set_style_border_color(c, lv_color_hex(PAL.accent), 0);
        lv_obj_set_style_border_opa(c, 255, 0);
    }
    return c;
}

lv_obj_t *ui_glass_card(lv_obj_t *parent, int x, int y, int w, int h, int radius)
{
    int px = ui_scale_x(x), py = ui_scale_y(y);
    int pw = ui_scale_x(w), ph = ui_scale_y(h);
    return glass(parent, px, py, pw, ph, ui_scale_x(radius), 32, GLASS_PANEL);
}

int ui_screen_side_index(int screen)
{
    switch (screen) {
        case SCREEN_HOME: return 0;
        case SCREEN_APPS: return 1;
        case SCREEN_GAMES:
        case SCREEN_FAVORITES:
        case SCREEN_RECENT: return 2;
        case SCREEN_GALLERY: return 3;
        case SCREEN_STORE: return 4;
        case SCREEN_FILES: return 5;
        case SCREEN_SETTINGS: return 6;
        case SCREEN_EDITOR:
        case SCREEN_OVERVIEW: return -1;
        default: return 0;
    }
}

/* Shared liquid-glass page frame: backdrop + sidebar + title/search/status
 * components (theme slots) + a content rect. Every screen except HOME uses
 * this, so the chrome never falls back to the old topbar/footer. */
/* Overview owns the whole screen: wallpaper + title/search/status, no content
 * panel (the panel's glass sheet showed up as a black box behind the cards).
 * The task cards and their footer are built by ui_build_overview(). */
void ui_page_glass_backdrop(App *app)
{
    if (!app || !app->ui.root) return;
    int W = app->backend.width > 0 ? app->backend.width : app->layout.w;
    int H = app->backend.height > 0 ? app->backend.height : app->layout.h;
    /* transparent screen: stale widgets would otherwise show through */
    backend_clear_frame(&app->backend);
    /* Flat layout presets (Switch / iiSU) destroy the backdrop and never
     * build one.  Switching back to Game Desktop with the same palette/size
     * used to skip this rebuild and leave presenter glass without a
     * wallpaper source, so check readiness and the flat -> glass transition
     * as well as size/colour. */
    static bool g_was_flat;
    bool flat = ui_flat_mode();
    const char *theme_wp = theme_style()->wallpaper;
    if (!flat && (g_was_flat || !backdrop_is_ready() ||
                  W != g_bg_w || H != g_bg_h ||
                  PAL.bg != g_last_bg || PAL.bg_bottom != g_last_bgb ||
                  strcmp(theme_wp, g_last_theme_wp) != 0)) {
        backdrop_build(W, H);
        g_bg_w = W;
        g_bg_h = H;
        g_last_bg = PAL.bg;
        g_last_bgb = PAL.bg_bottom;
        snprintf(g_last_theme_wp, sizeof(g_last_theme_wp), "%s", theme_wp);
    }
    g_was_flat = flat;
    backdrop_draw(app->ui.root);
}

static void ov_dock_clicked(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    lv_obj_t *t = lv_event_get_target(e);
    if (!app || !t) return;
    int idx = (int)(intptr_t)lv_obj_get_user_data(t);
    static const Screen scr[7] = {
        SCREEN_HOME, SCREEN_APPS, SCREEN_FAVORITES, SCREEN_GALLERY,
        SCREEN_STORE, SCREEN_FILES, SCREEN_SETTINGS
    };
    if (idx < 0 || idx >= 7) return;
    app_goto_screen(app, scr[idx]);
}

lv_obj_t *ui_overview_frame(App *app)
{
    if (!app) return NULL;
    g_app = app;
    g_frame_title = "多任务";
    W = app->backend.width > 0 ? app->backend.width : app->layout.w;
    H = app->backend.height > 0 ? app->backend.height : app->layout.h;
    {
        float zoom = app ? (float)app_effective_ui_scale(app) / 150.0f : 1.0f;
        if (zoom < 0.60f) zoom = 0.60f;
        if (zoom > 2.0f) zoom = 2.0f;
        FS = clamp_f(fmaxf((float)H / 1080.0f, 0.25f), 0.60f, 2.6f) * zoom;
    }
    ROOT = app->ui.root;
    ui_focus_forget_all();
    lv_obj_clean(ROOT);
    ui_overview_forget_widgets();
    ui_focus_forget_all();
    g_side_focus_obj = NULL;
    g_bar_rect[0] = g_bar_rect[1] = g_bar_rect[2] = g_bar_rect[3] = 0;
    /* Always keep the root transparent.  Reading the compositor-wallpaper
     * marker per build could race with overview/scale helpers and leave an
     * opaque black root permanently covering the wallpaper and its glass. */
    const LayoutUiStyle *lui = &theme_style()->layout_ui;
    if (lui->page_flat || lui->flat_ui) {
        /* Flat full-screen overview chrome (Switch / iiSU / Desktop): use the
         * flat solid desktop background, never the Game Desktop wallpaper. */
        lv_obj_set_style_bg_color(ROOT, lv_color_hex(PAL.bg), 0);
        lv_obj_set_style_bg_opa(ROOT, LV_OPA_COVER, 0);
        app->ui.desk_side_count = 0;
        app->desk_on_side = false;
        int cfg_inset = lui->page_inset > 0 ? lui->page_inset : 42;
        int cfg_top = lui->page_top_h > 0 ? lui->page_top_h : 112;
        int pad = px(FS * (float)cfg_inset);
        if (pad < 12) pad = 12;
        int top_h = px(FS * (float)cfg_top);
        if (top_h < 56) top_h = 56;
        bool switch_style = strcmp(lui->home_engine, "switch") == 0;
        if (switch_style) {
            /* Switch overview: multitask icon top-left, key hints at the very
             * top-right, and the home category dock pinned to the bottom edge
             * as a semicircle-ended bar. */
            int hdr_h = px(FS * 78.0f);
            if (hdr_h < 46) hdr_h = 46;
            if (hdr_h > top_h) hdr_h = top_h;
            int title_w = W / 2;
            if (title_w < 140) title_w = 140;
            label_raw(ROOT, "多任务", FONT_XL, PAL.text, 255,
                      pad, 0, title_w, hdr_h, LV_TEXT_ALIGN_LEFT, 0);
            lv_obj_t *hint = label_raw(ROOT, "", FONT_MD, PAL.text2, 230,
                                       W / 2, 0, W - pad - W / 2, hdr_h,
                                       LV_TEXT_ALIGN_RIGHT, 0);
            app->ui.flat_hint_label = hint;
            lv_obj_t *hline = plain(ROOT, pad, top_h - 1, W - pad * 2, 1, 0,
                                    PAL.border);
            lv_obj_set_style_bg_opa(hline, 160, 0);
            if (lui->home_dock_panel) {
                int cfg_circle = lui->home_dock_circle > 60 ? lui->home_dock_circle : 126;
                int cfg_gap = lui->home_dock_gap > 4 ? lui->home_dock_gap : 22;
                int circle_px = px(FS * (float)cfg_circle);
                int gap_px = px(FS * (float)cfg_gap);
                int pad_y = px(FS * 14.0f);
                int dock_h = circle_px + pad_y * 2;
                int total_w = 7 * circle_px + 6 * gap_px;
                int side_pad = px(FS * 30.0f);
                if (total_w + side_pad * 2 > W - pad * 2) side_pad = px(FS * 12.0f);
                int panel_w = total_w + side_pad * 2;
                if (panel_w > W - px(FS * 16.0f)) panel_w = W - px(FS * 16.0f);
                int panel_x = (W - panel_w) / 2;
                int dx = panel_x + side_pad;
                int final_y = H - dock_h;
                lv_obj_t *dock = lv_obj_create(ROOT);
                lv_obj_remove_style_all(dock);
                lv_obj_set_pos(dock, 0, final_y);
                lv_obj_set_size(dock, W, dock_h);
                lv_obj_set_style_bg_opa(dock, LV_OPA_TRANSP, 0);
                lv_obj_remove_flag(dock, LV_OBJ_FLAG_SCROLLABLE);
                lv_obj_remove_flag(dock, LV_OBJ_FLAG_CLICKABLE);
                lv_obj_t *bar = plain(dock, panel_x, 0, panel_w, dock_h,
                                      dock_h / 2, PAL.surface);
                lv_obj_set_style_border_width(bar, 1, 0);
                lv_obj_set_style_border_color(bar, lv_color_hex(PAL.border), 0);
                lv_obj_set_style_border_opa(bar, 130, 0);
                lv_obj_set_style_shadow_width(bar, px(FS * 18.0f), 0);
                lv_obj_set_style_shadow_color(bar, lv_color_hex(0x000000), 0);
                lv_obj_set_style_shadow_opa(bar, 70, 0);
                lv_obj_set_style_shadow_offset_y(bar, px(FS * 6.0f), 0);
                lv_obj_remove_flag(bar, LV_OBJ_FLAG_CLICKABLE);
                static const int dock_icons[7] = {
                    ICON_HOME, ICON_BAG, ICON_HEART, ICON_CAMERA, ICON_BAG,
                    ICON_FOLDER, ICON_GEAR
                };
                for (int i = 0; i < 7; i++) {
                    lv_obj_t *circle = plain(dock, dx, pad_y, circle_px,
                                             circle_px, circle_px / 2,
                                             PAL.card);
                    lv_obj_set_style_shadow_width(circle, px(FS * 8.0f), 0);
                    lv_obj_set_style_shadow_color(circle, lv_color_hex(0x000000), 0);
                    lv_obj_set_style_shadow_opa(circle, 70, 0);
                    lv_obj_set_style_shadow_offset_y(circle, px(FS * 4.0f), 0);
                    lv_obj_add_flag(circle, LV_OBJ_FLAG_CLICKABLE);
                    lv_obj_set_user_data(circle, (void *)(intptr_t)i);
                    lv_obj_add_event_cb(circle, ov_dock_clicked,
                                        LV_EVENT_CLICKED, app);
                    int isz2 = circle_px * 47 / 100;
                    lv_obj_t *im = art_icon(circle, isz2, dock_icons[i]);
                    if (im) {
                        lv_obj_set_pos(im, (circle_px - isz2) / 2,
                                       (circle_px - isz2) / 2);
                        uint32_t ic = i == 2 ? 0xFFE8272A : PAL.text2;
                        lv_obj_set_style_image_recolor(im, lv_color_hex(ic), 0);
                        lv_obj_set_style_image_recolor_opa(im, LV_OPA_COVER, 0);
                    }
                    dx += circle_px + gap_px;
                }
                /* Pinned flush to the bottom edge.  The dock is static here
                 * so the overview's GPU card shrink/slide runs without a
                 * concurrent full-width LVGL redraw every frame. */
                lv_obj_set_y(dock, final_y);
            }
            return ROOT;
        }
        int title_w = W / 2;
        if (title_w < 100) title_w = 100;
        label_raw(ROOT, "多任务", FONT_XL, PAL.text, 255,
                  pad, 0, title_w, top_h, LV_TEXT_ALIGN_LEFT, 0);
        lv_obj_t *hint = label_raw(ROOT, "", FONT_MD, PAL.text2, 230,
                                   W / 2, 0, W - pad - W / 2, top_h,
                                   LV_TEXT_ALIGN_RIGHT, 0);
        app->ui.flat_hint_label = hint;
        lv_obj_t *hline = plain(ROOT, pad, top_h - 1, W - pad * 2, 1, 0,
                                PAL.border);
        lv_obj_set_style_bg_opa(hline, 160, 0);
        return ROOT;
    }
    lv_obj_set_style_bg_opa(ROOT, LV_OPA_TRANSP, 0);
    legacy_sync_wallpaper_state(app);
    ui_page_glass_backdrop(app);
    legacy_draw_custom_wallpaper(app);
    compute_layout();
    resolve_components();
    app->desk_side = ui_screen_side_index(app->screen);
    app->desk_on_side = false;
    build_title(R_title);
    build_search(R_search);
    build_status(R_status);
    legacy_draw_avatar(app);
    return ROOT;
}

/* Flat Switch-style page frame used by the new layout presets: full-screen
 * flat background, a page header, a rounded category sidebar and a rounded
 * content panel.  Embedded page builders keep working unchanged. */
static lv_obj_t *ui_page_frame_flat(App *app, const char *title)
{
    g_app = app;
    g_frame_title = title;
    W = app->backend.width > 0 ? app->backend.width : app->layout.w;
    H = app->backend.height > 0 ? app->backend.height : app->layout.h;
    {
        float zoom = app ? (float)app_effective_ui_scale(app) / 150.0f : 1.0f;
        if (zoom < 0.60f) zoom = 0.60f;
        if (zoom > 2.0f) zoom = 2.0f;
        FS = clamp_f(fmaxf((float)H / 1080.0f, 0.25f), 0.60f, 2.6f) * zoom;
    }
    ROOT = app->ui.root;
    ui_focus_forget_all();
    lv_obj_clean(ROOT);
    ui_overview_forget_widgets();
    ui_focus_forget_all();
    g_side_focus_obj = NULL;
    g_bar_rect[0] = g_bar_rect[1] = g_bar_rect[2] = g_bar_rect[3] = 0;
    /* Switch layout pages do not repeat the game-desktop main sidebar: the
     * home dock is the only first-level navigation.  Pages keep only their
     * own secondary menu inside the content panel. */
    app->ui.desk_side_count = 0;
    app->desk_on_side = false;
    lv_obj_set_style_bg_opa(ROOT, LV_OPA_TRANSP, 0);
    ui_page_glass_backdrop(app);
    bool iisu_theme = strcmp(theme_style()->layout_ui.home_engine, "iisu") == 0;
    lh_draw_wallpaper(app, ROOT, W, H,
                      app ? app->config.bg_dim : 40, iisu_theme);

    /* Match the themed full-screen Settings geometry: 42 px page inset,
     * 112 px title bar, content from just below the title to the bottom
     * inset.  Pages fill the whole screen instead of a nested rounded card. */
    const ThemeStyle *ts = theme_style();
    int cfg_inset = ts->layout_ui.page_inset > 0 ? ts->layout_ui.page_inset : 42;
    int cfg_top = ts->layout_ui.page_top_h > 0 ? ts->layout_ui.page_top_h : 112;
    int cfg_gap = ts->layout_ui.page_gap >= 0 ? ts->layout_ui.page_gap : 14;
    int pad = px(FS * (float)cfg_inset);
    if (pad < 12) pad = 12;
    int top_h = px(FS * (float)cfg_top);
    if (top_h < 56) top_h = 56;

    /* Top header: page title on the left, key hints on the right. */
    int title_w = W / 2;
    if (title_w < 100) title_w = 100;
    label_raw(ROOT, title ? title : "", FONT_XL, PAL.text, 255,
              pad, 0, title_w, top_h, LV_TEXT_ALIGN_LEFT, 0);
    lv_obj_t *hint = label_raw(ROOT, "", FONT_SM, PAL.text2, 230,
                               W / 2, 0, W - pad - W / 2, top_h,
                               LV_TEXT_ALIGN_RIGHT, 0);
    app->ui.flat_hint_label = hint;
    lv_obj_t *hline = plain(ROOT, pad, top_h - 1, W - pad * 2, 1, 0, PAL.border);
    lv_obj_set_style_bg_opa(hline, 160, 0);

    int content_y = top_h + px(FS * (float)cfg_gap);
    int content_bottom = H - px(FS * (float)cfg_gap);
    int content_h = content_bottom - content_y;
    if (content_h < 120) content_h = 120;
    lv_obj_t *panel = plain(ROOT, pad, content_y, W - pad * 2, content_h, 0, PAL.bg);
    lv_obj_set_style_bg_opa(panel, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(panel, 0, 0);
    lv_obj_set_style_clip_corner(panel, false, 0);
    lv_obj_set_style_shadow_width(panel, 0, 0);
    return panel;
}

lv_obj_t *ui_page_frame(App *app, const char *title)
{
    if (!app) return NULL;
    const LayoutUiStyle *lui = &theme_style()->layout_ui;
    if ((lui->page_flat || lui->flat_ui) && app->screen != SCREEN_OVERVIEW)
        return ui_page_frame_flat(app, title);
    g_app = app;
    g_frame_title = title;
    W = app->backend.width > 0 ? app->backend.width : app->layout.w;
    H = app->backend.height > 0 ? app->backend.height : app->layout.h;
    {
        float zoom = app ? (float)app_effective_ui_scale(app) / 150.0f : 1.0f;
        if (zoom < 0.60f) zoom = 0.60f;
        if (zoom > 2.0f) zoom = 2.0f;
        FS = clamp_f(fmaxf((float)H / 1080.0f, 0.25f), 0.60f, 2.6f) * zoom;
    }

    ROOT = app->ui.root;
    ui_focus_forget_all();
    lv_obj_clean(ROOT);
    ui_overview_forget_widgets();
    ui_focus_forget_all();
    /* Always keep the root transparent.  Reading the compositor-wallpaper
     * marker per build could race with overview/scale helpers and leave an
     * opaque black root permanently covering the wallpaper and its glass. */
    lv_obj_set_style_bg_opa(ROOT, LV_OPA_TRANSP, 0);
    legacy_sync_wallpaper_state(app);
    ui_page_glass_backdrop(app);
    legacy_draw_custom_wallpaper(app);
    g_home_cards_n = 0;
    g_home_bar_title = NULL;
    compute_layout();
    resolve_components();
    compute_cards();

    app->desk_side = ui_screen_side_index(app->screen);
    app->desk_on_side = true;
    build_title(R_title);
    build_search(R_search);
    build_status(R_status);
    legacy_draw_avatar(app);
    /* Overview is a full-width page: no sidebar, but the title / search /
     * status banner and the bottom bar stay (old Taiji behaviour).  The file
     * picker also hides the main navigation rail (游戏库/应用库/设置...) so it
     * reads as a focused modal picker rather than a regular page; the file
     * location rail inside the picker remains available. */
    bool picker_files = app->screen == SCREEN_FILES &&
                        app->files_pick != FILES_PICK_NONE;
    bool full_width = (app->screen == SCREEN_OVERVIEW) || picker_files;
    if (!full_width) {
        build_sidebar();
    } else if (picker_files) {
        app->ui.desk_side_count = 0;
        app->desk_on_side = false;
        app->menu_bar_focus = false;
        g_side_focus_obj = NULL;
    }

    Rect c = R_grid;
    if (full_width) {
        c.x = R_sidebar.x;
        c.w = (R_grid.x + R_grid.w) - R_sidebar.x;
        c.y = R_sidebar.y;
        c.h = R_sidebar.h;
        if (c.w < 200) { c.x = R_grid.x; c.w = R_grid.w; }
    }
    /* Framed pages: the content panel shares the sidebar's exact top and
     * bottom so the two columns form one band. */
    if (!R_sidebar.hidden) {
        c.y = R_sidebar.y;
        c.h = R_sidebar.h;
    }
    if (getenv("TGD_DUMP_RECT"))
        fprintf(stderr, "[rect] sidebar y=%d h=%d bottom=%d | panel y=%d h=%d bottom=%d\n",
                R_sidebar.y, R_sidebar.h, R_sidebar.y + R_sidebar.h,
                c.y, c.h, c.y + c.h);
    if (c.hidden || c.w < 40 || c.h < 40) return ROOT;
    int r = clamp_i((int)(theme_style()->shape.radius_panel * (float)H), 10, 36);
    lv_obj_t *panel = glass(ROOT, c.x, c.y, c.w, c.h, r, 32, GLASS_PANEL);
    if (app->screen == SCREEN_OVERVIEW) {
        /* The overview has its own wallpaper + dim stage; drop the frame
         * panel's rim/shadow so it does not read as a black box behind the
         * cards, but keep the object for its children and stacking. */
        lv_obj_set_style_border_width(panel, 0, 0);
        lv_obj_set_style_shadow_width(panel, 0, 0);
    }
    /* Inner rails/cards have their own soft shadows; let them reach past the
     * content panel edge instead of being sliced at the bottom rim. */
    lv_obj_add_flag(panel, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    return panel;
}

/* ───────────────────────── build ───────────────────────── */

void ui_build_glass_home(App *app)
{
    if (!app) return;
    g_app = app;
    W = app->backend.width > 0 ? app->backend.width : app->layout.w;
    H = app->backend.height > 0 ? app->backend.height : app->layout.h;
    {
        float zoom = app ? (float)app_effective_ui_scale(app) / 150.0f : 1.0f;
        if (zoom < 0.60f) zoom = 0.60f;
        if (zoom > 2.0f) zoom = 2.0f;
        FS = clamp_f(fmaxf((float)H / 1080.0f, 0.25f), 0.60f, 2.6f) * zoom;
    }

    ROOT = app->ui.root;
    /* HOME owns the title here: do not inherit "多任务" / "应用库" from the
     * framed page we came back from. */
    g_frame_title = NULL;
    ui_focus_forget_all();
    lv_obj_clean(ROOT);
    ui_overview_forget_widgets();
    ui_focus_forget_all();
    /* Every sidebar item was just deleted; never let a stale pointer from the
     * previous build reach the focus frame. */
    g_side_focus_obj = NULL;
    if (app->desk_side < 0 || app->desk_side >= SIDE_COUNT) app->desk_side = 0;
    /* Always keep the root transparent.  Reading the compositor-wallpaper
     * marker per build could race with overview/scale helpers and leave an
     * opaque black root permanently covering the wallpaper and its glass. */
    lv_obj_set_style_bg_opa(ROOT, LV_OPA_TRANSP, 0);
    legacy_sync_wallpaper_state(app);
    ui_page_glass_backdrop(app);
    legacy_draw_custom_wallpaper(app);

    if (app->desk_platform < 0 ||
        app->desk_platform > app->library.platform_count)
        app->desk_platform = 0;

    compute_layout();
    resolve_components();
    compute_cards();

    if (L.card_w != g_cover_w || L.card_h != g_cover_h) {
        art_cover_cache_reset();
        g_cover_w = L.card_w;
        g_cover_h = L.card_h;
    }

    if (g_app->desk_home != g_art_home_mode) {
        art_cover_cache_reset();
        g_art_home_mode = g_app->desk_home;
        g_home_cover_w = g_home_cover_h = -1;
    }
    if (g_app->desk_home) {
        home_sections_prepare(g_app);
        int other = g_app->home_section ? 0 : 1;
        if (ui_glass_home_section_count(g_app, g_app->home_section) == 0 &&
            ui_glass_home_section_count(g_app, other) > 0) {
            g_app->home_section = other;
            g_app->home_focus = 0;
        }
    }
    int count = visible_count();
    /* With no home content the only ring is the sidebar one; make that tier
     * active immediately, otherwise the ring is visible but the D-pad does
     * nothing until B is pressed. */
    if (count == 0) {
        g_app->desk_on_side = true;
    }
    /* Entering the grid hands the focus frame from the menu to the cards. */
    if (!g_app->desk_on_side) g_app->menu_bar_focus = false;
    if (g_app->home_focus < 0) g_app->home_focus = 0;
    if (g_app->home_focus >= count) g_app->home_focus = count > 0 ? count - 1 : 0;
    /* Keep the legacy layout metrics in sync so controller edge handling and
     * any paging helper in app.c see the same grid as this page. */
    app->layout.home_cols = L.cols;
    app->layout.home_rows = L.rows;
    app->layout.home_page = L.cols * L.rows;

    build_title(R_title);
    build_search(R_search);
    build_status(R_status);
    legacy_draw_avatar(app);
    build_sidebar();
    build_cards();
    build_action_bar();
    if (!R_chips.hidden && theme_style()->comp.show_chips) build_chips();

    if (count == 0 || g_app->desk_on_side)
        ui_focus_rainbow_animate(g_side_focus_obj);
    if (count == 0 && !g_app->desk_home) {
        int el = backdrop_luma_at(L.main_x, L.grid_y, L.main_w,
                                  px(H * 0.30f), true);
        adaptive_label(ROOT, "还没有游戏", F_XL, L.main_x,
                       L.grid_y + px(H * 0.20f), L.main_w, px(H * 0.10f),
                       LV_TEXT_ALIGN_CENTER, px(2.0f * FS), el, 255);
    }
}

bool ui_glass_home_focus_refresh(App *app)
{
    if (!app || app->screen != SCREEN_HOME || !app->desk_home ||
        app->desk_on_side || app->modal != MODAL_NONE)
        return false;
    const char *ctrl = backend_controller_name(&app->backend);
    if (!ctrl || !*ctrl) return false;
    lv_obj_t *card = NULL;
    for (int i = 0; i < g_home_cards_n; i++) {
        if (g_home_cards_sec[i] == app->home_section &&
            g_home_cards_idx[i] == app->home_focus) {
            card = g_home_cards_obj[i];
            break;
        }
    }
    if (!card || !lv_obj_is_valid(card)) return false;
    ui_report_focus_widget(card);
    if (g_home_bar_title && lv_obj_is_valid(g_home_bar_title)) {
        Game *g = ui_glass_home_section_game(app, app->home_section,
                                             app->home_focus);
        lv_label_set_text(g_home_bar_title, tr(g ? game_name(g) : ""));
    }
    return true;
}

void ui_glass_home_invalidate(void)
{
    g_home_all_src = NULL;
    g_home_all_src_n = -1;
}

void ui_glass_home_refresh(void)
{
    if (g_app) app_rebuild(g_app);
}

/* Re-enter an already-built Home view after another page overwrote the
 * home-local layout/global pointers.  No widgets are created or deleted. */
void ui_glass_home_resume(App *app)
{
    if (!app || !app->ui.root) return;
    g_app = app;
    W = app->backend.width > 0 ? app->backend.width : app->layout.w;
    H = app->backend.height > 0 ? app->backend.height : app->layout.h;
    {
        float zoom = (float)app_effective_ui_scale(app) / 150.0f;
        if (zoom < 0.60f) zoom = 0.60f;
        if (zoom > 2.0f) zoom = 2.0f;
        FS = clamp_f(fmaxf((float)H / 1080.0f, 0.25f), 0.60f, 2.6f) * zoom;
    }
    ROOT = app->ui.root;
    g_frame_title = NULL;
    compute_layout();
    resolve_components();
    compute_cards();
    ui_glass_home_side_sync(app);
    g_preview_overlay = NULL;
}

/* Minimal gallery page: the screenshot index arrives in stage 2. */
void ui_build_gallery_legacy(App *app)
{
    if (!app) return;
    app->desk_side = 3;
    app->desk_on_side = true;
    lv_obj_t *panel = ui_page_frame(app, "截图");
    if (!panel) return;
    lv_obj_t *t = lv_label_create(panel);
    lv_obj_remove_style_all(t);
    lv_label_set_text(t, tr("还没有截图"));
    lv_obj_set_style_text_font(t, F_XL, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(PAL.text), 0);
    lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(t, lv_pct(100));
    lv_obj_align(t, LV_ALIGN_CENTER, 0, 0);

    lv_obj_t *sub = lv_label_create(panel);
    lv_obj_remove_style_all(sub);
    lv_label_set_text(sub, tr("截取的画面会出现在这里"));
    lv_obj_set_style_text_font(sub, F_MD, 0);
    lv_obj_set_style_text_color(sub, lv_color_hex(PAL.text2), 0);
    lv_obj_set_style_text_align(sub, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(sub, lv_pct(100));
    lv_obj_align(sub, LV_ALIGN_CENTER, 0, (int)(90 * FS));
}

void ui_confirm(void)
{
    if (!g_app) return;
    if (g_app->desk_on_side) {
        if (g_app->desk_side == 0) {
            g_app->desk_on_side = false;
            app_rebuild(g_app);
        } else {
            ui_glass_home_activate_side(g_app, g_app->desk_side);
        }
        return;
    }
    Game *game = visible_game(g_app, g_app->home_focus);
    if (game) {
        g_app->desk_on_side = false;
        app_launch_game(g_app, game);
    }
}

void ui_back(void)
{
    if (!g_app) return;
    if (!g_app->desk_on_side) {
        g_app->desk_on_side = true;
        g_app->desk_side = 0;
        app_rebuild(g_app);
    }
}

void ui_nav(int dx, int dy)
{
    if (!g_app) return;
    if (g_app->desk_on_side) {
        if (dy != 0) {
            /* Preview: moving through the main menu opens that page directly,
             * like the settings/store/file rails do. */
            int next = (g_app->desk_side + dy + SIDE_COUNT) % SIDE_COUNT;
            ui_glass_home_activate_side(g_app, next);
            return;
        } else if (dx > 0) {
            g_app->desk_on_side = false;
            app_rebuild(g_app);
        }
        return;
    }
    int count = visible_count();
    if (count <= 0) return;
    int cols = L.cols;
    if (dx < 0) {
        if (g_app->home_focus % cols == 0) {
            g_app->desk_on_side = true;
            app_rebuild(g_app);
            return;
        }
        if (g_app->home_focus > 0) g_app->home_focus--;
    } else if (dx > 0) {
        if (g_app->home_focus + 1 < count) g_app->home_focus++;
    } else if (dy < 0) {
        if (g_app->home_focus - cols >= 0) g_app->home_focus -= cols;
    } else if (dy > 0) {
        if (g_app->home_focus + cols < count) g_app->home_focus += cols;
    }
    app_rebuild(g_app);
}

/* Controller routing helpers for app.c (declared there, not in a header). */
int ui_glass_home_visible_count(App *app)
{
    return visible_count_for(app);
}

Game *ui_glass_home_visible_game(App *app, int vis)
{
    return visible_game(app, vis);
}

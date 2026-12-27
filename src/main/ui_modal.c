// SPDX-License-Identifier: GPL-3.0-or-later
#include "app.h"
#include "ui_glass_components.h"
#include "ui_glass_backdrop.h"
#include "smb_share.h"
#include "catalog.h"
#include "i18n.h"
#include "theme.h"
#include "util.h"
#include "user_avatar.h"
#include "external_osk.h"
#include "gamepad_profile.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <math.h>
#include <string.h>

static lv_obj_t *g_ch_rows[64];
static lv_obj_t *g_ch_dots[64];
static int g_ch_first;
static int g_ch_built;
static int g_ch_total;

typedef struct {
    App *app;
    int index;
    char id[96];
} ModalCtx;

static void modal_ctx_free(lv_event_t *e) { free(lv_event_get_user_data(e)); }

/* Shared glass treatment for modal rows and buttons: translucent PAL.surface,
 * a 1 px rim and the theme's panel radius.  Focused rows switch the rim and
 * the fill to the accent palette. */
static int modal_glass_radius(void)
{
    float rp = theme_style()->shape.radius_panel;
    int r = (int)lroundf(rp * 420.0f);
    return ui_clamp(r, 10, 22);
}

static void modal_glass_fill(lv_obj_t *o, bool focused, bool pill)
{
    (void)focused;   /* focus is drawn by the presenter, not by a tint */
    if (!o) return;
    int r = pill ? lv_obj_get_height(o) / 2
                 : ui_scale_x(modal_glass_radius());
    /* Shared liquid-glass component: the sibling provides the body, while
     * the row keeps only its text and (for focus) the presenter frame. */
    ui_glass_attach(o, r, false);
    lv_obj_set_style_border_width(o, 0, 0);
    lv_obj_set_style_shadow_width(o, 0, 0);
    lv_obj_set_style_shadow_opa(o, 0, 0);
    lv_obj_set_style_shadow_spread(o, 0, 0);
}

static void ime_box_clicked(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    ui_ime_show(app);
}

/* Long paths and commands used to wrap inside the 28 px input line and
 * painted over the hint below it.  Keep a short tail so the caret stays
 * visible, and mark the truncation with an ellipsis. */
static void modal_input_tail(char *out, size_t out_size, const char *body,
                             size_t max_bytes)
{
    if (!out || out_size == 0) return;
    if (!body) body = "";
    size_t len = strlen(body);
    size_t keep = len < max_bytes ? len : max_bytes;
    const char *p = body + (len - keep);
    while (*p && ((unsigned char)*p & 0xC0) == 0x80) p++;
    if (len > keep)
        snprintf(out, out_size, "…%s|", p);
    else
        snprintf(out, out_size, "%s|", p);
}


static lv_obj_t *panel_title(App *app, lv_obj_t *panel, const char *title)
{
    lv_obj_t *t = ui_label(panel, title, FONT_XL, PAL.text, 0, 0, 100, 34);
    (void)app;
    return t;
}

static void modal_common_title(App *app, lv_obj_t *panel, const char *title, const char *sub)
{
    /* Leave room for the close/browse chip in the top-right corner. */
    lv_obj_t *t = ui_label(panel, title, FONT_XL, PAL.text, 30, 24, 580, 34);
    lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);
    if (sub && *sub) {
        lv_obj_t *s = ui_label(panel, sub, FONT_SM, PAL.text2, 30, 62, 570, 24);
        lv_label_set_long_mode(s, LV_LABEL_LONG_DOT);
    }
    lv_obj_t *line = ui_rect(panel, 30, 96, 660, 1, 0, PAL.border);
    lv_obj_set_style_bg_opa(line, 160, 0);
    (void)app;
}

/* ui_modal_panel() caps the panel at 62 %/78 % of the layout but leaves the
 * draw scale at the pre-cap value, so wide dialogs painted their 760-840 px
 * content outside a 396 px panel at 640x480.  Recompute the fit with the same
 * design scale and resize the panel instead of clipping its children. */

/* ── list dialogs drawn by the taiji-dialog layer ──────────────────────────
 * Help, confirm, choice, menu and the editor help are lists: the compositor
 * layer draws them with the same glass + scaling as the app editor, so the
 * in-app sheet stays hidden and never bakes its own glass. */
typedef enum {
    DLG_SEL_NONE, DLG_SEL_CONFIRM, DLG_SEL_CHOICE, DLG_SEL_MENU,
    DLG_SEL_SEARCH, DLG_SEL_ROOTS, DLG_SEL_MAPPING, DLG_SEL_SMB, DLG_SEL_DATE
} DlgSelKind;

static struct {
    bool valid;
    DlgSelKind sel_kind;
    char title[128];
    char body[2048];
    char footer[128];
    char input[512];
    char progress[512];
    char image[512];
    char block[2048];
    int n;
    char labels[64][96];
    char values[64][192];
    char row_images[64][256];
    char row_symbols[64][24];
    bool grid;
    float wf, hf;
} g_list_dlg;

static int list_dlg_selected(App *app)
{
    switch (g_list_dlg.sel_kind) {
    case DLG_SEL_CONFIRM: return app ? app->confirm_focus : 0;
    case DLG_SEL_CHOICE: return app ? app->choice_focus : 0;
    case DLG_SEL_MENU: return app ? app->menu_focus : 0;
    case DLG_SEL_SEARCH: return app ? app->search_focus : 0;
    case DLG_SEL_ROOTS: return app ? app->roots_focus : 0;
    case DLG_SEL_MAPPING: return app ? app->mapping_step : 0;
    case DLG_SEL_SMB: return app ? app->smb_ui.edit_focus : 0;
    case DLG_SEL_DATE: return app ? app->oobe_date_field : 0;
    default: return -1;
    }
}

/* Mirror the taiji-dialog layer's sheet geometry (dialog_overlay.c) so the
 * sheet can shrink to its actual content on every aspect ratio instead of
 * keeping a fixed fraction of the screen height with a large blank tail. */
static int list_dlg_sc(float s, int v)
{
    return (int)lround((double)v * (double)s);
}

static float list_dlg_scale(int sheet_w)
{
    const char *env = getenv("TAIJI_DIALOG_SCALE");
    double sc;
    if (env && *env) sc = atof(env);
    else sc = (sheet_w > 200) ? (double)sheet_w / 998.0 : 1.0;
    if (sc < 0.50) sc = 0.50;
    return (float)sc;
}

/* Height of a list / grid / input dialog in physical pixels, matching the
 * rows produced by dialog_overlay.c.  Returns -1 for dialogs with custom
 * layouts (detail/media cards) that should keep their design size. */
/* Estimate wrapped lines for a confirm body using the same font sizes and
 * margins as dialog_overlay.c.  Explicit newlines must count as line breaks;
 * the old character-count formula ignored them and clipped multi-line bodies
 * (e.g. the offline update / Recovery confirmation). */
static int confirm_body_lines(const char *body, int text_w, int glyph_w)
{
    if (!body || !*body) return 1;
    if (glyph_w < 1) glyph_w = 1;
    if (text_w < glyph_w) text_w = glyph_w;
    int lines = 0;
    const char *p = body;
    for (;;) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        int para_lines = 1;
        int width = 0;
        for (size_t i = 0; i < len;) {
            unsigned char c = (unsigned char)p[i];
            int cp_len = 1;
            uint32_t cp = c;
            if ((c & 0xE0) == 0xC0 && i + 1 < len) {
                cp_len = 2;
                cp = ((uint32_t)(c & 0x1F) << 6) |
                     ((uint32_t)(p[i + 1] & 0x3F));
            } else if ((c & 0xF0) == 0xE0 && i + 2 < len) {
                cp_len = 3;
                cp = ((uint32_t)(c & 0x0F) << 12) |
                     (((uint32_t)(p[i + 1] & 0x3F)) << 6) |
                     ((uint32_t)(p[i + 2] & 0x3F));
            } else if ((c & 0xF8) == 0xF0 && i + 3 < len) {
                cp_len = 4;
                cp = ((uint32_t)(c & 0x07) << 18) |
                     (((uint32_t)(p[i + 1] & 0x3F)) << 12) |
                     (((uint32_t)(p[i + 2] & 0x3F)) << 6) |
                     ((uint32_t)(p[i + 3] & 0x3F));
            }
            /* CJK / full-width glyphs occupy a full em; ASCII averages ~0.6em. */
            int w = cp >= 0x2E80 ? glyph_w : (cp == ' ' ? glyph_w * 3 / 10
                                                        : glyph_w * 6 / 10);
            if (width > 0 && width + w > text_w) {
                para_lines++;
                width = 0;
            }
            width += w;
            i += (size_t)cp_len;
        }
        lines += para_lines;
        if (!nl) break;
        p = nl + 1;
    }
    return lines < 1 ? 1 : lines;
}

static int list_dlg_content_height(int sheet_w, bool actions)
{
    if (g_list_dlg.progress[0] || g_list_dlg.image[0] || g_list_dlg.block[0])
        return -1;
    float s = list_dlg_scale(sheet_w);
    if (g_list_dlg.sel_kind == DLG_SEL_CONFIRM) {
        /* Confirm layout (dialog_overlay.c g_confirm): title, wrapped body,
         * then the two bottom buttons. */
        int sc22 = list_dlg_sc(s, 22);
        int sc18 = list_dlg_sc(s, 18);
        int sc10 = list_dlg_sc(s, 10);
        int sc26 = list_dlg_sc(s, 26);
        int sc32 = list_dlg_sc(s, 32);
        int title_h = list_dlg_sc(s, 52);
        int sub_h = list_dlg_sc(s, 30);
        int btn_h = list_dlg_sc(s, 76);
        if (btn_h < 44) btn_h = 44;
        int text_w = sheet_w - sc32 * 2;
        int lines = confirm_body_lines(g_list_dlg.body, text_w, sub_h);
        int body_h = lines * sub_h + sc10;
        int body_min = sub_h * 2 + 4;
        if (body_h < body_min) body_h = body_min;
        return sc22 + title_h + sc18 + sc10 + body_h + btn_h + sc26;
    }
    int sc12 = list_dlg_sc(s, 12);
    int top = sc12 + list_dlg_sc(s, 52) + sc12;
    if (g_list_dlg.body[0])
        top += list_dlg_sc(s, 6) + list_dlg_sc(s, 30);
    if (g_list_dlg.input[0])
        top += list_dlg_sc(s, 64) + sc12;
    int bottom = sc12 + (actions ? list_dlg_sc(s, 48) + list_dlg_sc(s, 10) : 0);

    int content = 0;
    int n = g_list_dlg.n;
    if (g_list_dlg.grid && n > 0) {
        int tiny = list_dlg_sc(s, 28);
        int th = list_dlg_sc(s, 136);
        if (th < tiny + list_dlg_sc(s, 8)) th = tiny + list_dlg_sc(s, 8);
        int cell_h = list_dlg_sc(s, 8) + th + list_dlg_sc(s, 4) + tiny +
                     list_dlg_sc(s, 10);
        int gapy = list_dlg_sc(s, 8);
        int rows = (n + 3) / 4;
        content = rows * cell_h + (rows - 1) * gapy;
    } else if (n > 0) {
        int rh = list_dlg_sc(s, 120);
        int gap = list_dlg_sc(s, 8);
        content = n * rh + (n - 1) * gap;
    }
    return top + content + bottom;
}

static void list_dlg_send(App *app)
{
    if (!app || !g_list_dlg.valid) return;
    float base = ui_get_base_scale();
    if (base < 0.1f) base = 1.0f;
    int usable_h = app->layout.content_h;
    if (usable_h <= 0) usable_h = app->layout.h * 70 / 100;
    /* A single-line text dialog has only title + hint + input.  Size it from
     * its content (~27% of its width) instead of a tall screen fraction so
     * the password/input sheet no longer leaves a large empty lower half. */
    bool compact_form = (app->modal == MODAL_TEXT &&
                         g_list_dlg.sel_kind == DLG_SEL_NONE &&
                         g_list_dlg.n == 0 && g_list_dlg.input[0] &&
                         !g_list_dlg.progress[0] &&
                         !g_list_dlg.image[0] && !g_list_dlg.block[0]);
    int w, h, min_h;
    if (compact_form) {
        w = (int)((float)app->layout.w * 0.50f * base);
        if (w < 320) w = 320;
        if (w > 1400) w = 1400;
        /* Room for title, hint, input and the Cancel/Confirm row. */
        h = (int)((float)w * 0.29f);
        min_h = 200;
    } else {
        w = (int)((float)app->layout.w * g_list_dlg.wf * base);
        h = (int)((float)usable_h * g_list_dlg.hf * base);
        if (w < 320) w = 320;
        if (w > 1400) w = 1400;
        /* Menus match the app-library (应用设置) sheet: 68 % of the layout
         * width capped at 1100 px, and 90 % of the usable height. */
        if (g_list_dlg.sel_kind == DLG_SEL_MENU && w > 1100) w = 1100;
        min_h = g_list_dlg.sel_kind == DLG_SEL_CONFIRM ? 250 : 300;
    }
    int maxh = (int)((float)usable_h * 0.94f * base);
    if (maxh < 300) maxh = 300;
    if (h < min_h) h = min_h;
    if (h > maxh) h = maxh;
    {
        int fit_h = list_dlg_content_height(w, compact_form);
        if (fit_h > 0) {
            if (fit_h < 120) fit_h = 120;
            if (g_list_dlg.sel_kind == DLG_SEL_CONFIRM) {
                /* Confirm sheets must fit their wrapped body; grow taller for
                 * multi-line bodies instead of clipping the text under the
                 * buttons, and shrink short prompts to their content. */
                if (fit_h < min_h) fit_h = min_h;
                if (fit_h > maxh) fit_h = maxh;
                h = fit_h;
            } else if (fit_h < h) {
                h = fit_h;
            }
        }
    }
    /* Input dialogs sit above the on-screen keyboard instead of under it. */
    /* The text/search dialogs always drive the on-screen keyboard: reserve
     * its area even on the first publish, before the OSK reports visible. */
    int kb = 0;
    if (app->modal == MODAL_TEXT || app->modal == MODAL_SEARCH)
        kb = app->backend.height * 42 / 100;
    int kb_off = 0;
    if (kb > 0) {
        int cap = app->backend.height - kb - 40;
        if (cap < 300) cap = 300;
        if (h > cap) h = cap;
        kb_off = kb / 2;
    }
    char *msg = malloc(32768);
    if (!msg) return;
    size_t used = (size_t)snprintf(msg, 32768,
        "show\x1f%s\x1f%d\x1f%d\x1f%d", g_list_dlg.title,
        list_dlg_selected(app), w, h);
    if (g_list_dlg.body[0])
        used += (size_t)snprintf(msg + used, 32768 - used,
                                 "\x1f@body\x1e%s", g_list_dlg.body);
    if (g_list_dlg.input[0])
        used += (size_t)snprintf(msg + used, 32768 - used,
                                 "\x1f@input\x1e%s", g_list_dlg.input);
    if (g_list_dlg.progress[0] && used < 32000)
        used += (size_t)snprintf(msg + used, 32768 - used,
                                 "\x1f@progress\x1e%s", g_list_dlg.progress);
    if (g_list_dlg.image[0] && used < 32000)
        used += (size_t)snprintf(msg + used, 32768 - used,
                                 "\x1f@image\x1e%s", g_list_dlg.image);
    if (g_list_dlg.block[0] && used < 32000)
        used += (size_t)snprintf(msg + used, 32768 - used,
                                 "\x1f@block\x1e%s", g_list_dlg.block);
    if (g_list_dlg.sel_kind == DLG_SEL_CONFIRM && used < 32000)
        used += (size_t)snprintf(msg + used, 32768 - used,
                                 "\x1f@confirm\x1e" "1");
    if (kb_off > 0 && used < 32000)
        used += (size_t)snprintf(msg + used, 32768 - used,
                                 "\x1f@offset\x1e%d", kb_off);
    if (compact_form && used < 32000)
        used += (size_t)snprintf(msg + used, 32768 - used,
                                 "\x1f@actions\x1e" "1");
    const LayoutUiStyle *lui = &theme_style()->layout_ui;
    if (lui->dialog_flat && used < 32000)
        used += (size_t)snprintf(msg + used, 32768 - used,
                                 "\x1f@flat\x1e%d,%d,1",
                                 lui->dialog_alpha, lui->dialog_row_alpha);
    for (int i = 0; i < g_list_dlg.n && used < 32000; i++)
        used += (size_t)snprintf(msg + used, 32768 - used, "\x1f%s\x1e%s",
                                 g_list_dlg.labels[i], g_list_dlg.values[i]);
    if (g_list_dlg.grid && used < 32000)
        used += (size_t)snprintf(msg + used, 32768 - used,
                                 "\x1f@grid\x1e" "1");
    for (int i = 0; i < g_list_dlg.n && used < 32000; i++) {
        if (!g_list_dlg.row_images[i][0]) continue;
        used += (size_t)snprintf(msg + used, 32768 - used,
                                 "\x1f@thumb\x1e%d\x1e%s",
                                 i, g_list_dlg.row_images[i]);
    }
    for (int i = 0; i < g_list_dlg.n && used < 32000; i++) {
        if (!g_list_dlg.row_symbols[i][0]) continue;
        used += (size_t)snprintf(msg + used, 32768 - used,
                                 "\x1f@sym\x1e%d\x1e%s",
                                 i, g_list_dlg.row_symbols[i]);
    }
    /* Key hints live in the main UI's footer pill; dialogs no longer draw
     * their own bottom hint line (it duplicated / conflicted with it). */
    dialog_overlay_send(msg);
    free(msg);
}

static void dialog_publish_list(App *app, const char *title, DlgSelKind kind,
                                float wf, float hf,
                                const char *const *labels,
                                const char *const *values, int n,
                                const char *body, const char *footer,
                                const char *const *images,
                                const char *const *symbols, bool grid)
{
    if (!app) return;
    memset(&g_list_dlg, 0, sizeof(g_list_dlg));
    g_list_dlg.valid = true;
    g_list_dlg.sel_kind = kind;
    g_list_dlg.wf = wf;
    g_list_dlg.hf = hf;
    snprintf(g_list_dlg.title, sizeof(g_list_dlg.title), "%s",
             title ? title : "");
    snprintf(g_list_dlg.body, sizeof(g_list_dlg.body), "%s", body ? body : "");
    snprintf(g_list_dlg.footer, sizeof(g_list_dlg.footer), "%s",
             footer ? footer : "");
    g_list_dlg.input[0] = 0;
    g_list_dlg.progress[0] = 0;
    if (n > 64) n = 64;
    if (n < 0) n = 0;
    g_list_dlg.n = n;
    for (int i = 0; i < n; i++) {
        snprintf(g_list_dlg.labels[i], sizeof(g_list_dlg.labels[i]), "%s",
                 labels && labels[i] ? labels[i] : "");
        snprintf(g_list_dlg.values[i], sizeof(g_list_dlg.values[i]), "%s",
                 values && values[i] ? values[i] : "");
        if (images && images[i] && images[i][0])
            snprintf(g_list_dlg.row_images[i], sizeof(g_list_dlg.row_images[i]),
                     "%s", images[i]);
        if (symbols && symbols[i] && symbols[i][0])
            snprintf(g_list_dlg.row_symbols[i], sizeof(g_list_dlg.row_symbols[i]),
                     "%s", symbols[i]);
    }
    g_list_dlg.grid = grid;
    list_dlg_send(app);
}

static void dialog_republish_list(App *app)
{
    list_dlg_send(app);
}

static void dialog_publish_rich(App *app, DlgSelKind kind, const char *title,
                                const char *body, const char *input,
                                const char *progress, const char *image,
                                const char *block,
                                const char *const *labels,
                                const char *const *values, int n,
                                const char *footer, float wf, float hf);

/* Plain list dialog with an explicit selection model. */
static void dialog_publish_rows(App *app, DlgSelKind kind, const char *title,
                                const char *body, const char *const *labels,
                                const char *const *values, int n,
                                const char *footer, float wf, float hf)
{
    dialog_publish_rich(app, kind, title, body, NULL, NULL, NULL, NULL,
                        labels, values, n, footer, wf, hf);
}

/* A list dialog with an optional image banner and a wrapped text block. */
void ui_modal_publish_gamepad(App *app, const char *title, const char *body,
                              const char *image, const char *const *labels,
                              const char *const *values, int n,
                              const char *footer)
{
    dialog_publish_rich(app, DLG_SEL_NONE, title, body, NULL, NULL, image,
                        NULL, labels, values, n, footer, 0.54f, 0.84f);
}

static void dialog_publish_rich(App *app, DlgSelKind kind,
                                const char *title, const char *body,
                                const char *input, const char *progress,
                                const char *image, const char *block,
                                const char *const *labels,
                                const char *const *values, int n,
                                const char *footer, float wf, float hf)
{
    if (!app) return;
    memset(&g_list_dlg, 0, sizeof(g_list_dlg));
    g_list_dlg.valid = true;
    g_list_dlg.sel_kind = kind;
    g_list_dlg.wf = wf;
    g_list_dlg.hf = hf;
    snprintf(g_list_dlg.title, sizeof(g_list_dlg.title), "%s",
             title ? title : "");
    snprintf(g_list_dlg.body, sizeof(g_list_dlg.body), "%s", body ? body : "");
    snprintf(g_list_dlg.footer, sizeof(g_list_dlg.footer), "%s",
             footer ? footer : "");
    snprintf(g_list_dlg.input, sizeof(g_list_dlg.input), "%s",
             input ? input : "");
    snprintf(g_list_dlg.progress, sizeof(g_list_dlg.progress), "%s",
             progress ? progress : "");
    snprintf(g_list_dlg.image, sizeof(g_list_dlg.image), "%s",
             image ? image : "");
    snprintf(g_list_dlg.block, sizeof(g_list_dlg.block), "%s",
             block ? block : "");
    if (n > 64) n = 64;
    if (n < 0) n = 0;
    g_list_dlg.n = n;
    for (int i = 0; i < n; i++) {
        snprintf(g_list_dlg.labels[i], sizeof(g_list_dlg.labels[i]), "%s",
                 labels && labels[i] ? labels[i] : "");
        snprintf(g_list_dlg.values[i], sizeof(g_list_dlg.values[i]), "%s",
                 values && values[i] ? values[i] : "");
    }
    list_dlg_send(app);
}

/* Same layer dialog, with a single-line input and/or a progress state. */
static void dialog_publish_form(App *app, const char *title, const char *body,
                                const char *input, const char *progress,
                                const char *const *labels,
                                const char *const *values, int n,
                                const char *footer, float wf, float hf)
{
    memset(&g_list_dlg, 0, sizeof(g_list_dlg));
    g_list_dlg.valid = true;
    g_list_dlg.sel_kind = n > 0 ? DLG_SEL_SEARCH : DLG_SEL_NONE;
    g_list_dlg.wf = wf;
    g_list_dlg.hf = hf;
    snprintf(g_list_dlg.title, sizeof(g_list_dlg.title), "%s",
             title ? title : "");
    snprintf(g_list_dlg.body, sizeof(g_list_dlg.body), "%s", body ? body : "");
    snprintf(g_list_dlg.footer, sizeof(g_list_dlg.footer), "%s",
             footer ? footer : "");
    snprintf(g_list_dlg.input, sizeof(g_list_dlg.input), "%s",
             input ? input : "");
    snprintf(g_list_dlg.progress, sizeof(g_list_dlg.progress), "%s",
             progress ? progress : "");
    if (n > 64) n = 64;
    if (n < 0) n = 0;
    g_list_dlg.n = n;
    for (int i = 0; i < n; i++) {
        snprintf(g_list_dlg.labels[i], sizeof(g_list_dlg.labels[i]), "%s",
                 labels && labels[i] ? labels[i] : "");
        snprintf(g_list_dlg.values[i], sizeof(g_list_dlg.values[i]), "%s",
                 values && values[i] ? values[i] : "");
    }
    list_dlg_send(app);
}

static lv_obj_t *modal_panel(App *app, int w, int h)
{
    /* One shared sizing/centring path; ui_modal_panel() caps the height to
     * 84 % of the free area and keeps the draw scale consistent. */
    return ui_modal_panel(app, w, h);
}

/* ── Search ───────────────────────────────────────────────────────────────── */

static void search_row_cb(lv_event_t *e)
{
    ModalCtx *ctx = lv_event_get_user_data(e);
    if (!ctx) return;
    app_close_modal(ctx->app);
    app_open_game(ctx->app, ctx->id);
}

static void search_close_cb(lv_event_t *e)
{
    app_close_modal(lv_event_get_user_data(e));
}

void ui_build_modal_search(App *app)
{
    lv_obj_t *panel = modal_panel(app, 760, 500);
    modal_common_title(app, panel, "搜索游戏", "在所有平台中按名称查找");

    lv_obj_t *box = ui_rect(panel, 30, 112, 700, 52, 16, PAL.card);
    lv_obj_set_style_bg_opa(box, 190, 0);
    lv_obj_set_style_border_width(box, 1, 0);
    lv_obj_set_style_border_color(box, lv_color_hex(PAL.border_focus), 0);
    lv_obj_set_style_border_opa(box, 120, 0);
    lv_obj_add_flag(box, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(box, ime_box_clicked, LV_EVENT_CLICKED, app);
    ui_glass_attach(box, 16, false);
    char shown[300];
    if (app->search_buf[0]) modal_input_tail(shown, sizeof(shown), app->search_buf, 60);
    else snprintf(shown, sizeof(shown), "输入游戏名称...");
    app->ui.modal_input = ui_label(box, shown, FONT_MD, app->search_buf[0] ? PAL.text : PAL.text3,
                                   18, 14, 664, 26);
    lv_label_set_long_mode(app->ui.modal_input, LV_LABEL_LONG_CLIP);
    lv_obj_t *sclose = ui_rect(panel, 620, 26, 110, 38, 19, PAL.card);
    lv_obj_set_style_bg_opa(sclose, 170, 0);
    lv_obj_set_style_border_width(sclose, 1, 0);
    lv_obj_set_style_border_color(sclose, lv_color_hex(PAL.border_focus), 0);
    lv_obj_set_style_border_opa(sclose, 150, 0);
    lv_obj_add_flag(sclose, LV_OBJ_FLAG_CLICKABLE);
    ui_label_center(sclose, "关闭", FONT_SM, PAL.text2, 0, 8, 110, 22);
    lv_obj_add_event_cb(sclose, search_close_cb, LV_EVENT_CLICKED, app);
    modal_glass_fill(sclose, false, true);

    GameList list = library_query(&app->library, "all", SORT_NAME, FILTER_ALL, app->search_buf);
    if (app->search_focus >= list.count) app->search_focus = list.count > 0 ? list.count - 1 : 0;
    if (app->search_focus < 0) app->search_focus = 0;
    app->ui.modal_list_count = 0;
    if (app->search_buf[0] == '\0') {
        ui_label(panel, "输入关键字开始搜索。中文、英文名称都可以。", FONT_SM, PAL.text3, 34, 198, 660, 24);
    } else if (list.count == 0) {
        ui_label(panel, "没有找到匹配的游戏。", FONT_MD, PAL.text2, 34, 198, 660, 30);
    } else {
        char count[64];
        snprintf(count, sizeof(count), "%d 个结果", list.count);
        ui_label(panel, count, FONT_XS, PAL.accent2, 34, 176, 300, 20);
        for (int i = 0; i < 7 && i < list.count; i++) {
            Game *g = list.items[i];
            bool sel = i == app->search_focus;
            lv_obj_t *row = ui_rect(panel, 30, 204 + i * 38, 700, 34, 12,
                                    PAL.card);
            lv_obj_set_style_bg_opa(row, 80, 0);
            modal_glass_fill(row, sel, false);
            lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_t *nl = ui_label(row, g->name, FONT_SM, PAL.text,
                                    14, 6, 500, 22);
            lv_label_set_long_mode(nl, LV_LABEL_LONG_DOT);
            const char *pn = catalog_zh_name(g->platform_id);
            lv_obj_t *pl = ui_label(row, pn, FONT_XS, PAL.text3, 500, 7, 160, 20);
            lv_obj_set_style_text_align(pl, LV_TEXT_ALIGN_RIGHT, 0);
            ModalCtx *ctx = xmalloc(sizeof(*ctx));
            ctx->app = app;
            ctx->index = i;
            snprintf(ctx->id, sizeof(ctx->id), "%s", g->id);
            lv_obj_add_event_cb(row, search_row_cb, LV_EVENT_CLICKED, ctx);
            lv_obj_add_event_cb(row, modal_ctx_free, LV_EVENT_DELETE, ctx);
            app->ui.modal_list[app->ui.modal_list_count++] = row;
        }
    }
    char search_hint[96];
    ui_button_hint(app, search_hint, sizeof(search_hint),
                   "{A} 打开 / {B} 关闭");
    {
        char names[64][128];
        const char *labs[64];
        const char *vals[64];
        int rn = 0;
        for (int i = 0; i < list.count && rn < 64; i++) {
            Game *g = list.items[i];
            snprintf(names[rn], sizeof(names[rn]), "%s", g->name);
            labs[rn] = names[rn];
            vals[rn] = catalog_zh_name(g->platform_id);
            rn++;
        }
        char in[300];
        if (app->search_buf[0])
            snprintf(in, sizeof(in), "%s", app->search_buf);
        else
            snprintf(in, sizeof(in), "输入游戏名称...");
        dialog_publish_form(app, "搜索游戏", "在所有平台中按名称查找",
                            in, NULL, labs, vals, rn, search_hint,
                            0.58f, 0.82f);
    }
    ui_label(panel, search_hint, FONT_XS, PAL.text3, 30, 474, 700, 20);
    if (app->search_focus >= 0 && app->search_focus < app->ui.modal_list_count &&
        app->ui.modal_list[app->search_focus])
        ui_focus_rainbow_animate(app->ui.modal_list[app->search_focus]);
    game_list_free(&list);
}

/* ── Detail ───────────────────────────────────────────────────────────────── */

static void detail_launch_cb(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    Game *g = library_find_game(&app->library, app->selected_game_id);
    if (g) { app_close_modal(app); app_launch_game(app, g); }
}

static void detail_fav_cb(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    Game *g = library_find_game(&app->library, app->selected_game_id);
    if (g) { app_toggle_favorite(app, g); ui_build_modal(app); }
}

static void detail_edit_cb(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    Game *g = library_find_game(&app->library, app->selected_game_id);
    if (!g) return;
    app_close_modal(app);
    app_open_text(app, TEXT_GAME_COMMAND, 0, "游戏启动命令", g->command,
                  "留空则使用平台默认命令。%ROM% 表示游戏路径。");
}

void ui_build_modal_detail(App *app)
{
    Game *g = library_find_game(&app->library, app->selected_game_id);
    if (!g) return;
    lv_obj_t *panel = modal_panel(app, 760, 520);
    lv_obj_t *cover = ui_rect(panel, 30, 34, 300, 400, 20, PAL.card_soft);
    lv_obj_set_style_clip_corner(cover, true, 0);
    if (g->cover_path && g->cover_path[0] && file_exists(g->cover_path)) {
        lv_obj_t *img = lv_image_create(cover);
        lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_style_all(img);
        lv_obj_set_size(img, ui_scale_x(300), ui_scale_y(400));
        lv_obj_center(img);
        char *src = ui_img_src(g->cover_path);
        lv_image_set_src(img, src);
        lv_image_set_inner_align(img, LV_IMAGE_ALIGN_CONTAIN);
        free(src);
    } else {
        char glyph[8] = {0};
        int bytes = 1;
        unsigned char c = (unsigned char)g->name[0];
        if ((c & 0xE0) == 0xC0) bytes = 2;
        else if ((c & 0xF0) == 0xE0) bytes = 3;
        else if ((c & 0xF8) == 0xF0) bytes = 4;
        memcpy(glyph, g->name, (size_t)bytes);
        ui_label_center(cover, glyph, FONT_HERO, 0x55FFFFFF, 0, 160, 300, 90);
    }

    int x = 360;
    ui_label(panel, catalog_zh_name(g->platform_id), FONT_XS, PAL.accent2, x, 38, 360, 20);
    lv_obj_t *title = ui_label(panel, g->name, FONT_XXL, PAL.text, x, 62, 360, 76);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    char meta[512];
    bool has_dev = g->developer && g->developer[0];
    bool has_date = g->release_date && g->release_date[0];
    snprintf(meta, sizeof(meta), "%s%s%s", has_dev ? g->developer : "",
             has_dev && has_date ? "  /  " : "",
             has_date ? g->release_date : "");
    lv_obj_t *ml = ui_label(panel, meta, FONT_SM, PAL.text2, x, 148, 360, 24);
    lv_label_set_long_mode(ml, LV_LABEL_LONG_DOT);
    /* Favourite state is informational, not a destructive warning: use the
     * theme accent (danger stays reserved for delete/uninstall actions). */
    ui_label(panel, g->favorite ? "已收藏" : "未收藏", FONT_SM,
             g->favorite ? PAL.accent : PAL.text3, x, 178, 200,
             ui_text_height(FONT_SM));
    const char *desc_text =
        g->description && g->description[0] ? g->description : "暂无游戏简介。";
    lv_font_t *desc_font = strlen(desc_text) > 360 ? FONT_XS : FONT_SM;
    lv_obj_t *desc = ui_label(panel, desc_text, desc_font, PAL.text2,
                              x, 212, 360, 150);
    lv_label_set_long_mode(desc, LV_LABEL_LONG_WRAP);
    char *played = format_playtime(g->play_seconds);
    char stats[256];
    snprintf(stats, sizeof(stats), "游玩 %d 次  /  %s", g->play_count, played);
    free(played);
    ui_label(panel, stats, FONT_XS, PAL.text3, x, 372, 360, 22);

    lv_obj_t *b1 = ui_rect(panel, x, 420, 140, 44, 22, PAL.accent);
    lv_obj_set_style_bg_opa(b1, 230, 0);
    lv_obj_add_flag(b1, LV_OBJ_FLAG_CLICKABLE);
    ui_label_center(b1, "开始游戏", FONT_SM, 0xFFFFFFFF, 0, 11, 140, 22);
    lv_obj_add_event_cb(b1, detail_launch_cb, LV_EVENT_CLICKED, app);
    lv_obj_t *b2 = ui_rect(panel, x + 154, 420, 100, 44, 22, PAL.card);
    lv_obj_add_flag(b2, LV_OBJ_FLAG_CLICKABLE);
    ui_label_center(b2, g->favorite ? "取消收藏" : "收藏", FONT_SM, PAL.text, 0, 11, 100, 22);
    lv_obj_add_event_cb(b2, detail_fav_cb, LV_EVENT_CLICKED, app);
    lv_obj_t *b3 = ui_rect(panel, x + 268, 420, 100, 44, 22, PAL.card);
    lv_obj_add_flag(b3, LV_OBJ_FLAG_CLICKABLE);
    ui_label_center(b3, "编辑命令", FONT_SM, PAL.text, 0, 11, 100, 22);
    lv_obj_add_event_cb(b3, detail_edit_cb, LV_EVENT_CLICKED, app);
    modal_glass_fill(b2, false, true);
    modal_glass_fill(b3, false, true);
    lv_obj_set_style_border_color(b1, lv_color_hex(PAL.accent), 0);
    lv_obj_set_style_border_width(b1, 1, 0);
    lv_obj_set_style_border_opa(b1, 230, 0);

    char detail_hint[200];
    ui_button_hint(app, detail_hint, sizeof(detail_hint),
                   "{A} 开始游戏 / {Y} 收藏 / {R2} 固定首页 / {X} 编辑命令 / {B} 关闭");
    ui_label(panel, detail_hint, FONT_XS, PAL.text3, 30, 496, 700, 20);
    {
        char meta_line[512];
        snprintf(meta_line, sizeof(meta_line), "%s%s%s%s%s",
                 catalog_zh_name(g->platform_id),
                 has_dev ? "  /  " : "", has_dev ? g->developer : "",
                 has_date ? "  /  " : "", has_date ? g->release_date : "");
        char *img = (g->cover_path && g->cover_path[0] &&
                     file_exists(g->cover_path)) ? ui_img_src(g->cover_path)
                                                  : NULL;
        char played2[64];
        char *pt = format_playtime(g->play_seconds);
        snprintf(played2, sizeof(played2), "%d 次 / %s", g->play_count, pt);
        free(pt);
        const char *dlabs[5] = {"收藏", "首页", "游玩", "平台", "启动命令"};
        const char *dvals[5] = {
            g->favorite ? "已收藏" : "未收藏",
            g->fixed ? "已固定" : "未固定", played2,
            catalog_zh_name(g->platform_id),
            (g->command && g->command[0]) ? g->command : "默认"
        };
        dialog_publish_rich(app, DLG_SEL_NONE, g->name, meta_line,
                            NULL, NULL, img, desc_text,
                            dlabs, dvals, 5, detail_hint, 0.60f, 0.86f);
        free(img);
    }
}

/* ── Text ─────────────────────────────────────────────────────────────────── */

static void text_browse_cb(lv_event_t *e)
{
    app_files_pick_start(lv_event_get_user_data(e));
}

static void text_confirm_cb(lv_event_t *e)
{
    app_input(lv_event_get_user_data(e), IN_CONFIRM, NULL);
}

static void text_cancel_cb(lv_event_t *e)
{
    app_input(lv_event_get_user_data(e), IN_CANCEL, NULL);
}

void ui_build_modal_text(App *app)
{
    lv_obj_t *panel = modal_panel(app, 760, 340);
    modal_common_title(app, panel, app->modal_title, app->modal_hint);
    lv_obj_t *box = ui_rect(panel, 30, 122, 700, 60, 16, PAL.card);
    lv_obj_set_style_bg_opa(box, 190, 0);
    lv_obj_set_style_border_width(box, 1, 0);
    lv_obj_set_style_border_color(box, lv_color_hex(PAL.border_focus), 0);
    lv_obj_set_style_border_opa(box, 120, 0);
    lv_obj_add_flag(box, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(box, ime_box_clicked, LV_EVENT_CLICKED, app);
    ui_glass_attach(box, 16, false);
    char body[2100], shown[2100];
    if (app->text_purpose == TEXT_SMB_PASS ||
        app->text_purpose == TEXT_SSH_PASSWORD) {
        size_t n = strlen(app->input_buf);
        if (n >= sizeof(body) - 1) n = sizeof(body) - 2;
        memset(body, '*', n);
        body[n] = '\0';
    } else {
        snprintf(body, sizeof(body), "%s",
                 app->input_buf[0] ? app->input_buf : "");
    }
    modal_input_tail(shown, sizeof(shown), body, 60);
    app->ui.modal_input = ui_label(box, shown, FONT_MD,
                                   app->input_buf[0] ? PAL.text : PAL.text3, 18, 16, 664, 28);
    lv_label_set_long_mode(app->ui.modal_input, LV_LABEL_LONG_CLIP);
    bool can_browse = app_files_pick_supported(app);
    const char *hint = "直接输入字符 / {A} 确认 / {B} 取消 / 退格 删除";
    if (can_browse)
        hint = app->text_purpose == TEXT_ROOT ?
            "{Y} 浏览目录 / {A} 确认 / {B} 取消 / 退格 删除" :
            "{Y} 浏览文件 / {A} 确认 / {B} 取消 / 退格 删除";
    char text_hint[192];
    ui_button_hint(app, text_hint, sizeof(text_hint), hint);
    ui_label(panel, text_hint, FONT_XS, PAL.text3, 30, 300,
             can_browse ? 450 : 480, 20);
    lv_obj_t *cancel = ui_rect(panel, 520, 252, 90, 40, 20, PAL.card);
    lv_obj_set_style_bg_opa(cancel, 170, 0);
    lv_obj_set_style_border_width(cancel, 1, 0);
    lv_obj_set_style_border_color(cancel, lv_color_hex(PAL.border), 0);
    lv_obj_add_flag(cancel, LV_OBJ_FLAG_CLICKABLE);
    ui_label_center(cancel, "取消", FONT_SM, PAL.text2, 0, 8, 90, 22);
    lv_obj_add_event_cb(cancel, text_cancel_cb, LV_EVENT_CLICKED, app);
    lv_obj_t *ok = ui_rect(panel, 620, 252, 110, 40, 20, PAL.accent);
    lv_obj_set_style_bg_opa(ok, 230, 0);
    lv_obj_add_flag(ok, LV_OBJ_FLAG_CLICKABLE);
    ui_label_center(ok, "确定", FONT_SM, 0xFFFFFFFF, 0, 8, 110, 22);
    lv_obj_add_event_cb(ok, text_confirm_cb, LV_EVENT_CLICKED, app);
    modal_glass_fill(cancel, false, true);
    lv_obj_set_style_border_width(ok, 1, 0);
    lv_obj_set_style_border_color(ok, lv_color_hex(PAL.accent), 0);
    lv_obj_set_style_border_opa(ok, 240, 0);
    if (can_browse) {
        lv_obj_t *btn = ui_rect(panel, 620, 26, 110, 38, 19, PAL.card);
        lv_obj_set_style_bg_opa(btn, 170, 0);
        lv_obj_set_style_border_width(btn, 1, 0);
        lv_obj_set_style_border_color(btn, lv_color_hex(PAL.border_focus), 0);
        lv_obj_set_style_border_opa(btn, 150, 0);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        ui_label_center(btn, app->text_purpose == TEXT_ROOT ? "浏览目录" : "浏览文件",
                        FONT_SM, PAL.accent2, 0, 8, 110, 22);
        lv_obj_add_event_cb(btn, text_browse_cb, LV_EVENT_CLICKED, app);
        modal_glass_fill(btn, false, true);
    }
    {
        char in[512];
        if (app->text_purpose == TEXT_SMB_PASS ||
            app->text_purpose == TEXT_SSH_PASSWORD) {
            size_t n = strlen(app->input_buf);
            if (n > sizeof(in) - 2) n = sizeof(in) - 2;
            memset(in, '*', n);
            in[n] = '\0';
        } else {
            snprintf(in, sizeof(in), "%s", app->input_buf);
        }
        if (!in[0]) snprintf(in, sizeof(in), "输入内容...");
        dialog_publish_form(app, app->modal_title, app->modal_hint, in, NULL,
                            NULL, NULL, 0, text_hint, 0.54f, 0.52f);
    }
}

/* Fast path for the external OSK: only the input string (and for search the
 * result metadata) changes while typing, so update the dialog layer state
 * without tearing down and rebuilding the hidden LVGL modal panel. */
static void modal_text_sync(App *app)
{
    char body[2100], shown[2100];
    if (app->text_purpose == TEXT_SMB_PASS ||
        app->text_purpose == TEXT_SSH_PASSWORD) {
        size_t n = strlen(app->input_buf);
        if (n >= sizeof(body) - 1) n = sizeof(body) - 2;
        memset(body, '*', n);
        body[n] = '\0';
    } else {
        snprintf(body, sizeof(body), "%s", app->input_buf);
    }
    modal_input_tail(shown, sizeof(shown), body, 60);
    if (app->ui.modal_input && lv_obj_is_valid(app->ui.modal_input)) {
        lv_label_set_text(app->ui.modal_input, shown);
        lv_obj_set_style_text_color(app->ui.modal_input,
            lv_color_hex(app->input_buf[0] ? PAL.text : PAL.text3), 0);
    }
    char in[2100];
    if (app->text_purpose == TEXT_SMB_PASS ||
        app->text_purpose == TEXT_SSH_PASSWORD) {
        size_t n = strlen(app->input_buf);
        if (n >= sizeof(in) - 1) n = sizeof(in) - 2;
        memset(in, '*', n);
        in[n] = '\0';
    } else {
        snprintf(in, sizeof(in), "%s", app->input_buf);
    }
    if (!in[0]) snprintf(in, sizeof(in), "输入内容...");
    bool can_browse = app_files_pick_supported(app);
    const char *hint = "直接输入字符 / {A} 确认 / {B} 取消 / 退格 删除";
    if (can_browse)
        hint = app->text_purpose == TEXT_ROOT ?
            "{Y} 浏览目录 / {A} 确认 / {B} 取消 / 退格 删除" :
            "{Y} 浏览文件 / {A} 确认 / {B} 取消 / 退格 删除";
    char text_hint[192];
    ui_button_hint(app, text_hint, sizeof(text_hint), hint);
    dialog_publish_form(app, app->modal_title, app->modal_hint, in, NULL,
                        NULL, NULL, 0, text_hint, 0.54f, 0.52f);
}

static void modal_search_sync(App *app)
{
    char shown[300];
    if (app->search_buf[0]) modal_input_tail(shown, sizeof(shown), app->search_buf, 60);
    else snprintf(shown, sizeof(shown), "输入游戏名称...");
    if (app->ui.modal_input && lv_obj_is_valid(app->ui.modal_input)) {
        lv_label_set_text(app->ui.modal_input, shown);
        lv_obj_set_style_text_color(app->ui.modal_input,
            lv_color_hex(app->search_buf[0] ? PAL.text : PAL.text3), 0);
    }
    GameList list = library_query(&app->library, "all", SORT_NAME, FILTER_ALL,
                                  app->search_buf);
    if (app->search_focus >= list.count)
        app->search_focus = list.count > 0 ? list.count - 1 : 0;
    if (app->search_focus < 0) app->search_focus = 0;
    char search_hint[96];
    ui_button_hint(app, search_hint, sizeof(search_hint), "{A} 打开 / {B} 关闭");
    char names[64][128];
    const char *labs[64];
    const char *vals[64];
    int rn = 0;
    for (int i = 0; i < list.count && rn < 64; i++) {
        Game *g = list.items[i];
        snprintf(names[rn], sizeof(names[rn]), "%s", g->name);
        labs[rn] = names[rn];
        vals[rn] = catalog_zh_name(g->platform_id);
        rn++;
    }
    char in[300];
    if (app->search_buf[0]) snprintf(in, sizeof(in), "%s", app->search_buf);
    else snprintf(in, sizeof(in), "输入游戏名称...");
    dialog_publish_form(app, "搜索游戏", "在所有平台中按名称查找",
                        in, NULL, labs, vals, rn, search_hint,
                        0.58f, 0.82f);
    game_list_free(&list);
}

void ui_refresh_modal_input(App *app)
{
    if (!app) return;
    if (app->modal == MODAL_TEXT) { modal_text_sync(app); return; }
    if (app->modal == MODAL_SEARCH) { modal_search_sync(app); return; }
    ui_refresh_modal(app);
}

/* ── Confirm ──────────────────────────────────────────────────────────────── */

static void confirm_yes_cb(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    app->confirm_focus = 0;
    /* Reuse the keyboard path. */
    app_input(app, IN_CONFIRM, NULL);
}

static void confirm_no_cb(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    app_close_modal(app);
}

void ui_build_modal_confirm(App *app)
{
    lv_obj_t *panel = modal_panel(app, 600, 290);
    lv_obj_t *title = ui_label(panel, app->modal_title, FONT_XL, PAL.text,
                               30, 34, 540, 36);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_font_t *body_font = strlen(app->modal_body) > 120 ? FONT_XS : FONT_SM;
    lv_obj_t *body = ui_label(panel, app->modal_body, body_font,
                              PAL.text2, 30, 82, 540, 96);
    lv_label_set_long_mode(body, LV_LABEL_LONG_WRAP);
    lv_obj_t *yes = ui_rect(panel, 170, 196, 120, 44, 22, PAL.card);
    lv_obj_set_style_bg_opa(yes, 160, 0);
    lv_obj_add_flag(yes, LV_OBJ_FLAG_CLICKABLE);
    ui_label_center(yes, "确认", FONT_MD, PAL.text, 0, 10, 120, 24);
    lv_obj_add_event_cb(yes, confirm_yes_cb, LV_EVENT_CLICKED, app);
    lv_obj_t *no = ui_rect(panel, 310, 196, 120, 44, 22, PAL.card);
    lv_obj_set_style_bg_opa(no, 160, 0);
    lv_obj_add_flag(no, LV_OBJ_FLAG_CLICKABLE);
    ui_label_center(no, "取消", FONT_MD, PAL.text, 0, 10, 120, 24);
    lv_obj_add_event_cb(no, confirm_no_cb, LV_EVENT_CLICKED, app);
    modal_glass_fill(yes, app->confirm_focus == 0, true);
    modal_glass_fill(no, app->confirm_focus == 1, true);
    ui_focus_rainbow_animate(app->confirm_focus == 0 ? yes : no);
    char confirm_hint[96];
    ui_button_hint(app, confirm_hint, sizeof(confirm_hint),
                   "{A} 确认 / {B} 取消");
    ui_label_center(panel, confirm_hint, FONT_XS, PAL.text3, 0, 254, 600, 20);
    const char *cl[2] = {"确认", "取消"};
    dialog_publish_list(app, app->modal_title, DLG_SEL_CONFIRM, 0.50f, 0.34f,
                        cl, NULL, 2, app->modal_body,
                        "A 确认 / B 取消", NULL, NULL, false);
}

/* ── Choice ───────────────────────────────────────────────────────────────── */

static void choice_scroll_cb(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (app) app->core_scrolled = true;
}

static void choice_row_pressed_cb(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (app) app->core_scrolled = false;
}

static void choice_click_cb(lv_event_t *e)
{
    ModalCtx *ctx = lv_event_get_user_data(e);
    if (!ctx) return;
    App *app = ctx->app;
    /* A swipe inside the scrollable core list must not launch the core that
     * happens to be under the finger when it is released. */
    if (app->choice_purpose == CHOICE_CORE && app->core_scrolled) {
        app->core_scrolled = false;
        return;
    }
    int values[8] = {0, 4, 5, 6, 7, 8};
    int value = ctx->index;
    if (app->choice_purpose == CHOICE_THEME) value = ctx->index;
    else if (app->choice_purpose == CHOICE_COLUMNS) value = values[ctx->index];
    else if (app->choice_purpose == CHOICE_ICON_SIZE ||
             app->choice_purpose == CHOICE_APP_ICON_SIZE)
        value = ctx->index + 1;
    else if (app->choice_purpose == CHOICE_SORT) value = ctx->index;
    else if (app->choice_purpose == CHOICE_UI_SCALE) {
        int vals[16];
        int n = app_ui_scale_values(vals, 16, app_ui_scale_max(app));
        value = (ctx->index >= 0 && ctx->index < n) ? vals[ctx->index] : 100;
    }
    else if (app->choice_purpose == CHOICE_APP_SCALE ||
             app->choice_purpose == CHOICE_APP_SCALE_ITEM) {
        int vals[16];
        int n = app_ui_scale_values(vals, 16, 200);
        if (ctx->index <= 0) value = 0;
        else value = (ctx->index - 1 < n) ? vals[ctx->index - 1] : 100;
    }
    else value = ctx->index;
    app_do_choice(app, ctx->index, value);
}

static void choice_default_cb(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
    ModalCtx *ctx = lv_event_get_user_data(e);
    if (!ctx || !ctx->app) return;
    App *app = ctx->app;
    if (ctx->index < 0 || ctx->index >= app->files_open_with_count) return;
    int app_index = app->files_open_with_apps[ctx->index];
    app_close_modal(app);
    app_files_open_with(app, app_index, true);
}

void ui_build_modal_choice(App *app)
{
    const char *opts[512];
    const char *thumbs[64];
    const char *symbols[64];
    memset(thumbs, 0, sizeof(thumbs));
    memset(symbols, 0, sizeof(symbols));
    bool grid = false;
    int n = 0;
    app->core_scrolled = false;
    int shared_n = app_choice_index_count(app);
    if (shared_n >= 0) {
        n = shared_n;
        if (n > 64) n = 64;
        for (int i = 0; i < n; i++)
            opts[i] = app_choice_option_label(app, i);
    } else if (app->choice_purpose == CHOICE_CORE) {
        n = app->core_item_count;
        if (n > 64) n = 64;
        for (int i = 0; i < n; i++) opts[i] = app->core_items[i].label;
    } else if (app->choice_purpose == CHOICE_THEME) {
        if (theme_allowed_count() > 0) {
            bool auto_ok = theme_allowed_count() >= 2 &&
                           theme_allowed_index_of(0) >= 0 &&
                           theme_allowed_index_of(1) >= 0;
            int allowed = theme_allowed_count();
            if (allowed > 64) allowed = 64;
            n = 0;
            if (auto_ok) opts[n++] = "自动（深色/浅色）";
            for (int i = 0; i < allowed && n < 65; i++)
                opts[n++] = theme_allowed_label(i);
        } else {
            n = theme_builtin_count() + 1;
            opts[0] = "自动（深色/浅色）";
            for (int i = 0; i < n - 1; i++) opts[i + 1] = theme_preset_name(i);
        }
    } else if (app->choice_purpose == CHOICE_LAYOUT) {
        n = theme_layout_count() + 1;
        if (n > 64) n = 64;
        opts[0] = "太极桌面";
        for (int i = 1; i < n; i++) opts[i] = theme_layout_name(i - 1);
    } else if (app->choice_purpose == CHOICE_COLUMNS) {
        n = 6;
        const char *o[] = {"自动（按窗口宽度）", "4 列", "5 列", "6 列", "7 列", "8 列"};
        for (int i = 0; i < 6; i++) opts[i] = o[i];
    } else if (app->choice_purpose == CHOICE_SORT) {
        n = 4;
        const char *o[] = {"名称 A-Z", "最近游玩", "最多游玩", "收藏优先"};
        for (int i = 0; i < 4; i++) opts[i] = o[i];
    } else if (app->choice_purpose == CHOICE_RENDERER) {
        n = 4;
        const char *o[] = {"OpenGL", "OpenGL ES", "VULKAN", "软件（兼容）"};
        for (int i = 0; i < 4; i++) opts[i] = o[i];
    } else if (app->choice_purpose == CHOICE_LANGUAGE) {
        n = 2;
        opts[0] = "中文";
        opts[1] = "English";
    } else if (app->choice_purpose == CHOICE_EXTRACT_TARGET) {
        n = 2;
        opts[0] = "解压到当前目录";
        opts[1] = "解压到指定目录…";
    } else if (app->choice_purpose == CHOICE_OPEN_WITH) {
        n = app->files_open_with_count + (app->files_open_with_builtin ? 1 : 0);
        if (n > 64) n = 64;
        for (int i = 0; i < n; i++) {
            if (app->files_open_with_builtin) {
                if (i == 0) { opts[i] = "内置文本编辑器"; continue; }
                opts[i] = app->apps.apps[app->files_open_with_apps[i - 1]].name;
            } else {
                opts[i] = app->apps.apps[app->files_open_with_apps[i]].name;
            }
        }
    } else if (app->choice_purpose == CHOICE_ARCHIVE_FORMAT) {
        n = 3;
        opts[0] = "7Z";
        opts[1] = "ZIP";
        opts[2] = "TAR";
    } else if (app->choice_purpose == CHOICE_AVATAR) {
        int nb = user_avatar_builtin_count();
        if (nb > 62) nb = 62;
        n = 0;
        static char thumb_bufs[64][512];
        for (int i = 0; i < nb; i++) {
            const char *ap = user_avatar_builtin_path(i);
            if (i < 64 && ap && ap[0]) {
                snprintf(thumb_bufs[i], sizeof(thumb_bufs[i]), "A:%s", ap);
                thumbs[i] = thumb_bufs[i];
            }
            opts[n++] = user_avatar_builtin_label(i);
        }
        symbols[nb] = LV_SYMBOL_PLUS;
        opts[n++] = "选择图片…";
        symbols[nb + 1] = LV_SYMBOL_REFRESH;
        opts[n++] = "恢复默认头像";
        grid = true;
    } else if (app->choice_purpose == CHOICE_TIMEZONE) {
        n = app_timezone_option_count(app);
        if (n > 64) n = 64;
        for (int i = 0; i < n; i++) opts[i] = app_timezone_option_label(app, i);
    } else if (app->choice_purpose == CHOICE_UI_SCALE) {
        static char labels[16][24];
        int vals[16];
        int max = app_ui_scale_max(app);
        n = app_ui_scale_values(vals, 16, max);
        for (int i = 0; i < n; i++) {
            snprintf(labels[i], sizeof(labels[i]), "%.2fx  (%d%%)",
                     (double)vals[i] / 100.0, vals[i]);
            opts[i] = labels[i];
        }
    } else if (app->choice_purpose == CHOICE_ICON_SIZE ||
               app->choice_purpose == CHOICE_APP_ICON_SIZE) {
        n = 3;
        opts[0] = "1x1";
        opts[1] = "2x2";
        opts[2] = "3x3";
    } else if (app->choice_purpose == CHOICE_GAMEPAD_PROFILE) {
        n = GPAD_PROFILE_COUNT;
        for (int i = 0; i < n; i++) opts[i] = gamepad_profile_label(i);
    } else if (app->choice_purpose == CHOICE_APP_SCALE ||
               app->choice_purpose == CHOICE_APP_SCALE_ITEM) {
        static char labels[16][24];
        static char follow[64];
        bool item = app->choice_purpose == CHOICE_APP_SCALE_ITEM;
        int eff = app_third_party_scale_setting(app);
        snprintf(follow, sizeof(follow), "%s (%d%%)",
                 item ? "跟随全局缩放" : "跟随界面缩放", eff);
        opts[0] = follow;
        int vals[16];
        int vn = app_ui_scale_values(vals, 16, 200);
        n = 1;
        for (int i = 0; i < vn; i++) {
            snprintf(labels[i], sizeof(labels[i]), "%.2fx  (%d%%)",
                     (double)vals[i] / 100.0, vals[i]);
            opts[n++] = labels[i];
        }
    } else {
        n = 4;
        const char *o[] = {"全部游戏", "仅收藏", "未游玩", "多人游戏"};
        for (int i = 0; i < 4; i++) opts[i] = o[i];
    }
    if (n <= 0) {
        fprintf(stderr, "[modal] choice without options\n");
        app_close_modal(app);
        return;
    }
    /* A list can shrink (e.g. timezone/cores) while the saved focus still
     * points past the end; clamp before indexing options[]. */
    if (app->choice_focus < 0) app->choice_focus = 0;
    if (app->choice_focus >= n) app->choice_focus = n - 1;
    dialog_publish_list(app, app->modal_title, DLG_SEL_CHOICE, 0.58f, 0.88f,
                        (const char *const *)opts, NULL, n, NULL,
                        "A 确认 / B 取消", thumbs, symbols, grid);

    int current = -1;
    if (shared_n >= 0) {
        current = app_choice_current_option(app);
    } else if (app->choice_purpose == CHOICE_TIMEZONE) {
        current = app_timezone_current_option(app);
    } else if (app->choice_purpose == CHOICE_LANGUAGE) {
        current = app->config.language == 1 ? 1 : 0;
    } else if (app->choice_purpose == CHOICE_THEME) {
        if (theme_allowed_count() > 0) {
            bool auto_ok = theme_allowed_count() >= 2 &&
                           theme_allowed_index_of(0) >= 0 &&
                           theme_allowed_index_of(1) >= 0;
            if (auto_ok && app->config.theme_auto) {
                current = 0;
            } else {
                current = theme_allowed_index_of(app->active_theme);
                if (current < 0) current = 0;
                if (auto_ok) current++;
            }
        } else {
            current = app->config.theme_auto ? 0 : app->config.theme + 1;
        }
    } else if (app->choice_purpose == CHOICE_LAYOUT) {
        current = 0;
        for (int i = 0; i < theme_layout_count(); i++) {
            if (strcmp(theme_layout_name(i), app->config.layout_name) == 0) {
                current = i + 1;
                break;
            }
        }
    } else if (app->choice_purpose == CHOICE_COLUMNS) {
        const int vals[] = {0, 4, 5, 6, 7, 8};
        for (int i = 0; i < 6; i++)
            if (vals[i] == app->grid_columns) current = i;
    } else if (app->choice_purpose == CHOICE_RENDERER) {
        const char *cfg = app->config.renderer;
        if (strstr(cfg, "gles") || strstr(cfg, "GLES")) current = 1;
        else if (strstr(cfg, "vulkan") || strstr(cfg, "Vulkan")) current = 2;
        else if (strstr(cfg, "software") || strstr(cfg, "Software") ||
                 strcmp(cfg, "sw") == 0 || strcmp(cfg, "sdl") == 0) current = 3;
        else if (*cfg) current = 0;
    } else if (app->choice_purpose == CHOICE_ICON_SIZE) {
        Game *g = app->choice_game_id[0]
                      ? library_find_game(&app->library, app->choice_game_id)
                      : NULL;
        if (g && g->icon_size >= 1 && g->icon_size <= 3)
            current = g->icon_size - 1;
    } else if (app->choice_purpose == CHOICE_APP_ICON_SIZE) {
        AppEntry *ae = (app->app_edit_index >= 0 &&
                        app->app_edit_index < app->apps.count)
                           ? &app->apps.apps[app->app_edit_index] : NULL;
        if (ae) {
            if (ae->icon_size >= 1 && ae->icon_size <= 3)
                current = ae->icon_size - 1;
            else {
                int fp = -1;
                for (int i = 0; i < app->app_filter_count; i++) {
                    if (app->app_filter[i] == app->app_edit_index) {
                        fp = i;
                        break;
                    }
                }
                current = (fp == 0) ? 1 : 0;
            }
        }
    } else if (app->choice_purpose == CHOICE_SORT) {
        current = app->sort_mode;
    } else if (app->choice_purpose == CHOICE_FILTER) {
        current = app->filter_mode;
    } else if (app->choice_purpose == CHOICE_GAMEPAD_PROFILE) {
        current = gamepad_profile_current_id();
    } else if (app->choice_purpose == CHOICE_UI_SCALE &&
               !app->config.ui_scale_auto) {
        int vals[16];
        int vn = app_ui_scale_values(vals, 16, app_ui_scale_max(app));
        for (int i = 0; i < vn; i++)
            if (vals[i] == app->config.ui_scale) current = i;
    } else if (app->choice_purpose == CHOICE_APP_SCALE) {
        current = 0;
        if (app->config.app_scale >= 100) {
            int vals[16];
            int vn = app_ui_scale_values(vals, 16, 200);
            for (int i = 0; i < vn; i++)
                if (vals[i] == app->config.app_scale) current = i + 1;
        }
    } else if (app->choice_purpose == CHOICE_APP_SCALE_ITEM) {
        current = 0;
        int cur_scale = 0;
        if (app->app_edit_index >= 0 && app->app_edit_index < app->apps.count)
            cur_scale = app->apps.apps[app->app_edit_index].scale;
        if (cur_scale >= 100) {
            int vals[16];
            int vn = app_ui_scale_values(vals, 16, 200);
            for (int i = 0; i < vn; i++)
                if (vals[i] == cur_scale) current = i + 1;
        }
    }
    if (current >= n) current = -1;

    /* Keep the list window slightly shorter than the panel: at 1080p seven
     * rows clipped the last one against the hint.  Six rows always fit, and
     * the edge-triggered window below still reaches every entry. */
    int max_visible = 6;
    int phys_h = app->backend.height > 0 ? app->backend.height : app->layout.h;
    if (phys_h <= 260) max_visible = 2;
    else if (phys_h <= 360) max_visible = 4;
    else if (phys_h <= 520) max_visible = 5;
    int visible = n < max_visible ? n : max_visible;
    if (visible < 1) visible = 1;
    int list_h = visible * 48;
    /* LVGL 会在可视区底部多画一行，预留一行高度避免压住按键提示。 */
    int h = 170 + list_h;
    lv_obj_t *panel = modal_panel(app, 600, h);
    lv_obj_t *title = ui_label(panel, app->modal_title, FONT_XL, PAL.text,
                               30, 26, 540, 34);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    lv_obj_t *line = ui_rect(panel, 30, 72, 540, 1, 0, PAL.border);
    lv_obj_set_style_bg_opa(line, 150, 0);

    /* The shared modal cap may make the panel shorter than the requested
     * list; recompute how many rows actually fit so nothing clips. */
    {
        lv_obj_update_layout(panel);
        int panel_h = ui_unscale_y(lv_obj_get_height(panel));
        int avail = panel_h - 88 - 28;
        int fit = avail > 0 ? avail / 48 : 1;
        if (fit < 1) fit = 1;
        if (visible > fit) visible = fit;
        list_h = visible * 48;
    }

    /* Edge-triggered list scrolling: the focus moves inside the visible
     * window and the window only shifts when it reaches the top/bottom row.
     * Centering the focused row made long lists jump on every step. */
    int start_index = 0;
    if (n > visible) {
        if (app->choice_top < 0) app->choice_top = 0;
        if (app->choice_top > n - visible) app->choice_top = n - visible;
        if (app->choice_focus < app->choice_top)
            app->choice_top = app->choice_focus;
        else if (app->choice_focus >= app->choice_top + visible)
            app->choice_top = app->choice_focus - visible + 1;
        if (app->choice_top > n - visible) app->choice_top = n - visible;
        start_index = app->choice_top;
    } else {
        app->choice_top = 0;
    }

    /* Core lists can be long; use a real scroll container so touch users can
     * reach every core and the trailing "all installed"/"back" rows. */
    lv_obj_t *list_parent = panel;
    lv_obj_t *scroll = NULL;
    int list_x = 30, list_y = 80;
    if (app->choice_purpose == CHOICE_CORE) {
        scroll = lv_obj_create(panel);
        lv_obj_remove_style_all(scroll);
        lv_obj_set_pos(scroll, ui_scale_x(30), ui_scale_y(88));
        lv_obj_set_size(scroll, ui_scale_x(540), ui_scale_y(list_h));
        lv_obj_set_style_bg_opa(scroll, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(scroll, 0, 0);
        lv_obj_set_style_pad_all(scroll, 0, 0);
        lv_obj_set_style_radius(scroll, 0, 0);
        lv_obj_set_scroll_dir(scroll, LV_DIR_VER);
        ui_scrollbar_style(scroll);
        lv_obj_add_flag(scroll, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(scroll, choice_scroll_cb, LV_EVENT_SCROLL, app);
        list_parent = scroll;
        list_x = 0;
        list_y = 0;
    }
    int first = scroll ? 0 : start_index;
    int last = scroll ? n : start_index + visible;
    g_ch_first = first;
    g_ch_built = last - first;
    if (g_ch_built > 64) g_ch_built = 64;
    g_ch_total = n;
    for (int k = 0; k < 64; k++) { g_ch_rows[k] = NULL; g_ch_dots[k] = NULL; }
    lv_obj_t *focus_row = NULL;
    for (int i = first; i < last && i < n; i++) {
        bool sel = i == app->choice_focus;
        int ry = list_y + (scroll ? i * 48 : (i - start_index) * 48);
        lv_obj_t *row = ui_comp_row(list_parent, list_x, ry,
                                    scroll ? 526 : 540, 44, 14);
        lv_obj_set_style_bg_opa(row, 80, 0);
        modal_glass_fill(row, sel, false);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, choice_row_pressed_cb, LV_EVENT_PRESSED, app);
        int text_x = 18;
        int text_w = 480;
        if (app->choice_purpose == CHOICE_OPEN_WITH) {
            bool builtin = app->files_open_with_builtin;
            bool is_builtin = builtin && i == 0;
            int list_index = builtin ? i - 1 : i;
            text_x = 54;
            text_w = 380;
            if (is_builtin) {
                ui_label(row, LV_SYMBOL_EDIT, FONT_MD, PAL.accent2,
                         14, 9, 28, 24);
            } else {
                int app_index = (list_index >= 0 &&
                                 list_index < app->files_open_with_count) ?
                                app->files_open_with_apps[list_index] : -1;
                AppEntry *ae = (app_index >= 0) ? &app->apps.apps[app_index] : NULL;
                char *src = (ae && ae->icon[0] && file_exists(ae->icon)) ?
                            ui_img_src(ae->icon) : NULL;
                if (src) {
                    lv_obj_t *icon = lv_image_create(row);
                    lv_obj_remove_flag(icon, LV_OBJ_FLAG_CLICKABLE);
                    lv_obj_remove_style_all(icon);
                    lv_obj_set_pos(icon, 14, 10);
                    lv_obj_set_size(icon, 28, 28);
                    lv_image_set_src(icon, src);
                    lv_image_set_inner_align(icon, LV_IMAGE_ALIGN_CONTAIN);
                    free(src);
                } else {
                    ui_label(row, LV_SYMBOL_FILE, FONT_MD, PAL.text2,
                             14, 9, 28, 24);
                }
            }
            int def_index = builtin ? app->files_open_with_default + 1
                                    : app->files_open_with_default;
            if (is_builtin) {
                /* The built-in editor has no "set as default" action. */
            } else if (def_index >= 0 && i == def_index) {
                ui_label(row, "当前默认", FONT_XS, PAL.accent2,
                         386, 16, 146, 18);
            } else {
                lv_obj_t *def = ui_rect(row, 452, 11, 76, 26, 13, PAL.card_soft);
                lv_obj_set_style_bg_opa(def, 180, 0);
                lv_obj_set_style_border_width(def, 1, 0);
                lv_obj_set_style_border_color(def, lv_color_hex(PAL.border_focus), 0);
                lv_obj_set_style_border_opa(def, 90, 0);
                lv_obj_add_flag(def, LV_OBJ_FLAG_CLICKABLE);
                ui_glass_attach(def, 13, false);
                ui_label_center(def, "设为默认", FONT_XS, PAL.text2,
                                0, 5, 76, 16);
                ModalCtx *dctx = xmalloc(sizeof(*dctx));
                dctx->app = app;
                dctx->index = list_index;
                dctx->id[0] = '\0';
                lv_obj_add_event_cb(def, choice_default_cb, LV_EVENT_CLICKED, dctx);
                lv_obj_add_event_cb(def, modal_ctx_free, LV_EVENT_DELETE, dctx);
            }
        }
        lv_obj_t *opt = ui_label(row, opts[i], FONT_MD, PAL.text,
                                 text_x, 12, text_w, 24);
        lv_label_set_long_mode(opt, LV_LABEL_LONG_DOT);
        if (i == current && app->choice_purpose != CHOICE_OPEN_WITH) {
            ui_label_center(row, LV_SYMBOL_OK, FONT_SM, PAL.success,
                            498, 14, 24, 20);
        }
        if (i - first >= 0 && i - first < 64) g_ch_rows[i - first] = row;
        ModalCtx *ctx = xmalloc(sizeof(*ctx));
        ctx->app = app;
        ctx->index = i;
        ctx->id[0] = '\0';
        lv_obj_add_event_cb(row, choice_click_cb, LV_EVENT_CLICKED, ctx);
        lv_obj_add_event_cb(row, modal_ctx_free, LV_EVENT_DELETE, ctx);
        if (i == app->choice_focus)
            focus_row = row;
    }
    if (scroll && focus_row) {
        lv_obj_update_layout(scroll);
        lv_obj_scroll_to_view(focus_row, LV_ANIM_OFF);
    }
    if (focus_row) ui_focus_rainbow_animate(focus_row);
    const char *hint;
    if (app->choice_purpose == CHOICE_CORE)
        hint = app->core_picker_all ?
            "{A} 确认 / {B} 返回兼容核心" :
            "{A} 确认 / {B} 取消";
    else if (app->choice_purpose == CHOICE_OPEN_WITH)
        hint = (app->files_open_with_builtin &&
                app->files_open_with_count == 0)
            ? "{A} 打开 / {B} 返回"
            : "{A} 仅本次打开 / {Y} 设为默认 / {B} 返回";
    else
        hint = "{A} 确认 / {B} 取消";
    char hintbuf[160];
    ui_button_hint(app, hintbuf, sizeof(hintbuf), hint);
    ui_label_center(panel, hintbuf, FONT_XS, PAL.text3, 0, h - 36, 600, 20);
}

/* ── Menu ─────────────────────────────────────────────────────────────────── */

static void menu_click_cb(lv_event_t *e)
{
    ModalCtx *ctx = lv_event_get_user_data(e);
    if (!ctx) return;
    App *app = ctx->app;
    const char *labels[20];
    MenuAction acts[20];
    int n = 0;
    app_menu_labels(app, labels, acts, &n);
    const char *menu_title = app->menu_game_id[0] ? "游戏选项" : "工具菜单";
    dialog_publish_list(app, menu_title, DLG_SEL_MENU, 0.68f, 0.90f,
                        (const char *const *)labels, NULL, n, NULL,
                        "A 确认 / B 关闭", NULL, NULL, false);
    if (ctx->index >= 0 && ctx->index < n) app_run_menu_action(app, acts[ctx->index]);
}

static void menu_info_close_cb(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    app_close_modal(app);
}

static void ui_build_modal_menu_info(App *app)
{
    static const char *keys[5] = {"名称", "类型", "大小", "修改时间", "位置"};
    const char *vals[5] = {
        app->file_info_name, app->file_info_type, app->file_info_size,
        app->file_info_time, app->file_info_path,
    };
    int n = 5;
    int h = 130 + n * 50;
    lv_obj_t *panel = modal_panel(app, 560, h);
    ui_label(panel, "文件属性", FONT_XL, PAL.text, 30, 26, 500, 34);
    lv_obj_t *line = ui_rect(panel, 30, 72, 500, 1, 0, PAL.border);
    lv_obj_set_style_bg_opa(line, 150, 0);
    for (int i = 0; i < n; i++) {
        lv_obj_t *row = ui_rect(panel, 30, 84 + i * 50, 500, 42, 12, PAL.card);
        lv_obj_set_style_bg_opa(row, 55, 0);
        modal_glass_fill(row, false, false);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        ui_label(row, keys[i], FONT_XS, PAL.text3, 18, 12, 84, 20);
        lv_obj_t *v = ui_label(row, vals[i], i == 0 ? FONT_MD : FONT_SM,
                               i == 0 ? PAL.accent2 : PAL.text,
                               110, i == 0 ? 9 : 11, 372, 24);
        lv_label_set_long_mode(v, LV_LABEL_LONG_DOT);
        lv_obj_add_event_cb(row, menu_info_close_cb, LV_EVENT_CLICKED, app);
    }
    char hint[64];
    ui_button_hint(app, hint, sizeof(hint), "{A} / {B} / Esc 关闭");
    ui_label_center(panel, hint, FONT_XS, PAL.text3, 0, h - 34, 560, 20);
    dialog_publish_rows(app, DLG_SEL_NONE, "文件属性", NULL,
                        keys, vals, n, hint, 0.52f, 0.64f);
}

static int g_menu_scroll_y;

static void menu_scroll_cb(lv_event_t *e)
{
    lv_obj_t *list = lv_event_get_target(e);
    if (list) g_menu_scroll_y = (int)lv_obj_get_scroll_y(list);
}

void ui_build_modal_menu(App *app)
{
    if (app->menu_info) {
        ui_build_modal_menu_info(app);
        return;
    }    const char *labels[20];
    MenuAction acts[20];
    int n = 0;
    app_menu_labels(app, labels, acts, &n);
    /* Long menus (the file manager has up to 15 entries) used to be scaled
     * down until the whole list fitted, which made the text unreadable.
     * Cap the panel to the available height and scroll the rows instead. */
    UiLayout *L = &app->layout;
    int max_h = L->h - L->pad * 2;
    if (max_h < 200) max_h = 200;
    int h = 130 + n * 50;
    if (h > max_h) h = max_h;
    const char *menu_title = app->menu_game_id[0] ? "游戏选项" : "工具菜单";
    lv_obj_t *panel = modal_panel(app, 560, h);
    ui_label(panel, menu_title, FONT_XL, PAL.text, 30, 26, 500, 34);
    lv_obj_t *line = ui_rect(panel, 30, 72, 500, 1, 0, PAL.border);
    lv_obj_set_style_bg_opa(line, 150, 0);
    int list_top = 84;
    lv_obj_update_layout(panel);
    int panel_h = ui_unscale_y(lv_obj_get_height(panel));
    int list_h = panel_h - list_top - 46;
    if (list_h < 50) list_h = 50;
    lv_obj_t *list = ui_comp_card(panel, 30, list_top, 500, list_h, 0);
    lv_obj_set_style_bg_opa(list, 0, 0);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    ui_scrollbar_style(list);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_event_cb(list, menu_scroll_cb, LV_EVENT_SCROLL, NULL);
    app->ui.modal_scroll = list;
    lv_obj_t *focus_row = NULL;
    for (int i = 0; i < n; i++) {
        bool sel = i == app->menu_focus;
        lv_obj_t *row = ui_comp_row(list, 0, i * 50, 484, 42, 12);
        lv_obj_set_style_bg_opa(row, 65, 0);
        modal_glass_fill(row, sel, false);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        ui_label(row, labels[i], FONT_MD, PAL.text, 18, 9, 450, 24);
        if (acts[i] == MENU_QUIT) lv_obj_set_style_text_color(
            lv_obj_get_child(row, 0), lv_color_hex(PAL.danger), 0);
        ModalCtx *ctx = xmalloc(sizeof(*ctx));
        ctx->app = app;
        ctx->index = i;
        ctx->id[0] = '\0';
        lv_obj_add_event_cb(row, menu_click_cb, LV_EVENT_CLICKED, ctx);
        lv_obj_add_event_cb(row, modal_ctx_free, LV_EVENT_DELETE, ctx);
        if (sel) focus_row = row;
    }
    if (focus_row) {
        lv_obj_update_layout(list);
        lv_obj_scroll_to_y(list, g_menu_scroll_y, LV_ANIM_OFF);
        int row_y = ui_scale_y(app->menu_focus * 50);
        int row_h = ui_scale_y(42);
        int view_h = lv_obj_get_height(list);
        int sy = (int)lv_obj_get_scroll_y(list);
        if (row_y < sy)
            lv_obj_scroll_to_y(list, row_y, LV_ANIM_OFF);
        else if (row_y + row_h > sy + view_h)
            lv_obj_scroll_to_y(list, row_y + row_h - view_h, LV_ANIM_OFF);
        ui_focus_rainbow_animate(focus_row);
    }
    char hint[128];
    ui_button_hint(app, hint, sizeof(hint),
                   "{A} 执行 / {B} 关闭");
    ui_label_center(panel, hint, FONT_XS, PAL.text3, 0, h - 34, 560, 20);
    dialog_publish_list(app, menu_title, DLG_SEL_MENU, 0.68f, 0.90f,
                        (const char *const *)labels, NULL, n, NULL, hint, NULL, NULL, false);
}

/* ── Roots ────────────────────────────────────────────────────────────────── */

static void roots_row_cb(lv_event_t *e)
{
    ModalCtx *ctx = lv_event_get_user_data(e);
    if (!ctx) return;
    App *app = ctx->app;
    app->roots_focus = ctx->index;
    if (app->config.root_count > 0) {
        app_open_confirm(app, CONFIRM_REMOVE_ROOT, ctx->index,
                         "移除这个目录？", app->config.roots[ctx->index]);
    }
}

void ui_build_modal_roots(App *app)
{
    int count = app->config.root_count;
    int visible = count > 8 ? 8 : (count > 0 ? count : 1);
    int h = 116 + visible * 44 + 26;
    lv_obj_t *panel = modal_panel(app, 820, h);
    modal_common_title(app, panel, "游戏目录",
                       "太极会扫描这些目录下的平台子文件夹");
    if (count == 0) {
        ui_label(panel, "还没有添加目录。", FONT_MD, PAL.text2, 34, 140, 700, 30);
    } else {
        if (app->roots_focus >= count) app->roots_focus = count - 1;
        if (app->roots_focus < 0) app->roots_focus = 0;
        /* The old builder stopped at eight roots, while the input handler
         * still let the focus run to the end of a longer list.  Scroll instead
         * so every configured directory stays reachable. */
        lv_obj_t *list = lv_obj_create(panel);
        lv_obj_remove_style_all(list);
        lv_obj_set_pos(list, ui_scale_x(30), ui_scale_y(116));
        lv_obj_set_size(list, ui_scale_x(760), ui_scale_y(visible * 44));
        lv_obj_set_style_pad_all(list, 0, 0);
        lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
        lv_obj_set_scroll_dir(list, LV_DIR_VER);
        ui_scrollbar_style(list);
        lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_t *roots_focus_row = NULL;
        for (int i = 0; i < count; i++) {
            bool sel = i == app->roots_focus;
            lv_obj_t *row = ui_comp_row(list, 0, i * 44, 760, 38, 12);
            lv_obj_set_style_bg_opa(row, 75, 0);
            modal_glass_fill(row, sel, false);
            lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_t *path = ui_label(row, app->config.roots[i], FONT_SM,
                                      PAL.text, 14, 8, 730, 22);
            lv_label_set_long_mode(path, LV_LABEL_LONG_DOT);
            ModalCtx *ctx = xmalloc(sizeof(*ctx));
            ctx->app = app;
            ctx->index = i;
            ctx->id[0] = '\0';
            lv_obj_add_event_cb(row, roots_row_cb, LV_EVENT_CLICKED, ctx);
            lv_obj_add_event_cb(row, modal_ctx_free, LV_EVENT_DELETE, ctx);
            if (sel) roots_focus_row = row;
        }
        if (roots_focus_row) {
            lv_obj_update_layout(list);
            lv_obj_scroll_to_view(roots_focus_row, LV_ANIM_OFF);
            ui_focus_rainbow_animate(roots_focus_row);
        }
    }
    char roots_hint[96];
    ui_button_hint(app, roots_hint, sizeof(roots_hint),
                   "{X} 添加目录 / {A} 移除选中目录 / {B} 关闭");
    ui_label(panel, roots_hint, FONT_XS, PAL.text3, 30,
             116 + visible * 44 + 2, 760, 20);
    {
        const char *rlabs[64];
        int rn = count > 64 ? 64 : count;
        for (int i = 0; i < rn; i++) rlabs[i] = app->config.roots[i];
        dialog_publish_rows(app, DLG_SEL_ROOTS, "游戏目录",
                            "太极会扫描这些目录下的平台子文件夹",
                            rlabs, NULL, rn, roots_hint, 0.56f, 0.78f);
    }
}

/* ── Mapping ──────────────────────────────────────────────────────────────── */

void ui_build_modal_mapping(App *app)
{
    lv_obj_t *panel = modal_panel(app, 700, 436);
    ui_label(panel, "手动按键映射", FONT_XL, PAL.text, 30, 26, 640, 34);
    ui_label(panel, "依次按下手柄上要绑定的按键。Esc 取消。", FONT_SM, PAL.text2, 30, 66, 640, 24);
    char step_a[64], step_b[64], step_x[64], step_y[64];
    snprintf(step_a, sizeof(step_a), "确认键（%s）",
             backend_button_confirm_label(&app->backend));
    snprintf(step_b, sizeof(step_b), "取消键（%s）",
             backend_button_cancel_label(&app->backend));
    snprintf(step_x, sizeof(step_x), "主菜单键（%s）",
             backend_button_west_label(&app->backend));
    snprintf(step_y, sizeof(step_y), "次菜单键（%s）",
             backend_button_north_label(&app->backend));
    const char *steps[] = {step_a, step_b, step_x, step_y};
    int x = 30;
    for (int i = 0; i < 4; i++) {
        int y = 104 + i * 58;
        bool cur = i == app->mapping_step;
        bool done = i < app->mapping_step;
        lv_obj_t *row = ui_rect(panel, x, y, 640, 46, 14,
                                cur ? PAL.accent : PAL.card);
        lv_obj_set_style_bg_opa(row, cur ? 36 : 75, 0);
        modal_glass_fill(row, cur, false);
        ui_label(row, steps[i], FONT_MD, cur ? PAL.accent2 : PAL.text, 18, 11, 300, 24);
        char val[64];
        if (done) snprintf(val, sizeof(val), "按钮 #%d", app->mapping_values[i]);
        else if (cur) snprintf(val, sizeof(val), "请按键...");
        else snprintf(val, sizeof(val), "等待");
        lv_obj_t *v = ui_label(row, val, FONT_SM, cur ? PAL.warning : PAL.text3, 380, 12, 240, 24);
        lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
    }
    ui_label(panel, "捕获后会自动保存并启用自定义映射", FONT_XS, PAL.text3,
             30, 396, 500, 20);
    lv_obj_t *mcancel = ui_rect(panel, 560, 380, 110, 40, 20, PAL.card);
    lv_obj_set_style_bg_opa(mcancel, 170, 0);
    lv_obj_set_style_border_width(mcancel, 1, 0);
    lv_obj_set_style_border_color(mcancel, lv_color_hex(PAL.border), 0);
    lv_obj_add_flag(mcancel, LV_OBJ_FLAG_CLICKABLE);
    ui_label_center(mcancel, "取消", FONT_SM, PAL.text2, 0, 8, 110, 22);
    lv_obj_add_event_cb(mcancel, text_cancel_cb, LV_EVENT_CLICKED, app);
    modal_glass_fill(mcancel, false, true);
    {
        const char *ml[4] = {step_a, step_b, step_x, step_y};
        char mv[4][64];
        for (int i = 0; i < 4; i++) {
            if (i < app->mapping_step)
                snprintf(mv[i], sizeof(mv[i]), "按钮 #%d",
                         app->mapping_values[i]);
            else if (i == app->mapping_step)
                snprintf(mv[i], sizeof(mv[i]), "请按键...");
            else
                snprintf(mv[i], sizeof(mv[i]), "等待");
        }
        dialog_publish_rows(app, DLG_SEL_MAPPING, "手动按键映射",
                            "依次按下手柄上要绑定的按键。Esc 取消。",
                            ml, (const char *const *)mv, 4,
                            "捕获后会自动保存并启用自定义映射 / Esc 取消",
                            0.52f, 0.66f);
    }
    (void)panel_title;
}

/* ── Help ─────────────────────────────────────────────────────────────────── */

void ui_build_modal_help(App *app)
{
    lv_obj_t *panel = modal_panel(app, 840, 604);
    ui_label(panel, "操作帮助", FONT_XL, PAL.text, 30, 26, 720, 34);
    lv_obj_t *line = ui_rect(panel, 30, 72, 720, 1, 0, PAL.border);
    lv_obj_set_style_bg_opa(line, 150, 0);
    static const struct { const char *k; const char *d; } rows[] = {
        {"方向键", "移动焦点"},
        {"{A} / Enter", "进入平台 / 启动或恢复应用"},
        {"{B} / Esc", "关闭弹窗或退一层"},
        {"{Y}", "主界面搜索 / 收藏游戏"},
        {"{X} / {START}", "主界面选项菜单 / 工具菜单"},
        {"{L1} / {R1}", "应用/游戏库切换分类，其他页切换栏目"},
        {"{L2}", "应用库收藏当前应用"},
        {"{R2}", "打开控制中心"},
        {"{BACK}", "显示本帮助"},
        {"首行 / 侧栏首项", "按上进入顶部导航，再进状态栏"},
        {"长按电源键", "打开电源菜单"},
        {"{GUIDE}", "从外部程序返回太极"},
        {"F11 / F5", "全屏 / 扫描"},
        {"Ctrl+Q", "退出太极"},
        {"模拟器命令", "设置 / 模拟器；支持 %ROM% %NAME% %PLATFORM% %DIR%"},
    };
    int nr = (int)(sizeof(rows) / sizeof(rows[0]));
    int label_w = 0;
    char lab[96];
    for (int i = 0; i < nr; i++) {
        ui_button_hint(app, lab, sizeof(lab), rows[i].k);
        int tw = ui_text_width(lab, (uint32_t)strlen(lab), FONT_MD, 0);
        if (tw > label_w) label_w = tw;
    }
    label_w = ui_clamp(label_w + 16, 120, 260);
    {
        char hk[16][96];
        const char *hl[16];
        const char *hv[16];
        int hn = nr > 16 ? 16 : nr;
        for (int i = 0; i < hn; i++) {
            ui_button_hint(app, hk[i], sizeof(hk[i]), rows[i].k);
            hl[i] = hk[i];
            hv[i] = rows[i].d;
        }
        dialog_publish_list(app, "操作帮助", DLG_SEL_NONE, 0.60f, 0.84f,
                            hl, hv, hn, "手柄按键 / 键盘按键",
                            "A / B / Esc 关闭", NULL, NULL, false);
    }
    int desc_w = 768 - label_w - 14;
    lv_obj_update_layout(panel);
    int panel_h = ui_unscale_y(lv_obj_get_height(panel));
    int scroll_h = panel_h - 90 - 28;
    if (scroll_h < 80) scroll_h = 80;
    lv_obj_t *scroll = lv_obj_create(panel);
    lv_obj_remove_style_all(scroll);
    lv_obj_set_pos(scroll, ui_scale_x(36), ui_scale_y(90));
    lv_obj_set_size(scroll, ui_scale_x(768), ui_scale_y(scroll_h));
    lv_obj_set_style_pad_all(scroll, 0, 0);
    lv_obj_set_style_bg_opa(scroll, LV_OPA_TRANSP, 0);
    lv_obj_set_scroll_dir(scroll, LV_DIR_VER);
    ui_scrollbar_style(scroll);
    lv_obj_add_flag(scroll, LV_OBJ_FLAG_SCROLLABLE);
    /* Row pitch must follow the scaled font, otherwise a fitted sheet at
     * 1.8x draws the key labels on top of each other. */
    int row_h = ui_unscale_y(lv_font_get_line_height(FONT_SM)) + 6;
    if (row_h < 22) row_h = 22;
    for (int i = 0; i < nr; i++) {
        ui_button_hint(app, lab, sizeof(lab), rows[i].k);
        lv_obj_t *kl = ui_label(scroll, lab, FONT_SM, PAL.accent2, 0,
                                i * row_h, label_w - 8, row_h - 2);
        lv_label_set_long_mode(kl, LV_LABEL_LONG_DOT);
        lv_obj_t *d = ui_label(scroll, rows[i].d, FONT_SM, PAL.text2,
                              label_w, i * row_h + 2, desc_w - 6, 22);
        lv_label_set_long_mode(d, LV_LABEL_LONG_DOT);
    }
    app->ui.modal_scroll = scroll;
    char close_hint[96];
    ui_button_hint(app, close_hint, sizeof(close_hint),
                   "{A} / {B} / Esc 关闭");
    ui_label_center(panel, close_hint, FONT_XS, PAL.text3, 0,
                    panel_h - 22, 840, 20);
    (void)app;
}


/* ── Editor key hints ─────────────────────────────────────────────────────── */

void ui_build_modal_editor_help(App *app)
{
    UiLayout *L = &app->layout;
    int max_h = L->h - L->pad * 2;
    if (max_h < 260) max_h = 260;
    int h = max_h < 392 ? max_h : 392;
    lv_obj_t *panel = modal_panel(app, 640, h);
    ui_label(panel, "文本编辑器", FONT_XL, PAL.text, 30, 22, 580, 34);
    ui_label(panel, "手柄按键 / 键盘按键", FONT_XS, PAL.text3, 30, 58, 580, 18);
    lv_obj_t *line = ui_rect(panel, 30, 84, 580, 1, 0, PAL.border);
    lv_obj_set_style_bg_opa(line, 150, 0);

    static const struct { const char *keys; const char *desc; } rows[] = {
        { "方向键 / 左摇杆", "移动光标（左右可跨行）" },
        { "{A}",   "呼出屏幕键盘，输入直接插入光标位置" },
        { "{Y}",   "退格（删除光标前的字符）" },
        { "{X}",   "在光标处换行" },
        { "{B}",   "返回文件管理器" },
        { "{START}", "保存文件" },
        { "{BACK}", "显示本按键提示" },
        { "{L1} / {R1}", "上下翻 10 行" },
        { "{L2} / {R2}", "跳到首行 / 末行" },
    };
    int n = (int)(sizeof(rows) / sizeof(rows[0]));
    {
        char ek[16][96];
        const char *el[16];
        const char *ev[16];
        int en = n > 16 ? 16 : n;
        for (int i = 0; i < en; i++) {
            ui_button_hint(app, ek[i], sizeof(ek[i]), rows[i].keys);
            el[i] = ek[i];
            ev[i] = rows[i].desc;
        }
        dialog_publish_list(app, "文本编辑器", DLG_SEL_NONE, 0.54f, 0.72f,
                            el, ev, en, "手柄按键 / 键盘按键",
                            "A / B 关闭", NULL, NULL, false);
    }
    int y = 92;
    for (int i = 0; i < n; i++) {
        char keys[80];
        ui_button_hint(app, keys, sizeof(keys), rows[i].keys);
        lv_obj_t *row = ui_rect(panel, 26, y - 3, 590, 28, 10, PAL.surface);
        modal_glass_fill(row, false, false);
        ui_label(row, keys, FONT_MD, PAL.accent2, 8, 2, 220, 24);
        lv_obj_t *d = ui_label(row, rows[i].desc, FONT_SM, PAL.text2,
                               234, 4, 340, 22);
        lv_label_set_long_mode(d, LV_LABEL_LONG_DOT);
        y += 30;
    }
    char close_hint[64];
    ui_button_hint(app, close_hint, sizeof(close_hint), "{A} / {B} 关闭");
    ui_label_center(panel, close_hint, FONT_XS, PAL.text3, 0, h - 22, 640, 18);
}

/* ── Local SMB share settings ────────────────────────────────────────────── */

typedef struct {
    App *app;
    int index;
} SmbShareCtx;

static void smb_share_row_cb(lv_event_t *e)
{
    SmbShareCtx *ctx = lv_event_get_user_data(e);
    if (!ctx || !ctx->app) return;
    ctx->app->smb_ui.edit_focus = ctx->index;
    app_input(ctx->app, IN_CONFIRM, NULL);
}

static void smb_share_ctx_free(lv_event_t *e)
{
    free(lv_event_get_user_data(e));
}

void ui_build_modal_smb_share(App *app)
{
    SmbUi *ui = &app->smb_ui;
    bool is_new = ui->edit_index < 0;
    SmbLocalShare temp;
    const SmbLocalShare *sh;
    if (is_new) {
        memset(&temp, 0, sizeof(temp));
        const char *base = strrchr(ui->pending_path, '/');
        base = base ? base + 1 : ui->pending_path;
        snprintf(temp.name, sizeof(temp.name), "%s", *base ? base : "share");
        snprintf(temp.path, sizeof(temp.path), "%s", ui->pending_path);
        temp.writable = ui->pending_writable;
        sh = &temp;
    } else {
        if (ui->edit_index >= ui->local_count) return;
        sh = &ui->local[ui->edit_index];
    }

    lv_obj_t *panel = modal_panel(app, 700, 340);
    ui_label(panel, is_new ? "共享文件夹" : "共享设置", FONT_XL, PAL.text,
             30, 22, 640, 34);
    lv_obj_t *name = ui_label(panel, sh->name, FONT_MD, PAL.accent2,
                              30, 60, 640, 24);
    lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);
    lv_obj_t *path = ui_label(panel, sh->path, FONT_XS, PAL.text3, 30, 88, 640, 18);
    lv_label_set_long_mode(path, LV_LABEL_LONG_DOT);
    lv_obj_t *line = ui_rect(panel, 30, 116, 640, 1, 0, PAL.border);
    lv_obj_set_style_bg_opa(line, 150, 0);

    for (int i = 0; i < 2; i++) {
        bool focus = ui->edit_focus == i;
        lv_obj_t *row = ui_rect(panel, 30, 130 + i * 64, 640, 54, 12,
                                PAL.card);
        lv_obj_set_style_bg_opa(row, 45, 0);
        modal_glass_fill(row, focus, false);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        if (focus) ui_set_focus_ring(row, true, PAL.accent);
        int lh = ui_text_height(FONT_MD);
        if (i == 0) {
            ui_label(row, "访问权限", FONT_MD, PAL.text, 18,
                     (54 - lh) / 2, 300, lh);
            lv_obj_t *v = ui_label(row, sh->writable ? "访客读写" : "访客只读",
                                   FONT_SM, sh->writable ? PAL.warning : PAL.success,
                                   380, (54 - lh) / 2, 240, lh);
            lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_RIGHT, 0);
        } else {
            ui_label(row, is_new ? "创建共享" : "删除共享", FONT_MD,
                     is_new ? PAL.accent2 : PAL.danger, 18,
                     (54 - lh) / 2, 320, lh);
        }
        SmbShareCtx *ctx = xmalloc(sizeof(*ctx));
        ctx->app = app;
        ctx->index = i;
        lv_obj_add_event_cb(row, smb_share_row_cb, LV_EVENT_CLICKED, ctx);
        lv_obj_add_event_cb(row, smb_share_ctx_free, LV_EVENT_DELETE, ctx);
    }

    char hintbuf[96];
    ui_button_hint(app, hintbuf, sizeof(hintbuf), "{A} 确认 / {B} 关闭");
    ui_label_center(panel, hintbuf, FONT_XS, PAL.text3, 0, 292, 700, 18);
    {
        const char *sl[2] = {"访问权限",
                             is_new ? "创建共享" : "删除共享"};
        char sv0[32];
        snprintf(sv0, sizeof(sv0), "%s",
                 sh->writable ? "访客读写" : "访客只读");
        const char *sv[2] = {sv0, ""};
        char sbody[600];
        snprintf(sbody, sizeof(sbody), "%s  ·  %s", sh->name, sh->path);
        dialog_publish_rows(app, DLG_SEL_SMB,
                            is_new ? "共享文件夹" : "共享设置", sbody,
                            sl, sv, 2, hintbuf, 0.54f, 0.60f);
    }
}

/* ── Power menu ───────────────────────────────────────────────────────────── */

static void power_clicked(lv_event_t *e)
{
    ModalCtx *ctx = lv_event_get_user_data(e);
    if (!ctx) return;
    ctx->app->power_focus = ctx->index;
    ui_update_power_focus(ctx->app);
    app_power_menu_activate(ctx->app, ctx->index);
}

/* The power menu is drawn by the taiji-dialog layer (compositor glass), so
 * the in-app sheet is only the input model. */
static void power_publish(App *app)
{
    if (!app) return;
    static const char *labels[4] = {"休眠", "重启", "关机", "登出"};
    const char *sub_labels[3] = {
        "直接重启", "重启到安卓",
        app_reboot_platform_is_qcom() ? "重启到ABL" : "重启到LK"
    };
    int n = app->power_submenu ? 3 : 4;
    const char *const *items = app->power_submenu ? sub_labels : labels;
    float base = ui_get_base_scale();
    if (base < 0.1f) base = 1.0f;
    /* Full-screen sheet: the compositor blurs the whole scene behind it and
     * the overlay draws only the buttons, centred. */
    int w = app->backend.width > 0 ? app->backend.width : app->layout.w;
    int h = app->backend.height > 0 ? app->backend.height : app->layout.h;
    (void)base;
    if (w < 320) w = app->layout.w;
    if (h < 240) h = app->layout.h;
    char msg[2048];
    size_t used = (size_t)snprintf(msg, sizeof(msg),
                                   "show\x1f电源菜单\x1f%d\x1f%d\x1f%d",
                                   app->power_focus, w, h);
    const LayoutUiStyle *lui = &theme_style()->layout_ui;
    if (lui->power_flat && used < sizeof(msg) - 32)
        used += (size_t)snprintf(msg + used, sizeof(msg) - used,
                                 "\x1f@flat\x1e%d,%d,1",
                                 lui->dialog_alpha, lui->dialog_row_alpha);
    for (int i = 0; i < n && used < sizeof(msg) - 32; i++)
        used += (size_t)snprintf(msg + used, sizeof(msg) - used,
                                 "\x1f%s\x1e", items[i]);
    dialog_overlay_send(msg);
}

void ui_update_power_focus(App *app)
{
    for (int i = 0; i < app->ui.power_button_count; i++) {
        lv_obj_t *btn = app->ui.power_buttons[i];
        if (!btn) continue;
        bool focused = i == app->power_focus;
        lv_obj_set_style_bg_color(btn,
            lv_color_hex(PAL.surface), 0);
        lv_obj_set_style_bg_opa(btn, PAL.is_light ? 150 : 85, 0);
        lv_obj_set_style_border_width(btn, 1, 0);
        lv_obj_set_style_border_color(btn,
            lv_color_hex(PAL.border), 0);
        lv_obj_set_style_border_opa(btn, PAL.is_light ? 170 : 115, 0);
        lv_obj_set_style_shadow_width(btn, 0, 0);
        if (focused) ui_focus_rainbow_animate(btn);
    }
    power_publish(app);
}

void ui_build_modal_power(App *app)
{
    const char *labels[4] = {"休眠", "重启", "关机", "登出"};
    const char *icons[4] = {
        LV_SYMBOL_PAUSE, LV_SYMBOL_REFRESH, LV_SYMBOL_POWER, LV_SYMBOL_LEFT
    };
    if (app->power_submenu) {
        labels[0] = "直接重启"; icons[0] = LV_SYMBOL_REFRESH;
        labels[1] = "重启到安卓"; icons[1] = LV_SYMBOL_GPS;
        labels[2] = app_reboot_platform_is_qcom() ? "重启到ABL" : "重启到LK";
        icons[2] = LV_SYMBOL_POWER;
    }
    int n = app->power_submenu ? 3 : 4;
    int panel_h = n == 3 ? 330 : 396;
    lv_obj_t *panel = modal_panel(app, 460, panel_h);
    ui_label(panel, "电源菜单", FONT_XL, PAL.text, 30, 22, 400, 36);
    ui_label(panel, "长按电源键打开", FONT_XS, PAL.text2, 30, 60, 400, 20);
    lv_obj_t *line = ui_rect(panel, 30, 90, 400, 1, 0, PAL.border);
    lv_obj_set_style_bg_opa(line, 150, 0);

    app->ui.power_button_count = 0;
    int bw = 380, bh = 54, gap = 12, x = 40, y = 108;
    for (int i = 0; i < n; i++) {
        lv_obj_t *btn = ui_rect(panel, x, y, bw, bh, 16, PAL.card);
        lv_obj_set_style_bg_opa(btn, 100, 0);
        lv_obj_set_style_border_width(btn, 2, 0);
        lv_obj_set_style_border_color(btn, lv_color_hex(PAL.border_focus), 0);
        lv_obj_set_style_border_opa(btn, 0, 0);
        lv_obj_set_style_shadow_width(btn, 10, 0);
        lv_obj_set_style_shadow_color(btn, lv_color_hex(PAL.accent), 0);
        lv_obj_set_style_shadow_opa(btn, 0, 0);
        modal_glass_fill(btn, i == app->power_focus, false);
        lv_obj_add_flag(btn, LV_OBJ_FLAG_CLICKABLE);
        ui_label_center(btn, icons[i], FONT_LG, PAL.accent2, 8, (bh - 22) / 2, 42, 24);
        ui_label(btn, labels[i], FONT_MD, PAL.text, 58, (bh - 24) / 2, 180, 24);
        ModalCtx *ctx = xmalloc(sizeof(*ctx));
        ctx->app = app;
        ctx->index = i;
        lv_obj_add_event_cb(btn, power_clicked, LV_EVENT_CLICKED, ctx);
        lv_obj_add_event_cb(btn, modal_ctx_free, LV_EVENT_DELETE, ctx);
        app->ui.power_buttons[app->ui.power_button_count++] = btn;
        y += bh + gap;
    }
    char power_hint[64];
    ui_button_hint(app, power_hint, sizeof(power_hint),
                   "{A} 确认 / {B} 关闭");
    ui_label_center(panel, power_hint, FONT_XS, PAL.text3,
                    0, n == 3 ? 306 : 372, 460, 20);
    ui_update_power_focus(app);
}

/* ── Scan ─────────────────────────────────────────────────────────────────── */

void ui_build_modal_scan(App *app)
{
    lv_obj_t *panel = modal_panel(app, 460, 190);
    lv_obj_t *spinner = lv_spinner_create(panel);
    int pw = lv_obj_get_width(panel);
    int ph = lv_obj_get_height(panel);
    int ss = ui_clamp(pw * 42 / 460, 26, 42);
    lv_obj_set_size(spinner, ss, ss);
    lv_obj_set_pos(spinner, pw * 40 / 460, ph * 74 / 190);
    lv_obj_set_style_arc_color(spinner, lv_color_hex(PAL.accent), LV_PART_INDICATOR);
    lv_obj_set_style_arc_width(spinner, 3, LV_PART_INDICATOR);
    ui_label(panel, "正在扫描游戏库...", FONT_LG, PAL.text,
             104, 64, 300, 30);
    ui_label(panel, "识别平台、封面与游戏资料", FONT_SM, PAL.text2,
             104, 102, 300, 24);
    ui_label(panel, "文件较多时可能需要几秒", FONT_XS, PAL.text3,
             40, 146, 380, 20);
    dialog_publish_form(app, "正在扫描游戏库...", "识别平台、封面与游戏资料",
                        NULL, "文件较多时可能需要几秒", NULL, NULL, 0,
                        NULL, 0.38f, 0.44f);
    (void)app;
}

/* ── OOBE date & time ─────────────────────────────────────────────────────── */

typedef struct {
    App *app;
    int field;
} DateFieldCtx;

static void oobe_date_field_cb(lv_event_t *e)
{
    DateFieldCtx *ctx = lv_event_get_user_data(e);
    if (ctx && ctx->app) app_oobe_date_set_field(ctx->app, ctx->field);
}

static void oobe_date_apply_cb(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (app) app_oobe_date_apply(app);
}

static void oobe_date_cancel_cb(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (app) app_close_modal(app);
}

void ui_build_modal_oobe_date(App *app)
{
    if (app->oobe_date[0] < 1970) {
        time_t now = time(NULL);
        struct tm tm;
        if (localtime_r(&now, &tm)) {
            app->oobe_date[0] = tm.tm_year + 1900;
            app->oobe_date[1] = tm.tm_mon + 1;
            app->oobe_date[2] = tm.tm_mday;
            app->oobe_date[3] = tm.tm_hour;
            app->oobe_date[4] = tm.tm_min;
        }
    }
    lv_obj_t *panel = modal_panel(app, 640, 340);
    ui_label(panel, tr("设置日期与时间"), FONT_XL, PAL.text, 30, 26, 580, 36);
    lv_obj_t *sub = ui_label(panel, tr("左右选择要修改的部分，上下调整数值；应用后会关闭自动时间同步。"),
                             FONT_XS, PAL.text3, 30, 70, 580, 20);
    lv_label_set_long_mode(sub, LV_LABEL_LONG_DOT);

    static const char *units[5] = {"年", "月", "日", "时", "分"};
    for (int i = 0; i < 5; i++) {
        app->ui.oobe_date_boxes[i] = NULL;
        app->ui.oobe_date_values[i] = NULL;
    }
    int bw = 96, gap = 12, bh = 88;
    int total = 5 * bw + 4 * gap;
    int x0 = (640 - total) / 2;
    int y0 = 108;
    for (int i = 0; i < 5; i++) {
        bool sel = app->oobe_date_field == i;
        lv_obj_t *box = ui_rect(panel, x0 + i * (bw + gap), y0, bw, bh, 14,
                                PAL.card_soft);
        lv_obj_set_style_bg_opa(box, 140, 0);
        lv_obj_set_style_border_width(box, 1, 0);
        lv_obj_set_style_border_color(box, lv_color_hex(PAL.border), 0);
        lv_obj_set_style_border_opa(box, 90, 0);
        modal_glass_fill(box, sel, false);
        if (sel) ui_focus_rainbow_animate(box);
        lv_obj_add_flag(box, LV_OBJ_FLAG_CLICKABLE);
        DateFieldCtx *ctx = xmalloc(sizeof(*ctx));
        ctx->app = app;
        ctx->field = i;
        lv_obj_add_event_cb(box, oobe_date_field_cb, LV_EVENT_CLICKED, ctx);
        lv_obj_add_event_cb(box, modal_ctx_free, LV_EVENT_DELETE, ctx);

        char value[16];
        if (i == 0) snprintf(value, sizeof(value), "%04d", app->oobe_date[0]);
        else if (i == 1 || i == 2 || i == 3 || i == 4)
            snprintf(value, sizeof(value), "%02d", app->oobe_date[i]);

        lv_obj_t *v = ui_label_center(box, value, FONT_LG,
                                      sel ? PAL.text : PAL.text2,
                                      0, 16, bw, 34);
        lv_obj_set_style_text_align(v, LV_TEXT_ALIGN_CENTER, 0);
        ui_label_center(box, tr(units[i]), FONT_XS, PAL.text3, 0, 56, bw, 18);
        app->ui.oobe_date_boxes[i] = box;
        app->ui.oobe_date_values[i] = v;
    }

    char preview[64];
    snprintf(preview, sizeof(preview), "%04d-%02d-%02d  %02d:%02d",
             app->oobe_date[0], app->oobe_date[1], app->oobe_date[2],
             app->oobe_date[3], app->oobe_date[4]);
    ui_label_center(panel, preview, FONT_MD, PAL.accent2, 0, 212, 640, 26);

    lv_obj_t *apply = ui_rect(panel, 150, 258, 150, 44, 22, PAL.accent);
    lv_obj_set_style_bg_opa(apply, 220, 0);
    lv_obj_add_flag(apply, LV_OBJ_FLAG_CLICKABLE);
    ui_label_center(apply, tr("应用修改"), FONT_MD, 0xFFFFFFFF, 0, 10, 150, 24);
    lv_obj_add_event_cb(apply, oobe_date_apply_cb, LV_EVENT_CLICKED, app);

    lv_obj_t *cancel = ui_rect(panel, 340, 258, 150, 44, 22, PAL.card);
    lv_obj_set_style_bg_opa(cancel, 170, 0);
    lv_obj_add_flag(cancel, LV_OBJ_FLAG_CLICKABLE);
    ui_label_center(cancel, tr("取消"), FONT_MD, PAL.text2, 0, 10, 150, 24);
    lv_obj_add_event_cb(cancel, oobe_date_cancel_cb, LV_EVENT_CLICKED, app);
    modal_glass_fill(cancel, false, true);

    char hint[160];
    ui_button_hint(app, hint, sizeof(hint),
                   tr("{A} 应用 / {B} 取消"));
    ui_label_center(panel, hint, FONT_XS, PAL.text3, 0, 310, 640, 20);
}

void ui_oobe_date_focus_update(App *app)
{
    for (int i = 0; i < 5; i++) {
        lv_obj_t *box = app->ui.oobe_date_boxes[i];
        if (!box) continue;
        bool sel = i == app->oobe_date_field;
        lv_obj_set_style_bg_color(box, lv_color_hex(PAL.card_soft), 0);
        lv_obj_set_style_bg_opa(box, 140, 0);
        lv_obj_set_style_border_width(box, 1, 0);
        lv_obj_set_style_border_color(box, lv_color_hex(PAL.border), 0);
        lv_obj_set_style_border_opa(box, 90, 0);
        if (app->ui.oobe_date_values[i])
            lv_obj_set_style_text_color(
                app->ui.oobe_date_values[i],
                lv_color_hex(sel ? PAL.text : PAL.text2), 0);
        if (sel) ui_focus_rainbow_animate(box);
    }
}


/* Move the choice focus without rebuilding the dialog.  Handles the normal
 * (non-scrolling) list; long core lists still fall back to a rebuild. */
void ui_choice_focus_update(App *app)
{
    if (!app) return;
    int idx = app->choice_focus;
    if (app->choice_purpose == CHOICE_CORE ||
        idx < g_ch_first || idx >= g_ch_first + g_ch_built) {
        ui_refresh_modal(app);
        dialog_republish_list(app);
        return;
    }
    dialog_republish_list(app);
    lv_obj_t *focus = NULL;
    for (int k = 0; k < g_ch_built; k++) {
        lv_obj_t *row = g_ch_rows[k];
        if (!row || !lv_obj_is_valid(row)) continue;
        bool sel = (g_ch_first + k) == idx;
        modal_glass_fill(row, sel, false);
        if (g_ch_dots[k]) {
            if (sel) lv_obj_clear_flag(g_ch_dots[k], LV_OBJ_FLAG_HIDDEN);
            else lv_obj_add_flag(g_ch_dots[k], LV_OBJ_FLAG_HIDDEN);
        }
        if (sel) { ui_set_focus_ring(row, true, PAL.accent); focus = row; }
        else ui_set_focus_ring(row, false, PAL.accent);
    }
    if (focus) ui_scroll_into_view(focus, false);
}

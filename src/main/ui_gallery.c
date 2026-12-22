// SPDX-License-Identifier: GPL-3.0-or-later
/* 截图 gallery: lists $XDG_PICTURES_DIR/Screenshots (fallback
 * ~/Pictures/Screenshots), newest first, with thumbnails from
 * $XDG_RUNTIME_DIR/taiji/thumbs and a full-screen viewer. */
#define _GNU_SOURCE
#include "app.h"
#include "ui_glass_components.h"
#include "i18n.h"
#include "theme.h"
#include "ui.h"
#include "util.h"
#include "thumb.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include <pthread.h>

#define GAL_MAX 256
#define GAL_GAP 16
#define GAL_CAPTION 30

typedef struct {
    char path[PATH_MAX];
    char thumb[PATH_MAX];
    char name[96];
    time_t mtime;
} Shot;

static Shot g_shots[GAL_MAX];
static App *g_app;
static bool g_rebuild_pending;
static lv_obj_t *g_tiles[GAL_MAX];
static float g_build_base = 1.0f;
static int g_tile_count;
static int g_tile_start;
static int g_shot_count;
static int g_focus;
static int g_page;
static int g_built_page;
static int g_cols = 4;
static int g_rows = 2;
static int per_page(void);
static int g_viewing = -1;      /* index in g_shots, -1 = none */
static int g_confirm_delete = -1; /* index, -1 = none */
static bool g_confirm_batch;    /* confirm deletes every selected shot */
static bool g_preview_standalone; /* preview overlaid on the running app */
static int g_view_action;       /* 0 delete, 1 keep/save in the preview */
static char g_sel_paths[GAL_MAX][PATH_MAX];
static int g_sel_count;
static lv_obj_t *g_confirm_overlay;
static lv_obj_t *g_confirm_btns[2];
static int g_confirm_focus;
static lv_obj_t *g_viewer_overlay;
static lv_obj_t *g_view_buttons[2];
static lv_obj_t *g_view_labels[2];
static time_t g_dir_mtime;
static int64_t g_last_scan_ms;
static void viewer_refresh(void);
static void gallery_thumb_worker_start(void);

static void *gallery_thumb_worker(void *arg)
{
    char **paths = arg;
    if (!paths) return NULL;
    for (int i = 0; paths[i]; i++) {
        char *t = thumb_ensure_shots(paths[i]);
        free(t);
    }
    for (int i = 0; paths[i]; i++) free(paths[i]);
    free(paths);
    return NULL;
}

static void gallery_thumb_worker_start(void)
{
    static bool started;
    if (started || g_shot_count <= 1) return;
    started = true;
    char **paths = calloc((size_t)g_shot_count + 1, sizeof(char *));
    if (!paths) return;
    for (int i = 0; i < g_shot_count; i++) paths[i] = xstrdup(g_shots[i].path);
    pthread_t th;
    if (pthread_create(&th, NULL, gallery_thumb_worker, paths) == 0) {
        pthread_detach(th);
    } else {
        for (int i = 0; i < g_shot_count; i++) free(paths[i]);
        free(paths);
        started = false;
    }
}

static bool shot_selected(const char *path)
{
    if (!path || !*path) return false;
    for (int i = 0; i < g_sel_count; i++)
        if (strcmp(g_sel_paths[i], path) == 0) return true;
    return false;
}

static void selection_toggle(const char *path)
{
    if (!path || !*path) return;
    for (int i = 0; i < g_sel_count; i++) {
        if (strcmp(g_sel_paths[i], path) == 0) {
            memmove(&g_sel_paths[i], &g_sel_paths[i + 1],
                    sizeof(g_sel_paths[0]) * (size_t)(g_sel_count - i - 1));
            g_sel_count--;
            return;
        }
    }
    if (g_sel_count >= GAL_MAX) return;
    snprintf(g_sel_paths[g_sel_count], sizeof(g_sel_paths[0]), "%s", path);
    g_sel_count++;
}

static void selection_remove(const char *path)
{
    if (!path || !*path) return;
    for (int i = 0; i < g_sel_count; i++) {
        if (strcmp(g_sel_paths[i], path) == 0) {
            memmove(&g_sel_paths[i], &g_sel_paths[i + 1],
                    sizeof(g_sel_paths[0]) * (size_t)(g_sel_count - i - 1));
            g_sel_count--;
            return;
        }
    }
}

static void selection_clear(void)
{
    g_sel_count = 0;
}

static void delete_shot_at(int idx)
{
    if (idx < 0 || idx >= g_shot_count) return;
    unlink(g_shots[idx].path);
    if (strcmp(g_shots[idx].thumb, g_shots[idx].path) != 0)
        unlink(g_shots[idx].thumb);
    const char *rt = getenv("XDG_RUNTIME_DIR");
    char log[PATH_MAX];
    snprintf(log, sizeof(log), "%s/taiji/logs/screenshot.log",
             rt && *rt ? rt : "/tmp");
    FILE *f = fopen(log, "a");
    if (f) { fprintf(f, "[gallery] deleted %s\n", g_shots[idx].path); fclose(f); }
}

static const char *pictures_dir(char *buf, size_t size)
{
    const char *xdg = getenv("XDG_PICTURES_DIR");
    if (xdg && *xdg) {
        snprintf(buf, size, "%s", xdg);
        return buf;
    }
    const char *home = getenv("HOME");
    snprintf(buf, size, "%s/Pictures", home && *home ? home : "/tmp");
    return buf;
}

static const char *shots_dir(char *buf, size_t size)
{
    char pics[PATH_MAX];
    pictures_dir(pics, sizeof(pics));
    snprintf(buf, size, "%s/Screenshots", pics);
    return buf;
}

static bool is_image(const char *name)
{
    size_t n = strlen(name);
    if (n < 4) return false;
    const char *dot = strrchr(name, '.');
    if (!dot) return false;
    return strcasecmp(dot, ".png") == 0 || strcasecmp(dot, ".jpg") == 0 ||
           strcasecmp(dot, ".jpeg") == 0 || strcasecmp(dot, ".bmp") == 0;
}

static int shot_cmp(const void *a, const void *b)
{
    const Shot *x = a, *y = b;
    if (x->mtime != y->mtime) return x->mtime < y->mtime ? 1 : -1;
    return strcmp(y->name, x->name);
}

static void thumb_for(const char *name, char *out, size_t size)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    char base[96];
    snprintf(base, sizeof(base), "%s", name);
    char *dot = strrchr(base, '.');
    if (dot) *dot = '\0';
    snprintf(out, size, "%s/taiji/thumbs/shot-%s.png",
             rt && *rt ? rt : "/tmp", base);
}

static void gallery_scan(void)
{
    g_shot_count = 0;
    char dir[PATH_MAX];
    shots_dir(dir, sizeof(dir));
    struct stat st;
    g_dir_mtime = stat(dir, &st) == 0 ? st.st_mtime : 0;
    g_last_scan_ms = 0;
    if (getenv("TGD_GALLERY_TRACE")) fprintf(stderr, "[scan] dir=%s\n", dir);
    DIR *d = opendir(dir);
    if (!d) { if (getenv("TGD_GALLERY_TRACE")) fprintf(stderr, "[scan] opendir failed\n"); return; }
    struct dirent *e;
    while ((e = readdir(d)) && g_shot_count < GAL_MAX) {
        if (e->d_name[0] == '.' || !is_image(e->d_name)) continue;
        char full[PATH_MAX];
        snprintf(full, sizeof(full), "%s/%s", dir, e->d_name);
        struct stat fs;
        if (stat(full, &fs) != 0) continue;
        Shot *s = &g_shots[g_shot_count++];
        snprintf(s->path, sizeof(s->path), "%s", full);
        snprintf(s->name, sizeof(s->name), "%s", e->d_name);
        s->mtime = fs.st_mtime;
        thumb_for(e->d_name, s->thumb, sizeof(s->thumb));
        if (!file_exists(s->thumb)) snprintf(s->thumb, sizeof(s->thumb), "%s", full);
    }
    closedir(d);
    if (getenv("TGD_GALLERY_TRACE")) fprintf(stderr, "[scan] count=%d\n", g_shot_count);
    if (g_shot_count > 1)
        qsort(g_shots, (size_t)g_shot_count, sizeof(Shot), shot_cmp);
    gallery_thumb_worker_start();
}

static void close_viewer(void)
{
    g_viewing = -1;
    g_confirm_delete = -1;
    g_confirm_batch = false;
    if (g_preview_standalone) {
        if (g_app) app_shot_preview_finish(g_app);
        return;
    }
    if (g_app) app_rebuild(g_app);
}

static void viewer_click_cb(lv_event_t *e)
{
    (void)e;
    close_viewer();
}

static void open_shot(App *app, int idx)
{
    if (idx < 0 || idx >= g_shot_count) return;
    g_viewing = idx;
    g_view_action = 1; /* keep/save is the safe default */
    app_rebuild(app);
}

static void gallery_delete_apply(App *app)
{
    if (g_confirm_batch) {
        for (int i = 0; i < g_shot_count; i++)
            if (shot_selected(g_shots[i].path)) delete_shot_at(i);
        selection_clear();
    } else {
        int idx = g_confirm_delete;
        if (idx >= 0 && idx < g_shot_count) {
            selection_remove(g_shots[idx].path);
            delete_shot_at(idx);
        }
    }
    g_confirm_delete = -1;
    g_confirm_batch = false;
    gallery_scan();
    if (g_shot_count <= 0) {
        g_focus = 0;
        g_page = 0;
    } else {
        if (g_focus >= g_shot_count) g_focus = g_shot_count - 1;
        if (g_focus < 0) g_focus = 0;
        int pp = per_page();
        if (pp > 0) g_page = g_focus / pp;
    }
    app_rebuild(app);
}

/* Delete / keep from the full-screen preview.  The preview closes in both
 * cases; deleting also removes the PNG and its thumbnail. */
static void viewer_activate(App *app)
{
    if (g_viewing < 0 || g_viewing >= g_shot_count) return;
    if (g_view_action == 0) {
        selection_remove(g_shots[g_viewing].path);
        delete_shot_at(g_viewing);
        g_viewing = -1;
        gallery_scan();
        if (g_focus >= g_shot_count) g_focus = g_shot_count > 0 ? g_shot_count - 1 : 0;
        if (g_focus < 0) g_focus = 0;
        int pp = per_page();
        if (pp > 0 && g_shot_count > 0) g_page = g_focus / pp;
    } else {
        g_viewing = -1;
    }
    if (g_preview_standalone) {
        app_shot_preview_finish(app);
        return;
    }
    app_rebuild(app);
}

/* True while the full-screen screenshot preview is open.  The backend focus
 * frame is an overlay above the app, so it must be suppressed here. */
bool gallery_preview_active(void)
{
    return g_viewing >= 0;
}

/* The preview/confirm overlays live on the screen, not the page root, so a
 * page switch would otherwise leave them above the new page. */
void gallery_reset_overlays(void)
{
    if (g_viewer_overlay) {
        if (lv_obj_is_valid(g_viewer_overlay)) lv_obj_del(g_viewer_overlay);
        g_viewer_overlay = NULL;
    }
    if (g_confirm_overlay) {
        if (lv_obj_is_valid(g_confirm_overlay)) lv_obj_del(g_confirm_overlay);
        g_confirm_overlay = NULL;
    }
    g_viewing = -1;
    g_confirm_delete = -1;
    g_confirm_batch = false;
}

/* Open the preview for a specific file (used by the capture key). */
void gallery_open_preview(App *app, const char *path)
{
    if (!app) return;
    gallery_scan();
    int idx = -1;
    if (path && *path) {
        for (int i = 0; i < g_shot_count; i++) {
            if (strcmp(g_shots[i].path, path) == 0) { idx = i; break; }
        }
    }
    if (idx < 0 && g_shot_count > 0) idx = 0; /* newest */
    if (idx < 0) return;
    g_focus = idx;
    g_viewing = idx;
    g_view_action = 1;
    g_confirm_delete = -1;
    g_confirm_batch = false;
    int pp = per_page();
    if (pp > 0) g_page = idx / pp;
    app_rebuild(app);
}

bool gallery_standalone_preview_active(void)
{
    return g_preview_standalone;
}

bool gallery_open_preview_standalone(App *app, const char *path)
{
    if (!app) return false;
    g_app = app;
    g_preview_standalone = true;
    if (g_viewer_overlay) {
        if (lv_obj_is_valid(g_viewer_overlay)) lv_obj_del(g_viewer_overlay);
        g_viewer_overlay = NULL;
    }
    if (g_confirm_overlay) {
        if (lv_obj_is_valid(g_confirm_overlay)) lv_obj_del(g_confirm_overlay);
        g_confirm_overlay = NULL;
    }
    gallery_scan();
    int idx = -1;
    if (path && *path) {
        for (int i = 0; i < g_shot_count; i++) {
            if (strcmp(g_shots[i].path, path) == 0) { idx = i; break; }
        }
    }
    if (idx < 0 && g_shot_count > 0) idx = 0;
    if (idx < 0) {
        g_preview_standalone = false;
        return false;
    }
    g_focus = idx;
    g_viewing = idx;
    g_view_action = 1;
    g_confirm_delete = -1;
    g_confirm_batch = false;
    app->screen = SCREEN_GALLERY;
    app_rebuild(app);
    return true;
}

void gallery_close_standalone_preview(App *app)
{
    gallery_reset_overlays();
    g_preview_standalone = false;
    if (app) ui_discard_current_root(app);
}

void gallery_standalone_preview_input(App *app, InputAction action)
{
    if (!app || !g_preview_standalone) return;
    if (g_viewing < 0) {
        app_shot_preview_finish(app);
        return;
    }
    if (action == IN_CANCEL || action == IN_B) {
        g_viewing = -1;
        app_shot_preview_finish(app);
        return;
    }
    if (action == IN_LEFT || action == IN_RIGHT) {
        g_view_action = g_view_action == 0 ? 1 : 0;
        viewer_refresh();
        return;
    }
    if (action == IN_CONFIRM || action == IN_A) {
        viewer_activate(app);
        return;
    }
    if (action == IN_X) {
        g_view_action = 0;
        viewer_activate(app);
        return;
    }
}

static void delete_yes_cb(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (app) gallery_delete_apply(app);
}

static void delete_no_cb(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    g_confirm_delete = -1;
    g_confirm_batch = false;
    g_confirm_focus = 0;
    if (app) app_rebuild(app);
}

static void viewer_delete_cb(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (!app) return;
    g_view_action = 0;
    viewer_activate(app);
}

static void viewer_save_cb(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (!app) return;
    g_view_action = 1;
    viewer_activate(app);
}

static void gallery_card_stop(lv_event_t *e)
{
    lv_event_stop_bubbling(e);
}

static void tile_click_cb(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    lv_obj_t *tile = lv_event_get_target(e);
    int idx = (int)(intptr_t)lv_obj_get_user_data(tile);
    g_focus = idx;
    /* Touch selection must show the same focus frame as pad navigation. */
    ui_focus_rainbow_animate(tile);
    lv_refr_now(NULL);
    backend_present(&app->backend);
    open_shot(app, idx);
}

/* ── build ─────────────────────────────────────────────────────────────── */

static void viewer_refresh(void)
{
    for (int i = 0; i < 2; ++i) {
        lv_obj_t *b = g_view_buttons[i];
        lv_obj_t *l = g_view_labels[i];
        if (!b || !lv_obj_is_valid(b)) continue;
        bool on = (g_view_action == i);
        /* The presenter's flowing ring is the only selection frame; a second
         * blue outline around 保存 read as an extra selected box. */
        lv_obj_set_style_border_width(b, 0, 0);
        if (l && lv_obj_is_valid(l)) {
            lv_obj_set_style_text_color(l, lv_color_hex(
                on ? (i == 0 ? PAL.danger : PAL.accent) : PAL.text2), 0);
        }
    }
    lv_obj_t *active = g_view_buttons[g_view_action ? 1 : 0];
    if (active && lv_obj_is_valid(active)) ui_focus_rainbow_animate(active);
    lv_refr_now(NULL);
}

static void build_viewer(App *app, lv_obj_t *parent, int w, int h)
{
    g_view_buttons[0] = g_view_buttons[1] = NULL;
    g_view_labels[0] = g_view_labels[1] = NULL;
    (void)parent;
    (void)w;
    (void)h;
    lv_obj_t *screen = lv_screen_active();
    int sw = lv_obj_get_width(screen);
    int sh = lv_obj_get_height(screen);
    int top = sh * 9 / 100;
    int bottom = sh * 915 / 1000;
    if (!g_preview_standalone) {
        int bx = 0, by = 0, bw = 0, bh = 0;
        ui_glass_bar_rect(&bx, &by, &bw, &bh);
        if (bw > 100 && bh > 20 && by > top && by < sh) bottom = by;
        (void)bx;
    } else {
        top = sh * 7 / 100;
        bottom = sh * 93 / 100;
    }
    int free_h = bottom - top;
    if (free_h < 160) free_h = sh;

    int pad = 18;
    int btn_h = 54;
    int name_h = 30;
    int hint_h = 22;
    int gap = 10;
    int max_card_w = sw * 72 / 100;
    int max_card_h = free_h * 86 / 100;
    int img_max_w = max_card_w - pad * 2;
    int img_max_h = max_card_h - pad * 2 - btn_h - name_h - hint_h - gap;
    if (img_max_h < 80) img_max_h = 80;
    /* Match the captured frame's real aspect ratio.  The old fixed 16:9 box
     * letterboxed the device's 3:2 screenshots and made the preview look
     * small with dark side bars. */
    double img_ratio = 9.0 / 16.0;
    {
        char src[PATH_MAX + 3];
        snprintf(src, sizeof(src), "A:%s", g_shots[g_viewing].path);
        lv_image_header_t hdr;
        if (lv_image_decoder_get_info(src, &hdr) == LV_RESULT_OK &&
            hdr.w > 0 && hdr.h > 0)
            img_ratio = (double)hdr.h / (double)hdr.w;
    }
    int img_w = img_max_w;
    int img_h = (int)((double)img_w * img_ratio);
    if (img_h > img_max_h) {
        img_h = img_max_h;
        img_w = (int)((double)img_h / img_ratio);
    }
    if (img_w < 80) img_w = 80;
    if (img_h < 60) img_h = 60;
    int card_w = img_w + pad * 2;
    int card_h = pad + img_h + name_h + hint_h + gap + btn_h + pad;
    int cx = (sw - card_w) / 2;
    int cy = top + (free_h - card_h) / 2;
    if (cy < top) cy = top;

    lv_obj_t *ov = lv_obj_create(screen);
    g_viewer_overlay = ov;
    lv_obj_remove_style_all(ov);
    lv_obj_set_pos(ov, 0, 0);
    lv_obj_set_size(ov, sw, sh);
    lv_obj_set_style_bg_color(ov, lv_color_hex(PAL.overlay & 0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(ov, g_preview_standalone ? 140 : 210, 0);
    lv_obj_add_flag(ov, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(ov, viewer_click_cb, LV_EVENT_CLICKED, app);
    lv_obj_move_foreground(ov);

    lv_obj_t *card = ui_comp_card(ov, cx, cy, card_w, card_h, 20);
    if (!card) return;
    /* The preview sits above the full-screen dim overlay, but presenter glass
     * is composited under the whole app texture, so the dim hides the card's
     * material and rim.  Give the preview sheet its own visible body. */
    lv_obj_set_style_bg_color(card, lv_color_hex(PAL.surface), 0);
    lv_obj_set_style_bg_opa(card, 238, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(PAL.border_focus), 0);
    lv_obj_set_style_border_opa(card, 150, 0);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(card, gallery_card_stop, LV_EVENT_CLICKED, NULL);

    ui_image(card, g_shots[g_viewing].path, pad, pad, img_w, img_h, 14, false);
    lv_obj_t *cap = lv_label_create(card);
    lv_obj_remove_style_all(cap);
    lv_label_set_text(cap, g_shots[g_viewing].name);
    lv_obj_set_style_text_font(cap, FONT_MD, 0);
    lv_obj_set_style_text_color(cap, lv_color_hex(PAL.text), 0);
    lv_obj_set_width(cap, img_w);
    lv_obj_set_pos(cap, pad, pad + img_h + 2);
    lv_label_set_long_mode(cap, LV_LABEL_LONG_DOT);

    char hint[160];
    snprintf(hint, sizeof(hint), "%s %s    %s %s",
             backend_button_confirm_label(&app->backend), tr("确认"),
             backend_button_cancel_label(&app->backend), tr("关闭"));
    lv_obj_t *hl = lv_label_create(card);
    lv_obj_remove_style_all(hl);
    lv_label_set_text(hl, hint);
    lv_obj_set_style_text_font(hl, FONT_XS, 0);
    lv_obj_set_style_text_color(hl, lv_color_hex(PAL.text3), 0);
    lv_obj_set_width(hl, card_w - pad * 2);
    lv_obj_set_style_text_align(hl, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_pos(hl, pad, pad + img_h + name_h + 2);

    int bw2 = ui_clamp((card_w - pad * 2 - gap) / 2, 120, 220);
    int total = bw2 * 2 + gap;
    int bx2 = (card_w - total) / 2;
    int by2 = card_h - pad - btn_h;
    const char *labels[2] = { "删除", "保存" };
    lv_obj_t *btns[2] = { NULL, NULL };
    for (int i = 0; i < 2; i++) {
        int x = bx2 + i * (bw2 + gap);
        bool on = (g_view_action == i);
        lv_obj_t *b = ui_glass_chip(card, x, by2, bw2, btn_h, on);
        btns[i] = b;
        g_view_buttons[i] = b;
        lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_style_border_width(b, 0, 0);
        lv_obj_add_event_cb(b, i == 0 ? viewer_delete_cb : viewer_save_cb,
                            LV_EVENT_CLICKED, app);
        lv_obj_t *l = lv_label_create(b);
        lv_obj_remove_style_all(l);
        g_view_labels[i] = l;
        lv_label_set_text(l, tr(labels[i]));
        lv_obj_set_style_text_font(l, FONT_MD, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(
            on ? (i == 0 ? PAL.danger : PAL.accent) : PAL.text2), 0);
        lv_obj_center(l);
    }
    /* The presenter focuses the 删除/保存 chip, not the gallery tile behind
     * the preview. */
    ui_focus_rainbow_animate(btns[g_view_action ? 1 : 0]);
}

static void build_delete_confirm(App *app, lv_obj_t *parent, int w, int h)
{
    (void)parent;
    (void)w;
    (void)h;
    /* This dialog lives above every page layer and is centred in the free
     * window area, not inside the gallery's embedded content slot. */
    lv_obj_t *screen = lv_screen_active();
    int sw = lv_obj_get_width(screen);
    int sh = lv_obj_get_height(screen);
    int free_h = sh;
    int bx = 0, by = 0, bw = 0, bh = 0;
    ui_glass_bar_rect(&bx, &by, &bw, &bh);
    if (bw > 100 && bh > 20 && by > 0 && by < sh) free_h = by;
    else free_h = sh * 915 / 1000;
    int pw = ui_clamp(sw * 42 / 100, 520, 760);
    int ph = ui_clamp(free_h * 34 / 100, 260, 380);

    lv_obj_t *ov = lv_obj_create(screen);
    g_confirm_overlay = ov;
    lv_obj_remove_style_all(ov);
    lv_obj_set_pos(ov, 0, 0);
    lv_obj_set_size(ov, sw, sh);
    lv_obj_set_style_bg_color(ov, lv_color_hex(PAL.overlay & 0xFFFFFF), 0);
    lv_obj_set_style_bg_opa(ov, 200, 0);
    lv_obj_add_flag(ov, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(ov, delete_no_cb, LV_EVENT_CLICKED, app);
    lv_obj_move_foreground(ov);

    int top_inset = sh * 9 / 100;
    int px = (sw - pw) / 2;
    int py = top_inset + ((free_h - top_inset) - ph) / 2;
    if (py < top_inset) py = top_inset;
    lv_obj_t *p = lv_obj_create(ov);
    lv_obj_remove_style_all(p);
    lv_obj_set_pos(p, px, py);
    lv_obj_set_size(p, pw, ph);
    lv_obj_set_style_radius(p, 26, 0);
    lv_obj_set_style_bg_color(p, lv_color_hex(PAL.card), 0);
    lv_obj_set_style_bg_opa(p, theme_style()->layout_ui.dialog_flat
                                   ? (lv_opa_t)ui_clamp(theme_style()->layout_ui.dialog_alpha, 0, 255)
                                   : LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(p, 1, 0);
    lv_obj_set_style_border_color(p, lv_color_hex(PAL.border), 0);
    lv_obj_set_style_border_opa(p, 190, 0);
    lv_obj_set_style_shadow_width(p, 0, 0);
    lv_obj_remove_flag(p, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(p, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(p, gallery_card_stop, LV_EVENT_CLICKED, NULL);

    g_confirm_btns[0] = g_confirm_btns[1] = NULL;

    int pad = ui_clamp(pw * 6 / 100, 26, 44);
    int title_font_h = lv_font_get_line_height(FONT_LG);
    int sub_font_h = lv_font_get_line_height(FONT_MD);
    int title_y = ui_clamp(ph * 9 / 100, 22, 38);
    lv_obj_t *t = lv_label_create(p);
    lv_obj_remove_style_all(t);
    char title[96];
    if (g_confirm_batch) {
        snprintf(title, sizeof(title), "删除选中的 %d 张截图？", g_sel_count);
    } else {
        snprintf(title, sizeof(title), "%s", tr("删除这张截图？"));
    }
    lv_label_set_text(t, title);
    lv_obj_set_style_text_font(t, FONT_LG, 0);
    lv_obj_set_style_text_color(t, lv_color_hex(PAL.text), 0);
    lv_obj_set_pos(t, pad, title_y);
    lv_obj_set_width(t, pw - pad * 2);
    lv_label_set_long_mode(t, LV_LABEL_LONG_DOT);

    int sub_y = title_y + title_font_h + 14;
    lv_obj_t *sub = lv_label_create(p);
    lv_obj_remove_style_all(sub);
    lv_label_set_text(sub, g_confirm_batch ? tr("删除后无法恢复")
                      : g_shots[g_confirm_delete].name);
    lv_obj_set_style_text_font(sub, FONT_MD, 0);
    lv_obj_set_style_text_color(sub, lv_color_hex(PAL.text2), 0);
    lv_obj_set_pos(sub, pad, sub_y);
    lv_obj_set_width(sub, pw - pad * 2);
    lv_label_set_long_mode(sub, LV_LABEL_LONG_DOT);

    if (!g_confirm_batch) {
        int warn_y = sub_y + sub_font_h + 10;
        lv_obj_t *warn = lv_label_create(p);
        lv_obj_remove_style_all(warn);
        lv_label_set_text(warn, tr("删除后无法恢复"));
        lv_obj_set_style_text_font(warn, FONT_SM, 0);
        lv_obj_set_style_text_color(warn, lv_color_hex(PAL.danger), 0);
        lv_obj_set_pos(warn, pad, warn_y);
        lv_obj_set_width(warn, pw - pad * 2);
        lv_label_set_long_mode(warn, LV_LABEL_LONG_DOT);
    }

    const char *labels[2] = { "确认删除", "取消" };
    int btn_h = ui_clamp(ph * 18 / 100, 52, 72);
    int btn_gap = 18;
    int btn_w = (pw - pad * 2 - btn_gap) / 2;
    int btn_y = ph - pad - btn_h;
    for (int i = 0; i < 2; i++) {
        int bx0 = pad + i * (btn_w + btn_gap);
        lv_obj_t *b = lv_obj_create(p);
        lv_obj_remove_style_all(b);
        lv_obj_set_pos(b, bx0, btn_y);
        lv_obj_set_size(b, btn_w, btn_h);
        lv_obj_set_style_radius(b, btn_h / 2, 0);
        lv_obj_set_style_bg_color(b, lv_color_hex(i == 0 ? PAL.danger : PAL.elevated), 0);
        lv_obj_set_style_bg_opa(b, i == 0 ? 225 : 255, 0);
        lv_obj_set_style_border_width(b, 1, 0);
        lv_obj_set_style_border_color(b, lv_color_hex(i == 0 ? PAL.danger : PAL.border), 0);
        lv_obj_set_style_border_opa(b, 220, 0);
        lv_obj_add_flag(b, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_remove_flag(b, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_event_cb(b, i == 0 ? delete_yes_cb : delete_no_cb,
                            LV_EVENT_CLICKED, app);
        lv_obj_t *l = lv_label_create(b);
        lv_obj_remove_style_all(l);
        lv_label_set_text(l, tr(labels[i]));
        lv_obj_set_style_text_font(l, FONT_MD, 0);
        lv_obj_set_style_text_color(l, lv_color_hex(i == 0 ? 0xFFFFFFFF : PAL.text), 0);
        lv_obj_center(l);
        g_confirm_btns[i] = b;
    }
    if (g_confirm_focus < 0 || g_confirm_focus > 1) g_confirm_focus = 0;
    if (g_confirm_btns[g_confirm_focus])
        ui_report_focus_widget(g_confirm_btns[g_confirm_focus]);
}

static int per_page(void) { return g_cols * g_rows; }

/* The grid is laid out in physical pixels, so the shared footer must be drawn
 * with the real scale and then the neutral grid scale restored. */
static void gallery_footer(App *app)
{
    ui_set_base_scale(g_build_base);
    ui_set_draw_scale(g_build_base);
    const char *yhint = g_sel_count <= 0 ? "Y 多选"
                        : (g_sel_count < g_shot_count ? "Y 全选" : "Y 取消");
    ui_footer_pill(app, "截图", g_shot_count, "A 预览", "B 返回",
                   "X 删除", yhint);
    ui_set_base_scale(1.0f);
    ui_set_draw_scale(1.0f);
}



static void gallery_build_content_inner(App *app)
{
    /* These overlays are created on the screen (not the page root) so they
     * survive parent cleanup.  Delete them before resetting the pointers:
     * assigning NULL first made the delete branches below dead code, leaving
     * the preview/dim overlay on top of the rebuilt page (stale focus box and
     * invisible glass). */
    if (g_confirm_overlay) {
        if (lv_obj_is_valid(g_confirm_overlay)) lv_obj_del(g_confirm_overlay);
        g_confirm_overlay = NULL;
    }
    if (g_viewer_overlay) {
        if (lv_obj_is_valid(g_viewer_overlay)) lv_obj_del(g_viewer_overlay);
        g_viewer_overlay = NULL;
    }
    lv_obj_t *root = app->ui.root;
    UiLayout *L = &app->layout;

    /* Physical slot size: the embedded layout is logical, this builder draws
     * in physical pixels. */
    int pw = (int)((float)L->w * g_build_base + 0.5f);
    int ph = (int)((float)L->h * g_build_base + 0.5f);
    if (pw < 64 || ph < 64) return;

    gallery_scan();
    if (g_shot_count == 0) {
        lv_obj_t *t = lv_label_create(root);
        lv_obj_remove_style_all(t);
        lv_label_set_text(t, tr("还没有截图"));
        lv_obj_set_style_text_font(t, FONT_XL, 0);
        lv_obj_set_style_text_color(t, lv_color_hex(PAL.text), 0);
        lv_obj_set_width(t, lv_pct(100));
        lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(t, LV_ALIGN_CENTER, 0, -20);
        lv_obj_t *sub = lv_label_create(root);
        lv_obj_remove_style_all(sub);
        lv_label_set_text(sub, tr("按手柄截图键拍一张，截取的画面会出现在这里"));
        lv_obj_set_style_text_font(sub, FONT_MD, 0);
        lv_obj_set_style_text_color(sub, lv_color_hex(PAL.text2), 0);
        lv_obj_set_width(sub, lv_pct(100));
        lv_obj_set_style_text_align(sub, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(sub, LV_ALIGN_CENTER, 0, 30);
        lv_obj_t *hint = lv_label_create(root);
        lv_obj_remove_style_all(hint);
        {
            char hb[64];
            snprintf(hb, sizeof(hb), "%s %s",
                     backend_button_cancel_label(&app->backend), tr("返回"));
            lv_label_set_text(hint, hb);
        }
        lv_obj_set_style_text_font(hint, FONT_XS, 0);
        lv_obj_set_style_text_color(hint, lv_color_hex(PAL.text3), 0);
        lv_obj_set_width(hint, lv_pct(100));
        lv_obj_set_style_text_align(hint, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(hint, LV_ALIGN_CENTER, 0, 82);
        gallery_footer(app);
        return;
    }

    g_tile_count = 0;
    memset(g_tiles, 0, sizeof(g_tiles));
    if (g_viewing >= g_shot_count) g_viewing = -1;
    if (g_confirm_delete >= g_shot_count) g_confirm_delete = -1;

    int pad = ui_flat_mode() ? 0 : 6;
    int avail_w = pw - pad * 2;
    int avail_h = ph - pad * 2;
    /* At most four tiles per row; smaller panels fit fewer because the tile
     * minimum width scales with the panel height. */
    int min_tile = ui_clamp(ph * 18 / 100, 110, 240);
    g_cols = (avail_w + GAL_GAP) / (min_tile + GAL_GAP);
    if (g_cols < 2) g_cols = 2;
    if (g_cols > 4) g_cols = 4;
    int tile_w = (avail_w - GAL_GAP * (g_cols - 1)) / g_cols;
    if (tile_w < 48) return;
    int tile_h = tile_w * 9 / 16 + GAL_CAPTION;
    int rows_fit = (avail_h + GAL_GAP) / (tile_h + GAL_GAP);
    if (rows_fit < 1) rows_fit = 1;
    g_rows = rows_fit > 4 ? 4 : rows_fit;
    g_page = 0;
    g_built_page = 0;

    int count = g_shot_count;
    if (g_shot_count > 0) {
        if (g_focus < 0 || g_focus >= g_shot_count) g_focus = 0;
    }
    if (getenv("TGD_DUMP_RECT"))
        fprintf(stderr, "[gallery] cols=%d rows=%d tile=%dx%d avail=%dx%d\n",
                g_cols, g_rows, tile_w, tile_h, avail_w, avail_h);
    /* One continuously scrolling grid: moving focus scrolls by row / tile
     * instead of swapping whole pages. */
    lv_obj_t *grid = lv_obj_create(root);
    lv_obj_remove_style_all(grid);
    lv_obj_set_pos(grid, pad, pad);
    lv_obj_set_size(grid, avail_w, avail_h);
    lv_obj_set_style_pad_all(grid, 0, 0);
    lv_obj_set_style_bg_opa(grid, LV_OPA_TRANSP, 0);
    lv_obj_set_scroll_dir(grid, LV_DIR_VER);
    ui_scrollbar_style(grid);
    lv_obj_add_flag(grid, LV_OBJ_FLAG_SCROLLABLE);
    int grid_rows = (count + g_cols - 1) / g_cols;
    if (grid_rows < 1) grid_rows = 1;
    int content_h = grid_rows * (tile_h + GAL_GAP) - GAL_GAP;
    if (content_h < avail_h) content_h = avail_h;
    lv_obj_set_style_pad_bottom(grid, 0, 0);
    (void)content_h;
    g_tile_start = 0;
    g_tile_count = count;
    for (int idx = 0; idx < count; idx++) {
        int col = idx % g_cols;
        int row = idx / g_cols;
        int x = col * (tile_w + GAL_GAP);
        int y = row * (tile_h + GAL_GAP);
        lv_obj_t *tile = ui_comp_card(grid, x, y, tile_w, tile_h, 16);
        lv_obj_set_style_bg_opa(tile, 120, 0);
        lv_obj_set_user_data(tile, (void *)(intptr_t)idx);
        g_tiles[idx] = tile;
        lv_obj_add_flag(tile, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(tile, tile_click_cb, LV_EVENT_CLICKED, app);
        bool selected = shot_selected(g_shots[idx].path);
        if (selected && !ui_flat_mode()) {
            lv_obj_set_style_border_width(tile, 3, 0);
            lv_obj_set_style_border_color(tile, lv_color_hex(PAL.accent), 0);
            lv_obj_set_style_border_opa(tile, 255, 0);
        }

        int img_pad = 6;
        int iw = tile_w - img_pad * 2;
        int ih = tile_h - GAL_CAPTION - img_pad * 2;
        if (iw < 20) iw = 20;
        if (ih < 20) ih = 20;
        if (strcmp(g_shots[idx].thumb, g_shots[idx].path) == 0) {
            char *t = thumb_ensure_shots(g_shots[idx].path);
            if (t) {
                snprintf(g_shots[idx].thumb, sizeof(g_shots[idx].thumb), "%s", t);
                free(t);
            }
        }
        ui_image(tile, g_shots[idx].thumb, img_pad, img_pad, iw, ih, 12, true);

        lv_obj_t *cap = lv_label_create(tile);
        lv_obj_remove_style_all(cap);
        char shown[64];
        snprintf(shown, sizeof(shown), "%s", g_shots[idx].name);
        char *dot = strrchr(shown, '.');
        if (dot && dot != shown) *dot = '\0';
        lv_label_set_text(cap, shown);
        lv_obj_set_style_text_font(cap, FONT_XS, 0);
        lv_obj_set_style_text_color(cap, lv_color_hex(PAL.text2), 0);
        lv_obj_set_width(cap, tile_w - 12);
        lv_obj_set_style_text_align(cap, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(cap, LV_LABEL_LONG_DOT);
        lv_obj_set_pos(cap, 6, img_pad + ih + 2);

        if (selected) {
            int d = ui_clamp(tile_h * 14 / 100, 20, 34);
            lv_obj_t *badge = ui_rect(tile, tile_w - d - 8, 8, d, d, d / 2,
                                      PAL.accent);
            lv_obj_remove_flag(badge, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_t *mark = lv_label_create(badge);
            lv_obj_remove_style_all(mark);
            lv_label_set_text(mark, LV_SYMBOL_OK);
            lv_obj_set_style_text_font(mark, FONT_XS, 0);
            lv_obj_set_style_text_color(mark, lv_color_hex(0xFFFFFF), 0);
            lv_obj_center(mark);
        }
    }

    /* Initial focus frame on the current visible tile. */
    if (g_focus >= g_tile_start && g_focus < g_tile_start + g_tile_count &&
        g_tiles[g_focus])
        ui_focus_rainbow_animate(g_tiles[g_focus]);

    if (g_confirm_batch || g_confirm_delete >= 0)
        build_delete_confirm(app, root, pw, ph);
    else if (g_viewing >= 0) build_viewer(app, root, pw, ph);

    gallery_footer(app);
    /* The page footer is created after the content builder, so bring the
     * interactive preview / confirm above it. */
    if (g_viewer_overlay) lv_obj_move_foreground(g_viewer_overlay);
    if (g_confirm_overlay) lv_obj_move_foreground(g_confirm_overlay);
}

void gallery_raise_overlays(void)
{
    if (g_viewer_overlay) lv_obj_move_foreground(g_viewer_overlay);
    if (g_confirm_overlay) lv_obj_move_foreground(g_confirm_overlay);
}

/* The gallery lays out in physical pixels; build it with the draw/base scale
 * neutralised so thumbnails and captions are not double-scaled. */
static void gallery_build_content(App *app)
{
    float prev_s = ui_draw_scale();
    float prev_b = ui_get_base_scale();
    g_build_base = prev_b;
    ui_set_draw_scale(1.0f);
    ui_set_base_scale(1.0f);
    gallery_build_content_inner(app);
    ui_set_base_scale(prev_b);
    ui_set_draw_scale(prev_s);
}

void ui_build_gallery(App *app)
{
    if (!app) return;
    g_app = app;
    if (g_preview_standalone) {
        float prev_s = ui_draw_scale();
        float prev_b = ui_get_base_scale();
        g_build_base = prev_b;
        ui_set_draw_scale(1.0f);
        ui_set_base_scale(1.0f);
        if (g_viewing >= 0 && g_viewing < g_shot_count)
            build_viewer(app, NULL, 0, 0);
        ui_set_base_scale(prev_b);
        ui_set_draw_scale(prev_s);
        return;
    }
    app->desk_side = 3;
    app->desk_on_side = true;
    if (getenv("TGD_GALLERY_TRACE")) fprintf(stderr, "[g1] before frame\n");
    lv_obj_t *panel = ui_page_frame(app, "截图");
    if (getenv("TGD_GALLERY_TRACE")) fprintf(stderr, "[g2] frame=%p\n", (void *)panel);
    if (!panel) return;
    ui_embed_page(app, panel, gallery_build_content);
    if (getenv("TGD_GALLERY_TRACE")) fprintf(stderr, "[g3] embed done\n");
}

/* Move the gallery focus without rebuilding the page: retint the tiles and
 * scroll the focused one into view. */
static void gallery_set_focus(App *app, int idx)
{
    g_focus = idx;
    for (int i = 0; i < g_tile_count; i++) {
        if (i < 0 || i >= g_shot_count) continue;
        lv_obj_t *t = g_tiles[i];
        if (!t || !lv_obj_is_valid(t)) continue;
        lv_obj_set_style_border_width(t, 1, 0);
        lv_obj_set_style_border_color(t, lv_color_hex(PAL.border), 0);
    }
    if (idx >= 0 && idx < g_tile_count && g_tiles[idx]) {
        ui_scroll_into_view(g_tiles[idx], false);
        ui_focus_rainbow_animate(g_tiles[idx]);
    }
    lv_refr_now(NULL);
    backend_present(&app->backend);
}

void gallery_focus_first(App *app)
{
    if (!app || g_shot_count <= 0) return;
    g_focus = 0;
    g_page = 0;
    gallery_set_focus(app, 0);
}

/* ── input ─────────────────────────────────────────────────────────────── */

static bool gallery_overlay_input_impl(App *app, InputAction action)
{
    if (g_confirm_delete >= 0 || g_confirm_batch) {
        if (action == IN_CANCEL || action == IN_B || action == IN_PAD_CANCEL) {
            g_confirm_delete = -1;
            g_confirm_batch = false;
            g_confirm_focus = 0;
            app_rebuild(app);
        } else if (action == IN_LEFT || action == IN_RIGHT ||
                   action == IN_UP || action == IN_DOWN) {
            g_confirm_focus = 1 - g_confirm_focus;
            audio_play(SND_NAV);
            if (g_confirm_btns[g_confirm_focus] &&
                lv_obj_is_valid(g_confirm_btns[g_confirm_focus]))
                ui_report_focus_widget(g_confirm_btns[g_confirm_focus]);
        } else if (action == IN_CONFIRM || action == IN_PAD_CONFIRM ||
                   action == IN_A) {
            if (g_confirm_focus == 0) {
                g_confirm_focus = 0;
                gallery_delete_apply(app);
            } else {
                g_confirm_delete = -1;
                g_confirm_batch = false;
                g_confirm_focus = 0;
                app_rebuild(app);
            }
        }
        return true;
    }
    if (g_viewing >= 0) {
        if (action == IN_CANCEL || action == IN_B || action == IN_PAD_CANCEL) {
            g_viewing = -1;
            app_rebuild(app);
        } else if (action == IN_LEFT || action == IN_RIGHT) {
            g_view_action = g_view_action == 0 ? 1 : 0;
            viewer_refresh();
        } else if (action == IN_CONFIRM || action == IN_PAD_CONFIRM ||
                   action == IN_A) {
            viewer_activate(app);
        } else if (action == IN_X) {
            g_view_action = 0;
            viewer_activate(app);
        }
        return true;
    }
    return false;
}

void gallery_input(App *app, InputAction action)
{
    if (!app) return;
    if (gallery_overlay_input_impl(app, action)) return;
    int count = g_shot_count;
    if (count == 0) {
        if (action == IN_CANCEL || action == IN_B || action == IN_PAD_CANCEL)
            app_goto_screen(app, SCREEN_HOME);
        return;
    }
    switch (action) {
        case IN_LEFT:
            if (g_cols > 0 && (g_focus % g_cols) == 0) {
                if (!ui_flat_mode()) {
                    /* Leftmost column on desktop: hand focus back to the
                     * main menu rail. */
                    app->menu_bar_focus = true;
                    app->desk_side = 3;
                    audio_play(SND_BACK);
                    return;
                }
                if (g_focus > 0) g_focus--;
                break;
            }
            if (g_focus > 0) g_focus--;
            break;
        case IN_RIGHT:
            if (g_focus + 1 < count) g_focus++;
            break;
        case IN_UP:
            if (g_focus - g_cols >= 0) g_focus -= g_cols;
            break;
        case IN_DOWN:
            if (g_focus + g_cols < count) g_focus += g_cols;
            break;
        case IN_CONFIRM:
        case IN_PAD_CONFIRM:
        case IN_A:
            open_shot(app, g_focus);
            return;
        case IN_Y:
            /* First Y enters multi-select on the focused tile; the next Y
             * selects every screenshot; Y again clears the selection. */
            if (g_sel_count == 0) {
                selection_toggle(g_shots[g_focus].path);
            } else if (g_sel_count < g_shot_count) {
                g_sel_count = 0;
                for (int i = 0; i < g_shot_count && i < GAL_MAX; i++)
                    snprintf(g_sel_paths[i], sizeof(g_sel_paths[0]), "%s",
                             g_shots[i].path);
                g_sel_count = g_shot_count < GAL_MAX ? g_shot_count : GAL_MAX;
            } else {
                selection_clear();
            }
            audio_play(SND_NAV);
            app_rebuild(app);
            return;
        case IN_X:
            g_confirm_focus = 0;
            if (g_sel_count > 0) {
                g_confirm_batch = true;
                g_confirm_delete = -1;
            } else {
                g_confirm_batch = false;
                g_confirm_delete = g_focus;
            }
            app_rebuild(app);
            return;
        case IN_CANCEL:
        case IN_B:
        case IN_PAD_CANCEL:
            if (g_sel_count > 0) {
                selection_clear();
                app_rebuild(app);
                return;
            }
            app_goto_screen(app, SCREEN_HOME);
            return;
        default:
            break;
    }
    if (g_focus >= count) g_focus = count - 1;
    if (g_focus < 0) g_focus = 0;
    g_page = 0;
    gallery_set_focus(app, g_focus);
}

/* Poll the directory once a second while the page is visible so a shot taken
 * with the controller shows up immediately. */
static void gallery_rebuild_async(void *arg)
{
    (void)arg;
    g_rebuild_pending = false;
    if (g_app && g_app->screen == SCREEN_GALLERY) app_rebuild(g_app);
}

void gallery_tick(App *app)
{
    (void)app;
    int64_t now = lv_tick_get();
    if (g_last_scan_ms && now - g_last_scan_ms < 1000) return;
    g_last_scan_ms = now;
    char dir[PATH_MAX];
    shots_dir(dir, sizeof(dir));
    struct stat st;
    time_t m = stat(dir, &st) == 0 ? st.st_mtime : 0;
    int count_before = g_shot_count;
    if (m != g_dir_mtime) {
        gallery_scan();
        /* Pick up newly taken shots without rebuilding the tree: the grid is
         * rebuilt when the page is opened again.  (Auto-rebuild from the tick
         * kept re-entering the build pass and crashed.) */
        (void)count_before;
    }
}

/* ── iiSU-style gallery bridge ─────────────────────────────────────────── */
void gallery_scan_now(void) { gallery_scan(); }
int gallery_shot_total(void) { return g_shot_count; }
const char *gallery_shot_path_at(int idx)
{
    return (idx >= 0 && idx < g_shot_count) ? g_shots[idx].path : "";
}
const char *gallery_shot_thumb_at(int idx)
{
    return (idx >= 0 && idx < g_shot_count) ? g_shots[idx].thumb : "";
}
const char *gallery_shot_name_at(int idx)
{
    return (idx >= 0 && idx < g_shot_count) ? g_shots[idx].name : "";
}
void gallery_ensure_thumb(int idx)
{
    if (idx < 0 || idx >= g_shot_count) return;
    if (strcmp(g_shots[idx].thumb, g_shots[idx].path) == 0) {
        char *t = thumb_ensure_shots(g_shots[idx].path);
        if (t) {
            snprintf(g_shots[idx].thumb, sizeof(g_shots[idx].thumb), "%s", t);
            free(t);
        }
    }
}
bool gallery_shot_is_selected(int idx)
{
    if (idx < 0 || idx >= g_shot_count) return false;
    return shot_selected(g_shots[idx].path);
}
int gallery_selected_total(void) { return g_sel_count; }
void gallery_clear_selection(void) { selection_clear(); }
int gallery_focus_index(void) { return g_focus; }
void gallery_set_focus_index(int idx) { if (idx >= 0) g_focus = idx; }
void gallery_open_at(App *app, int idx) { open_shot(app, idx); }
void gallery_select_cycle_y(App *app)
{
    if (!app || g_shot_count <= 0) return;
    if (g_focus < 0 || g_focus >= g_shot_count) g_focus = 0;
    if (g_sel_count == 0) {
        selection_toggle(g_shots[g_focus].path);
    } else if (g_sel_count < g_shot_count) {
        g_sel_count = 0;
        for (int i = 0; i < g_shot_count && i < GAL_MAX; i++)
            snprintf(g_sel_paths[i], sizeof(g_sel_paths[0]), "%s",
                     g_shots[i].path);
        g_sel_count = g_shot_count < GAL_MAX ? g_shot_count : GAL_MAX;
    } else {
        selection_clear();
    }
    audio_play(SND_NAV);
    app_rebuild(app);
}
void gallery_request_delete(App *app)
{
    if (!app || g_shot_count <= 0) return;
    if (g_focus < 0 || g_focus >= g_shot_count) g_focus = 0;
    g_confirm_focus = 0;
    if (g_sel_count > 0) {
        g_confirm_batch = true;
        g_confirm_delete = -1;
    } else {
        g_confirm_batch = false;
        g_confirm_delete = g_focus;
    }
    app_rebuild(app);
}
bool gallery_overlay_input(App *app, InputAction action)
{
    if (!app) return false;
    return gallery_overlay_input_impl(app, action);
}
void gallery_build_overlays(App *app)
{
    if (!app) return;
    if (g_viewer_overlay) {
        if (lv_obj_is_valid(g_viewer_overlay)) lv_obj_del(g_viewer_overlay);
        g_viewer_overlay = NULL;
    }
    if (g_confirm_overlay) {
        if (lv_obj_is_valid(g_confirm_overlay)) lv_obj_del(g_confirm_overlay);
        g_confirm_overlay = NULL;
    }
    if (g_confirm_delete >= g_shot_count) g_confirm_delete = -1;
    if (g_viewing >= g_shot_count) g_viewing = -1;
    /* The preview and confirm dialogs draw in physical pixels via ui_image/
     * ui_rect; neutralise the logical scale while they are built from the
     * iiSU layout builder just as the legacy gallery builder does. */
    float prev_s = ui_draw_scale();
    float prev_b = ui_get_base_scale();
    ui_set_draw_scale(1.0f);
    ui_set_base_scale(1.0f);
    if (g_confirm_batch || g_confirm_delete >= 0)
        build_delete_confirm(app, app->ui.root, 0, 0);
    else if (g_viewing >= 0)
        build_viewer(app, app->ui.root, 0, 0);
    ui_set_base_scale(prev_b);
    ui_set_draw_scale(prev_s);
    if (g_viewer_overlay) lv_obj_move_foreground(g_viewer_overlay);
    if (g_confirm_overlay) lv_obj_move_foreground(g_confirm_overlay);
}

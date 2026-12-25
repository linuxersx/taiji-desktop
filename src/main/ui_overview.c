// SPDX-License-Identifier: GPL-3.0-or-later
#include "app.h"
#include "ui_glass_backdrop.h"
#include "theme.h"
#include "ui_glass_components.h"
#include "util.h"
#include "src/misc/cache/instance/lv_image_cache.h"
#include "../present/present_zoom.h"

#include <png.h>
#include <math.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

typedef struct {
    App *app;
    int index;
} OverviewCtx;

static void overview_ctx_free(lv_event_t *e)
{
    free(lv_event_get_user_data(e));
}

/* Tell taiji-overview where the focused card will land, so the OSD shrink ends
 * exactly on it.  Coordinates are the LVGL display pixels (the window's
 * logical size while the app's output scale is still active). */
static void overview_publish_card_rect(int x, int y, int w, int h, int radius,
                                       int sw, int sh);

static void overview_publish_main_rect(lv_obj_t *main_card, int radius)
{
    if (!main_card) return;
    lv_obj_update_layout(main_card);
    lv_area_t a;
    lv_obj_get_coords(main_card, &a);
    int inset = ui_scale_x(8);
    int cw = a.x2 - a.x1 + 1;
    int ch = a.y2 - a.y1 + 1;
    int img_r = ui_scale_x(ui_clamp(radius - 4, 6, 30));
    overview_publish_card_rect(a.x1 + inset, a.y1 + inset,
                               cw - inset * 2, ch - inset * 2, img_r,
                               lv_obj_get_width(lv_screen_active()),
                               lv_obj_get_height(lv_screen_active()));
}

static void overview_publish_card_rect(int x, int y, int w, int h, int radius,
                                       int sw, int sh)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return;
    char path[512], tmp[512];
    snprintf(path, sizeof(path), "%s/taiji/overview_rect", rt);
    snprintf(tmp, sizeof(tmp), "%s/taiji/.overview_rect.%d", rt, (int)getpid());
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "%d %d %d %d %d %d %d\n", x, y, w, h, radius, sw, sh);
    fclose(f);
    chmod(tmp, 0600);
    rename(tmp, path);
}

static bool g_overview_paging;
static int g_overview_radius = 16;
static bool g_focus_only;
static lv_obj_t *g_overview_counter;

static void overview_clicked(lv_event_t *e)
{
    OverviewCtx *ctx = lv_event_get_user_data(e);
    if (!ctx) return;
    if (g_overview_paging) return;
    App *app = ctx->app;
    /* Android-style: one tap on any task card opens it.  Defer the screen
     * change until after LVGL's event dispatch so the card object is not
     * deleted while its own CLICKED handler is running. */
    audio_play(SND_ENTER);
    app->pending_overview_activate = ctx->index;
}

typedef struct {
    App *app;
    int index;
} OverviewCloseCtx;

static bool g_overview_closing = false;

/* Fullscreen screenshot overlay used for the summon transition: the captured
 * app frame is shown over the whole window and animated down into the focused
 * task card.  The real app window is never resized. */
static lv_obj_t *g_overview_stage;
static lv_obj_t *g_zoom_overlay;
static lv_obj_t *g_zoom_card;
static lv_obj_t *g_zoom_curtain;
static lv_obj_t *g_hold_curtain;
static bool g_zoom_started;
static int64_t g_last_shrink_ms;
static uint32_t g_zoom_start_ms;
/* Kept so the transition can be rebuilt if the compositor resized Taiji
 * between building the overview and revealing it (output scale change). */
static char g_zoom_thumb[1024];
static int g_zoom_radius = 16;
static struct App *g_zoom_app;
static bool overview_card_known(lv_obj_t *card);

/* Presenter-composited multitask zoom quad.  The GPU draws the screenshot as
 * a textured rounded quad above the UI, animated at the display refresh rate;
 * no LVGL widget is resized per frame. */
typedef struct {
    App *app;
    lv_obj_t *card;
    int mode;          /* 1 = enter overview (shrink), 2 = open task (grow) */
    int index;
    bool active;
    bool started;
    uint32_t start_ms;
    float sx, sy, sw, sh;
    float ex, ey, ew, eh;
    float sr, er;
} PresenterZoom;
static PresenterZoom g_pzoom;
static bool g_zoom_presenter;

typedef struct {
    App *app;
    lv_obj_t *card;
    bool active;
    uint32_t start_ms;
    float t;
    int slide_px;
    int top, bottom;
} PresenterSlide;
static PresenterSlide g_slide;

static void pslide_exec(void *var, int32_t v)
{
    (void)var;
    if (!g_slide.active) return;
    float t = (float)v / 1000.0f;
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    g_slide.t = t;
    present_slide_set_progress(t);
}

static void pslide_abort(void)
{
    if (g_slide.active) {
        lv_anim_del(&g_slide, pslide_exec);
        present_slide_clear();
        g_slide.active = false;
    }
}

static void pslide_done(lv_anim_t *a)
{
    (void)a;
    if (!g_slide.active) return;
    App *app = g_slide.app;
    lv_obj_t *card = g_slide.card;
    present_slide_clear();
    g_slide.active = false;
    g_overview_paging = false;
    if (card && lv_obj_is_valid(card)) {
        if (overview_card_known(card)) {
            ui_report_focus_widget(card);
            overview_publish_main_rect(card, g_overview_radius);
        }
    }
    if (app) app->backend.needs_present = true;
}

int ui_overview_slide_band_dx(int y, int h)
{
    if (!g_slide.active) return 0;
    if (y + h <= g_slide.top || y >= g_slide.bottom) return 0;
    return (int)lroundf((1.0f - g_slide.t) * (float)g_slide.slide_px);
}

static uint8_t *zoom_decode_png(const char *path, int *out_w, int *out_h)
{
    if (!path || !*path) return NULL;
    png_image image;
    memset(&image, 0, sizeof(image));
    image.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_file(&image, path)) return NULL;
    image.format = PNG_FORMAT_RGBA;
    size_t size = PNG_IMAGE_SIZE(image);
    uint8_t *px = malloc(size ? size : 1);
    if (!px) {
        png_image_free(&image);
        return NULL;
    }
    if (!png_image_finish_read(&image, NULL, px, 0, NULL)) {
        free(px);
        png_image_free(&image);
        return NULL;
    }
    if (out_w) *out_w = (int)image.width;
    if (out_h) *out_h = (int)image.height;
    png_image_free(&image);
    return px;
}

static const char *zoom_image_path(App *app, int focus)
{
    if (!app || focus < 0 || focus >= app->tasks.count) return NULL;
    TaskEntry *t = &app->tasks.items[focus];
    if (t->kind == TASK_KIND_TAIJI) {
        const char *rt = getenv("XDG_RUNTIME_DIR");
        static char full[1024];
        if (rt && *rt) {
            /* Prefer the 960x540 preview: uploading/decode cost is 4x lower
             * than the 1080p frame and the 320 ms shrink stays smooth. */
            snprintf(full, sizeof(full), "%s/taiji/thumbs/taiji.png", rt);
            if (file_exists(full)) return full;
            snprintf(full, sizeof(full), "%s/taiji/thumbs/taiji-full.png", rt);
            if (file_exists(full)) return full;
        }
    }
    return t->thumb[0] ? t->thumb : NULL;
}

static bool zoom_card_rect(lv_obj_t *card, int *x, int *y, int *w, int *h,
                           int *radius)
{
    if (!card || !lv_obj_is_valid(card)) return false;
    lv_obj_update_layout(card);
    lv_area_t a;
    lv_obj_get_coords(card, &a);
    *x = a.x1;
    *y = a.y1;
    *w = a.x2 - a.x1 + 1;
    *h = a.y2 - a.y1 + 1;
    int r = lv_obj_get_style_radius(card, 0);
    if (r < 0) r = 0;
    *radius = r;
    return *w > 2 && *h > 2;
}

static void pzoom_exec(void *var, int32_t v)
{
    (void)var;
    if (!g_pzoom.active) return;
    float t = (float)v / 1000.0f;
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    float x = g_pzoom.sx + (g_pzoom.ex - g_pzoom.sx) * t;
    float y = g_pzoom.sy + (g_pzoom.ey - g_pzoom.sy) * t;
    float w = g_pzoom.sw + (g_pzoom.ew - g_pzoom.sw) * t;
    float h = g_pzoom.sh + (g_pzoom.eh - g_pzoom.sh) * t;
    float r = g_pzoom.sr + (g_pzoom.er - g_pzoom.sr) * t;
    present_zoom_set_quad(x, y, w, h, r, 1.0f, true);
}

static void pzoom_abort(void)
{
    if (g_pzoom.started) {
        lv_anim_del(&g_pzoom, pzoom_exec);
        g_pzoom.started = false;
    }
    if (present_zoom_supported() || present_zoom_active()) {
        present_zoom_set_quad(0, 0, 0, 0, 0, 0, false);
        present_zoom_clear();
    }
    g_pzoom.active = false;
    g_pzoom.mode = 0;
    g_zoom_presenter = false;
}

static void pzoom_done(lv_anim_t *a)
{
    (void)a;
    if (!g_pzoom.active) return;
    int mode = g_pzoom.mode;
    App *app = g_pzoom.app;
    lv_obj_t *card = g_pzoom.card;
    int index = g_pzoom.index;
    g_pzoom.started = false;
    if (mode == 1) {
        /* Shrink landed on the task card: the real overview is already right
         * underneath, so dropping the quad reveals it without a flash. */
        present_zoom_set_quad(0, 0, 0, 0, 0, 0, false);
        present_zoom_clear();
        g_pzoom.active = false;
        g_pzoom.mode = 0;
        g_zoom_presenter = false;
        /* Keep g_zoom_started set: a late helper overview_play must not
         * launch the fallback LVGL shrink a second time. */
        g_zoom_started = true;
        if (overview_card_known(card)) ui_report_focus_widget(card);
        if (app) app->backend.needs_present = true;
        return;
    }
    /* Grow finished: present one full-screen frame (overview + zoom quad) and
     * switch behind it so the app never flashes the overview or desktop. */
    if (app && app->screen == SCREEN_OVERVIEW) {
        present_zoom_set_quad(g_pzoom.ex, g_pzoom.ey, g_pzoom.ew, g_pzoom.eh,
                              g_pzoom.er, 1.0f, true);
        app->backend.needs_present = true;
        lv_refr_now(NULL);
        backend_present(&app->backend);
        app_overview_open_task_now(app, index);
    }
    present_zoom_set_quad(0, 0, 0, 0, 0, 0, false);
    present_zoom_clear();
    g_pzoom.active = false;
    g_pzoom.mode = 0;
    g_zoom_presenter = false;
    if (app && !app->ui_suspended) app->backend.needs_present = true;
}

static void pzoom_start_shrink(App *app)
{
    if (!app || !g_pzoom.active || g_pzoom.mode != 1 || g_pzoom.started)
        return;
    if (!present_zoom_supported()) return;
    int64_t shrink_now = lv_tick_get();
    if (g_last_shrink_ms && shrink_now - g_last_shrink_ms < 900) {
        /* A rebuild (scale change / second trigger) while the shrink already
         * ran must not replay the animation. */
        g_pzoom.active = false;
        g_pzoom.mode = 0;
        g_pzoom.started = true;
        g_zoom_started = true;
        g_zoom_presenter = false;
        present_zoom_set_quad(0, 0, 0, 0, 0, 0, false);
        present_zoom_clear();
        if (overview_card_known(g_pzoom.card)) ui_report_focus_widget(g_pzoom.card);
        if (app) app->backend.needs_present = true;
        return;
    }
    g_last_shrink_ms = shrink_now;
    int screen_w = lv_obj_get_width(lv_screen_active());
    int screen_h = lv_obj_get_height(lv_screen_active());
    int x = 0, y = 0, w = 0, h = 0, r = 0;
    if (screen_w <= 0 || screen_h <= 0 ||
        !zoom_card_rect(g_pzoom.card, &x, &y, &w, &h, &r)) {
        pzoom_abort();
        g_zoom_started = true;
        if (app) app->backend.needs_present = true;
        return;
    }
    g_pzoom.sx = 0; g_pzoom.sy = 0;
    g_pzoom.sw = (float)screen_w; g_pzoom.sh = (float)screen_h;
    g_pzoom.sr = 0.0f;
    g_pzoom.ex = (float)x; g_pzoom.ey = (float)y;
    g_pzoom.ew = (float)w; g_pzoom.eh = (float)h;
    g_pzoom.er = (float)r;
    present_zoom_set_quad(0, 0, (float)screen_w, (float)screen_h,
                          0.0f, 1.0f, true);
    lv_anim_t an;
    lv_anim_init(&an);
    lv_anim_set_var(&an, &g_pzoom);
    lv_anim_set_exec_cb(&an, pzoom_exec);
    lv_anim_set_values(&an, 0, 1000);
    lv_anim_set_duration(&an, theme_anim_ms(320));
    lv_anim_set_path_cb(&an, lv_anim_path_ease_out);
    lv_anim_set_user_data(&an, &g_pzoom);
    lv_anim_set_completed_cb(&an, pzoom_done);
    lv_anim_start(&an);
    g_pzoom.started = true;
    g_pzoom.start_ms = lv_tick_get();
    g_zoom_started = true;
    g_zoom_start_ms = g_pzoom.start_ms;
}

static void close_anim_exec(void *var, int32_t v)
{
    lv_obj_t *card = var;
    int h = lv_obj_get_height(card);
    int opa = 255 - 255 * v / 1000;
    if (opa < 0) opa = 0;
    lv_obj_set_style_translate_y(card, -((h + ui_scale_y(40)) * v / 1000), 0);
    lv_obj_set_style_opa(card, (lv_opa_t)opa, 0);
}

static void close_anim_completed(lv_anim_t *a)
{
    OverviewCloseCtx *ctx = lv_anim_get_user_data(a);
    if (!ctx || !ctx->app) return;
    /* Do not rebuild the UI from inside an animation callback. Queue the
     * close and let ui_tick() run it on the next frame. */
    ctx->app->overview_close_pending = ctx->index;
}

static void close_anim_deleted(lv_anim_t *a)
{
    OverviewCloseCtx *ctx = lv_anim_get_user_data(a);
    g_overview_closing = false;
    free(ctx);
}

static void overview_close_animate(App *app, int index)
{
    lv_obj_t *card = app->ui.overview_main_card;
    if (!card || !lv_obj_is_valid(card)) return;
    if (index < 0 || index >= app->tasks.count) return;
    if (app->config.reduce_motion) {
        app->overview_close_pending = index;
        return;
    }
    OverviewCloseCtx *ctx = xmalloc(sizeof(*ctx));
    ctx->app = app;
    ctx->index = index;
    g_overview_closing = true;

    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, card);
    lv_anim_set_exec_cb(&a, close_anim_exec);
    lv_anim_set_values(&a, 0, 1000);
    lv_anim_set_duration(&a, theme_anim_ms(220));
    lv_anim_set_path_cb(&a, lv_anim_path_ease_in);
    lv_anim_set_user_data(&a, ctx);
    lv_anim_set_completed_cb(&a, close_anim_completed);
    lv_anim_set_deleted_cb(&a, close_anim_deleted);
    lv_anim_start(&a);
}

static void overview_background_clicked(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (!app) return;
    audio_play(SND_BACK);
    app->pending_overview_close = true;
}

static void overview_gesture(lv_event_t *e)
{
    App *app = lv_event_get_user_data(e);
    if (!app) return;
    lv_indev_t *indev = lv_indev_active();
    lv_dir_t dir = indev ? lv_indev_get_gesture_dir(indev) : LV_DIR_NONE;
    /* A swipe must not turn into a click on release. */
    if (indev) lv_indev_wait_release(indev);

    int n = app->tasks.count;
    if (n <= 0) return;
    if (g_overview_closing || app->overview_close_pending >= 0) return;
    if (dir == LV_DIR_LEFT || dir == LV_DIR_RIGHT) {
        if (n <= 1) return;
        int focus = app->overview_focus + (dir == LV_DIR_LEFT ? 1 : -1);
        focus = (focus + n) % n;
        if (focus == app->overview_focus) return;
        app->overview_slide_dir = (dir == LV_DIR_LEFT) ? 1 : -1;
        app->pending_overview_focus = focus;
        app->overview_kill_armed = false;
        audio_play(SND_NAV);
    } else if (dir == LV_DIR_TOP) {
        int focus = app->overview_focus;
        if (focus < 0 || focus >= n) return;
        if (app->tasks.items[focus].kind == TASK_KIND_TAIJI) {
            ui_toast(app, "不能关闭太极");
            return;
        }
        audio_play(SND_BACK);
        overview_close_animate(app, focus);
    }
}

static const char *task_glyph(const TaskEntry *t)
{
    if (t->kind == TASK_KIND_TAIJI) return "太";
    if (t->kind == TASK_KIND_MUSIC) return "乐";
    if (t->kind == TASK_KIND_APP) return "应";
    return "窗";
}

/* The fallback task collector stores the app id in title (see tasks.c), so a
 * card can otherwise read "org.example.game" instead of the friendly name. */
static const char *task_title(const App *app, const TaskEntry *t)
{
    if (t->title[0] && (!t->id[0] || strcmp(t->title, t->id) != 0))
        return t->title;
    if ((t->kind == TASK_KIND_APP || t->kind == TASK_KIND_MUSIC) && t->id[0]) {
        const AppEntry *e = apps_find_const(&app->apps, t->id);
        if (e && e->name[0]) return e->name;
    }
    return t->title[0] ? t->title : "未命名任务";
}

static void fade_exec(void *var, int32_t v)
{
    lv_obj_set_style_opa((lv_obj_t *)var, (lv_opa_t)v, 0);
}

static void slide_exec(void *var, int32_t v)
{
    lv_obj_set_style_translate_x((lv_obj_t *)var, v, 0);
}

static void paging_done(lv_anim_t *a)
{
    lv_obj_t *card = lv_anim_get_user_data(a);
    g_overview_paging = false;
    if (card && lv_obj_is_valid(card)) {
        ui_report_focus_widget(card);
        overview_publish_main_rect(card, g_overview_radius);
    }
}

/* Recents-style summon: the focused task card starts covering the screen
 * (using the app's own preview image) and shrinks into the centre. */
static void ov_zoom_exec(void *var, int32_t v)
{
    lv_obj_set_style_transform_scale((lv_obj_t *)var, v, 0);
}

static void ov_zoom_done(lv_anim_t *a)
{
    lv_obj_t *card = lv_anim_get_user_data(a);
    if (overview_card_known(card)) ui_report_focus_widget(card);
}

/* How much the focused card must grow to cover the overview's content slot
 * (fallback when the app screenshot is unavailable). */
static int overview_zoom_start(lv_obj_t *stage, lv_obj_t *card)
{
    lv_obj_update_layout(stage);
    int cw = lv_obj_get_width(card);
    int ch = lv_obj_get_height(card);
    int sw = lv_obj_get_width(stage);
    int sh = lv_obj_get_height(stage);
    int start = 384;
    if (cw > 0 && ch > 0) {
        int sx = sw * 256 / cw;
        int sy = sh * 256 / ch;
        start = sx > sy ? sx : sy;
    }
    if (start < 563) start = 563;
    if (start > 1024) start = 1024;
    return start;
}

static void overview_zoom_anim(lv_obj_t *card, int start)
{
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, card);
    lv_anim_set_exec_cb(&a, ov_zoom_exec);
    lv_anim_set_values(&a, start, 256);
    lv_anim_set_duration(&a, theme_anim_ms(320));
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_set_user_data(&a, card);
    lv_anim_set_completed_cb(&a, ov_zoom_done);
    lv_anim_start(&a);
}

typedef struct {
    lv_obj_t *img;
    int sx, sy, sw, sh;
    int ex, ey, ew, eh;
    lv_obj_t *card;
} ZoomRect;

static void zoom_rect_exec(void *var, int32_t v)
{
    lv_obj_t *img = var;
    ZoomRect *z = lv_obj_get_user_data(img);
    if (!z) return;
    int x = z->sx + (z->ex - z->sx) * (int)v / 1000;
    int y = z->sy + (z->ey - z->sy) * (int)v / 1000;
    int w = z->sw + (z->ew - z->sw) * (int)v / 1000;
    int h = z->sh + (z->eh - z->sh) * (int)v / 1000;
    lv_obj_set_pos(img, x, y);
    lv_obj_set_size(img, w, h);
}

static void zoom_rect_done(lv_anim_t *a)
{
    ZoomRect *z = lv_anim_get_user_data(a);
    if (!z) return;
    lv_obj_t *img = z->img;
    lv_obj_t *card = z->card;
    if (g_zoom_overlay == img) g_zoom_overlay = NULL;
    if (g_zoom_curtain && lv_obj_is_valid(g_zoom_curtain)) {
        lv_obj_del(g_zoom_curtain);
    }
    g_zoom_curtain = NULL;
    if (img) lv_obj_del(img); /* delete event frees z */
    if (overview_card_known(card)) ui_report_focus_widget(card);
}

/* If the shrink animation never got a chance to run (app was still waking up
 * from a suspended external app), the full-screen screenshot stays on top of
 * the overview forever.  Drop it after a short grace period. */
void ui_overview_zoom_watchdog(void)
{
    if (g_zoom_presenter) {
        if (!g_pzoom.active) return;
        if (g_pzoom.started && lv_tick_get() - g_zoom_start_ms < 800) return;
        if (!g_pzoom.started) return;
        lv_obj_t *card = g_pzoom.card;
        App *app = g_pzoom.app;
        pzoom_abort();
        g_zoom_started = false;
        if (overview_card_known(card)) ui_report_focus_widget(card);
        if (app) app->backend.needs_present = true;
        return;
    }
    if (!g_zoom_overlay || !g_zoom_started) return;
    if (lv_tick_get() - g_zoom_start_ms < 800) return;
    lv_obj_t *img = g_zoom_overlay;
    g_zoom_overlay = NULL;
    /* The animation may still be queued; drop it before freeing its target so
     * its completion callback can never touch freed memory. */
    lv_anim_del(img, zoom_rect_exec);
    g_zoom_started = false;
    if (g_zoom_curtain && lv_obj_is_valid(g_zoom_curtain))
        lv_obj_del(g_zoom_curtain);
    g_zoom_curtain = NULL;
    if (img && lv_obj_is_valid(img)) lv_obj_del(img);
    if (overview_card_known(g_zoom_card)) ui_report_focus_widget(g_zoom_card);
}

static bool overview_card_known(lv_obj_t *card)
{
    if (!card) return false;
    for (int i = 0; i < 16; i++)
        if (g_zoom_app && g_zoom_app->ui.overview_cards[i] == card)
            return true;
    return false;
}

static void zoom_img_deleted(lv_event_t *e)
{
    free(lv_event_get_user_data(e));
}

static lv_obj_t *zoom_overlay_create(const char *thumb, int w, int h,
                                     int radius, lv_obj_t *card)
{
    lv_obj_t *box = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(box);
    lv_obj_set_pos(box, 0, 0);
    lv_obj_set_size(box, w, h);
    lv_obj_set_style_radius(box, radius, 0);
    lv_obj_set_style_clip_corner(box, true, 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(box, lv_color_hex(0x000000), 0);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *img = lv_image_create(box);
    lv_obj_remove_style_all(img);
    lv_obj_set_size(img, lv_pct(100), lv_pct(100));
    lv_obj_center(img);
    char *src = ui_img_src(thumb);
    lv_image_set_src(img, src);
    free(src);
    lv_image_set_inner_align(img, LV_IMAGE_ALIGN_COVER);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);

    ZoomRect *z = xmalloc(sizeof(*z));
    memset(z, 0, sizeof(*z));
    z->img = box;
    z->sw = w; z->sh = h;
    z->ex = 0; z->ey = 0; z->ew = w; z->eh = h;
    z->card = card;
    lv_obj_set_user_data(box, z);
    lv_obj_add_event_cb(box, zoom_img_deleted, LV_EVENT_DELETE, z);
    return box;
}

static void overview_zoom_begin(App *app)
{
    if (g_zoom_started) return;
    if (g_zoom_presenter) {
        pzoom_start_shrink(app);
        return;
    }
    if (g_zoom_overlay) {
        ZoomRect *z = lv_obj_get_user_data(g_zoom_overlay);
        lv_obj_t *card = g_zoom_card;
        if (!z || !card) return;
        if (g_last_shrink_ms && lv_tick_get() - g_last_shrink_ms < 1500) {
            g_zoom_started = true;
            g_zoom_overlay = NULL;
            if (lv_obj_is_valid((lv_obj_t *)z->img)) lv_obj_del((lv_obj_t *)z->img);
            return;
        }
        g_last_shrink_ms = lv_tick_get();
        g_zoom_started = true;
        g_zoom_start_ms = lv_tick_get();
        if (!g_zoom_curtain) {
            /* Opaque page-coloured curtain: the overview UI is not visible
             * until the screenshot has finished shrinking. */
            int sw = lv_obj_get_width(lv_screen_active());
            int sh = lv_obj_get_height(lv_screen_active());
            g_zoom_curtain = lv_obj_create(lv_screen_active());
            lv_obj_remove_style_all(g_zoom_curtain);
            lv_obj_set_pos(g_zoom_curtain, 0, 0);
            lv_obj_set_size(g_zoom_curtain, sw, sh);
            lv_obj_set_style_bg_color(g_zoom_curtain, lv_color_hex(PAL.bg), 0);
            lv_obj_set_style_bg_opa(g_zoom_curtain, LV_OPA_COVER, 0);
            lv_obj_remove_flag(g_zoom_curtain, LV_OBJ_FLAG_SCROLLABLE);
            lv_obj_remove_flag(g_zoom_curtain, LV_OBJ_FLAG_CLICKABLE);
        }
        lv_obj_update_layout(card);
        lv_area_t a;
        lv_obj_get_coords(card, &a);
        z->ex = a.x1;
        z->ey = a.y1;
        z->ew = a.x2 - a.x1 + 1;
        z->eh = a.y2 - a.y1 + 1;
        lv_obj_move_foreground(g_zoom_overlay);
        lv_anim_t an;
        lv_anim_init(&an);
        lv_anim_set_var(&an, g_zoom_overlay);
        lv_anim_set_exec_cb(&an, zoom_rect_exec);
        lv_anim_set_values(&an, 0, 1000);
        lv_anim_set_duration(&an, theme_anim_ms(320));
        lv_anim_set_path_cb(&an, lv_anim_path_ease_out);
        lv_anim_set_user_data(&an, z);
        lv_anim_set_completed_cb(&an, zoom_rect_done);
        lv_anim_start(&an);
        return;
    }
    /* No screenshot: never scale the card itself (that looked like a window
     * popping up and shrinking).  Just leave the finished overview in place. */
    g_zoom_started = true;
}

/* Selecting an app card: grow its screenshot back to full screen, commit that
 * frame, then let the app take over behind it.  This is the exact reverse of
 * the summon shrink and never shows the overview page in between. */
typedef struct {
    App *app;
    int index;
    lv_obj_t *box;
} TaskOpenZoom;

static void task_open_zoom_done(lv_anim_t *a)
{
    TaskOpenZoom *ctx = lv_anim_get_user_data(a);
    if (!ctx) return;
    App *app = ctx->app;
    lv_obj_t *box = ctx->box;
    int index = ctx->index;
    free(ctx);
    if (app && app->screen == SCREEN_OVERVIEW) {
        lv_refr_now(NULL);
        backend_present(&app->backend);
        app_overview_open_task_now(app, index);
    }
    if (box && lv_obj_is_valid(box)) lv_obj_del(box);
}

bool ui_overview_task_zoom_begin(App *app, int index)
{
    if (!app || app->screen != SCREEN_OVERVIEW) return false;
    if (app->config.reduce_motion) return false;
    if (index < 0 || index >= app->tasks.count) return false;
    TaskEntry *t = &app->tasks.items[index];
    if (!t->thumb[0] || !file_exists(t->thumb)) return false;

    lv_obj_t *card = NULL;
    for (int i = 0; i < app->ui.overview_card_count; i++) {
        lv_obj_t *c = app->ui.overview_cards[i];
        if (!c || !lv_obj_is_valid(c)) continue;
        int idx = (int)(intptr_t)lv_obj_get_user_data(c) - 1;
        if (idx == index) { card = c; break; }
    }
    if (!card) return false;
    lv_obj_update_layout(card);
    lv_area_t a;
    lv_obj_get_coords(card, &a);
    int sw = lv_obj_get_width(lv_screen_active());
    int sh = lv_obj_get_height(lv_screen_active());
    if (sw <= 0 || sh <= 0) return false;

    if (present_zoom_supported()) {
        int iw = 0, ih = 0;
        uint8_t *px = zoom_decode_png(t->thumb, &iw, &ih);
        int cx = 0, cy = 0, cw = 0, ch = 0, cr = 0;
        if (px && zoom_card_rect(card, &cx, &cy, &cw, &ch, &cr)) {
            present_zoom_set_image(px, iw, ih);
            free(px);
            lv_anim_del(&g_pzoom, pzoom_exec);
            g_zoom_presenter = true;
            g_pzoom.app = app;
            g_pzoom.card = card;
            g_pzoom.mode = 2;
            g_pzoom.index = index;
            g_pzoom.active = true;
            g_pzoom.started = true;
            g_pzoom.sx = (float)cx; g_pzoom.sy = (float)cy;
            g_pzoom.sw = (float)cw; g_pzoom.sh = (float)ch;
            g_pzoom.sr = (float)cr;
            g_pzoom.ex = 0.0f; g_pzoom.ey = 0.0f;
            g_pzoom.ew = (float)sw; g_pzoom.eh = (float)sh;
            g_pzoom.er = 0.0f;
            present_zoom_set_quad((float)cx, (float)cy, (float)cw,
                                  (float)ch, (float)cr, 1.0f, true);
            ui_focus_clear();
            lv_anim_t an;
            lv_anim_init(&an);
            lv_anim_set_var(&an, &g_pzoom);
            lv_anim_set_exec_cb(&an, pzoom_exec);
            lv_anim_set_values(&an, 0, 1000);
            lv_anim_set_duration(&an, theme_anim_ms(320));
            lv_anim_set_path_cb(&an, lv_anim_path_ease_in_out);
            lv_anim_set_user_data(&an, &g_pzoom);
            lv_anim_set_completed_cb(&an, pzoom_done);
            lv_anim_start(&an);
            g_pzoom.start_ms = lv_tick_get();
            g_zoom_start_ms = g_pzoom.start_ms;
            return true;
        }
        free(px);
    }

    /* The presenter draws the rainbow focus frame above LVGL, so it would
     * ride on top of the growing screenshot.  Drop it for the transition. */
    ui_focus_clear();

    int radius = g_zoom_radius > 0 ? g_zoom_radius : 24;
    lv_obj_t *box = lv_obj_create(lv_screen_active());
    lv_obj_remove_style_all(box);
    lv_obj_set_style_radius(box, radius, 0);
    lv_obj_set_style_clip_corner(box, true, 0);
    lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(box, lv_color_hex(0x000000), 0);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *img = lv_image_create(box);
    lv_obj_remove_style_all(img);
    lv_obj_set_size(img, lv_pct(100), lv_pct(100));
    lv_obj_center(img);
    char *src = ui_img_src(t->thumb);
    lv_image_set_src(img, src);
    free(src);
    lv_image_set_inner_align(img, LV_IMAGE_ALIGN_COVER);
    lv_obj_remove_flag(img, LV_OBJ_FLAG_CLICKABLE);

    ZoomRect *z = xmalloc(sizeof(*z));
    memset(z, 0, sizeof(*z));
    z->img = box;
    z->sx = a.x1;
    z->sy = a.y1;
    z->sw = a.x2 - a.x1 + 1;
    z->sh = a.y2 - a.y1 + 1;
    z->ex = 0;
    z->ey = 0;
    z->ew = sw;
    z->eh = sh;
    lv_obj_set_user_data(box, z);
    lv_obj_add_event_cb(box, zoom_img_deleted, LV_EVENT_DELETE, z);

    lv_obj_set_pos(box, z->sx, z->sy);
    lv_obj_set_size(box, z->sw, z->sh);
    lv_obj_move_foreground(box);

    TaskOpenZoom *ctx = xmalloc(sizeof(*ctx));
    ctx->app = app;
    ctx->index = index;
    ctx->box = box;
    lv_anim_t an;
    lv_anim_init(&an);
    lv_anim_set_var(&an, box);
    lv_anim_set_exec_cb(&an, zoom_rect_exec);
    lv_anim_set_values(&an, 0, 1000);
    lv_anim_set_duration(&an, theme_anim_ms(320));
    lv_anim_set_path_cb(&an, lv_anim_path_ease_in_out);
    lv_anim_set_user_data(&an, ctx);
    lv_anim_set_completed_cb(&an, task_open_zoom_done);
    lv_anim_start(&an);
    return true;
}

/* Called by the hotkey helper after it actually switches the compositor to
 * Taiji's workspace, so the shrink animation is visible to the user. */
void ui_overview_play_zoom(App *app)
{
    if (!app || app->screen != SCREEN_OVERVIEW) return;
    app->overview_zoom_pending = false;
    if (app->config.reduce_motion) {
        g_zoom_started = true;
        return;
    }
    /* play the shrink exactly once: ignore a late helper overview_play that
     * races the in-app long-press trigger */
    if (g_zoom_started) return;
    if (g_last_shrink_ms && lv_tick_get() - g_last_shrink_ms < 1500) {
        g_zoom_started = true;
        return;
    }
    if (g_zoom_presenter && g_pzoom.active && g_pzoom.mode == 1) {
        pzoom_start_shrink(app);
        return;
    }
    int sw = lv_obj_get_width(lv_screen_active());
    int sh = lv_obj_get_height(lv_screen_active());
    /* The overview may have been built while Taiji was still at the app's
     * output scale; the scale restore then resizes the window and rebuilds
     * the page, dropping the transition overlay.  Recreate/raise it BEFORE
     * the first present so the user never sees the card first and the shrink
     * starts from a real full-screen frame. */
    if (!g_zoom_started && g_zoom_overlay && sw > 0 && sh > 0 &&
        (lv_obj_get_width(g_zoom_overlay) != sw ||
         lv_obj_get_height(g_zoom_overlay) != sh)) {
        lv_obj_del(g_zoom_overlay);
        g_zoom_overlay = NULL;
        g_zoom_started = false;
    }
    if (!g_zoom_started && !g_zoom_overlay && g_zoom_card &&
        g_zoom_thumb[0] && file_exists(g_zoom_thumb) && sw > 0 && sh > 0) {
        g_zoom_overlay = zoom_overlay_create(g_zoom_thumb, sw, sh,
                                             g_zoom_radius, g_zoom_card);
    }
    if (g_zoom_overlay) lv_obj_move_foreground(g_zoom_overlay);
    /* Commit the fullscreen screenshot frame first, then animate it down. */
    lv_refr_now(NULL);
    backend_present(&app->backend);
    overview_zoom_begin(app);
}

/* Keep the transition overlay above the shell bar while it shrinks. */
void ui_overview_raise_zoom(void)
{
    if (g_zoom_overlay) lv_obj_move_foreground(g_zoom_overlay);
}

typedef struct { App *app; int index; } OvCloseCtx;
static void ov_close_cb(lv_event_t *e)
{
    /* Do not let the close tap also reach the card's activate handler. */
    lv_event_stop_bubbling(e);
    OvCloseCtx *c = lv_event_get_user_data(e);
    if (!c || !c->app) return;
    /* Only the centre card has a cached animation target.  Closing a side card
     * used to slide the centre card away while removing the side task; queue
     * those closes directly instead. */
    if (c->index == c->app->overview_focus)
        overview_close_animate(c->app, c->index);
    else
        c->app->overview_close_pending = c->index;
}
static void ov_close_free(lv_event_t *e) { free(lv_event_get_user_data(e)); }

static lv_obj_t *overview_card(App *app, lv_obj_t *parent, TaskEntry *t,
                               int index, int x, int y, int w, int h,
                               int radius, bool selected, int dim)
{
    lv_obj_t *card = ui_comp_card(parent, x, y, w, h, radius);
    /* Used by the page slide to stagger the cards by distance from focus. */
    lv_obj_set_user_data(card, (void *)(intptr_t)(index + 1));
    lv_obj_set_style_clip_corner(card, true, 0);
    lv_obj_set_style_shadow_width(card, 18, 0);
    lv_obj_set_style_shadow_color(card, lv_color_hex(PAL.is_light ? 0x406080 : 0x000000), 0);
    lv_obj_set_style_shadow_opa(card, 45, 0);
    lv_obj_set_style_shadow_offset_y(card, 5, 0);
    lv_obj_add_flag(card, LV_OBJ_FLAG_CLICKABLE);

    if (t->thumb[0]) {
        lv_obj_t *img = ui_image(card, t->thumb, 8, 8, w - 16, h - 16, ui_clamp(radius - 4, 6, 30), true);
        lv_obj_set_style_bg_opa(img, LV_OPA_TRANSP, 0);
        /* Match the summon shrink exactly: the OSD stretches the captured
         * frame into this rect, so the card must do the same (COVER crops a
         * few pixels and would visibly shift the content at the handoff). */
        lv_obj_t *inner = lv_obj_get_child(img, 0);
        if (inner) lv_image_set_inner_align(inner, LV_IMAGE_ALIGN_STRETCH);
    } else {
        ui_gradient(card, 0, 0, w, h, radius, PAL.elevated, PAL.card_soft);
        int glyph_h = h * 46 / 100;
        ui_label_center(card, task_glyph(t), w > 240 ? FONT_HERO : FONT_XXL,
                        PAL.text3, 0, h * 8 / 100, w, glyph_h);
    }

    if (dim > 0) {
        lv_obj_t *shade = ui_rect(card, 0, 0, w, h, radius, 0x05070C);
        lv_obj_set_style_bg_opa(shade, dim, 0);
    }

    /* Name + state sit in a compact bar above the preview. */
    int top_h = ui_clamp(h * 20 / 100, 26, 74);
    lv_obj_t *top = ui_rect(card, 0, 0, w, top_h, 0, PAL.surface);
    lv_obj_set_style_bg_opa(top, PAL.is_light ? 210 : 150, 0);

    char label[420];
    const char *friendly = task_title(app, t);
    if ((t->kind == TASK_KIND_APP || t->kind == TASK_KIND_MUSIC) &&
        t->subtitle[0]) {
        snprintf(label, sizeof(label), "%s (%s)", friendly, t->subtitle);
    } else {
        snprintf(label, sizeof(label), "%s", friendly);
    }
    int pad_x = ui_clamp(w * 4 / 100, 8, 22);
    lv_font_t *title_font = h > 200 ? FONT_MD : FONT_SM;
    /* Keep the title clear of the close button on cards wide enough to have
     * one; the two used to overlap and the title's last glyph was hidden. */
    int title_w = w - pad_x * 2;
    if (w > 180) title_w -= 34;
    if (title_w < 40) title_w = 40;
    lv_obj_t *name = ui_label(card, label, title_font, PAL.text, pad_x,
                              (top_h - 22) / 2, title_w, 24);
    lv_label_set_long_mode(name, LV_LABEL_LONG_DOT);

    if (selected) {
        /* Focus is the presenter rainbow frame, not an accent border. */
        lv_obj_set_style_shadow_width(card, app->config.low_power ? 0 : 24, 0);
        lv_obj_set_style_shadow_opa(card, 60, 0);
        /* While the summon zoom or a page slide plays the presenter ring would
         * sit at the final rect instead of following the cards; report it when
         * the animation completes. */
        if (!app->overview_animate && !g_overview_paging)
            ui_report_focus_widget(card);
    }

    OvCloseCtx *cc = xmalloc(sizeof(*cc)); cc->app = app; cc->index = index;
    lv_obj_t *xbtn = ui_comp_icon_button(card, w - 34, 6, 26,
                                         LV_SYMBOL_CLOSE, ov_close_cb, cc);
    if (xbtn) lv_obj_add_event_cb(xbtn, ov_close_free, LV_EVENT_DELETE, cc);
    else free(cc);
    OverviewCtx *ctx = xmalloc(sizeof(*ctx));
    ctx->app = app;
    ctx->index = index;
    lv_obj_add_event_cb(card, overview_clicked, LV_EVENT_CLICKED, ctx);
    lv_obj_add_event_cb(card, overview_ctx_free, LV_EVENT_DELETE, ctx);
    return card;
}

/* Transition overlays live on the screen (not on the page root), so a page
 * clean can orphan them.  An orphaned hold curtain is an opaque PAL.bg sheet
 * that sits under the next page and hides the wallpaper and every presenter
 * glass quad, leaving a flat black desktop after repeated multitask trips. */
static void overview_drop_transients(void)
{
    pslide_abort();
    pzoom_abort();
    if (g_hold_curtain && lv_obj_is_valid(g_hold_curtain)) {
        lv_anim_del(g_hold_curtain, NULL);
        lv_obj_del(g_hold_curtain);
    }
    g_hold_curtain = NULL;
    if (g_zoom_curtain && lv_obj_is_valid(g_zoom_curtain)) {
        lv_anim_del(g_zoom_curtain, NULL);
        lv_obj_del(g_zoom_curtain);
    }
    g_zoom_curtain = NULL;
    if (g_zoom_overlay && lv_obj_is_valid(g_zoom_overlay)) {
        lv_anim_del(g_zoom_overlay, NULL);
        lv_obj_del(g_zoom_overlay);
    }
    g_zoom_overlay = NULL;
}

static bool overview_switch_flat(void)
{
    const ThemeStyle *ts = theme_style();
    return ts && (ts->layout_ui.page_flat || ts->layout_ui.flat_ui) &&
           strcmp(ts->layout_ui.home_engine, "switch") == 0;
}

void ui_build_overview(App *app)
{
    /* The screen clean in ui_build() removed any previous overlay. */
    overview_drop_transients();
    g_zoom_card = NULL;
    g_zoom_started = false;
    g_zoom_thumb[0] = '\0';
    g_zoom_app = app;
    UiLayout *L = &app->layout;
    bool switch_flat = overview_switch_flat();
    lv_obj_t *reused_stage = NULL;
    if (g_focus_only) {
        /* A page change only rebuilds the cards inside the existing stage:
         * keep the wallpaper scrim/background object alive so it never gets
         * recreated or dragged along with the slide, and only redraw the
         * card rectangles. */
        ui_focus_clear();
        if (app->ui.overview_stage && lv_obj_is_valid(app->ui.overview_stage)) {
            reused_stage = app->ui.overview_stage;
            lv_obj_clean(reused_stage);
        } else if (app->ui.overview_stage &&
                   lv_obj_is_valid(app->ui.overview_stage)) {
            lv_obj_del(app->ui.overview_stage);
        }
        if (g_overview_counter && lv_obj_is_valid(g_overview_counter))
            lv_obj_del(g_overview_counter);
        g_overview_counter = NULL;
    } else if (!switch_flat) {
        ui_screen_background(app, NULL, PAL.accent);
    }
    g_overview_stage = NULL;
    app->ui.overview_stage = NULL;
    app->ui.overview_main_card = NULL;
    app->ui.overview_card_count = 0;
    for (int i = 0; i < 16; i++) app->ui.overview_cards[i] = NULL;
    /* A rebuild cancels any in-flight close animation; never leave the flag
     * latched, or every later swipe would be ignored. */
    g_overview_closing = false;
    g_overview_paging = false;

    int total = app->tasks.count;
    if (total <= 0) {
        int pw = ui_min(L->w - L->pad * 2, 520);
        int ph = ui_min(L->content_h, 200);
        int px = (L->w - pw) / 2;
        int py = L->content_y + (L->content_h - ph) / 2;
        lv_obj_t *panel = ui_comp_card(app->ui.root, px, py, pw, ph, 20);
        /* "没有可切换的任务" was not true: the task list always contains the
         * desktop itself, so an empty list means collection failed. */
        ui_label_center(panel, "暂时无法获取任务列表", FONT_LG, PAL.text, 20, 30, pw - 40, 36);
        char back_hint[64];
        ui_button_hint(app, back_hint, sizeof(back_hint), "按 {B} 返回主界面");
        ui_label_center(panel, back_hint, FONT_SM, PAL.text2, 20, 74, pw - 40, 28);
        ui_footer_pill(app, "多任务", -1, "B 返回", "", "", "");
        return;
    }
    if (app->overview_focus < 0) app->overview_focus = 0;
    if (app->overview_focus >= total) app->overview_focus = total - 1;
    int focus = app->overview_focus;
    int slide = app->overview_slide_dir;
    g_overview_paging = false;

    /* The helper refreshes the focused app's thumbnail right before the
     * summon (and may replace the small launch capture with the full-size
     * frame).  LVGL caches decoded file images by path, so drop the old entry
     * or a repeated summon would draw stale/corrupt pixels. */
    if (!g_focus_only) {
        const char *th = app->tasks.items[focus].thumb;
        if (th && th[0]) {
            char *src = ui_img_src(th);
            if (src) {
                lv_image_cache_drop(src);
                free(src);
            }
        }
    }

    /* The theme wallpaper is already painted behind the transparent Taiji
     * window by the compositor (or baked by the page frame on non-compositor
     * backends).  Do not stamp a second full-screen wallpaper image into the
     * LVGL overlay: the opaque copy covered the presenter glass and forced a
     * full-screen software redraw on every animation frame. */
    lv_obj_t *stage = reused_stage;
    if (!stage) {
        stage = lv_obj_create(app->ui.root);
        lv_obj_remove_style_all(stage);
        lv_obj_set_pos(stage, 0, 0);
        lv_obj_set_size(stage, ui_scale_x(L->w), ui_scale_y(L->h));
        lv_obj_remove_flag(stage, LV_OBJ_FLAG_SCROLLABLE);
        /* Dim the desktop behind the task cards but keep the wallpaper and the
         * top/bottom bars readable; a fully opaque stage turned the overview
         * into a black screen and hid the desktop identity. */
        lv_obj_set_style_bg_color(stage, lv_color_hex(PAL.bg), 0);
        /* Switch overview uses the flat solid home background directly. */
        lv_obj_set_style_bg_opa(stage, switch_flat ? 0
                               : (PAL.is_light ? 72 : 84), 0);
        /* Tapping empty space acts like Android's back gesture. */
        lv_obj_add_flag(stage, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(stage, overview_background_clicked, LV_EVENT_CLICKED, app);
        /* Stop the default gesture bubbling at the stage, otherwise LVGL
         * forwards the gesture to the screen and this handler never runs. */
        lv_obj_remove_flag(stage, LV_OBJ_FLAG_GESTURE_BUBBLE);
        lv_obj_add_event_cb(stage, overview_gesture, LV_EVENT_GESTURE, app);
    }
    g_overview_stage = stage;
    app->ui.overview_stage = stage;
    /* Flat layouts draw their page title/hints on the root before the stage;
     * keep the dim scrim + cards behind that header chrome. */
    {
        const LayoutUiStyle *lui = &theme_style()->layout_ui;
        if (lui->page_flat || lui->flat_ui)
            lv_obj_move_to_index(stage, 0);
    }

    int content_w = L->w - L->pad * 2;
    int area_top = L->content_y;
    int area_bottom = L->content_y + L->content_h;
    int sw_dock_h = 0;
    if (switch_flat) {
        /* Cards sit in the middle of the screen where the home cover row
         * lives, between the top hints bar and the bottom category dock. */
        float u = (float)L->h / 1080.0f;
        int top_h = (int)lroundf((float)(theme_style()->layout_ui.page_top_h > 0
                                             ? theme_style()->layout_ui.page_top_h
                                             : 112) * u);
        int circle = theme_style()->layout_ui.home_dock_circle > 60
                         ? theme_style()->layout_ui.home_dock_circle : 126;
        sw_dock_h = (int)lroundf((float)(circle + 28) * u);
        area_top = top_h + (int)lroundf(12.0f * u);
        area_bottom = L->h - sw_dock_h - (int)lroundf(12.0f * u);
        if (area_bottom < area_top + 120) area_bottom = area_top + 120;
    }
    int area_h = area_bottom - area_top;
    /* Fixed task-card size, independent of how many tasks exist.  Use the
     * same geometry as the old enlarged (focused) card so adding or removing
     * a task never makes the cards shrink or grow. */
    int card_h = area_h * (switch_flat ? 70 : 72) / 100;
    int card_w = card_h * 16 / 9;
    int max_w = content_w * 58 / 100;
    if (card_w > max_w) {
        card_w = max_w;
        card_h = card_w * 9 / 16;
    }
    if (card_w < 120) {
        card_w = 120;
        card_h = 68;
    }
    int gap = ui_clamp(card_w * 8 / 100, 8, 26);
    int center_y = switch_flat
                       ? area_top + (area_h - card_h) / 2
                       : L->content_y + (L->content_h - card_h) / 2;
    int radius = ui_clamp(ui_min(card_w, card_h) * 6 / 100, 10, 22);
    g_overview_radius = radius;
    int row_w = total * card_w + (total - 1) * gap;
    bool scroll_row = total > 1 && row_w > L->w;
    g_overview_paging = slide != 0 && !app->config.reduce_motion && scroll_row;
    int start_x = (L->w - row_w) / 2;
    int center_x = L->w / 2 - card_w / 2;
    int build_count = total < 16 ? total : 16;

    /* All tasks share one fixed size.  A single task is centred; when the
     * fixed-size row is wider than the screen it scrolls around the focused
     * card with neighbours peeking in from both sides. */
    lv_obj_t *main_card = NULL;
    for (int pass = 0; pass < 2; pass++) {
        for (int idx = 0; idx < build_count; idx++) {
            bool is_focus = idx == focus;
            if ((pass == 1) != is_focus) continue;
            int x = scroll_row
                        ? center_x + (idx - focus) * (card_w + gap)
                        : start_x + idx * (card_w + gap);
            if (x + card_w < 0 || x > L->w) continue;
            lv_obj_t *c = overview_card(app, stage, &app->tasks.items[idx], idx,
                                        x, center_y, card_w, card_h,
                                        radius, is_focus, is_focus ? 0 : 60);
            if (is_focus) main_card = c;
            if (app->ui.overview_card_count < 16)
                app->ui.overview_cards[app->ui.overview_card_count++] = c;
        }
    }
    if (!main_card) {
        main_card = overview_card(app, stage, &app->tasks.items[focus], focus,
                                  center_x, center_y, card_w, card_h,
                                  radius, true, 0);
        if (app->ui.overview_card_count < 16)
            app->ui.overview_cards[app->ui.overview_card_count++] = main_card;
    }
    app->ui.overview_main_card = main_card;
    g_zoom_card = main_card;

    char count_buf[32];
    snprintf(count_buf, sizeof(count_buf), "%d / %d", focus + 1, total);
    int indicator_y = switch_flat ? (L->h - sw_dock_h - 32) : (L->footer_y - 24);
    lv_obj_t *indicator = ui_label(app->ui.root, count_buf, FONT_XS, PAL.text2,
                                   L->w - L->pad - 80, indicator_y, 80, 20);
    lv_obj_set_style_text_align(indicator, LV_TEXT_ALIGN_RIGHT, 0);
    g_overview_counter = indicator;

    if (!g_focus_only)
        ui_footer_pill(app, "多任务", total, "A 切换", "B 返回", "X 关闭", "");
    if (!g_focus_only && L->w < 500) {
        char close_hint[40];
        snprintf(close_hint, sizeof(close_hint), "%s 关闭任务",
                 backend_button_west_label(&app->backend));
        ui_label(app->ui.root, close_hint, FONT_XS, PAL.text2,
                 L->pad, L->footer_y - 24, 140, 20);
    }

    {
        const char *t = app->tasks.items[focus].thumb;
        if (t && t[0]) snprintf(g_zoom_thumb, sizeof(g_zoom_thumb), "%s", t);
        g_zoom_radius = ui_clamp(radius, 8, 30);
    }
    app->overview_slide_dir = 0;
    bool animate = app->overview_animate;
    app->overview_animate = false;
    if (app->overview_transition) {
        /* Summon from a running app: the helper's OSD layer (above every
         * window) shrinks the real screenshot into this card.  Keep the page
         * content behind an opaque backdrop until the helper confirms the
         * shrink is done, so no overview UI is visible during the animation. */
        lv_obj_t *curtain = lv_obj_create(lv_screen_active());
        lv_obj_remove_style_all(curtain);
        lv_obj_set_pos(curtain, 0, 0);
        lv_obj_set_size(curtain, lv_obj_get_width(lv_screen_active()),
                        lv_obj_get_height(lv_screen_active()));
        lv_obj_set_style_bg_color(curtain, lv_color_hex(PAL.bg), 0);
        lv_obj_set_style_bg_opa(curtain, LV_OPA_COVER, 0);
        lv_obj_remove_flag(curtain, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(curtain, LV_OBJ_FLAG_CLICKABLE);
        g_hold_curtain = curtain;

        /* The card rect is published after the page is built. */
    } else if (g_overview_paging) {
        /* The row is wider than the screen: slide it by one slot over the fixed
         * wallpaper.  The GPU presenter copies the previous frame once and
         * shifts the card band in its shader, avoiding a per-frame redraw of
         * the huge LVGL image widgets. */
        lv_obj_set_style_translate_x(stage, 0, 0);
        lv_obj_set_style_opa(stage, 255, 0);
        int off = ui_scale_x(card_w + gap) * slide;
        bool presenter_slide = false;
        if (present_slide_supported() && main_card) {
            int screen_h = ui_scale_y(L->h);
            int top_px = ui_scale_y(center_y) - 32;
            int bottom_px = ui_scale_y(center_y + card_h) + 32;
            if (top_px < 0) top_px = 0;
            if (bottom_px > screen_h) bottom_px = screen_h;
            if (present_slide_prepare(off, top_px, bottom_px)) {
                lv_anim_del(&g_slide, pslide_exec);
                g_slide.app = app;
                g_slide.card = main_card;
                g_slide.active = true;
                g_slide.t = 0.0f;
                g_slide.slide_px = off;
                g_slide.top = top_px;
                g_slide.bottom = bottom_px;
                present_slide_set_progress(0.0f);
                lv_anim_t an;
                lv_anim_init(&an);
                lv_anim_set_var(&an, &g_slide);
                lv_anim_set_exec_cb(&an, pslide_exec);
                lv_anim_set_values(&an, 0, 1000);
                lv_anim_set_duration(&an, theme_anim_ms(320));
                lv_anim_set_path_cb(&an, lv_anim_path_ease_out);
                lv_anim_set_user_data(&an, &g_slide);
                lv_anim_set_completed_cb(&an, pslide_done);
                lv_anim_start(&an);
                g_slide.start_ms = lv_tick_get();
                presenter_slide = true;
            }
        }
        if (!presenter_slide) {
            for (int i = 0; i < app->ui.overview_card_count; i++) {
                lv_obj_t *c = app->ui.overview_cards[i];
                if (!c || !lv_obj_is_valid(c)) continue;
                int idx = (int)(intptr_t)lv_obj_get_user_data(c) - 1;
                bool is_main = idx == focus;
                lv_obj_set_style_translate_x(c, off, 0);
                lv_anim_t ca;
                lv_anim_init(&ca);
                lv_anim_set_var(&ca, c);
                lv_anim_set_exec_cb(&ca, slide_exec);
                lv_anim_set_values(&ca, off, 0);
                lv_anim_set_duration(&ca, theme_anim_ms(320));
                lv_anim_set_path_cb(&ca, lv_anim_path_ease_out);
                if (is_main) {
                    lv_anim_set_user_data(&ca, main_card);
                    lv_anim_set_completed_cb(&ca, paging_done);
                }
                lv_anim_start(&ca);
            }
        }
    } else if (animate && !app->config.reduce_motion) {
        const char *thumb = app->tasks.items[focus].thumb;
        const char *zpath = zoom_image_path(app, focus);
        lv_obj_set_style_opa(stage, 255, 0);
        bool started_presenter = false;
        if (present_zoom_supported() && !app->overview_zoom_pending && main_card) {
            int sw = lv_obj_get_width(lv_screen_active());
            int sh = lv_obj_get_height(lv_screen_active());
            if (sw > 0 && sh > 0 && present_zoom_capture_overlay()) {
                g_zoom_presenter = true;
                g_pzoom.app = app;
                g_pzoom.card = main_card;
                g_pzoom.mode = 1;
                g_pzoom.index = focus;
                g_pzoom.active = true;
                g_pzoom.started = false;
                present_zoom_set_quad(0, 0, (float)sw, (float)sh,
                                      0.0f, 1.0f, true);
                started_presenter = true;
            }
        }
        if (!started_presenter && present_zoom_supported() && zpath && file_exists(zpath)) {
            int iw = 0, ih = 0;
            uint8_t *px = zoom_decode_png(zpath, &iw, &ih);
            int sw = lv_obj_get_width(lv_screen_active());
            int sh = lv_obj_get_height(lv_screen_active());
            if (px && sw > 0 && sh > 0 && main_card) {
                present_zoom_set_image(px, iw, ih);
                free(px);
                g_zoom_presenter = true;
                g_pzoom.app = app;
                g_pzoom.card = main_card;
                g_pzoom.mode = 1;
                g_pzoom.index = focus;
                g_pzoom.active = true;
                g_pzoom.started = false;
                present_zoom_set_quad(0, 0, (float)sw, (float)sh,
                                      0.0f, 1.0f, true);
                started_presenter = true;
            } else {
                free(px);
            }
        }
        if (!started_presenter) {
            if (thumb && thumb[0] && file_exists(thumb)) {
                int sw = lv_obj_get_width(lv_screen_active());
                int sh = lv_obj_get_height(lv_screen_active());
                if (sw > 0 && sh > 0)
                    g_zoom_overlay = zoom_overlay_create(thumb, sw, sh, radius, main_card);
            } else {
                lv_obj_set_style_opa(stage, 0, 0);
                lv_anim_t fa;
                lv_anim_init(&fa);
                lv_anim_set_var(&fa, stage);
                lv_anim_set_exec_cb(&fa, fade_exec);
                lv_anim_set_values(&fa, 0, 255);
                lv_anim_set_duration(&fa, theme_anim_ms(180));
                lv_anim_set_path_cb(&fa, lv_anim_path_ease_out);
                lv_anim_start(&fa);
                if (main_card) ui_report_focus_widget(main_card);
            }
        }
        if (!app->overview_zoom_pending)
            overview_zoom_begin(app);
    }
    /* Every focus/page rebuild updates the card rect used by the task-open
     * zoom (and by the summon shrink).  During a page slide the published
     * rect is delayed until the animation settles (paging_done). */
    if (!g_overview_paging)
        overview_publish_main_rect(main_card, radius);
}

bool ui_overview_paging_active(void)
{
    return g_overview_paging;
}

bool ui_overview_transition_active(void)
{
    return g_pzoom.active || g_slide.active || g_zoom_overlay != NULL ||
           g_overview_paging || g_overview_closing || g_hold_curtain != NULL;
}

void ui_overview_report_focus(App *app)
{
    if (!app || app->screen != SCREEN_OVERVIEW ||
        ui_overview_transition_active())
        return;
    lv_obj_t *card = app->ui.overview_main_card;
    if (card && lv_obj_is_valid(card))
        ui_report_focus_widget(card);
}

/* Explicitly tear the overview widgets down before returning to a page; the
 * transparent screen can otherwise leave the card/footer as ghost widgets. */
void ui_overview_forget_widgets(void)
{
    overview_drop_transients();
    g_overview_counter = NULL;
    g_overview_stage = NULL;
    if (g_zoom_app) {
        memset(g_zoom_app->ui.overview_cards, 0,
               sizeof(g_zoom_app->ui.overview_cards));
        g_zoom_app->ui.overview_card_count = 0;
        g_zoom_app->ui.overview_main_card = NULL;
    }
}

void ui_overview_cleanup(void)
{
    pzoom_abort();
    ui_focus_forget_all();
    /* Cancel every overview animation before the widgets die: their completed
     * callbacks still reference the card objects. */
    if (g_overview_stage && lv_obj_is_valid(g_overview_stage))
        lv_anim_del(g_overview_stage, NULL);
    overview_drop_transients();
    /* Drop focus/footer pointers before anything is deleted so no late update
     * can touch freed objects. */
    if (g_zoom_app) {
        g_zoom_app->ui.footer = NULL;
        g_zoom_app->ui.footer_title_label = NULL;
        g_zoom_app->ui.footer_count_label = NULL;
        memset(g_zoom_app->ui.overview_cards, 0,
               sizeof(g_zoom_app->ui.overview_cards));
        g_zoom_app->ui.overview_card_count = 0;
        g_zoom_app->ui.overview_main_card = NULL;
    }
    if (g_overview_counter && lv_obj_is_valid(g_overview_counter))
        lv_obj_del(g_overview_counter);
    g_overview_counter = NULL;
    if (g_overview_stage && lv_obj_is_valid(g_overview_stage))
        lv_obj_del(g_overview_stage);
    g_overview_stage = NULL;
    g_zoom_card = NULL;
    g_zoom_started = false;
    g_last_shrink_ms = 0;
}

void ui_build_overview_focus(struct App *app)
{
    g_focus_only = true;
    ui_build_overview(app);
    g_focus_only = false;
}

/* The summon shrink finished above us: drop the opaque backdrop and show the
 * fully built overview page.  Called from the app loop, never from an event. */
void ui_overview_reveal(void)
{
    if (g_hold_curtain && lv_obj_is_valid(g_hold_curtain))
        lv_obj_del(g_hold_curtain);
    g_hold_curtain = NULL;
    if (g_zoom_app) g_zoom_app->overview_transition = false;
}

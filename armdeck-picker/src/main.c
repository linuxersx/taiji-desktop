// SPDX-License-Identifier: GPL-3.0-or-later
/* ArmDeck pre-SDDM session picker.
 *
 * Standalone fullscreen picker. It renders a small LVGL UI through a custom
 * SDL2 backend, discovers installed Wayland/X11 sessions, writes the SDDM
 * autologin drop-in for the selected session and exits. It never execs SDDM:
 * the systemd unit is ordered before sddm.service and releases the display by
 * exiting.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <setjmp.h>
#include <signal.h>
#include <spawn.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <png.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <SDL.h>
#include <lvgl.h>
#include <lvgl/font/lv_tiny_ttf.h>

#include "sessions.h"

/* ── Taiji "Deep Space" palette ───────────────────────────────────────────── */
#define COL_BG          0x0A0C12
#define COL_SURFACE     0x12151F
#define COL_CARD        0x1A1E2A
#define COL_ELEVATED    0x232838
#define COL_TEXT        0xE6EDF5
#define COL_TEXT2       0x9AA6B8
#define COL_TEXT3       0x64748B
#define COL_ACCENT      0x4D8BFF
#define COL_ACCENT2     0x00E5FF
#define COL_WARNING     0xFFB84C
#define COL_DANGER      0xFF6B6B
#define COL_BORDER      0x2A3042
#define COL_BORDER_FOCUS 0x6EA2FF

#ifndef TAIJI_PICKER_BUILD_FONT
#define TAIJI_PICKER_BUILD_FONT ""
#endif

#define ERROR_AUTO_EXIT_MS 12000
#define NAV_REPEAT_MS 110
#define PAD_AXIS 16000

typedef struct {
    lv_obj_t *row;
    lv_obj_t *name;
    lv_obj_t *comment;
    lv_obj_t *badge;
} RowWidgets;

static void row_clicked_cb(lv_event_t *e);

static SDL_Window *g_win;
static SDL_Renderer *g_ren;
static SDL_Texture *g_tex;
static int g_phys_w, g_phys_h;     /* real framebuffer/window size */
static int g_w, g_h;               /* logical LVGL/UI size after rotation */
static int g_rotation;             /* 0/90/180/270 degrees */
static int g_exit_code;
static bool g_running = true;
static bool g_windowed;
static volatile sig_atomic_t g_signal_received;

static lv_display_t *g_disp;
static uint32_t *g_draw_buf;       /* logical LVGL frame */
static uint32_t *g_phys_buf;       /* rotated frame sent to the display */
static bool g_ui_built;
static char *g_shot_path;
static bool g_shot_saved;
static bool g_present_dirty;
static bool g_phys_ready;
static bool g_present_test;
static unsigned long g_present_frames;
static bool g_render_error_logged;
static int g_ui_percent = 100;
static float g_ui_scale = 1.0f;
static uint32_t g_last_scroll_ms;
static int g_pointer_start_x, g_pointer_start_y;
static bool g_pointer_dragged;
static lv_indev_t *g_pointer;
static lv_point_t g_pointer_pos;
static bool g_pointer_pressed;   /* physical button/touch state */
static bool g_pointer_latched;   /* guarantee one PRESSED read per press */
static bool g_pointer_valid;

static lv_font_t *FONT_XS, *FONT_SM, *FONT_MD, *FONT_LG, *FONT_XL, *FONT_XXL, *FONT_HERO;
static void *g_font_data;
static size_t g_font_size;

static SessionList g_sessions;
static RowWidgets *g_rows;
static char *g_user;
static char *g_saved_default;

/* Gamepad repeat/latch state. */
static Uint32 g_last_nav_ms;

/* Startup input guard: controllers and keyboards can emit stale events while
 * the KMSDRM mode is being set up. Ignore everything for this long. */
static Uint32 g_input_enable_at;
static bool g_startup_input_logged;
static int g_startup_ignored_count;

static void log_startup_ignored(const char *what)
{
    if (g_startup_ignored_count++ >= 16) return;
    fprintf(stderr, "[armdeck-picker] startup guard: ignored %s\n", what);
    g_startup_input_logged = true;
}

/* ── logging / helpers ────────────────────────────────────────────────────── */
static uint32_t sdl_ticks(void)
{
    return SDL_GetTicks();
}

static void on_signal(int sig)
{
    g_signal_received = sig;
    g_running = false;
    g_exit_code = 3;
}

static bool input_ready(void)
{
    return (Sint32)(SDL_GetTicks() - g_input_enable_at) >= 0;
}

static unsigned input_guard_ms(void)
{
    const char *env = getenv("TAIJI_PICKER_INPUT_GUARD_MS");
    if (env && *env) {
        int value = atoi(env);
        if (value >= 0 && value <= 10000) return (unsigned)value;
    }
    return 400;
}

static char *read_whole_file(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long len = ftell(f);
    if (len <= 0 || len > (32L * 1024L * 1024L)) {
        fclose(f);
        return NULL;
    }
    rewind(f);
    char *data = malloc((size_t)len);
    if (!data) {
        fclose(f);
        return NULL;
    }
    size_t got = fread(data, 1, (size_t)len, f);
    fclose(f);
    if (got != (size_t)len) {
        free(data);
        return NULL;
    }
    if (out_len) *out_len = got;
    return data;
}

static lv_font_t *montserrat_for_px(int px)
{
    if (px <= 12) return (lv_font_t *)&lv_font_montserrat_12;
    if (px <= 14) return (lv_font_t *)&lv_font_montserrat_14;
    if (px <= 16) return (lv_font_t *)&lv_font_montserrat_16;
    if (px <= 20) return (lv_font_t *)&lv_font_montserrat_20;
    if (px <= 24) return (lv_font_t *)&lv_font_montserrat_24;
    if (px <= 28) return (lv_font_t *)&lv_font_montserrat_28;
    if (px <= 32) return (lv_font_t *)&lv_font_montserrat_32;
    if (px <= 40) return (lv_font_t *)&lv_font_montserrat_40;
    return (lv_font_t *)&lv_font_montserrat_48;
}

static lv_font_t *make_font(int px)
{
    if (px < 9) px = 9;
    if (px > 240) px = 240;
    if (!g_font_data) return montserrat_for_px(px);
    lv_font_t *f = lv_tiny_ttf_create_data_ex(g_font_data, g_font_size, px,
                                              LV_FONT_KERNING_NONE, 1024);
    if (!f) return montserrat_for_px(px);
    f->fallback = montserrat_for_px(px);
    return f;
}

static bool font_extension_ok(const char *name)
{
    size_t n = strlen(name);
    return (n > 4 && strcasecmp(name + n - 4, ".ttf") == 0) ||
           (n > 4 && strcasecmp(name + n - 4, ".otf") == 0) ||
           (n > 4 && strcasecmp(name + n - 4, ".ttc") == 0);
}

static int font_name_score(const char *name)
{
    if (!font_extension_ok(name)) return -1;
    int score = 0;
    if (strstr(name, "NotoSansCJK")) score += 100;
    if (strstr(name, "NotoSansSC") || strstr(name, "NotoSansTC")) score += 90;
    if (strcasestr(name, "cjk")) score += 40;
    if (strstr(name, "Regular")) score += 25;
    if (strstr(name, "Medium")) score += 10;
    size_t n = strlen(name);
    if (strcasecmp(name + n - 4, ".ttc") == 0) score += 5;
    else if (strcasecmp(name + n - 4, ".otf") == 0) score += 3;
    else score += 1;
    return score;
}

/* Recursively find the best CJK-looking font below the usual font roots.
 * Keeps the highest score; bounded depth avoids symlink loops. */
static void scan_font_dir(const char *dir, int depth, char *best,
                          size_t best_size, int *best_score)
{
    if (depth > 6) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *entry;
    while ((entry = readdir(d))) {
        if (entry->d_name[0] == '.') continue;
        char path[PATH_MAX];
        int n = snprintf(path, sizeof(path), "%s/%s", dir, entry->d_name);
        if (n < 0 || (size_t)n >= sizeof(path)) continue;

        struct stat st;
        if (stat(path, &st) != 0) continue;
        if (S_ISDIR(st.st_mode)) {
            scan_font_dir(path, depth + 1, best, best_size, best_score);
            continue;
        }
        int score = font_name_score(entry->d_name);
        if (score > *best_score) {
            *best_score = score;
            snprintf(best, best_size, "%s", path);
        }
    }
    closedir(d);
}

static bool try_load_font(const char *path)
{
    if (!path || !*path) return false;
    size_t len = 0;
    char *data = read_whole_file(path, &len);
    if (!data) return false;
    g_font_data = data;
    g_font_size = len;
    fprintf(stderr, "[armdeck-picker] font: %s (%zu bytes)\n", path, len);
    return true;
}

static bool load_font(void)
{
    const char *env = getenv("TAIJI_PICKER_FONT");
    if (env && *env && try_load_font(env)) return true;
    const char *paths[] = {
        "/usr/share/armdeck-picker/TaijiCJK.ttf",
        TAIJI_PICKER_BUILD_FONT,
        "/usr/share/taiji/assets/fonts/TaijiCJK.ttf",
        "/usr/share/fonts/noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/truetype/noto/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/noto/NotoSansCJK-Regular.otf",
        "/usr/share/fonts/google-noto-cjk/NotoSansCJK-Regular.ttc",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/noto/NotoSans-Regular.ttf",
        NULL,
    };
    for (int i = 0; paths[i]; i++) {
        if (!paths[i] || !*paths[i]) continue;
        if (try_load_font(paths[i])) return true;
    }

    /* The package installs TaijiCJK, but search all system font trees as a
     * fallback so unpackaged/dev runs still get CJK glyphs. */
    static const char *roots[] = {
        "/usr/share/fonts",
        "/usr/local/share/fonts",
        "/usr/share/taiji/assets/fonts",
        "/usr/share/armdeck-picker",
        NULL,
    };
    char best[PATH_MAX] = "";
    int best_score = -1;
    for (int i = 0; roots[i]; i++)
        scan_font_dir(roots[i], 0, best, sizeof(best), &best_score);
    if (best_score > 0 && try_load_font(best)) return true;

    fprintf(stderr, "[armdeck-picker] warning: no CJK font found, using Latin fallback\n");
    return false;
}

static void load_theme_fonts(void)
{
    float scale = g_ui_scale;
    if (scale < 0.85f) scale = 0.85f;
    if (scale > 2.60f) scale = 2.60f;
    int base[] = {12, 14, 17, 21, 28, 38, 52};
    lv_font_t **out[] = {&FONT_XS, &FONT_SM, &FONT_MD, &FONT_LG, &FONT_XL, &FONT_XXL, &FONT_HERO};
    for (int i = 0; i < 7; i++)
        *out[i] = make_font((int)((float)base[i] * scale + 0.5f));
}

static lv_color_t color_hex(uint32_t rgb)
{
    return lv_color_hex(rgb & 0xFFFFFFu);
}

static int picker_nearest_ui_percent(int raw)
{
    static const int steps[] = {100, 125, 150, 175, 200, 225, 250, 275, 300};
    int best = steps[0];
    int best_d = abs(raw - best);
    for (size_t i = 1; i < sizeof(steps) / sizeof(steps[0]); i++) {
        int d = abs(raw - steps[i]);
        if (d < best_d) {
            best_d = d;
            best = steps[i];
        }
    }
    return best;
}

/* Match Taiji's display scaling: ui_scale_auto picks a step from the logical
 * display height (720p=100% and never below 100%), while an explicit
 * ui_scale=100..300 in the user's Taiji config wins. */
static void picker_load_ui_scale(const char *user)
{
    int auto_scale = 1;
    int manual = 0;

    const char *env = getenv("TAIJI_PICKER_UI_SCALE");
    if (env && *env) {
        int v = atoi(env);
        if (v >= 100 && v <= 300) {
            g_ui_percent = v;
            g_ui_scale = (float)v / 100.0f;
            fprintf(stderr, "[armdeck-picker] ui scale=%d%% (env)\n", v);
            return;
        }
    }

    struct passwd *pw = user ? getpwnam(user) : NULL;
    if (pw && pw->pw_dir && *pw->pw_dir) {
        char path[PATH_MAX];
        snprintf(path, sizeof(path), "%s/.config/taiji/config.ini", pw->pw_dir);
        FILE *f = fopen(path, "r");
        if (f) {
            char line[256];
            while (fgets(line, sizeof(line), f)) {
                char *p = line;
                while (*p == ' ' || *p == '\t') p++;
                int v = 0;
                if (sscanf(p, "ui_scale_auto=%d", &v) == 1) auto_scale = v;
                else if (sscanf(p, "ui_scale=%d", &v) == 1) manual = v;
            }
            fclose(f);
        }
    }

    if (!auto_scale && manual >= 100 && manual <= 300) {
        g_ui_percent = manual;
    } else {
        int h = g_h > 0 ? g_h : 720;
        g_ui_percent = picker_nearest_ui_percent(h * 100 / 720);
        if (g_ui_percent < 100) g_ui_percent = 100;
    }
    if (g_ui_percent < 100) g_ui_percent = 100;
    if (g_ui_percent > 300) g_ui_percent = 300;
    g_ui_scale = (float)g_ui_percent / 100.0f;
    fprintf(stderr, "[armdeck-picker] ui scale=%d%% (auto=%d manual=%d)\n",
            g_ui_percent, auto_scale, manual);
}

static int scaled(int px)
{
    float s = g_ui_scale;
    if (s < 0.85f) s = 0.85f;
    if (s > 2.60f) s = 2.60f;
    return (int)((float)px * s + 0.5f);
}

static lv_font_t *picker_title_font(void)
{
    if (g_h < 420) return FONT_LG;
    if (g_h < 560) return FONT_XL;
    if (g_h < 680) return FONT_XXL;
    return FONT_HERO;
}

typedef struct {
    lv_obj_t *obj;
    lv_timer_t *timer;
    uint32_t last_scroll;
} PickerScrollbar;

static void picker_scrollbar_tick(lv_timer_t *t)
{
    PickerScrollbar *s = lv_timer_get_user_data(t);
    if (!s || !s->obj) return;
    if (lv_tick_get() - s->last_scroll < 900) return;
    if (lv_obj_get_style_bg_opa(s->obj, LV_PART_SCROLLBAR) != LV_OPA_TRANSP)
        lv_obj_set_style_bg_opa(s->obj, LV_OPA_TRANSP, LV_PART_SCROLLBAR);
}

static void picker_scrollbar_delete(lv_event_t *e)
{
    PickerScrollbar *s = lv_event_get_user_data(e);
    if (!s) return;
    if (s->timer) lv_timer_del(s->timer);
    free(s);
}

static void picker_scrolled_cb(lv_event_t *e)
{
    g_last_scroll_ms = SDL_GetTicks();
    PickerScrollbar *s = lv_event_get_user_data(e);
    if (!s || !s->obj) return;
    s->last_scroll = lv_tick_get();
    lv_obj_set_style_bg_opa(s->obj, 120, LV_PART_SCROLLBAR);
}

static bool picker_scrolled_recently(void)
{
    return g_last_scroll_ms != 0 &&
           (uint32_t)(SDL_GetTicks() - g_last_scroll_ms) < 300;
}

static void picker_style_scrollbar(lv_obj_t *obj)
{
    if (!obj) return;
    int w = scaled(4);
    if (w < 3) w = 3;
    lv_obj_set_style_width(obj, w, LV_PART_SCROLLBAR);
    lv_obj_set_style_radius(obj, LV_RADIUS_CIRCLE, LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(obj, color_hex(COL_BORDER_FOCUS), LV_PART_SCROLLBAR);
    /* Idle bars are invisible; picker_scrolled_cb fades them in for 900 ms. */
    lv_obj_set_style_bg_opa(obj, LV_OPA_TRANSP, LV_PART_SCROLLBAR);
    lv_obj_set_style_border_width(obj, 0, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(obj, scaled(2), LV_PART_SCROLLBAR);

    PickerScrollbar *s = calloc(1, sizeof(*s));
    if (!s) return;
    s->obj = obj;
    lv_obj_add_event_cb(obj, picker_scrolled_cb, LV_EVENT_SCROLL, s);
    lv_obj_add_event_cb(obj, picker_scrollbar_delete, LV_EVENT_DELETE, s);
    s->timer = lv_timer_create(picker_scrollbar_tick, 200, s);
}

/* ── SDL display flush / rotation / screenshot ───────────────────────────── */
static void rotate_frame(const uint32_t *src, int sw, int sh,
                         uint32_t *dst, int dw, int dh, int rotation)
{
    if (rotation == 0) {
        memcpy(dst, src, (size_t)sw * (size_t)sh * sizeof(uint32_t));
        return;
    }
    for (int y = 0; y < dh; y++) {
        for (int x = 0; x < dw; x++) {
            int sx, sy;
            if (rotation == 90) {
                sx = y;
                sy = sh - 1 - x;
            } else if (rotation == 270) {
                sx = sw - 1 - y;
                sy = x;
            } else { /* 180 */
                sx = sw - 1 - x;
                sy = sh - 1 - y;
            }
            dst[(size_t)y * (size_t)dw + (size_t)x] =
                src[(size_t)sy * (size_t)sw + (size_t)sx];
        }
    }
}

static bool save_png_rgb(const char *path, const uint32_t *pixels, int w, int h)
{
    FILE *f = fopen(path, "wb");
    if (!f) {
        fprintf(stderr, "[armdeck-picker] screenshot: cannot open %s: %s\n",
                path, strerror(errno));
        return false;
    }
    png_structp png = png_create_write_struct(PNG_LIBPNG_VER_STRING, NULL, NULL, NULL);
    png_infop info = png ? png_create_info_struct(png) : NULL;
    if (!png || !info) {
        if (png) png_destroy_write_struct(&png, info ? &info : NULL);
        fclose(f);
        return false;
    }
    if (setjmp(png_jmpbuf(png))) {
        png_destroy_write_struct(&png, &info);
        fclose(f);
        return false;
    }
    png_init_io(png, f);
    png_set_IHDR(png, info, (png_uint_32)w, (png_uint_32)h, 8,
                 PNG_COLOR_TYPE_RGB, PNG_INTERLACE_NONE,
                 PNG_COMPRESSION_TYPE_DEFAULT, PNG_FILTER_TYPE_DEFAULT);
    png_set_compression_level(png, 3);
    png_write_info(png, info);

    uint8_t *row = malloc((size_t)w * 3u);
    if (!row) {
        png_destroy_write_struct(&png, &info);
        fclose(f);
        return false;
    }
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint32_t c = pixels[(size_t)y * (size_t)w + (size_t)x];
            row[x * 3 + 0] = (uint8_t)((c >> 16) & 0xFF);
            row[x * 3 + 1] = (uint8_t)((c >> 8) & 0xFF);
            row[x * 3 + 2] = (uint8_t)(c & 0xFF);
        }
        png_write_row(png, row);
    }
    free(row);
    png_write_end(png, NULL);
    png_destroy_write_struct(&png, &info);
    fclose(f);
    fprintf(stderr, "[armdeck-picker] screenshot: %s (%dx%d rotation=%d)\n",
            path, w, h, g_rotation);
    return true;
}

static const char *orientation_name(SDL_DisplayOrientation o)
{
    switch (o) {
    case SDL_ORIENTATION_LANDSCAPE: return "LANDSCAPE";
    case SDL_ORIENTATION_LANDSCAPE_FLIPPED: return "LANDSCAPE_FLIPPED";
    case SDL_ORIENTATION_PORTRAIT: return "PORTRAIT";
    case SDL_ORIENTATION_PORTRAIT_FLIPPED: return "PORTRAIT_FLIPPED";
    default: return "UNKNOWN";
    }
}

static int detect_rotation(int phys_w, int phys_h)
{
    SDL_DisplayOrientation orientation = SDL_GetDisplayOrientation(0);
    fprintf(stderr,
            "[armdeck-picker] kernel/display orientation=%d (%s) mode=%dx%d\n",
            (int)orientation, orientation_name(orientation), phys_w, phys_h);

    const char *env = getenv("TAIJI_PICKER_ROTATE");
    if (env && *env) {
        int value = atoi(env);
        if (value == 0 || value == 90 || value == 180 || value == 270) {
            fprintf(stderr, "[armdeck-picker] rotation override from env: %d\n", value);
            return value;
        }
        fprintf(stderr, "[armdeck-picker] ignoring invalid TAIJI_PICKER_ROTATE=%s\n", env);
    }

    int rotation = 0;
    if (orientation == SDL_ORIENTATION_PORTRAIT) rotation = 90;
    else if (orientation == SDL_ORIENTATION_PORTRAIT_FLIPPED) rotation = 270;
    else if (orientation == SDL_ORIENTATION_LANDSCAPE_FLIPPED) rotation = 180;
    else if (phys_w < phys_h) rotation = 90; /* KMSDRM: portrait mode on a landscape panel */

    fprintf(stderr, "[armdeck-picker] rotation=%d (logical %dx%d)\n",
            rotation, (rotation == 90 || rotation == 270) ? phys_h : phys_w,
            (rotation == 90 || rotation == 270) ? phys_w : phys_h);
    return rotation;
}

static void flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px)
{
    (void)area;
    (void)px; /* direct mode renders into g_draw_buf at absolute coordinates */
    (void)disp;
    /* LVGL only tells us that its logical frame changed. Scanout happens in
     * present_frame() on every iteration, which is required by the KMSDRM
     * backend: a single present during the first flush can happen before the
     * GBM/DRM page flip is ready and leaves the primary plane black. */
    if (g_draw_buf) g_present_dirty = true;
    lv_display_flush_ready(disp);
}

static void present_frame(void)
{
    if (!g_ren || !g_tex || !g_phys_buf) return;

    if (g_present_dirty) {
        rotate_frame(g_draw_buf, g_w, g_h, g_phys_buf,
                     g_phys_w, g_phys_h, g_rotation);
        if (SDL_UpdateTexture(g_tex, NULL, g_phys_buf, g_phys_w * 4) != 0) {
            fprintf(stderr, "[armdeck-picker] SDL_UpdateTexture failed: %s\n",
                    SDL_GetError());
        }
        g_present_dirty = false;
        g_phys_ready = true;
    }

    /* Never leave an offscreen render target bound: KMSDRM scans out the
     * default framebuffer only. */
    SDL_SetRenderTarget(g_ren, NULL);
    SDL_RenderSetViewport(g_ren, NULL);
    SDL_SetRenderDrawColor(g_ren, 0x0A, 0x0C, 0x12, 0xFF);
    if (SDL_RenderClear(g_ren) != 0 || SDL_RenderCopy(g_ren, g_tex, NULL, NULL) != 0) {
        if (!g_render_error_logged) {
            fprintf(stderr, "[armdeck-picker] render failed: %s\n", SDL_GetError());
            g_render_error_logged = true;
        }
    }
    SDL_RenderPresent(g_ren);
    g_present_frames++;

    if (g_present_frames <= 3 || (g_present_frames % 120) == 0) {
        int ow = 0, oh = 0;
        SDL_GetRendererOutputSize(g_ren, &ow, &oh);
        fprintf(stderr,
                "[armdeck-picker] present frame=%lu target=%p output=%dx%d "
                "texture=%dx%d rotation=%d\n",
                g_present_frames, (void *)SDL_GetRenderTarget(g_ren),
                ow, oh, g_phys_w, g_phys_h, g_rotation);
    }

    if (g_shot_path && g_ui_built && g_phys_ready && !g_shot_saved) {
        g_shot_saved = save_png_rgb(g_shot_path, g_phys_buf, g_phys_w, g_phys_h);
    }
}

static void present_test_frame(void)
{
    if (!g_ren) return;
    SDL_SetRenderTarget(g_ren, NULL);
    SDL_RenderSetViewport(g_ren, NULL);

    /* Bright, unmistakable frame: solid background plus moving bars. */
    SDL_SetRenderDrawColor(g_ren, 0x10, 0x38, 0x78, 0xFF);
    SDL_RenderClear(g_ren);

    int bar_w = g_phys_w / 10;
    if (bar_w < 32) bar_w = 32;
    int travel_x = g_phys_w + bar_w;
    int bx = (int)((g_present_frames * 14UL) % (unsigned long)travel_x) - bar_w;
    SDL_Rect vbar = { bx, 0, bar_w, g_phys_h };
    SDL_SetRenderDrawColor(g_ren, 0x40, 0xE0, 0xFF, 0xFF);
    SDL_RenderFillRect(g_ren, &vbar);

    int bar_h = g_phys_h / 14;
    if (bar_h < 24) bar_h = 24;
    int travel_y = g_phys_h + bar_h;
    int by = (int)((g_present_frames * 9UL) % (unsigned long)travel_y) - bar_h;
    SDL_Rect hbar = { 0, by, g_phys_w, bar_h };
    SDL_SetRenderDrawColor(g_ren, 0xFF, 0xB8, 0x4C, 0xFF);
    SDL_RenderFillRect(g_ren, &hbar);

    SDL_Rect marker = { 24, 24, 160, 160 };
    SDL_SetRenderDrawColor(g_ren, 0xFF, 0x30, 0x60, 0xFF);
    SDL_RenderFillRect(g_ren, &marker);

    SDL_RenderPresent(g_ren);
    g_present_frames++;
    if (g_present_frames <= 3 || (g_present_frames % 120) == 0) {
        int ow = 0, oh = 0;
        SDL_GetRendererOutputSize(g_ren, &ow, &oh);
        fprintf(stderr,
                "[armdeck-picker] present-test frame=%lu target=%p output=%dx%d\n",
                g_present_frames, (void *)SDL_GetRenderTarget(g_ren), ow, oh);
    }
}

static bool create_display_backend(SDL_Window *win)
{
    SDL_Renderer *ren = SDL_CreateRenderer(
        win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED);
    if (!ren) ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    if (!ren) ren = SDL_CreateRenderer(win, -1, 0);
    if (!ren) {
        fprintf(stderr, "[armdeck-picker] SDL_CreateRenderer: %s\n", SDL_GetError());
        return false;
    }
    g_ren = ren;
    SDL_RendererInfo rinfo;
    if (SDL_GetRendererInfo(ren, &rinfo) == 0) {
        fprintf(stderr, "[armdeck-picker] renderer: %s flags=0x%x\n",
                rinfo.name ? rinfo.name : "?", rinfo.flags);
    }

    int out_w = 0, out_h = 0;
    if (SDL_GetRendererOutputSize(ren, &out_w, &out_h) != 0 ||
        out_w <= 0 || out_h <= 0) {
        SDL_GetWindowSize(win, &out_w, &out_h);
    }
    if (out_w <= 0 || out_h <= 0) {
        out_w = 1280;
        out_h = 720;
    }
    g_phys_w = out_w;
    g_phys_h = out_h;
    g_rotation = detect_rotation(g_phys_w, g_phys_h);

    if (g_rotation == 90 || g_rotation == 270) {
        g_w = g_phys_h;
        g_h = g_phys_w;
    } else {
        g_w = g_phys_w;
        g_h = g_phys_h;
    }

    g_tex = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ARGB8888,
                              SDL_TEXTUREACCESS_STREAMING, g_phys_w, g_phys_h);
    if (!g_tex) {
        fprintf(stderr, "[armdeck-picker] SDL_CreateTexture: %s\n", SDL_GetError());
        return false;
    }
    SDL_SetTextureBlendMode(g_tex, SDL_BLENDMODE_NONE);

    size_t draw_size = (size_t)g_w * (size_t)g_h * sizeof(uint32_t);
    size_t phys_size = (size_t)g_phys_w * (size_t)g_phys_h * sizeof(uint32_t);
    g_draw_buf = calloc(1, draw_size);
    g_phys_buf = calloc(1, phys_size);
    if (!g_draw_buf || !g_phys_buf) return false;

    lv_init();
    lv_tick_set_cb(sdl_ticks);
    g_disp = lv_display_create(g_w, g_h);
    lv_display_set_color_format(g_disp, LV_COLOR_FORMAT_ARGB8888);
    lv_display_set_buffers(g_disp, g_draw_buf, NULL, (uint32_t)draw_size,
                           LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(g_disp, flush_cb);
    lv_display_set_default(g_disp);
    return true;
}

/* ── SDL input plumbing ───────────────────────────────────────────────────── */
static void pointer_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
    (void)indev;
    data->point = g_pointer_valid ? g_pointer_pos : (lv_point_t){0, 0};
    if (g_pointer_latched) {
        /* A fast xdotool/SDL click can deliver press and release in the same
         * event batch. Report PRESSED once so LVGL still emits CLICKED. */
        g_pointer_latched = false;
        data->state = LV_INDEV_STATE_PRESSED;
    } else {
        data->state = (g_pointer_valid && g_pointer_pressed)
                          ? LV_INDEV_STATE_PRESSED
                          : LV_INDEV_STATE_RELEASED;
    }
}

static void set_pointer(int x, int y, bool pressed)
{
    /* SDL reports physical window coordinates. Map them back to the logical
     * (rotated) LVGL coordinate system used by the UI. */
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x >= g_phys_w) x = g_phys_w - 1;
    if (y >= g_phys_h) y = g_phys_h - 1;
    int ux = x, uy = y;
    switch (g_rotation) {
    case 90:
        ux = y;
        uy = g_h - 1 - x;
        break;
    case 270:
        ux = g_w - 1 - y;
        uy = x;
        break;
    case 180:
        ux = g_w - 1 - x;
        uy = g_h - 1 - y;
        break;
    default:
        break;
    }
    if (ux < 0) ux = 0;
    if (uy < 0) uy = 0;
    if (ux >= g_w) ux = g_w - 1;
    if (uy >= g_h) uy = g_h - 1;
    g_pointer_pos.x = ux;
    g_pointer_pos.y = uy;
    if (pressed && !g_pointer_pressed) {
        g_pointer_latched = true;
        g_pointer_start_x = ux;
        g_pointer_start_y = uy;
        g_pointer_dragged = false;
    } else if (pressed) {
        int dx = abs(ux - g_pointer_start_x);
        int dy = abs(uy - g_pointer_start_y);
        int threshold = scaled(10);
        if (dx > threshold || dy > threshold) g_pointer_dragged = true;
    }
    g_pointer_pressed = pressed;
    g_pointer_valid = true;
}

/* ── UI ───────────────────────────────────────────────────────────────────── */
typedef enum {
    TAB_WAYLAND = 0,
    TAB_X11 = 1,
    TAB_COUNT = 2,
} PickerTab;

typedef enum {
    PAD_FAMILY_XBOX = 0,
    PAD_FAMILY_PS = 1,
    PAD_FAMILY_SWITCH = 2,
} PadFamily;

static lv_obj_t *g_title;
static lv_obj_t *g_underline;
static lv_obj_t *g_list;
static lv_obj_t *g_status;
static lv_obj_t *g_user_row;
static lv_obj_t *g_user_label;
static lv_obj_t *g_tab_label[TAB_COUNT];
static lv_obj_t *g_tab_underline[TAB_COUNT];
static lv_obj_t *g_user_menu;
static lv_obj_t **g_user_menu_rows;
static int g_user_menu_height;
static int g_user_menu_row_count;
static int g_user_menu_x;
static int g_user_menu_y;
static int g_user_menu_width;

static PickerTab g_tab = TAB_WAYLAND;
static int *g_visible;
static int g_visible_count;
static int g_focus = -1;

static UserList g_users;
static int g_user_highlight;
static bool g_user_menu_open;
static PadFamily g_pad_family = PAD_FAMILY_XBOX;

static lv_obj_t *g_countdown_label;
static int g_timeout_seconds = 15;
static int g_countdown_default = -1;
static Uint32 g_countdown_start_ms;
static Uint32 g_timeout_notice_until;
static int g_countdown_last_second;
static bool g_countdown_active;
static bool g_countdown_canceled;
static int g_stick_dir;
static int g_raw_stick_dir;

static int scaled(int px);
static void rebuild_session_rows(void);
static int picker_row_height(void);
static int picker_column_width(void);
static void layout_picker_ui(void);

static bool session_matches_tab(const Session *s)
{
    return (g_tab == TAB_WAYLAND && s->type == SESSION_TYPE_WAYLAND) ||
           (g_tab == TAB_X11 && s->type == SESSION_TYPE_X11);
}

static const char *tab_name(PickerTab tab)
{
    return tab == TAB_WAYLAND ? "Wayland" : "X11";
}

static int focused_session(void)
{
    if (g_focus < 0 || g_focus >= g_visible_count) return -1;
    return g_visible[g_focus];
}

static void refresh_row_styles(void)
{
    if (!g_rows) return;
    for (int i = 0; i < g_sessions.count; i++) {
        RowWidgets *r = &g_rows[i];
        if (!r->row) continue;
        bool selected = (i == focused_session());
        lv_obj_set_style_bg_color(r->row,
            color_hex(selected ? COL_ELEVATED : COL_CARD), 0);
        lv_obj_set_style_bg_opa(r->row, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(r->row, selected ? 3 : 1, 0);
        lv_obj_set_style_border_color(r->row,
            color_hex(selected ? COL_BORDER_FOCUS : COL_BORDER), 0);
        lv_obj_set_style_border_opa(r->row, selected ? LV_OPA_COVER : 150, 0);
        lv_obj_set_style_shadow_width(r->row, selected ? 18 : 0, 0);
        lv_obj_set_style_shadow_color(r->row, color_hex(COL_ACCENT), 0);
        lv_obj_set_style_shadow_opa(r->row, selected ? 110 : 0, 0);
        lv_obj_set_style_text_color(r->name,
            color_hex(selected ? COL_TEXT : COL_TEXT2), 0);
        lv_obj_set_style_text_color(r->badge,
            color_hex(g_sessions.items[i].type == SESSION_TYPE_WAYLAND ? COL_ACCENT2 : COL_WARNING), 0);
        lv_obj_set_style_bg_color(r->badge,
            color_hex(selected ? COL_SURFACE : COL_ELEVATED), 0);
    }
}

static void update_tab_styles(void)
{
    for (int i = 0; i < TAB_COUNT; i++) {
        bool active = ((PickerTab)i == g_tab);
        if (g_tab_label[i])
            lv_obj_set_style_text_color(g_tab_label[i],
                color_hex(active ? COL_TEXT : COL_TEXT3), 0);
        if (g_tab_underline[i])
            lv_obj_set_style_bg_opa(g_tab_underline[i],
                active ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
    }
}

static void update_user_label(void)
{
    if (!g_user_label) return;
    char *text = NULL;
    if (asprintf(&text, "登录用户：%s " LV_SYMBOL_DOWN, g_user ? g_user : "") < 0) text = NULL;
    lv_label_set_text(g_user_label, text ? text : "登录用户：" LV_SYMBOL_DOWN);
    free(text);
}

static void update_footer(void)
{
    if (!g_status) return;
    const char *start = "B";       /* physical east: Xbox B */
    const char *defstart = "A";    /* physical south: Xbox A */
    const char *userm = "X";       /* physical west: Xbox X */
    const char *timeoutkey = "Y";  /* physical north: Xbox Y */
    const char *startkey = "ST";   /* Start = poweroff */
    const char *selectkey = "SE";  /* Select/Back = reboot */
    if (g_pad_family == PAD_FAMILY_PS) {
        start = "○";
        defstart = "×";
        userm = "□";
        timeoutkey = "△";
    } else if (g_pad_family == PAD_FAMILY_SWITCH) {
        start = "A";               /* physical east prints A */
        defstart = "B";            /* physical south prints B */
        userm = "Y";               /* physical west prints Y */
        timeoutkey = "X";          /* physical north prints X */
        startkey = "+";
        selectkey = "−";
    }
    char text[768];
    if (g_w < scaled(1200)) {
        snprintf(text, sizeof(text),
                 "L1/R1 切换   %s 启动   %s 默认   %s 用户   %s 倒计时   "
                 "%s 关机   %s 重启   Enter/Esc",
                 start, defstart, userm, timeoutkey, startkey, selectkey);
    } else {
        snprintf(text, sizeof(text),
                 "L1/R1 切换会话类型   上下 选择   %s 启动   %s 默认启动   %s 用户   "
                 "%s 倒计时   %s 关机   %s 重启   Enter/Esc 键盘",
                 start, defstart, userm, timeoutkey, startkey, selectkey);
    }
    lv_label_set_text(g_status, text);
}

static void set_focus(int focus, bool animate)
{
    if (g_visible_count <= 0) {
        g_focus = -1;
        refresh_row_styles();
        return;
    }
    if (focus < 0) focus = 0;
    if (focus >= g_visible_count) focus = g_visible_count - 1;
    g_focus = focus;
    refresh_row_styles();
    int session = focused_session();
    if (session >= 0 && g_rows && g_rows[session].row) {
        lv_obj_update_layout(g_list);
        lv_obj_scroll_to_view(g_rows[session].row,
                              animate ? LV_ANIM_ON : LV_ANIM_OFF);
    }
    if (session >= 0)
        fprintf(stderr, "[armdeck-picker] focus=%d session=%s tab=%s\n",
                g_focus, g_sessions.items[session].id, tab_name(g_tab));
}

static void refresh_user_menu_styles(void)
{
    for (int i = 0; i < g_user_menu_row_count; i++) {
        lv_obj_t *row = g_user_menu_rows[i];
        bool active = (i == g_user_highlight);
        /* Only the background changes: no per-entry border that could shift
         * the text or make the fill look one or two pixels off-centre. */
        lv_obj_set_style_bg_color(row,
            color_hex(active ? COL_ELEVATED : COL_CARD), 0);
        lv_obj_set_style_bg_opa(row, active ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(row, 0, 0);
        lv_obj_t *label = lv_obj_get_child(row, 0);
        if (label)
            lv_obj_set_style_text_color(label,
                color_hex(active ? COL_TEXT : COL_TEXT2), 0);
        if (active) lv_obj_scroll_to_view(row, LV_ANIM_ON);
    }
}

static void close_user_menu(const char *trigger)
{
    if (!g_user_menu_open) return;
    if (g_user_menu) lv_obj_delete(g_user_menu);
    g_user_menu = NULL;
    free(g_user_menu_rows);
    g_user_menu_rows = NULL;
    g_user_menu_row_count = 0;
    g_user_menu_height = 0;
    g_user_menu_open = false;
    g_stick_dir = 0;
    g_raw_stick_dir = 0;
    fprintf(stderr, "[armdeck-picker] user-menu close trigger=%s\n",
            trigger ? trigger : "unknown");
}

static void select_user(int index, const char *trigger)
{
    if (index < 0 || index >= g_users.count) return;
    char *name = strdup(g_users.names[index]);
    if (!name) return;
    free(g_user);
    g_user = name;
    update_user_label();
    fprintf(stderr, "[armdeck-picker] user-selected trigger=%s user=%s\n",
            trigger ? trigger : "unknown", g_user);
    close_user_menu(trigger);
}

static void user_menu_row_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    if (g_pointer_dragged || picker_scrolled_recently()) {
        fprintf(stderr, "[armdeck-picker] user-menu click ignored after drag/scroll\n");
        return;
    }
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    select_user(idx, "pointer-user-menu");
}

static void build_user_menu(void)
{
    lv_obj_t *scr = lv_screen_active();
    int row_h = scaled(52);
    int menu_h = g_user_menu_height;

    g_user_menu = lv_obj_create(scr);
    lv_obj_remove_style_all(g_user_menu);
    lv_obj_set_pos(g_user_menu, g_user_menu_x, g_user_menu_y);
    lv_obj_set_size(g_user_menu, g_user_menu_width, menu_h);
    lv_obj_set_style_bg_color(g_user_menu, color_hex(COL_CARD), 0);
    lv_obj_set_style_bg_opa(g_user_menu, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(g_user_menu, scaled(14), 0);
    lv_obj_set_style_border_width(g_user_menu, 2, 0);
    lv_obj_set_style_border_color(g_user_menu, color_hex(COL_BORDER_FOCUS), 0);
    lv_obj_set_style_shadow_width(g_user_menu, 24, 0);
    lv_obj_set_style_shadow_color(g_user_menu, color_hex(COL_ACCENT), 0);
    lv_obj_set_style_shadow_opa(g_user_menu, 120, 0);
    lv_obj_set_style_pad_all(g_user_menu, scaled(8), 0);
    lv_obj_set_style_pad_row(g_user_menu, scaled(4), 0);
    lv_obj_set_flex_flow(g_user_menu, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_scroll_dir(g_user_menu, LV_DIR_VER);
    lv_obj_add_flag(g_user_menu, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(g_user_menu, LV_SCROLLBAR_MODE_ACTIVE);
    picker_style_scrollbar(g_user_menu);
    lv_obj_add_event_cb(g_user_menu, picker_scrolled_cb, LV_EVENT_SCROLL, NULL);

    g_user_menu_rows = calloc((size_t)(g_users.count > 0 ? g_users.count : 1),
                              sizeof(*g_user_menu_rows));
    g_user_menu_row_count = 0;

    if (g_users.count == 0) {
        lv_obj_t *empty = lv_label_create(g_user_menu);
        lv_label_set_text(empty, "没有可用用户");
        lv_obj_set_style_text_font(empty, FONT_MD, 0);
        lv_obj_set_style_text_color(empty, color_hex(COL_TEXT3), 0);
        return;
    }

    for (int i = 0; i < g_users.count; i++) {
        lv_obj_t *row = lv_obj_create(g_user_menu);
        lv_obj_remove_style_all(row);
        lv_obj_set_width(row, lv_pct(100));
        lv_obj_set_height(row, row_h);
        lv_obj_set_style_radius(row, scaled(10), 0);
        lv_obj_set_style_pad_hor(row, scaled(16), 0);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_CENTER,
                              LV_FLEX_ALIGN_CENTER);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, user_menu_row_cb, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);
        lv_obj_t *name = lv_label_create(row);
        lv_label_set_text(name, g_users.names[i]);
        lv_obj_set_width(name, lv_pct(100));
        lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(name, FONT_LG, 0);
        lv_obj_set_style_text_color(name, color_hex(COL_TEXT2), 0);
        g_user_menu_rows[g_user_menu_row_count++] = row;
    }
    refresh_user_menu_styles();
    lv_obj_move_foreground(g_user_menu);
    int col = picker_column_width();
    int column_x = (g_w - col) / 2;
    fprintf(stderr,
            "[armdeck-picker] user-menu geometry x=%d y=%d w=%d h=%d "
            "center_x=%d column_center=%d\n",
            g_user_menu_x, g_user_menu_y, g_user_menu_width, menu_h,
            g_user_menu_x + g_user_menu_width / 2,
            column_x + col / 2);
}

static void toggle_user_menu(const char *trigger)
{
    if (g_user_menu_open) {
        fprintf(stderr, "[armdeck-picker] user-menu: toggle ignored while open (%s)\n",
                trigger ? trigger : "unknown");
        return;
    }
    if (g_users.count <= 0) {
        fprintf(stderr, "[armdeck-picker] user-menu: no regular users\n");
        return;
    }
    g_user_highlight = 0;
    if (g_user) {
        for (int i = 0; i < g_users.count; i++) {
            if (strcmp(g_users.names[i], g_user) == 0) {
                g_user_highlight = i;
                break;
            }
        }
    }
    int row_h = scaled(52);
    int menu_h = scaled(16) + g_users.count * row_h +
                 (g_users.count > 1 ? (g_users.count - 1) * scaled(4) : 0);
    int cap = scaled(330);
    int screen_cap = g_h * 40 / 100;
    if (cap > screen_cap) cap = screen_cap;
    if (menu_h > cap) menu_h = cap;
    g_user_menu_height = menu_h;
    g_user_menu_open = true;
    build_user_menu();
    fprintf(stderr, "[armdeck-picker] user-menu open trigger=%s user=%s\n",
            trigger ? trigger : "unknown", g_user ? g_user : "?");
}

static void user_row_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    if (g_user_menu_open) {
        fprintf(stderr, "[armdeck-picker] user-row click ignored while menu open\n");
        return;
    }
    toggle_user_menu("pointer-user-row");
}

static void finish_with_session(int index, const char *trigger)
{
    if (index < 0 || index >= g_sessions.count) {
        fprintf(stderr, "[armdeck-picker] no focused session (%s)\n",
                trigger ? trigger : "unknown");
        return;
    }
    Session *s = &g_sessions.items[index];
    fprintf(stderr, "[armdeck-picker] confirm trigger=%s index=%d id=%s user=%s\n",
            trigger ? trigger : "unknown", index, s->id, g_user ? g_user : "?");
    char err[512];
    if (picker_write_autologin(s->id, g_user, err, sizeof(err))) {
        char *conf_dir = picker_config_dir();
        fprintf(stderr,
                "[armdeck-picker] wrote %s/sddm.conf.d/10-armdeck-autologin.conf "
                "user=%s session=%s\n",
                conf_dir ? conf_dir : "?", g_user, s->id);
        free(conf_dir);
        g_exit_code = 0;
    } else {
        fprintf(stderr, "[armdeck-picker] write failed: %s\n", err);
        g_exit_code = 1;
    }
    g_running = false;
}

static void launch_focused(const char *trigger)
{
    if (!input_ready()) {
        fprintf(stderr, "[armdeck-picker] ignoring confirm during startup guard (%s)\n",
                trigger ? trigger : "unknown");
        return;
    }
    int session = focused_session();
    if (session < 0) {
        fprintf(stderr, "[armdeck-picker] confirm ignored: no session in %s tab\n",
                tab_name(g_tab));
        return;
    }
    finish_with_session(session, trigger);
}

static int find_session_id(const char *id)
{
    if (!id || !*id) return -1;
    for (int i = 0; i < g_sessions.count; i++) {
        if (strcmp(g_sessions.items[i].id, id) == 0) return i;
    }
    return -1;
}

static int resolve_default_session(void)
{
    int idx = find_session_id(g_saved_default);
    if (idx < 0) idx = session_list_default_index(&g_sessions);
    return idx;
}

static void choose_default(const char *trigger)
{
    if (!input_ready()) {
        fprintf(stderr, "[armdeck-picker] ignoring default during startup guard (%s)\n",
                trigger ? trigger : "unknown");
        return;
    }
    int idx = resolve_default_session();
    if (idx >= 0 && find_session_id(g_saved_default) == idx)
        fprintf(stderr, "[armdeck-picker] using saved default session=%s\n",
                g_saved_default);
    if (idx < 0) {
        g_exit_code = 2;
        g_running = false;
        return;
    }
    finish_with_session(idx, trigger);
}

static void save_default_and_launch(const char *trigger)
{
    if (!input_ready()) {
        fprintf(stderr, "[armdeck-picker] ignoring set-default during startup guard (%s)\n",
                trigger ? trigger : "unknown");
        return;
    }
    int session = focused_session();
    if (session < 0) {
        fprintf(stderr, "[armdeck-picker] set-default ignored: no session in %s tab\n",
                tab_name(g_tab));
        return;
    }
    const char *id = g_sessions.items[session].id;
    char err[512];
    if (picker_write_default_session(id, err, sizeof(err))) {
        char *path = picker_default_session_path();
        fprintf(stderr, "[armdeck-picker] saved default session=%s path=%s trigger=%s\n",
                id, path ? path : "?", trigger ? trigger : "unknown");
        free(path);
    } else {
        fprintf(stderr, "[armdeck-picker] saved default failed: %s\n", err);
    }
    finish_with_session(session, trigger);
}

static void handle_start(const char *trigger)
{
    if (!input_ready()) {
        fprintf(stderr, "[armdeck-picker] ignoring start during startup guard (%s)\n",
                trigger ? trigger : "unknown");
        return;
    }
    if (g_user_menu_open) {
        /* East/right closes the user menu without changing the user. */
        close_user_menu(trigger);
        return;
    }
    launch_focused(trigger);
}

static void handle_enter(const char *trigger)
{
    if (!input_ready()) {
        fprintf(stderr, "[armdeck-picker] ignoring confirm during startup guard (%s)\n",
                trigger ? trigger : "unknown");
        return;
    }
    if (g_user_menu_open) {
        select_user(g_user_highlight, trigger);
        return;
    }
    launch_focused(trigger);
}

static void handle_set_default(const char *trigger)
{
    if (!input_ready()) {
        fprintf(stderr, "[armdeck-picker] ignoring set-default during startup guard (%s)\n",
                trigger ? trigger : "unknown");
        return;
    }
    if (g_user_menu_open) {
        select_user(g_user_highlight, trigger);
        return;
    }
    save_default_and_launch(trigger);
}

static void nav_focus(int delta)
{
    if (g_visible_count <= 0) {
        fprintf(stderr, "[armdeck-picker] navigation ignored: no sessions in %s tab\n",
                tab_name(g_tab));
        return;
    }
    int next = g_focus + delta;
    if (next < 0) next = 0;
    if (next >= g_visible_count) next = g_visible_count - 1;
    set_focus(next, true);
}

static void nav_user_menu(int delta)
{
    if (!g_user_menu_open || g_users.count <= 0) return;
    int next = g_user_highlight + delta;
    if (next < 0) next = 0;
    if (next >= g_users.count) next = g_users.count - 1;
    g_user_highlight = next;
    refresh_user_menu_styles();
    fprintf(stderr, "[armdeck-picker] user-menu focus=%d user=%s\n",
            g_user_highlight, g_users.names[g_user_highlight]);
}

static void handle_nav(int delta)
{
    if (g_user_menu_open) nav_user_menu(delta);
    else nav_focus(delta);
}

static void handle_default(const char *trigger)
{
    if (!input_ready()) {
        fprintf(stderr, "[armdeck-picker] ignoring default during startup guard (%s)\n",
                trigger ? trigger : "unknown");
        return;
    }
    if (g_user_menu_open) {
        close_user_menu(trigger);
        return;
    }
    choose_default(trigger);
}

static void switch_tab(PickerTab tab, const char *trigger)
{
    if (tab < 0 || tab >= TAB_COUNT) return;
    if (g_user_menu_open) {
        fprintf(stderr, "[armdeck-picker] tab switch ignored while user menu open\n");
        return;
    }
    if (tab == g_tab) {
        update_tab_styles();
        return;
    }
    g_tab = tab;
    fprintf(stderr, "[armdeck-picker] tab trigger=%s tab=%s\n",
            trigger ? trigger : "unknown", tab_name(g_tab));
    rebuild_session_rows();
    update_tab_styles();
    update_footer();
}

static void switch_tab_relative(int delta, const char *trigger)
{
    int tab = ((int)g_tab + delta + TAB_COUNT) % TAB_COUNT;
    switch_tab((PickerTab)tab, trigger);
}

static void create_session_row(int session_index, int row_h)
{
    Session *s = &g_sessions.items[session_index];
    bool compact = g_h < 560;
    bool tiny = g_h < 420;
    lv_font_t *name_font = tiny ? FONT_MD : (compact ? FONT_LG : FONT_XL);
    lv_font_t *comment_font = compact ? FONT_XS : FONT_SM;
    int pad_h = compact ? scaled(14) : scaled(22);
    int pad_v = compact ? scaled(4) : scaled(10);

    lv_obj_t *row = lv_obj_create(g_list);
    lv_obj_remove_style_all(row);
    lv_obj_set_width(row, lv_pct(100));
    lv_obj_set_height(row, row_h);
    lv_obj_set_style_radius(row, scaled(18), 0);
    lv_obj_set_style_pad_hor(row, pad_h, 0);
    lv_obj_set_style_pad_ver(row, pad_v, 0);
    lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_add_event_cb(row, row_clicked_cb, LV_EVENT_CLICKED,
                        (void *)(intptr_t)session_index);

    lv_obj_t *left = lv_obj_create(row);
    lv_obj_remove_style_all(left);
    lv_obj_set_width(left, lv_pct(compact ? 58 : 70));
    lv_obj_set_height(left, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(left, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(left, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_align(left, LV_ALIGN_CENTER, 0, 0);
    lv_obj_set_style_pad_row(left, scaled(3), 0);
    lv_obj_remove_flag(left, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(left, LV_OBJ_FLAG_CLICKABLE);

    lv_obj_t *name = lv_label_create(left);
    lv_label_set_text(name, s->name);
    lv_obj_set_width(name, lv_pct(100));
    lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_set_style_text_align(name, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(name, name_font, 0);
    lv_obj_set_style_text_color(name, color_hex(COL_TEXT), 0);

    lv_obj_t *comment = NULL;
    if (s->comment[0] && !tiny) {
        comment = lv_label_create(left);
        lv_label_set_text(comment, s->comment);
        lv_obj_set_width(comment, lv_pct(100));
        lv_label_set_long_mode(comment, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_align(comment, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(comment, comment_font, 0);
        lv_obj_set_style_text_color(comment, color_hex(COL_TEXT3), 0);
    }

    lv_obj_t *right = lv_obj_create(row);
    lv_obj_remove_style_all(right);
    lv_obj_set_size(right, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_flex_flow(right, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(right, LV_FLEX_ALIGN_END, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    lv_obj_set_style_pad_column(right, scaled(compact ? 4 : 8), 0);
    lv_obj_remove_flag(right, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(right, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_align(right, LV_ALIGN_RIGHT_MID, 0, 0);

    if (session_index == resolve_default_session() && !tiny) {
        lv_obj_t *def = lv_label_create(right);
        lv_label_set_text(def, "默认");
        lv_obj_set_style_text_font(def, FONT_XS, 0);
        lv_obj_set_style_text_color(def, color_hex(0xF2C94C), 0);
        lv_obj_set_style_bg_opa(def, LV_OPA_TRANSP, 0);
    }

    lv_obj_t *badge = lv_label_create(right);
    lv_label_set_text(badge, session_type_name(s->type));
    lv_obj_set_style_text_font(badge, compact ? FONT_XS : FONT_SM, 0);
    lv_obj_set_style_text_color(badge,
        color_hex(s->type == SESSION_TYPE_WAYLAND ? COL_ACCENT2 : COL_WARNING), 0);
    lv_obj_set_style_bg_color(badge, color_hex(COL_ELEVATED), 0);
    lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(badge, scaled(9), 0);
    lv_obj_set_style_pad_hor(badge, scaled(compact ? 7 : 12), 0);
    lv_obj_set_style_pad_ver(badge, scaled(compact ? 3 : 5), 0);

    g_rows[session_index].row = row;
    g_rows[session_index].name = name;
    g_rows[session_index].comment = comment;
    g_rows[session_index].badge = badge;
}

static void rebuild_session_rows(void)
{
    if (!g_list) return;
    lv_obj_clean(g_list);
    free(g_visible);
    g_visible = calloc((size_t)(g_sessions.count > 0 ? g_sessions.count : 1),
                       sizeof(*g_visible));
    g_visible_count = 0;
    free(g_rows);
    g_rows = calloc((size_t)(g_sessions.count > 0 ? g_sessions.count : 1),
                    sizeof(*g_rows));

    int row_h = picker_row_height();

    for (int i = 0; i < g_sessions.count; i++) {
        if (!session_matches_tab(&g_sessions.items[i])) continue;
        g_visible[g_visible_count++] = i;
        create_session_row(i, row_h);
    }

    if (g_visible_count == 0) {
        g_focus = -1;
        lv_obj_t *empty = lv_label_create(g_list);
        lv_label_set_text(empty, "没找到会话");
        lv_obj_set_width(empty, lv_pct(100));
        lv_obj_set_style_pad_top(empty, scaled(44), 0);
        lv_obj_set_style_text_align(empty, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_set_style_text_font(empty, g_h < 560 ? FONT_LG : FONT_XL, 0);
        lv_obj_set_style_text_color(empty, color_hex(COL_TEXT3), 0);
        fprintf(stderr, "[armdeck-picker] tab=%s sessions=0 empty\n", tab_name(g_tab));
    }
    layout_picker_ui();
    if (g_visible_count > 0) {
        fprintf(stderr, "[armdeck-picker] tab=%s sessions=%d\n",
                tab_name(g_tab), g_visible_count);
        set_focus(0, false);
    }
    update_tab_styles();
}

static void tab_clicked_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    if (g_pointer_dragged || picker_scrolled_recently()) {
        fprintf(stderr, "[armdeck-picker] tab click ignored after drag/scroll\n");
        return;
    }
    if (g_user_menu_open) {
        fprintf(stderr, "[armdeck-picker] tab click ignored while user menu open\n");
        return;
    }
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    switch_tab((PickerTab)idx, "pointer-tab");
}

static int picker_row_height(void)
{
    int h = g_h * 92 / 1000;
    int min_h = scaled(g_h < 420 ? 46 : 54);
    int max_h = scaled(104);
    if (h < min_h) h = min_h;
    if (h > max_h) h = max_h;
    return h;
}

static int picker_column_width(void)
{
    int margin = g_w * 4 / 100;
    int min_margin = scaled(16);
    if (margin < min_margin) margin = min_margin;
    int safe = g_w - margin * 2;
    if (safe < scaled(200)) safe = g_w;
    int col = g_w * 62 / 100;
    int min_col = scaled(420);
    int max_col = scaled(1280);
    if (min_col > safe) min_col = safe;
    if (col < min_col) col = min_col;
    if (col > max_col) col = max_col;
    if (col > safe) col = safe;
    return col;
}

static void layout_picker_ui(void)
{
    int col = picker_column_width();
    int content_x = (g_w - col) / 2;
    int row_h = picker_row_height();
    int gap = scaled(12);
    bool compact = g_h < 560;
    bool tiny = g_h < 420;

    int safe_top = g_h * 4 / 100;
    int min_top = scaled(tiny ? 8 : 16);
    if (safe_top < min_top) safe_top = min_top;
    int safe_bottom = g_h * 3 / 100;
    int min_bottom = scaled(tiny ? 8 : 14);
    if (safe_bottom < min_bottom) safe_bottom = min_bottom;

    lv_font_t *title_font = picker_title_font();
    lv_font_t *aux_font = tiny ? FONT_SM : FONT_LG;
    if (g_title) lv_obj_set_style_text_font(g_title, title_font, 0);
    if (g_user_label) lv_obj_set_style_text_font(g_user_label, aux_font, 0);
    for (int i = 0; i < TAB_COUNT; i++)
        if (g_tab_label[i]) lv_obj_set_style_text_font(g_tab_label[i], aux_font, 0);

    int title_gap = compact ? scaled(4) : scaled(10);
    int underline_h = compact ? scaled(3) : scaled(5);
    int after_title = compact ? scaled(10) : scaled(20);
    int after_tabs = compact ? scaled(10) : scaled(22);
    int title_h = lv_font_get_line_height(title_font);
    int user_h = lv_font_get_line_height(aux_font) + scaled(4);
    int tab_h = lv_font_get_line_height(aux_font);
    int footer_font_h = lv_font_get_line_height(tiny ? FONT_XS : FONT_SM);
    int footer_h = tiny ? 0 : footer_font_h;
    int countdown_h = lv_font_get_line_height(tiny ? FONT_SM : FONT_MD);
    int tab_w = scaled(180);
    int max_tab_w = col / TAB_COUNT;
    if (tab_w > max_tab_w) tab_w = max_tab_w;
    if (tab_w < scaled(70)) tab_w = scaled(70);

    int menu_gap = scaled(8);
    int tab_gap = compact ? scaled(10) : scaled(16);
    int header_h = title_h + title_gap + underline_h + after_title +
                   user_h + tab_gap + tab_h + scaled(7) + after_tabs;
    int footer_top = g_h - safe_bottom - footer_h;
    int countdown_top = footer_top - countdown_h - scaled(4);
    int block_limit = countdown_top - scaled(8);
    int available = block_limit - safe_top;
    if (available < scaled(80)) available = scaled(80);

    int max_list_h = available - header_h;
    if (max_list_h < scaled(40)) max_list_h = scaled(40);
    /* On normal-height screens keep the old breathing room.  On a short
     * display the list must consume all remaining height, otherwise the
     * scroll viewport becomes too small to show even one row. */
    int list_h = max_list_h;
    if (g_h >= 700) {
        int preferred_list_h = g_h * 52 / 100;
        if (preferred_list_h < scaled(180)) preferred_list_h = scaled(180);
        if (list_h > preferred_list_h) list_h = preferred_list_h;
    }
    if (list_h < scaled(40)) list_h = scaled(40);
    int content_h = g_visible_count > 0
                        ? g_visible_count * (row_h + gap) - gap : 0;
    bool scrolls = content_h > list_h;

    int block_h = header_h + list_h;
    /* Centre between the top safe margin and the footer, with equal visual
     * margins. If the block would collide with the countdown line, cap it. */
    int top_y = safe_top + (footer_top - safe_top - block_h) / 2;
    if (top_y + block_h > block_limit) top_y = block_limit - block_h;
    if (top_y < safe_top) top_y = safe_top;

    int y = top_y;
    if (g_title) {
        lv_obj_set_pos(g_title, content_x, y);
        lv_obj_set_width(g_title, col);
        lv_obj_set_style_text_align(g_title, LV_TEXT_ALIGN_CENTER, 0);
    }
    y += title_h;
    if (g_underline) {
        int ul_w = scaled(compact ? 70 : 92);
        lv_obj_set_size(g_underline, ul_w, underline_h);
        lv_obj_set_pos(g_underline, content_x + (col - ul_w) / 2, y + title_gap);
    }
    y += title_gap + underline_h + after_title;

    int user_y = y;
    if (g_user_row) {
        lv_obj_set_pos(g_user_row, content_x, user_y);
        lv_obj_set_width(g_user_row, col);
    }
    y += user_h;

    int tab_y = y + tab_gap;
    int group_w = tab_w * TAB_COUNT;
    int group_x = content_x + (col - group_w) / 2;
    for (int i = 0; i < TAB_COUNT; i++) {
        if (g_tab_label[i]) {
            lv_obj_set_pos(g_tab_label[i], group_x + i * tab_w, tab_y);
            lv_obj_set_width(g_tab_label[i], tab_w);
            lv_obj_set_style_text_align(g_tab_label[i], LV_TEXT_ALIGN_CENTER, 0);
        }
        if (g_tab_underline[i]) {
            int ul_w = scaled(86);
            lv_obj_set_pos(g_tab_underline[i],
                           group_x + i * tab_w + (tab_w - ul_w) / 2,
                           tab_y + tab_h + scaled(3));
        }
    }
    y = tab_y + tab_h + scaled(7) + after_tabs;

    int list_y = y;
    if (g_list) {
        lv_obj_set_pos(g_list, content_x, list_y);
        lv_obj_set_size(g_list, col, list_h);
        lv_obj_set_style_pad_row(g_list, gap, 0);
        lv_obj_set_scrollbar_mode(g_list,
            scrolls ? LV_SCROLLBAR_MODE_ACTIVE : LV_SCROLLBAR_MODE_OFF);
    }
    fprintf(stderr,
            "[armdeck-picker] layout col=%d x=%d top=%d header=%d list_y=%d "
            "list_h=%d tabs_y=%d tab=%s rows=%d menu_open=%d\n",
            col, content_x, top_y, header_h, list_y, list_h, tab_y,
            tab_name(g_tab), g_visible_count, g_user_menu_open ? 1 : 0);

    g_user_menu_y = user_y + user_h + menu_gap;
    int menu_w = col * 66 / 100;
    int min_menu_w = scaled(320);
    int max_menu_w = scaled(760);
    if (menu_w < min_menu_w) menu_w = min_menu_w;
    if (menu_w > max_menu_w) menu_w = max_menu_w;
    if (menu_w > col) menu_w = col;
    /* Match the column parity so the integer centre is exactly the column
     * centre (avoids the 1 px asymmetry the user noticed). */
    if ((menu_w & 1) != (col & 1)) menu_w--;
    g_user_menu_width = menu_w;
    g_user_menu_x = content_x + (col - menu_w) / 2;

    int safe_margin = g_w * 4 / 100;
    int min_margin = scaled(tiny ? 8 : 16);
    if (safe_margin < min_margin) safe_margin = min_margin;
    if (g_status) {
        if (tiny) lv_obj_add_flag(g_status, LV_OBJ_FLAG_HIDDEN);
        else {
            lv_obj_remove_flag(g_status, LV_OBJ_FLAG_HIDDEN);
            lv_obj_set_style_text_font(g_status, compact ? FONT_XS : FONT_SM, 0);
        }
        lv_obj_set_width(g_status, g_w - safe_margin * 2);
        lv_obj_align(g_status, LV_ALIGN_BOTTOM_MID, 0, -safe_bottom);
    }
    if (g_countdown_label) {
        lv_obj_set_style_text_font(g_countdown_label, tiny ? FONT_SM : FONT_MD, 0);
        lv_obj_set_width(g_countdown_label, g_w - safe_margin * 2);
        lv_obj_set_style_text_align(g_countdown_label, LV_TEXT_ALIGN_CENTER, 0);
        lv_label_set_long_mode(g_countdown_label, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_align(g_countdown_label, LV_ALIGN_BOTTOM_MID, 0,
                     -(safe_bottom + footer_h + scaled(4)));
    }
}

static lv_obj_t *make_root(void)
{
    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr);
    lv_obj_set_size(scr, g_w, g_h);
    lv_obj_set_style_bg_color(scr, color_hex(COL_BG), 0);
    lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_screen_load(scr);
    return scr;
}

static void build_picker_ui(void)
{
    const char *initial_tab = getenv("TAIJI_PICKER_INITIAL_TAB");
    bool tab_forced = false;
    if (initial_tab && *initial_tab) {
        if (strcasecmp(initial_tab, "x11") == 0) {
            g_tab = TAB_X11;
            tab_forced = true;
        } else if (strcasecmp(initial_tab, "wayland") == 0) {
            g_tab = TAB_WAYLAND;
            tab_forced = true;
        }
    }
    if (!tab_forced && g_saved_default) {
        int saved = find_session_id(g_saved_default);
        if (saved >= 0) {
            g_tab = g_sessions.items[saved].type == SESSION_TYPE_WAYLAND
                        ? TAB_WAYLAND : TAB_X11;
        }
    }

    lv_obj_t *scr = make_root();

    g_title = lv_label_create(scr);
    lv_label_set_text(g_title, "选择桌面会话");
    lv_obj_set_style_text_font(g_title, picker_title_font(), 0);
    lv_obj_set_style_text_color(g_title, color_hex(COL_TEXT), 0);

    g_underline = lv_obj_create(scr);
    lv_obj_remove_style_all(g_underline);
    lv_obj_set_size(g_underline, scaled(92), scaled(5));
    lv_obj_set_style_radius(g_underline, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(g_underline, color_hex(COL_ACCENT), 0);
    lv_obj_set_style_bg_opa(g_underline, LV_OPA_COVER, 0);

    g_user_row = lv_obj_create(scr);
    lv_obj_remove_style_all(g_user_row);
    lv_obj_set_size(g_user_row, LV_SIZE_CONTENT, LV_SIZE_CONTENT);
    lv_obj_set_style_pad_ver(g_user_row, scaled(2), 0);
    lv_obj_set_style_pad_hor(g_user_row, scaled(2), 0);
    lv_obj_add_flag(g_user_row, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_ext_click_area(g_user_row, scaled(8));
    lv_obj_add_event_cb(g_user_row, user_row_cb, LV_EVENT_CLICKED, NULL);

    g_user_label = lv_label_create(g_user_row);
    lv_obj_set_width(g_user_label, lv_pct(100));
    lv_obj_set_style_text_align(g_user_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(g_user_label, g_h < 420 ? FONT_SM : FONT_LG, 0);
    lv_obj_set_style_text_color(g_user_label, color_hex(COL_TEXT2), 0);
    update_user_label();

    for (int i = 0; i < TAB_COUNT; i++) {
        lv_obj_t *label = lv_label_create(scr);
        lv_label_set_text(label, tab_name((PickerTab)i));
        lv_obj_set_style_text_font(label, g_h < 420 ? FONT_SM : FONT_LG, 0);
        lv_obj_add_flag(label, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_set_ext_click_area(label, scaled(6));
        lv_obj_add_event_cb(label, tab_clicked_cb, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);
        g_tab_label[i] = label;

        lv_obj_t *ul = lv_obj_create(scr);
        lv_obj_remove_style_all(ul);
        lv_obj_set_size(ul, scaled(86), scaled(4));
        lv_obj_set_style_radius(ul, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(ul, color_hex(COL_ACCENT), 0);
        lv_obj_set_style_bg_opa(ul, LV_OPA_TRANSP, 0);
        g_tab_underline[i] = ul;
    }

    g_list = lv_obj_create(scr);
    lv_obj_remove_style_all(g_list);
    lv_obj_set_size(g_list, 1, 1);
    lv_obj_set_style_bg_opa(g_list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(g_list, 0, 0);
    lv_obj_set_style_pad_row(g_list, scaled(12), 0);
    lv_obj_set_flex_flow(g_list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(g_list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);
    lv_obj_set_scroll_dir(g_list, LV_DIR_VER);
    lv_obj_add_flag(g_list, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_scrollbar_mode(g_list, LV_SCROLLBAR_MODE_ACTIVE);
    picker_style_scrollbar(g_list);
    lv_obj_add_event_cb(g_list, picker_scrolled_cb, LV_EVENT_SCROLL, NULL);

    g_status = lv_label_create(scr);
    lv_obj_set_style_text_align(g_status, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(g_status, FONT_SM, 0);
    lv_obj_set_style_text_color(g_status, color_hex(COL_TEXT3), 0);
    update_footer();

    g_countdown_label = lv_label_create(scr);
    lv_obj_set_style_text_align(g_countdown_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_style_text_font(g_countdown_label,
        g_h < 420 ? FONT_SM : FONT_MD, 0);
    lv_obj_set_style_text_color(g_countdown_label, color_hex(COL_ACCENT2), 0);
    lv_label_set_text(g_countdown_label, "");

    picker_list_users(&g_users);
    fprintf(stderr, "[armdeck-picker] regular users=%d\n", g_users.count);

    g_pointer = lv_indev_create();
    lv_indev_set_type(g_pointer, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(g_pointer, pointer_read_cb);
    lv_indev_set_scroll_limit(g_pointer, 7);
    lv_indev_set_scroll_throw(g_pointer, 14);

    rebuild_session_rows();
    update_tab_styles();

    if (g_saved_default) {
        int saved = find_session_id(g_saved_default);
        if (saved >= 0) {
            for (int i = 0; i < g_visible_count; i++) {
                if (g_visible[i] != saved) continue;
                set_focus(i, false);
                fprintf(stderr,
                        "[armdeck-picker] preselect saved default session=%s tab=%s\n",
                        g_saved_default, tab_name(g_tab));
                break;
            }
        }
    }

    const char *open_menu = getenv("TAIJI_PICKER_OPEN_USER_MENU");
    if (open_menu && *open_menu && strcmp(open_menu, "0") != 0)
        toggle_user_menu("env");
}

static void build_error_ui(void)
{
    lv_obj_t *scr = make_root();
    int pad = scaled(64);

    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "选择桌面会话");
    lv_obj_set_style_text_font(title, FONT_XXL, 0);
    lv_obj_set_style_text_color(title, color_hex(COL_TEXT), 0);
    lv_obj_set_pos(title, pad, scaled(52));

    lv_obj_t *error = lv_label_create(scr);
    lv_label_set_text(error, "未找到可用的桌面会话");
    lv_obj_set_style_text_font(error, FONT_HERO, 0);
    lv_obj_set_style_text_color(error, color_hex(COL_DANGER), 0);
    lv_obj_align(error, LV_ALIGN_CENTER, 0, -scaled(40));

    lv_obj_t *detail = lv_label_create(scr);
    lv_label_set_text(detail,
                      "检查 /usr/share/wayland-sessions 与 /usr/share/xsessions\n"
                      "未写入 autologin 配置。");
    lv_obj_set_style_text_font(detail, FONT_MD, 0);
    lv_obj_set_style_text_color(detail, color_hex(COL_TEXT2), 0);
    lv_obj_set_style_text_align(detail, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_align(detail, LV_ALIGN_CENTER, 0, scaled(40));

    lv_obj_t *hint = lv_label_create(scr);
    lv_label_set_text(hint, "按任意键退出（12 秒后自动退出）");
    lv_obj_set_style_text_font(hint, FONT_SM, 0);
    lv_obj_set_style_text_color(hint, color_hex(COL_TEXT3), 0);
    lv_obj_align(hint, LV_ALIGN_BOTTOM_MID, 0, -scaled(34));

    g_status = hint;
}

/* ── auto-start countdown ─────────────────────────────────────────────────── */
static void show_timeout_notice(void)
{
    if (!g_countdown_label) return;
    char text[64];
    if (g_timeout_seconds > 0)
        snprintf(text, sizeof(text), "倒计时：%d 秒", g_timeout_seconds);
    else
        snprintf(text, sizeof(text), "倒计时：已关闭");
    lv_label_set_text(g_countdown_label, text);
}

static void cycle_timeout(const char *trigger)
{
    if (g_user_menu_open) {
        fprintf(stderr, "[armdeck-picker] timeout cycle ignored while user menu open\n");
        return;
    }
    int next;
    if (g_timeout_seconds == 15) next = 30;
    else if (g_timeout_seconds == 30) next = 0;
    else if (g_timeout_seconds == 0) next = 5;
    else if (g_timeout_seconds == 5) next = 10;
    else next = 15;
    g_timeout_seconds = next;

    char err[512];
    char *path = picker_timeout_config_path();
    bool saved = picker_save_timeout(next, err, sizeof(err));
    fprintf(stderr,
            "[armdeck-picker] timeout changed seconds=%d saved=%d trigger=%s path=%s%s%s\n",
            next, saved ? 1 : 0, trigger ? trigger : "unknown",
            path ? path : "?", saved ? "" : " error=", saved ? "" : err);
    free(path);

    g_countdown_canceled = false;
    g_timeout_notice_until = SDL_GetTicks() + 1400;
    if (next > 0) {
        int def = resolve_default_session();
        g_countdown_default = def;
        g_countdown_active = def >= 0;
        g_countdown_start_ms = SDL_GetTicks();
        g_countdown_last_second = next;
        if (def >= 0)
            fprintf(stderr,
                    "[armdeck-picker] countdown rearmed seconds=%d default=%s trigger=%s\n",
                    next, g_sessions.items[def].id, trigger ? trigger : "unknown");
    } else {
        g_countdown_active = false;
        g_countdown_default = -1;
        g_countdown_last_second = 0;
    }
    show_timeout_notice();
}

static void note_user_input(const char *trigger)
{
    if (!input_ready()) return;
    if (g_countdown_canceled) return;
    g_countdown_canceled = true;
    g_countdown_active = false;
    g_timeout_notice_until = 0;
    if (g_countdown_label) lv_label_set_text(g_countdown_label, "");
    fprintf(stderr, "[armdeck-picker] countdown canceled trigger=%s\n",
            trigger ? trigger : "unknown");
}

static void update_countdown(void)
{
    Uint32 now = SDL_GetTicks();
    if (g_timeout_notice_until) {
        if ((Sint32)(now - g_timeout_notice_until) < 0) {
            show_timeout_notice();
            return;
        }
        g_timeout_notice_until = 0;
        g_countdown_last_second = -1;
    }

    if (g_timeout_seconds <= 0 || g_countdown_canceled) {
        if (g_countdown_label && lv_label_get_text(g_countdown_label)[0])
            lv_label_set_text(g_countdown_label, "");
        return;
    }
    if (!input_ready() || g_present_frames == 0) return;

    if (!g_countdown_active) {
        int def = resolve_default_session();
        if (def < 0) return;
        g_countdown_default = def;
        g_countdown_start_ms = now;
        g_countdown_last_second = g_timeout_seconds;
        g_countdown_active = true;
        if (g_countdown_label) {
            char text[256];
            snprintf(text, sizeof(text), "%d 秒后自动启动：%s",
                     g_timeout_seconds, g_sessions.items[def].name);
            lv_label_set_text(g_countdown_label, text);
        }
        fprintf(stderr,
                "[armdeck-picker] countdown start seconds=%d default=%s\n",
                g_timeout_seconds, g_sessions.items[def].id);
    }

    int remain = g_timeout_seconds - (int)((now - g_countdown_start_ms) / 1000);
    if (remain < 0) remain = 0;
    if (remain == g_countdown_last_second) return;

    g_countdown_last_second = remain;
    if (g_countdown_label) {
        char text[256];
        const char *name = g_countdown_default >= 0
                               ? g_sessions.items[g_countdown_default].name : "?";
        snprintf(text, sizeof(text), "%d 秒后自动启动：%s", remain, name);
        lv_label_set_text(g_countdown_label, text);
    }
    fprintf(stderr, "[armdeck-picker] countdown remaining=%d\n", remain);

    if (remain == 0) {
        const char *id = g_countdown_default >= 0
                             ? g_sessions.items[g_countdown_default].id : "?";
        fprintf(stderr, "[armdeck-picker] countdown expired default=%s\n", id);
        finish_with_session(g_countdown_default, "countdown-timeout");
    }
}

/* ── events / input devices ──────────────────────────────────────────────── */
static bool is_nav_up_key(SDL_Keycode key)
{
    return key == SDLK_UP || key == SDLK_w || key == SDLK_k;
}

static bool is_nav_down_key(SDL_Keycode key)
{
    return key == SDLK_DOWN || key == SDLK_s || key == SDLK_j;
}

static bool is_confirm_key(SDL_Keycode key)
{
    return key == SDLK_RETURN || key == SDLK_KP_ENTER ||
           key == SDLK_SPACE || key == SDLK_a;
}

static bool is_default_key(SDL_Keycode key)
{
    return key == SDLK_ESCAPE || key == SDLK_BACKSPACE || key == SDLK_b;
}

static void handle_key(SDL_KeyboardEvent *key)
{
    if (key->repeat && SDL_GetTicks() - g_last_nav_ms < NAV_REPEAT_MS) return;
    SDL_Keycode code = key->keysym.sym;
    char trigger[64];
    snprintf(trigger, sizeof(trigger), "key:%s", SDL_GetKeyName(code));

    if (is_nav_up_key(code)) {
        g_last_nav_ms = SDL_GetTicks();
        handle_nav(-1);
    } else if (is_nav_down_key(code)) {
        g_last_nav_ms = SDL_GetTicks();
        handle_nav(1);
    } else if (code == SDLK_LEFT || code == SDLK_RIGHT || code == SDLK_TAB) {
        switch_tab_relative(code == SDLK_LEFT ? -1 : 1, trigger);
    } else if (is_confirm_key(code)) {
        handle_enter(trigger);
    } else if (is_default_key(code)) {
        handle_default(trigger);
    } else if (code == SDLK_u) {
        toggle_user_menu(trigger);
    } else if (code == SDLK_t) {
        cycle_timeout(trigger);
    }
}

static void row_clicked_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    if (g_pointer_dragged || picker_scrolled_recently()) {
        fprintf(stderr, "[armdeck-picker] session click ignored after drag/scroll\n");
        return;
    }
    if (!input_ready()) {
        fprintf(stderr, "[armdeck-picker] ignoring pointer click during startup guard\n");
        return;
    }
    if (g_user_menu_open) {
        fprintf(stderr, "[armdeck-picker] session click ignored while user menu open\n");
        return;
    }
    int session = (int)(intptr_t)lv_event_get_user_data(e);
    for (int i = 0; i < g_visible_count; i++) {
        if (g_visible[i] != session) continue;
        set_focus(i, false);
        launch_focused("pointer-click");
        return;
    }
}

/* True when the device name suggests a platform, used for hint labels. */
static PadFamily family_from_name(const char *name)
{
    if (!name) return PAD_FAMILY_XBOX;
    if (strcasestr(name, "playstation") || strcasestr(name, "dualsense") ||
        strcasestr(name, "dualshock") || strcasestr(name, "sony"))
        return PAD_FAMILY_PS;
    if (strcasestr(name, "switch") || strcasestr(name, "nintendo") ||
        strcasestr(name, "joy-con") || strcasestr(name, "joycon"))
        return PAD_FAMILY_SWITCH;
    return PAD_FAMILY_XBOX;
}

static PadFamily family_from_type(SDL_GameControllerType type)
{
    switch (type) {
    case SDL_CONTROLLER_TYPE_PS3:
    case SDL_CONTROLLER_TYPE_PS4:
    case SDL_CONTROLLER_TYPE_PS5:
        return PAD_FAMILY_PS;
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO:
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT:
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT:
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR:
        return PAD_FAMILY_SWITCH;
    default:
        return PAD_FAMILY_XBOX;
    }
}

static const char *controller_type_name(SDL_GameControllerType type)
{
    switch (type) {
    case SDL_CONTROLLER_TYPE_XBOX360: return "xbox360";
    case SDL_CONTROLLER_TYPE_XBOXONE: return "xboxone";
    case SDL_CONTROLLER_TYPE_PS3: return "ps3";
    case SDL_CONTROLLER_TYPE_PS4: return "ps4";
    case SDL_CONTROLLER_TYPE_PS5: return "ps5";
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_PRO: return "switch-pro";
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_LEFT: return "joycon-left";
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_RIGHT: return "joycon-right";
    case SDL_CONTROLLER_TYPE_NINTENDO_SWITCH_JOYCON_PAIR: return "joycon-pair";
    default: return "unknown";
    }
}

#define MAX_CONTROLLERS 8
#define MAX_JOYSTICKS 8
static SDL_GameController *g_controllers[MAX_CONTROLLERS];
static int g_controller_count;
static SDL_Joystick *g_joysticks[MAX_JOYSTICKS];
static int g_joystick_count;
static Uint32 g_stick_next;
static Uint32 g_raw_stick_next;

static void recompute_pad_family(void)
{
    PadFamily family = PAD_FAMILY_XBOX;
    for (int i = 0; i < g_controller_count; i++) {
        SDL_GameControllerType type = SDL_GameControllerGetType(g_controllers[i]);
        PadFamily f = family_from_type(type);
        if (f != PAD_FAMILY_XBOX) {
            family = f;
            break;
        }
        family = f;
    }
    if (g_controller_count == 0) {
        for (int i = 0; i < g_joystick_count; i++)
            family = family_from_name(SDL_JoystickName(g_joysticks[i]));
    }
    if (family != g_pad_family) {
        g_pad_family = family;
        fprintf(stderr, "[armdeck-picker] pad family=%s\n",
                family == PAD_FAMILY_PS ? "playstation" :
                family == PAD_FAMILY_SWITCH ? "switch" : "xbox");
        update_footer();
    }
}

static bool controller_instance_open(SDL_JoystickID id)
{
    for (int i = 0; i < g_controller_count; i++) {
        SDL_Joystick *joy = SDL_GameControllerGetJoystick(g_controllers[i]);
        if (joy && SDL_JoystickInstanceID(joy) == id) return true;
    }
    return false;
}

static void add_controller(int device_index)
{
    if (g_controller_count >= MAX_CONTROLLERS) return;
    if (!SDL_IsGameController(device_index)) return;
    SDL_GameController *ctrl = SDL_GameControllerOpen(device_index);
    if (!ctrl) {
        fprintf(stderr, "[armdeck-picker] controller open failed index=%d: %s\n",
                device_index, SDL_GetError());
        return;
    }
    SDL_Joystick *joy = SDL_GameControllerGetJoystick(ctrl);
    SDL_JoystickID id = joy ? SDL_JoystickInstanceID(joy) : -1;
    if (controller_instance_open(id)) {
        SDL_GameControllerClose(ctrl);
        return;
    }
    g_controllers[g_controller_count++] = ctrl;
    SDL_GameControllerType type = SDL_GameControllerGetType(ctrl);
    fprintf(stderr,
            "[armdeck-picker] controller opened: %s type=%s(%d) instance=%d "
            "buttons=%d axes=%d\n",
            SDL_GameControllerName(ctrl), controller_type_name(type), (int)type,
            (int)id, SDL_JoystickNumButtons(joy), SDL_JoystickNumAxes(joy));
    recompute_pad_family();
}

static void remove_controller(SDL_JoystickID id)
{
    for (int i = 0; i < g_controller_count; i++) {
        SDL_Joystick *joy = SDL_GameControllerGetJoystick(g_controllers[i]);
        if (!joy || SDL_JoystickInstanceID(joy) != id) continue;
        fprintf(stderr, "[armdeck-picker] controller removed instance=%d\n", (int)id);
        SDL_GameControllerClose(g_controllers[i]);
        for (int j = i + 1; j < g_controller_count; j++)
            g_controllers[j - 1] = g_controllers[j];
        g_controller_count--;
        recompute_pad_family();
        return;
    }
}

static void add_joystick(int device_index)
{
    if (g_joystick_count >= MAX_JOYSTICKS) return;
    if (SDL_IsGameController(device_index)) return;
    SDL_Joystick *joy = SDL_JoystickOpen(device_index);
    if (!joy) {
        fprintf(stderr, "[armdeck-picker] joystick open failed index=%d: %s\n",
                device_index, SDL_GetError());
        return;
    }
    g_joysticks[g_joystick_count++] = joy;
    fprintf(stderr,
            "[armdeck-picker] joystick opened: %s instance=%d buttons=%d axes=%d "
            "hats=%d (raw fallback)\n",
            SDL_JoystickName(joy), (int)SDL_JoystickInstanceID(joy),
            SDL_JoystickNumButtons(joy), SDL_JoystickNumAxes(joy),
            SDL_JoystickNumHats(joy));
    recompute_pad_family();
}

static void remove_joystick(SDL_JoystickID id)
{
    for (int i = 0; i < g_joystick_count; i++) {
        if (SDL_JoystickInstanceID(g_joysticks[i]) != id) continue;
        fprintf(stderr, "[armdeck-picker] joystick removed instance=%d\n", (int)id);
        SDL_JoystickClose(g_joysticks[i]);
        for (int j = i + 1; j < g_joystick_count; j++)
            g_joysticks[j - 1] = g_joysticks[j];
        g_joystick_count--;
        recompute_pad_family();
        return;
    }
}

static void open_all_input_devices(void)
{
    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        if (SDL_IsGameController(i)) add_controller(i);
        else add_joystick(i);
    }
    fprintf(stderr, "[armdeck-picker] input devices: controllers=%d raw_joysticks=%d\n",
            g_controller_count, g_joystick_count);
}

extern char **environ;

static void power_action(const char *action, const char *trigger)
{
    const char *dry = getenv("TAIJI_PICKER_POWER_DRY_RUN");
    bool dry_run = dry && (strcmp(dry, "1") == 0 ||
                           strcasecmp(dry, "true") == 0 ||
                           strcasecmp(dry, "yes") == 0);
    fprintf(stderr,
            "[armdeck-picker] power action=%s trigger=%s dry_run=%d uid=%d\n",
            action, trigger ? trigger : "unknown", dry_run ? 1 : 0,
            (int)geteuid());
    if (dry_run) {
        fprintf(stderr, "[armdeck-picker] power dry-run: would run systemctl --no-block %s\n",
                action);
        return;
    }
    if (geteuid() != 0) {
        fprintf(stderr,
                "[armdeck-picker] power denied: picker is not root (uid=%d); "
                "not running systemctl %s\n",
                (int)geteuid(), action);
        return;
    }

    char *argv[] = { "systemctl", "--no-block", (char *)action, NULL };
    pid_t pid = -1;
    int rc = posix_spawn(&pid, "/usr/bin/systemctl", NULL, NULL, argv, environ);
    if (rc != 0) {
        fprintf(stderr, "[armdeck-picker] power spawn failed action=%s: %s\n",
                action, strerror(rc));
        return;
    }
    fprintf(stderr, "[armdeck-picker] power spawned action=%s pid=%ld\n",
            action, (long)pid);
}

static void handle_controller_button(SDL_ControllerButtonEvent *b)
{
    const char *name = SDL_GameControllerGetStringForButton(
        (SDL_GameControllerButton)b->button);
    char trigger[96];
    snprintf(trigger, sizeof(trigger), "gamepad:%s", name ? name : "?");

    switch (b->button) {
    case SDL_CONTROLLER_BUTTON_DPAD_UP:
        handle_nav(-1);
        break;
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
        handle_nav(1);
        break;
    case SDL_CONTROLLER_BUTTON_A: /* physical south = save default + start */
        handle_set_default(trigger);
        break;
    case SDL_CONTROLLER_BUTTON_B: /* physical east = start */
        handle_start(trigger);
        break;
    case SDL_CONTROLLER_BUTTON_START:
        power_action("poweroff", trigger);
        break;
    case SDL_CONTROLLER_BUTTON_BACK:
        power_action("reboot", trigger);
        break;
    case SDL_CONTROLLER_BUTTON_X: /* physical west */
        toggle_user_menu(trigger);
        break;
    case SDL_CONTROLLER_BUTTON_Y: /* physical north: cycle timeout */
        cycle_timeout(trigger);
        break;
    case SDL_CONTROLLER_BUTTON_LEFTSHOULDER:
        switch_tab_relative(-1, trigger);
        break;
    case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER:
        switch_tab_relative(1, trigger);
        break;
    default:
        break;
    }
}

static void handle_controller_axis(SDL_ControllerAxisEvent *axis)
{
    if (axis->axis != SDL_CONTROLLER_AXIS_LEFTY) return;
    int dir = axis->value <= -PAD_AXIS ? -1 :
              axis->value >= PAD_AXIS ? 1 : 0;
    if (dir == 0) {
        g_stick_dir = 0;
        return;
    }
    if (dir == g_stick_dir) return;
    g_stick_dir = dir;
    g_stick_next = SDL_GetTicks() + 380;
    if (input_ready()) handle_nav(dir);
}

static void handle_raw_button(Uint8 button)
{
    char trigger[64];
    snprintf(trigger, sizeof(trigger), "joystick:button%d", (int)button);
    switch (button) {
    case 0: handle_set_default(trigger); break;   /* south */
    case 1: handle_start(trigger); break;         /* east */
    case 2: toggle_user_menu(trigger); break;     /* west */
    case 3: cycle_timeout(trigger); break;        /* north */
    case 4: switch_tab_relative(-1, trigger); break;
    case 5: switch_tab_relative(1, trigger); break;
    case 6: power_action("reboot", trigger); break; /* select/back */
    case 7: power_action("poweroff", trigger); break; /* start */
    case 11: handle_nav(-1); break;               /* dpad up */
    case 12: handle_nav(1); break;                /* dpad down */
    default: break;
    }
}

static void handle_raw_axis(SDL_JoyAxisEvent *axis)
{
    /* Left stick Y is axis 1 on virtually all Linux gamepads. */
    if (axis->axis != 1) return;
    int dir = axis->value <= -PAD_AXIS ? -1 :
              axis->value >= PAD_AXIS ? 1 : 0;
    if (dir == 0) {
        g_raw_stick_dir = 0;
        return;
    }
    if (dir == g_raw_stick_dir) return;
    g_raw_stick_dir = dir;
    g_raw_stick_next = SDL_GetTicks() + 380;
    if (input_ready()) handle_nav(dir);
}

static void handle_raw_hat(Uint8 value)
{
    if (value & SDL_HAT_UP) handle_nav(-1);
    else if (value & SDL_HAT_DOWN) handle_nav(1);
}

static void poll_stick_repeat(void)
{
    if (!input_ready()) {
        g_stick_dir = 0;
        g_raw_stick_dir = 0;
        return;
    }
    Uint32 now = SDL_GetTicks();
    if (g_stick_dir && (Sint32)(now - g_stick_next) >= 0) {
        handle_nav(g_stick_dir);
        g_stick_next = now + 180;
    }
    if (g_raw_stick_dir && (Sint32)(now - g_raw_stick_next) >= 0) {
        handle_nav(g_raw_stick_dir);
        g_raw_stick_next = now + 180;
    }
}

static void handle_finger(SDL_TouchFingerEvent *f, bool down, bool motion)
{
    float x = f->x;
    float y = f->y;
    if (x >= 0.0f && x <= 1.0f && y >= 0.0f && y <= 1.0f) {
        x *= (float)g_phys_w;
        y *= (float)g_phys_h;
    }
    if (down)
        fprintf(stderr, "[armdeck-picker] finger down raw=%.3f,%.3f phys=%d,%d\n",
                f->x, f->y, (int)x, (int)y);
    else if (!motion)
        fprintf(stderr, "[armdeck-picker] finger up raw=%.3f,%.3f phys=%d,%d\n",
                f->x, f->y, (int)x, (int)y);
    set_pointer((int)x, (int)y, down || motion);
    if (!motion && !down) g_pointer_pressed = false;
}

static void log_controller_button(SDL_ControllerButtonEvent *b, bool down)
{
    const char *name = SDL_GameControllerGetStringForButton(
        (SDL_GameControllerButton)b->button);
    fprintf(stderr,
            "[armdeck-picker] controller-button which=%d button=%s(%d) %s\n",
            (int)b->which, name ? name : "?", b->button, down ? "down" : "up");
}

static void log_controller_axis(SDL_ControllerAxisEvent *a)
{
    const char *name = SDL_GameControllerGetStringForAxis(
        (SDL_GameControllerAxis)a->axis);
    fprintf(stderr,
            "[armdeck-picker] controller-axis which=%d axis=%s(%d) value=%d\n",
            (int)a->which, name ? name : "?", a->axis, a->value);
}

static void modal_key(SDL_KeyboardEvent *key)
{
    if (key->repeat && SDL_GetTicks() - g_last_nav_ms < NAV_REPEAT_MS) return;
    SDL_Keycode code = key->keysym.sym;
    char trigger[64];
    snprintf(trigger, sizeof(trigger), "key:%s", SDL_GetKeyName(code));
    if (is_nav_up_key(code)) {
        g_last_nav_ms = SDL_GetTicks();
        handle_nav(-1);
    } else if (is_nav_down_key(code)) {
        g_last_nav_ms = SDL_GetTicks();
        handle_nav(1);
    } else if (is_confirm_key(code)) {
        /* Enter/Space/keyboard A map to the physical east face button. */
        select_user(g_user_highlight, trigger);
    } else if (is_default_key(code)) {
        close_user_menu(trigger);
    } else {
        fprintf(stderr, "[armdeck-picker] user-menu modal ignored key=%s\n",
                SDL_GetKeyName(code));
    }
}

static void modal_controller_button(SDL_ControllerButtonEvent *b)
{
    const char *name = SDL_GameControllerGetStringForButton(
        (SDL_GameControllerButton)b->button);
    char trigger[96];
    snprintf(trigger, sizeof(trigger), "gamepad:%s", name ? name : "?");
    switch (b->button) {
    case SDL_CONTROLLER_BUTTON_DPAD_UP:
        handle_nav(-1);
        break;
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
        handle_nav(1);
        break;
    case SDL_CONTROLLER_BUTTON_B: /* physical east: select user */
        select_user(g_user_highlight, trigger);
        break;
    case SDL_CONTROLLER_BUTTON_A: /* physical south: close unchanged */
        close_user_menu(trigger);
        break;
    default:
        fprintf(stderr,
                "[armdeck-picker] user-menu modal ignored controller button=%s(%d)\n",
                name ? name : "?", b->button);
        break;
    }
}

static void modal_raw_button(Uint8 button)
{
    char trigger[64];
    snprintf(trigger, sizeof(trigger), "joystick:button%d", (int)button);
    switch (button) {
    case 11: handle_nav(-1); break;               /* dpad up */
    case 12: handle_nav(1); break;                /* dpad down */
    case 1: select_user(g_user_highlight, trigger); break; /* east */
    case 0: close_user_menu(trigger); break;      /* south */
    default:
        fprintf(stderr,
                "[armdeck-picker] user-menu modal ignored joystick button=%d\n",
                button);
        break;
    }
}

static void pump_events(void)
{
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
        case SDL_QUIT:
            fprintf(stderr, "[armdeck-picker] SDL_QUIT event\n");
            g_exit_code = g_exit_code ? g_exit_code : 3;
            g_running = false;
            break;
        case SDL_KEYDOWN:
            if (!input_ready()) {
                char what[96];
                snprintf(what, sizeof(what), "keydown %s",
                         SDL_GetKeyName(e.key.keysym.sym));
                log_startup_ignored(what);
                break;
            }
            if (g_user_menu_open) {
                modal_key(&e.key);
                break;
            }
            note_user_input("keyboard");
            handle_key(&e.key);
            break;
        case SDL_MOUSEMOTION:
            if (!input_ready()) break;
            if (!g_user_menu_open) note_user_input("mouse-motion");
            if (g_pointer_pressed || (e.motion.state & SDL_BUTTON_LMASK))
                set_pointer(e.motion.x, e.motion.y, true);
            else
                set_pointer(e.motion.x, e.motion.y, false);
            break;
        case SDL_MOUSEBUTTONDOWN:
            if (!input_ready()) {
                log_startup_ignored("mouse button down");
                break;
            }
            if (!g_user_menu_open) note_user_input("mouse-button");
            if (e.button.button == SDL_BUTTON_LEFT)
                set_pointer(e.button.x, e.button.y, true);
            break;
        case SDL_MOUSEBUTTONUP:
            if (!input_ready()) break;
            if (!g_user_menu_open) note_user_input("mouse-button");
            if (e.button.button == SDL_BUTTON_LEFT)
                set_pointer(e.button.x, e.button.y, false);
            break;
        case SDL_FINGERDOWN:
            if (!input_ready()) {
                log_startup_ignored("finger down");
                break;
            }
            if (!g_user_menu_open) note_user_input("touch");
            handle_finger(&e.tfinger, true, false);
            break;
        case SDL_FINGERMOTION:
            if (!input_ready()) break;
            if (!g_user_menu_open) note_user_input("touch");
            handle_finger(&e.tfinger, false, true);
            break;
        case SDL_FINGERUP:
            if (!input_ready()) break;
            handle_finger(&e.tfinger, false, false);
            break;
        case SDL_CONTROLLERBUTTONDOWN:
            log_controller_button(&e.cbutton, true);
            if (!input_ready()) {
                char what[96];
                const char *name = SDL_GameControllerGetStringForButton(
                    (SDL_GameControllerButton)e.cbutton.button);
                snprintf(what, sizeof(what), "controller button %s (%d)",
                         name ? name : "?", e.cbutton.button);
                log_startup_ignored(what);
                break;
            }
            if (g_user_menu_open) {
                modal_controller_button(&e.cbutton);
                break;
            }
            if (e.cbutton.button != SDL_CONTROLLER_BUTTON_Y)
                note_user_input("controller-button");
            handle_controller_button(&e.cbutton);
            break;
        case SDL_CONTROLLERBUTTONUP:
            log_controller_button(&e.cbutton, false);
            break;
        case SDL_CONTROLLERAXISMOTION:
            log_controller_axis(&e.caxis);
            if (!input_ready()) break;
            if (g_user_menu_open) {
                if (e.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY)
                    handle_controller_axis(&e.caxis);
                else
                    fprintf(stderr,
                            "[armdeck-picker] user-menu modal ignored axis=%d\n",
                            e.caxis.axis);
                break;
            }
            if (e.caxis.value <= -PAD_AXIS || e.caxis.value >= PAD_AXIS)
                note_user_input("controller-axis");
            handle_controller_axis(&e.caxis);
            break;
        case SDL_JOYBUTTONDOWN:
            fprintf(stderr,
                    "[armdeck-picker] joystick-button which=%d button=%d down\n",
                    (int)e.jbutton.which, e.jbutton.button);
            /* SDL emits raw joystick events for devices opened as game
             * controllers too; acting on both would move twice per press. */
            if (controller_instance_open(e.jbutton.which)) break;
            if (!input_ready()) {
                char what[96];
                snprintf(what, sizeof(what), "joystick button %d", e.jbutton.button);
                log_startup_ignored(what);
                break;
            }
            if (g_user_menu_open) {
                modal_raw_button(e.jbutton.button);
                break;
            }
            if (e.jbutton.button != 3)
                note_user_input("joystick-button");
            handle_raw_button(e.jbutton.button);
            break;
        case SDL_JOYBUTTONUP:
            fprintf(stderr,
                    "[armdeck-picker] joystick-button which=%d button=%d up\n",
                    (int)e.jbutton.which, e.jbutton.button);
            break;
        case SDL_JOYAXISMOTION:
            fprintf(stderr,
                    "[armdeck-picker] joystick-axis which=%d axis=%d value=%d\n",
                    (int)e.jaxis.which, e.jaxis.axis, e.jaxis.value);
            if (controller_instance_open(e.jaxis.which)) break;
            if (!input_ready()) break;
            if (g_user_menu_open) {
                if (e.jaxis.axis == 1)
                    handle_raw_axis(&e.jaxis);
                break;
            }
            if (e.jaxis.value <= -PAD_AXIS || e.jaxis.value >= PAD_AXIS)
                note_user_input("joystick-axis");
            handle_raw_axis(&e.jaxis);
            break;
        case SDL_JOYHATMOTION:
            fprintf(stderr,
                    "[armdeck-picker] joystick-hat which=%d hat=%d value=%d\n",
                    (int)e.jhat.which, e.jhat.hat, e.jhat.value);
            if (controller_instance_open(e.jhat.which)) break;
            if (!input_ready()) break;
            if (g_user_menu_open) {
                handle_raw_hat(e.jhat.value);
                break;
            }
            if (e.jhat.value != SDL_HAT_CENTERED)
                note_user_input("joystick-hat");
            handle_raw_hat(e.jhat.value);
            break;
        case SDL_CONTROLLERDEVICEADDED:
            add_controller(e.cdevice.which);
            break;
        case SDL_CONTROLLERDEVICEREMOVED:
            remove_controller(e.cdevice.which);
            break;
        case SDL_JOYDEVICEADDED:
            if (!SDL_IsGameController(e.jdevice.which))
                add_joystick(e.jdevice.which);
            break;
        case SDL_JOYDEVICEREMOVED:
            remove_joystick(e.jdevice.which);
            break;
        default:
            break;
        }
    }
}

/* ── main ─────────────────────────────────────────────────────────────────── */
static void teardown(void)
{
    for (int i = 0; i < g_controller_count; i++)
        SDL_GameControllerClose(g_controllers[i]);
    for (int i = 0; i < g_joystick_count; i++)
        SDL_JoystickClose(g_joysticks[i]);
    if (g_tex) SDL_DestroyTexture(g_tex);
    if (g_ren) SDL_DestroyRenderer(g_ren);
    if (g_win) SDL_DestroyWindow(g_win);
    free(g_draw_buf);
    free(g_phys_buf);
    free(g_shot_path);
    free(g_rows);
    free(g_visible);
    picker_user_list_free(&g_users);
    free(g_user);
    free(g_saved_default);
    free(g_font_data);
    session_list_free(&g_sessions);
    if (SDL_WasInit(SDL_INIT_VIDEO)) SDL_Quit();
}

static bool env_truthy(const char *name)
{
    const char *v = getenv(name);
    return v && *v && strcmp(v, "0") != 0 && strcasecmp(v, "false") != 0;
}

/* Diagnostic: surface stale presses that arrive while KMSDRM is starting. */
static void log_initial_input_state(void)
{
    SDL_PumpEvents();
    const Uint8 *keys = SDL_GetKeyboardState(NULL);
    int pressed = 0;
    for (int i = 0; i < SDL_NUM_SCANCODES; i++) {
        if (!keys[i]) continue;
        fprintf(stderr, "[armdeck-picker] initial keyboard state: %s pressed\n",
                SDL_GetScancodeName((SDL_Scancode)i));
        pressed++;
        if (pressed >= 8) break;
    }
    if (!pressed)
        fprintf(stderr, "[armdeck-picker] initial keyboard state: none pressed\n");

    int pad_pressed = 0;
    for (int c = 0; c < g_controller_count; c++) {
        for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; b++) {
            if (!SDL_GameControllerGetButton(g_controllers[c],
                                             (SDL_GameControllerButton)b))
                continue;
            fprintf(stderr, "[armdeck-picker] initial gamepad[%d] state: %s pressed\n",
                    c, SDL_GameControllerGetStringForButton(
                           (SDL_GameControllerButton)b));
            pad_pressed++;
        }
    }
    if (!pad_pressed)
        fprintf(stderr, "[armdeck-picker] initial gamepad state: none pressed\n");

    for (int j = 0; j < g_joystick_count; j++) {
        int buttons = SDL_JoystickNumButtons(g_joysticks[j]);
        for (int b = 0; b < buttons && b < 32; b++) {
            if (SDL_JoystickGetButton(g_joysticks[j], b))
                fprintf(stderr,
                        "[armdeck-picker] initial joystick[%d] button %d pressed\n",
                        j, b);
        }
    }
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    /* Earliest possible userspace marker.  journald can be unavailable or the
     * process can die before the first stderr write; /dev/kmsg survives both
     * and tells us whether the dynamic loader reached main() at all. */
    int kmsg = open("/dev/kmsg", O_WRONLY | O_CLOEXEC);
    if (kmsg >= 0) {
        char line[96];
        int n = snprintf(line, sizeof(line),
                         "[armdeck-picker] main entered pid=%d\n", (int)getpid());
        if (n > 0)
            (void)!write(kmsg, line, (size_t)n);
        close(kmsg);
    }

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);

    SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0");
    /* Force physical-position face buttons on every pad. Without this SDL
     * follows the printed A/B/X/Y labels on Nintendo controllers, which swaps
     * south/east/west/top relative to our positional actions. */
    SDL_SetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS, "0");
    fprintf(stderr,
            "[armdeck-picker] controller button labels hint=%s (0=physical positions)\n",
            SDL_GetHint(SDL_HINT_GAMECONTROLLER_USE_BUTTON_LABELS));
    /* Keep our SIGINT/SIGTERM handlers; SDL must not turn them into SDL_QUIT. */
    SDL_SetHint(SDL_HINT_NO_SIGNAL_HANDLERS, "1");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER | SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "[armdeck-picker] SDL init failed: %s\n", SDL_GetError());
        return 3;
    }
    SDL_GameControllerEventState(SDL_ENABLE);
    /* No cursor: on KMSDRM a black primary plane plus a visible cursor looks
     * like a working window but hides presentation failures. */
    SDL_ShowCursor(SDL_DISABLE);

    g_windowed = env_truthy("TAIJI_PICKER_WINDOWED");
    g_present_test = env_truthy("TAIJI_PICKER_PRESENT_TEST");

    int want_w = 1280, want_h = 720;
    Uint32 win_flags = SDL_WINDOW_SHOWN;
    if (g_windowed) {
        win_flags |= SDL_WINDOW_RESIZABLE;
        const char *size_env = getenv("TAIJI_PICKER_SIZE");
        if (size_env && *size_env) {
            int sw = 0, sh = 0;
            if (sscanf(size_env, "%dx%d", &sw, &sh) == 2 &&
                sw >= 320 && sh >= 240 && sw <= 8192 && sh <= 8192) {
                want_w = sw;
                want_h = sh;
                fprintf(stderr, "[armdeck-picker] TAIJI_PICKER_SIZE=%dx%d\n",
                        want_w, want_h);
            } else {
                fprintf(stderr,
                        "[armdeck-picker] ignoring invalid TAIJI_PICKER_SIZE=%s\n",
                        size_env);
            }
        }
    } else {
        SDL_DisplayMode mode;
        if (SDL_GetDesktopDisplayMode(0, &mode) == 0 &&
            mode.w > 0 && mode.h > 0) {
            want_w = mode.w;
            want_h = mode.h;
        }
        win_flags |= SDL_WINDOW_FULLSCREEN_DESKTOP;
    }

    g_win = SDL_CreateWindow("ArmDeck Session Picker",
                             SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED,
                             want_w, want_h, win_flags);
    if (!g_win) {
        fprintf(stderr, "[armdeck-picker] SDL_CreateWindow: %s\n", SDL_GetError());
        teardown();
        return 3;
    }

    if (!create_display_backend(g_win)) {
        fprintf(stderr, "[armdeck-picker] display backend failed: %s\n", SDL_GetError());
        teardown();
        return 3;
    }

    Uint32 actual_flags = SDL_GetWindowFlags(g_win);
    SDL_DisplayMode desktop_mode;
    bool desktop_sized = false;
    if (SDL_GetDesktopDisplayMode(0, &desktop_mode) == 0)
        desktop_sized = g_phys_w == desktop_mode.w && g_phys_h == desktop_mode.h;
    /* sdl2-compat/SDL3 may not report the desktop-fullscreen bit, but the
     * window still covers the display. Treat an exact mode-sized window as
     * fullscreen when the windowed override is absent. */
    bool fullscreen = (actual_flags & (SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP)) != 0 ||
                      (!g_windowed && desktop_sized);
    fprintf(stderr,
            "[armdeck-picker] display physical=%dx%d logical=%dx%d rotation=%d "
            "fullscreen=%d windowed_env=%d flags=0x%08x driver=%s\n",
            g_phys_w, g_phys_h, g_w, g_h, g_rotation,
            fullscreen ? 1 : 0, g_windowed ? 1 : 0,
            (unsigned)actual_flags,
            SDL_GetCurrentVideoDriver() ? SDL_GetCurrentVideoDriver() : "?");

    const char *shot = getenv("TAIJI_PICKER_SHOT");
    if (shot && *shot) {
        g_shot_path = strdup(shot);
        fprintf(stderr, "[armdeck-picker] screenshot hook: %s\n", g_shot_path);
    }

    if (g_present_test) {
        fprintf(stderr,
                "[armdeck-picker] present test mode: solid background + moving bars\n");
        while (g_running) {
            SDL_Event e;
            while (SDL_PollEvent(&e)) {
                if (e.type == SDL_QUIT) g_running = false;
                else if (e.type == SDL_KEYDOWN && e.key.keysym.sym == SDLK_ESCAPE)
                    g_running = false;
            }
            present_test_frame();
            SDL_Delay(16);
        }
        teardown();
        return 0;
    }

    load_font();

    session_list_discover(&g_sessions);
    g_user = picker_target_user();
    /* Read Taiji's ui_scale_auto/ui_scale before creating fonts and the UI. */
    picker_load_ui_scale(g_user);
    load_theme_fonts();
    g_saved_default = picker_read_default_session();
    g_timeout_seconds = picker_config_timeout();
    fprintf(stderr,
            "[armdeck-picker] user=%s sessions=%d saved_default=%s timeout=%d\n",
            g_user ? g_user : "?", g_sessions.count,
            g_saved_default ? g_saved_default : "(none)", g_timeout_seconds);

    if (g_sessions.count == 0) {
        build_error_ui();
        g_ui_built = true;
        g_input_enable_at = SDL_GetTicks() + input_guard_ms();
        g_exit_code = 2;
        /* No sessions: keep the error screen visible. Do not auto-exit and do
         * not run a countdown. A key press exits with status 2. */
        while (g_running) {
            pump_events();
            poll_stick_repeat();
            lv_timer_handler();
            present_frame();
            SDL_Delay(16);
        }
        fprintf(stderr, "[armdeck-picker] exiting code=%d signal=%d\n",
                g_exit_code, (int)g_signal_received);
        teardown();
        return 2;
    }

    build_picker_ui();
    open_all_input_devices();

    /* Drain and ignore everything that arrived while the mode/UI was being
     * prepared. No session may be confirmed before this window expires. */
    g_input_enable_at = SDL_GetTicks() + input_guard_ms();
    fprintf(stderr,
            "[armdeck-picker] startup input guard: %u ms; no launch before it expires\n",
            input_guard_ms());
    log_initial_input_state();

    g_ui_built = true;
    g_present_dirty = true;
    lv_obj_invalidate(lv_screen_active());

    while (g_running) {
        pump_events();
        if (!g_running) break;
        poll_stick_repeat();
        lv_timer_handler();
        present_frame(); /* every frame, not only on LVGL flush */
        update_countdown();
        SDL_Delay(16);
    }

    fprintf(stderr, "[armdeck-picker] exiting code=%d signal=%d reason=%s\n",
            g_exit_code, (int)g_signal_received,
            g_signal_received ? "signal" :
                (g_exit_code == 0 ? "session-selected" :
                 g_exit_code == 1 ? "write-failed" :
                 g_exit_code == 2 ? "no-sessions" : "sdl-quit-or-error"));
    int code = g_exit_code;
    teardown();
    return code;
}

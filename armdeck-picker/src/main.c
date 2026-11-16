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
#include <setjmp.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#include <png.h>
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
#define AXIS_RELEASE 8000

typedef struct {
    lv_obj_t *row;
    lv_obj_t *name;
    lv_obj_t *comment;
    lv_obj_t *badge;
} RowWidgets;

static SDL_Window *g_win;
static SDL_Renderer *g_ren;
static SDL_Texture *g_tex;
static SDL_GameController *g_pad;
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
static int g_selected;
static char *g_user;

/* Gamepad repeat/latch state. */
static bool g_axis_latched;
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
    float scale = (float)g_h / 720.0f;
    if (scale < 0.85f) scale = 0.85f;
    if (scale > 2.20f) scale = 2.20f;
    int base[] = {12, 14, 17, 21, 28, 38, 52};
    lv_font_t **out[] = {&FONT_XS, &FONT_SM, &FONT_MD, &FONT_LG, &FONT_XL, &FONT_XXL, &FONT_HERO};
    for (int i = 0; i < 7; i++)
        *out[i] = make_font((int)((float)base[i] * scale + 0.5f));
}

static lv_color_t color_hex(uint32_t rgb)
{
    return lv_color_hex(rgb & 0xFFFFFFu);
}

static int scaled(int px)
{
    float s = (float)g_h / 720.0f;
    if (s < 0.85f) s = 0.85f;
    if (s > 2.20f) s = 2.20f;
    return (int)((float)px * s + 0.5f);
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
    if (pressed && !g_pointer_pressed) g_pointer_latched = true;
    g_pointer_pressed = pressed;
    g_pointer_valid = true;
}

static void open_first_gamepad(void)
{
    for (int i = 0; i < SDL_NumJoysticks(); i++) {
        if (!SDL_IsGameController(i)) continue;
        g_pad = SDL_GameControllerOpen(i);
        if (g_pad) {
            fprintf(stderr, "[armdeck-picker] gamepad: %s\n",
                    SDL_GameControllerName(g_pad));
            return;
        }
    }
}

/* ── UI ───────────────────────────────────────────────────────────────────── */
static lv_obj_t *g_list;
static lv_obj_t *g_status;

static void refresh_row_styles(void)
{
    if (!g_rows) return;
    for (int i = 0; i < g_sessions.count; i++) {
        RowWidgets *r = &g_rows[i];
        bool selected = (i == g_selected);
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

static void select_index(int index, bool animate)
{
    if (index < 0) index = 0;
    if (index >= g_sessions.count) index = g_sessions.count - 1;
    if (index < 0) return;
    bool changed = index != g_selected;
    g_selected = index;
    refresh_row_styles();
    if (changed && g_rows && g_rows[index].row) {
        lv_obj_scroll_to_view(g_rows[index].row,
                              animate ? LV_ANIM_ON : LV_ANIM_OFF);
    }
    fprintf(stderr, "[armdeck-picker] selected %d %s\n", index,
            g_sessions.items[index].id);
}

static void finish_with_session(int index, const char *trigger)
{
    if (index < 0 || index >= g_sessions.count) {
        g_exit_code = 2;
        g_running = false;
        return;
    }
    Session *s = &g_sessions.items[index];
    fprintf(stderr, "[armdeck-picker] confirm trigger=%s index=%d id=%s\n",
            trigger ? trigger : "unknown", index, s->id);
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

static void launch_selected(const char *trigger)
{
    if (!input_ready()) {
        fprintf(stderr, "[armdeck-picker] ignoring confirm during startup guard (%s)\n",
                trigger ? trigger : "unknown");
        return;
    }
    finish_with_session(g_selected, trigger);
}

static void choose_default(const char *trigger)
{
    if (!input_ready()) {
        fprintf(stderr, "[armdeck-picker] ignoring default during startup guard (%s)\n",
                trigger ? trigger : "unknown");
        return;
    }
    int idx = session_list_default_index(&g_sessions);
    if (idx < 0) {
        g_exit_code = 2;
        g_running = false;
        return;
    }
    select_index(idx, true);
    finish_with_session(idx, trigger);
}

static void nav_step(int delta)
{
    if (g_sessions.count <= 0) return;
    int idx = g_selected + delta;
    if (idx < 0) idx = 0;
    if (idx >= g_sessions.count) idx = g_sessions.count - 1;
    select_index(idx, true);
}

static void row_clicked_cb(lv_event_t *e)
{
    if (lv_event_get_code(e) != LV_EVENT_CLICKED) return;
    int idx = (int)(intptr_t)lv_event_get_user_data(e);
    if (!input_ready()) {
        fprintf(stderr, "[armdeck-picker] ignoring pointer click during startup guard\n");
        return;
    }
    select_index(idx, false);
    /* A click/tap on a row is an explicit confirmation, not just a highlight. */
    launch_selected("pointer-click");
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
    lv_obj_t *scr = make_root();
    int pad = scaled(52);
    int title_y = scaled(46);

    lv_obj_t *title = lv_label_create(scr);
    lv_label_set_text(title, "选择桌面会话");
    lv_obj_set_style_text_font(title, FONT_HERO, 0);
    lv_obj_set_style_text_color(title, color_hex(COL_TEXT), 0);
    lv_obj_set_pos(title, pad, title_y);

    int title_h = lv_font_get_line_height(FONT_HERO);
    lv_obj_t *underline = lv_obj_create(scr);
    lv_obj_remove_style_all(underline);
    lv_obj_set_size(underline, scaled(92), scaled(5));
    lv_obj_set_style_radius(underline, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(underline, color_hex(COL_ACCENT), 0);
    lv_obj_set_style_bg_opa(underline, LV_OPA_COVER, 0);
    lv_obj_set_pos(underline, pad, title_y + title_h + scaled(10));

    lv_obj_t *subtitle = lv_label_create(scr);
    char *sub = NULL;
    if (asprintf(&sub, "登录用户：%s", g_user ? g_user : "") < 0) sub = NULL;
    lv_label_set_text(subtitle, sub ? sub : "登录用户：");
    free(sub);
    lv_obj_set_style_text_font(subtitle, FONT_LG, 0);
    lv_obj_set_style_text_color(subtitle, color_hex(COL_TEXT2), 0);
    int sub_y = title_y + title_h + scaled(24);
    lv_obj_set_pos(subtitle, pad, sub_y);

    int sub_h = lv_font_get_line_height(FONT_LG);
    int footer_h = lv_font_get_line_height(FONT_MD) + scaled(14);
    int list_y = sub_y + sub_h + scaled(26);
    int list_h = g_h - list_y - footer_h - pad;
    if (list_h < scaled(120)) list_h = scaled(120);

    lv_obj_t *list = lv_obj_create(scr);
    lv_obj_remove_style_all(list);
    lv_obj_set_pos(list, pad, list_y);
    lv_obj_set_size(list, g_w - pad * 2, list_h);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_pad_row(list, scaled(12), 0);
    lv_obj_set_flex_flow(list, LV_FLEX_FLOW_COLUMN);
    lv_obj_set_flex_align(list, LV_FLEX_ALIGN_START, LV_FLEX_ALIGN_START,
                          LV_FLEX_ALIGN_START);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(list, LV_SCROLLBAR_MODE_AUTO);
    lv_obj_set_style_width(list, scaled(4), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_color(list, color_hex(COL_BORDER), LV_PART_SCROLLBAR);
    lv_obj_set_style_bg_opa(list, LV_OPA_COVER, LV_PART_SCROLLBAR);
    g_list = list;

    int row_h = g_h * 92 / 1000;
    if (row_h < scaled(58)) row_h = scaled(58);
    if (row_h > scaled(104)) row_h = scaled(104);

    g_rows = calloc((size_t)g_sessions.count, sizeof(*g_rows));

    for (int i = 0; i < g_sessions.count; i++) {
        Session *s = &g_sessions.items[i];
        lv_obj_t *row = lv_obj_create(list);
        lv_obj_remove_style_all(row);
        lv_obj_set_width(row, lv_pct(100));
        lv_obj_set_height(row, row_h);
        lv_obj_set_style_radius(row, scaled(18), 0);
        lv_obj_set_style_pad_hor(row, scaled(22), 0);
        lv_obj_set_style_pad_ver(row, scaled(10), 0);
        lv_obj_remove_flag(row, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_flex_flow(row, LV_FLEX_FLOW_ROW);
        lv_obj_set_flex_align(row, LV_FLEX_ALIGN_SPACE_BETWEEN,
                              LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        lv_obj_add_event_cb(row, row_clicked_cb, LV_EVENT_CLICKED,
                            (void *)(intptr_t)i);

        lv_obj_t *left = lv_obj_create(row);
        lv_obj_remove_style_all(left);
        lv_obj_set_width(left, lv_pct(76));
        lv_obj_set_height(left, LV_SIZE_CONTENT);
        lv_obj_set_flex_flow(left, LV_FLEX_FLOW_COLUMN);
        lv_obj_set_flex_align(left, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_START,
                              LV_FLEX_ALIGN_START);
        lv_obj_set_style_pad_row(left, scaled(3), 0);
        lv_obj_remove_flag(left, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(left, LV_OBJ_FLAG_CLICKABLE);

        lv_obj_t *name = lv_label_create(left);
        lv_label_set_text(name, s->name);
        lv_obj_set_width(name, lv_pct(100));
        lv_label_set_long_mode(name, LV_LABEL_LONG_MODE_DOTS);
        lv_obj_set_style_text_font(name, FONT_XL, 0);
        lv_obj_set_style_text_color(name, color_hex(COL_TEXT), 0);

        lv_obj_t *comment = NULL;
        if (s->comment[0]) {
            comment = lv_label_create(left);
            lv_label_set_text(comment, s->comment);
            lv_obj_set_width(comment, lv_pct(100));
            lv_label_set_long_mode(comment, LV_LABEL_LONG_MODE_DOTS);
            lv_obj_set_style_text_font(comment, FONT_SM, 0);
            lv_obj_set_style_text_color(comment, color_hex(COL_TEXT3), 0);
        }

        lv_obj_t *badge = lv_label_create(row);
        lv_label_set_text(badge, session_type_name(s->type));
        lv_obj_set_style_text_font(badge, FONT_SM, 0);
        lv_obj_set_style_text_color(badge,
            color_hex(s->type == SESSION_TYPE_WAYLAND ? COL_ACCENT2 : COL_WARNING), 0);
        lv_obj_set_style_bg_color(badge, color_hex(COL_ELEVATED), 0);
        lv_obj_set_style_bg_opa(badge, LV_OPA_COVER, 0);
        lv_obj_set_style_radius(badge, scaled(9), 0);
        lv_obj_set_style_pad_hor(badge, scaled(12), 0);
        lv_obj_set_style_pad_ver(badge, scaled(5), 0);

        g_rows[i].row = row;
        g_rows[i].name = name;
        g_rows[i].comment = comment;
        g_rows[i].badge = badge;

        char *meta = NULL;
        if (asprintf(&meta, "session[%d] id=%s type=%s name=%s path=%s",
                     i, s->id, session_type_name(s->type), s->name, s->path) >= 0) {
            fprintf(stderr, "[armdeck-picker] %s\n", meta);
            free(meta);
        }
    }

    g_status = lv_label_create(scr);
    lv_label_set_text(g_status, "上下 选择   A/Enter 启动   B/Esc 使用默认");
    lv_obj_set_style_text_font(g_status, FONT_MD, 0);
    lv_obj_set_style_text_color(g_status, color_hex(COL_TEXT3), 0);
    lv_obj_align(g_status, LV_ALIGN_BOTTOM_MID, 0, -scaled(26));

    g_pointer = lv_indev_create();
    lv_indev_set_type(g_pointer, LV_INDEV_TYPE_POINTER);
    lv_indev_set_read_cb(g_pointer, pointer_read_cb);

    g_selected = session_list_default_index(&g_sessions);
    if (g_selected < 0) g_selected = 0;
    refresh_row_styles();
    select_index(g_selected, false);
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

/* ── events ───────────────────────────────────────────────────────────────── */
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
    if (g_sessions.count <= 0) {
        g_running = false;
        g_exit_code = 2;
        return;
    }
    if (key->repeat && SDL_GetTicks() - g_last_nav_ms < NAV_REPEAT_MS) return;
    SDL_Keycode code = key->keysym.sym;
    if (is_nav_up_key(code)) {
        g_last_nav_ms = SDL_GetTicks();
        nav_step(-1);
    } else if (is_nav_down_key(code)) {
        g_last_nav_ms = SDL_GetTicks();
        nav_step(1);
    } else if (is_confirm_key(code)) {
        char trigger[64];
        snprintf(trigger, sizeof(trigger), "key:%s", SDL_GetKeyName(code));
        launch_selected(trigger);
    } else if (is_default_key(code)) {
        char trigger[64];
        snprintf(trigger, sizeof(trigger), "key:%s", SDL_GetKeyName(code));
        choose_default(trigger);
    }
}

static void handle_controller_button(SDL_ControllerButtonEvent *b)
{
    if (g_sessions.count <= 0) {
        g_running = false;
        g_exit_code = 2;
        return;
    }
    switch (b->button) {
    case SDL_CONTROLLER_BUTTON_DPAD_UP:
        nav_step(-1);
        break;
    case SDL_CONTROLLER_BUTTON_DPAD_DOWN:
        nav_step(1);
        break;
    case SDL_CONTROLLER_BUTTON_A:
    case SDL_CONTROLLER_BUTTON_START: {
        char trigger[64];
        snprintf(trigger, sizeof(trigger), "gamepad:%s",
                 SDL_GameControllerGetStringForButton((SDL_GameControllerButton)b->button));
        launch_selected(trigger);
        break;
    }
    case SDL_CONTROLLER_BUTTON_B:
    case SDL_CONTROLLER_BUTTON_BACK: {
        char trigger[64];
        snprintf(trigger, sizeof(trigger), "gamepad:%s",
                 SDL_GameControllerGetStringForButton((SDL_GameControllerButton)b->button));
        choose_default(trigger);
        break;
    }
    default:
        break;
    }
}

static void handle_hat(SDL_JoyHatEvent *hat)
{
    if (hat->value & SDL_HAT_UP) nav_step(-1);
    else if (hat->value & SDL_HAT_DOWN) nav_step(1);
}

static void handle_axis(SDL_ControllerAxisEvent *axis)
{
    if (axis->axis != SDL_CONTROLLER_AXIS_LEFTY) return;
    int v = axis->value;
    if (v > -AXIS_RELEASE && v < AXIS_RELEASE) {
        g_axis_latched = false;
        return;
    }
    if (g_axis_latched) return;
    g_axis_latched = true;
    if (v <= -PAD_AXIS) nav_step(-1);
    else if (v >= PAD_AXIS) nav_step(1);
}

static void handle_finger(SDL_TouchFingerEvent *f, bool down, bool motion)
{
    float x = f->x;
    float y = f->y;
    if (x >= 0.0f && x <= 1.0f && y >= 0.0f && y <= 1.0f) {
        x *= (float)g_phys_w;
        y *= (float)g_phys_h;
    }
    set_pointer((int)x, (int)y, down || motion);
    if (!motion && !down) g_pointer_pressed = false;
}

static void pump_events(void)
{
    SDL_Event e;
    while (SDL_PollEvent(&e)) {
        switch (e.type) {
        case SDL_QUIT:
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
            handle_key(&e.key);
            break;
        case SDL_MOUSEMOTION:
            if (!input_ready()) break;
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
            if (e.button.button == SDL_BUTTON_LEFT)
                set_pointer(e.button.x, e.button.y, true);
            break;
        case SDL_MOUSEBUTTONUP:
            if (!input_ready()) break;
            if (e.button.button == SDL_BUTTON_LEFT)
                set_pointer(e.button.x, e.button.y, false);
            break;
        case SDL_FINGERDOWN:
            if (!input_ready()) {
                log_startup_ignored("finger down");
                break;
            }
            handle_finger(&e.tfinger, true, false);
            break;
        case SDL_FINGERMOTION:
            if (!input_ready()) break;
            handle_finger(&e.tfinger, false, true);
            break;
        case SDL_FINGERUP:
            if (!input_ready()) break;
            handle_finger(&e.tfinger, false, false);
            break;
        case SDL_CONTROLLERBUTTONDOWN:
            if (!input_ready()) {
                char what[96];
                snprintf(what, sizeof(what), "controller button %s (%d)",
                         SDL_GameControllerGetStringForButton(
                             (SDL_GameControllerButton)e.cbutton.button),
                         e.cbutton.button);
                log_startup_ignored(what);
                break;
            }
            handle_controller_button(&e.cbutton);
            break;
        case SDL_CONTROLLERAXISMOTION:
            if (!input_ready()) break;
            handle_axis(&e.caxis);
            break;
        case SDL_JOYHATMOTION:
            if (!input_ready()) break;
            handle_hat(&e.jhat);
            break;
        case SDL_CONTROLLERDEVICEADDED:
            if (!g_pad) {
                g_pad = SDL_GameControllerOpen(e.cdevice.which);
                if (g_pad)
                    fprintf(stderr, "[armdeck-picker] gamepad: %s\n",
                            SDL_GameControllerName(g_pad));
            }
            break;
        case SDL_CONTROLLERDEVICEREMOVED:
            if (g_pad) {
                SDL_Joystick *joy = SDL_GameControllerGetJoystick(g_pad);
                if (joy && SDL_JoystickInstanceID(joy) == e.cdevice.which) {
                    SDL_GameControllerClose(g_pad);
                    g_pad = NULL;
                    open_first_gamepad();
                }
            }
            break;
        default:
            break;
        }
    }
}

/* ── main ─────────────────────────────────────────────────────────────────── */
static void teardown(void)
{
    if (g_pad) SDL_GameControllerClose(g_pad);
    if (g_tex) SDL_DestroyTexture(g_tex);
    if (g_ren) SDL_DestroyRenderer(g_ren);
    if (g_win) SDL_DestroyWindow(g_win);
    free(g_draw_buf);
    free(g_phys_buf);
    free(g_shot_path);
    free(g_rows);
    free(g_user);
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

    if (g_pad) {
        int pad_pressed = 0;
        for (int b = 0; b < SDL_CONTROLLER_BUTTON_MAX; b++) {
            if (!SDL_GameControllerGetButton(g_pad, (SDL_GameControllerButton)b)) continue;
            fprintf(stderr, "[armdeck-picker] initial gamepad state: %s pressed\n",
                    SDL_GameControllerGetStringForButton((SDL_GameControllerButton)b));
            pad_pressed++;
        }
        if (!pad_pressed)
            fprintf(stderr, "[armdeck-picker] initial gamepad state: none pressed\n");
    }
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);

    SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0");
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
    load_theme_fonts();

    session_list_discover(&g_sessions);
    g_user = picker_target_user();
    fprintf(stderr, "[armdeck-picker] user=%s sessions=%d\n",
            g_user ? g_user : "?", g_sessions.count);

    if (g_sessions.count == 0) {
        build_error_ui();
        g_ui_built = true;
        g_input_enable_at = SDL_GetTicks() + input_guard_ms();
        Uint32 deadline = SDL_GetTicks() + ERROR_AUTO_EXIT_MS;
        g_exit_code = 2;
        while (g_running && SDL_GetTicks() < deadline) {
            pump_events();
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
    open_first_gamepad();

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
        lv_timer_handler();
        present_frame(); /* every frame, not only on LVGL flush */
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

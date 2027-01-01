// SPDX-License-Identifier: GPL-3.0-or-later
/* Taiji control-centre overlay.
 *
 * A separate layer-shell client, like taiji-osd.  The compositor blurs the
 * live scene behind this surface (namespace taiji-control); this client draws
 * the cards, the power/volume detail panes, icons, text and rim highlights.
 * It never captures the screen and never touches the main app's page.
 *
 * The main app owns all state and key handling.  It sends a structured state
 * datagram to control.sock on every change.  This client renders that state and
 * sends semantic tap commands back to control-cmd.sock, so touch works without
 * duplicating the whole input state machine here.
 */
#define _GNU_SOURCE
#include "protocol/wlr-layer-shell-unstable-v1-client-protocol.h"
#ifdef __linux__
#include <malloc.h>
#endif
#include "src/libs/tiny_ttf/lv_tiny_ttf.h"

#include <errno.h>
#include <fcntl.h>
#include <lvgl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <linux/memfd.h>
#include <time.h>
#include <unistd.h>
#include <wayland-client.h>

#include "ui_kit.h"
#include "config.h"
#include "theme.h"
#include "theme_auto.h"
#include "pad_hints.h"
#include "i18n.h"

#define CTRL_W 1040
#define CTRL_H 740
#define CTRL_MARGIN 24
#define CTRL_ROWS 6
#define CTRL_LIST_MAX 24
#define CTRL_LIST_ROW_H 85
#define CTRL_CARD_X 28
#define CTRL_CARD_Y 100
#define CTRL_CARD_W 300
#define CTRL_CARD_H 128
#define CTRL_CARD_GAP 16
#define CTRL_PANE_X 352
#define CTRL_PANE_Y 100
#define CTRL_PANE_W 660
#define CTRL_PANE_H 610

/* Layout-aware override: new home layouts use a flat Switch-style full-screen
 * sidebar layout.  These are design units (multiplied by SC()). */
static bool g_flat;
static bool g_iisu;
static bool g_layout_changed;
static int g_glass_opacity = 70;
static int g_glass_tint = 0;
static int g_bg_dim = 40;
static bool g_glass_outline = true;
static int g_focus_gradient = 4;
static uint32_t g_focus_c1 = 0x63D8FF;
static uint32_t g_focus_c2 = 0xB27BFF;
static bool g_focus_rainbow = false;
static int g_pane_x = CTRL_PANE_X;
static int g_pane_y = CTRL_PANE_Y;
static int g_pane_w = CTRL_PANE_W;
static int g_pane_h = CTRL_PANE_H;
#define CTRL_SEP "\x1f"
#define CTRL_TAP_MAX 160

/* The panel keeps its 960x740 design but scales as a whole with the output,
 * so 1280x720 / 1920x1080 / 3:2 / 4:3 all get a proportional control centre. */
static bool g_reduce_motion;
static float g_ui_scale = 1.0f;
static int g_w = CTRL_W;
static int g_h = CTRL_H;
static inline int SC(int v) { return (int)lround((double)v * (double)g_ui_scale); }

static volatile sig_atomic_t g_stop;
static struct wl_display *g_dpy;
static struct wl_compositor *g_comp;
static struct wl_shm *g_shm;
static struct wl_seat *g_seat;
static const struct wl_seat_listener seat_listener;
static struct wl_pointer *g_pointer;
static struct wl_touch *g_touch;
static struct zwlr_layer_shell_v1 *g_shell;
static struct wl_surface *g_surface;
static struct zwlr_layer_surface_v1 *g_layer;
static bool g_configured;
static bool g_visible;
static int g_sock = -1;
static char g_sock_path[512];
static int g_cmd_fd = -1;
static char g_cmd_path[512];

static lv_display_t *g_disp;
static size_t g_buf_size;
static lv_obj_t *g_cards[CTRL_ROWS];
static lv_obj_t *g_values[CTRL_ROWS];
static lv_obj_t *g_title;
static lv_obj_t *g_title_hint;
static lv_obj_t *g_scr;
static lv_obj_t *g_panel;
static lv_obj_t *g_detail;
static int g_theme_preset = -1;
static int g_ui_lang = -1;
static char g_last_state_sig[8192];
static void build_ui(void);
static void build_gamepad_pane(void);
static void build_light_pane(void);
static void control_rebuild_layout(void);
static void hide_panel(void);
static lv_obj_t *g_list_obj;
static uint8_t *g_base;
static int64_t g_render_until;
static lv_obj_t *g_focus_obj;
static int g_focus_radius;
static lv_font_t *g_font_title;
static lv_font_t *g_font_name;
static lv_font_t *g_font_small;
static lv_font_t *g_font_tiny;
static lv_font_t *g_font_big;

static int g_focus;
static int g_col;
static int g_item_focus;
static int g_item_first;
static char g_state[CTRL_ROWS][64];

/* Parsed header. */
static int g_wifi_conn, g_bt_conn, g_batt, g_vol;
static int g_wifi_scanning, g_bt_scanning;
static int g_wifi_avail, g_wifi_enabled, g_bt_avail, g_bt_enabled;
static int g_charging, g_health;
static char g_health_label[48];
static char g_wifi_ssid[96];
static char g_bt_name[96];
static int g_bright, g_bright_avail;
static int g_fan_avail, g_fan_manual, g_fan_pct, g_fan_temp, g_fan_persist;
static int g_perf_avail, g_perf_mode, g_perf_count;
static int g_gpu_avail, g_gpu_mode, g_gpu_count;
static int g_power_module, g_power_row, g_adv_open, g_adv_focus;
static int g_freq_persist;
static int g_vol_avail, g_vol_muted;
/* Gamepad preset state, parsed from the app (which only talks to the unified
 * armdeck-gamepad-profile CLI). */
static const char *const GPAD_LABELS[5] = {
    "自动（按机型布局）", "Steam Deck 控制器", "Switch Pro 控制器",
    "Xbox 360 控制器", "DualSense Edge"
};
static const char *const GPAD_SHORT[5] = {
    "自动", "Steam Deck", "Switch Pro", "Xbox 360", "DualSense"
};
static const char *const GPAD_DESC[5] = {
    "按本机 DTB 布局自动选择",
    "Valve Steam Deck 控制器（陀螺仪）",
    "Nintendo Switch Pro（陀螺仪）",
    "Xbox 360 控制器（无陀螺仪）",
    "DualSense Edge（陀螺仪）"
};
static int g_gpad_current = -1;
static int g_gpad_switching;
static char g_gpad_status[192];
static char g_gpad_msg[192];
/* Joystick light summary, sent from the main app. */
static int g_jl_avail, g_jl_on, g_jl_bright;
static char g_jl_color[32], g_jl_effect[64], g_jl_mode[16], g_jl_dev[96];
#define CONTROL_LIGHT_ITEMS 13
static lv_obj_t *g_light_rows[CONTROL_LIGHT_ITEMS];
static int g_light_rows_n;

/* CPU scheduler (sched_ext / SCX) sub-page state, parsed from the app. */
static int g_scx_available, g_scx_pane, g_scx_sched_focus, g_scx_mode_focus;
static int g_scx_saved_sched, g_scx_saved_mode;
static int g_scx_actual_sched, g_scx_actual_mode;
static int g_scx_phase, g_scx_busy, g_scx_pane_sched;
static char g_scx_status[160];
static char g_scx_warn[256];
typedef struct {
    char label[64];
    char note[128];
    int selected;
} ScxRowView;
static ScxRowView g_scx_sched_rows[8];
static int g_scx_sched_rows_n;
static ScxRowView g_scx_mode_rows[8];
static int g_scx_mode_rows_n;
static lv_obj_t *g_scx_rows[8];
static int g_scx_rows_n;
static lv_obj_t *g_scx_mark;

/* Parsed device list. */
static char g_dev_name[CTRL_LIST_MAX][192];
static int g_dev_flags[CTRL_LIST_MAX];
static int g_dev_signal[CTRL_LIST_MAX];
static int g_dev_count;

/* Parsed CPU/GPU mode labels. */
static char g_perf_labels[4][40];
static int g_perf_modes[4];
static char g_gpu_labels[4][40];
static int g_gpu_modes[4];

/* Parsed advanced frequency rows. */
typedef struct {
    int gpu;
    int cluster;
    char label[64];
    int cur;
    int max;
    int display;
    char unit[24];
} AdvRow;
static AdvRow g_adv[12];
static int g_adv_count;

/* Parsed volume rows. */
typedef struct {
    int kind;
    int index;
    int pct;
    int muted;
    int selected;
    int expandable;
    int expanded;
    char label[96];
    char value[96];
} VolRowView;
static VolRowView g_volrows[64];
static int g_volrow_count;

/* Touch/click hit regions.  The object pointer is resolved at tap time, so a
 * scrolled pane still hits the right row. */
typedef struct {
    lv_obj_t *obj;
    char cmd[96];
    int vmin;
    int vmax;
} TapRegion;
static TapRegion g_taps[CTRL_TAP_MAX];
static int g_tap_count;

/* The overlay is a separate binary and does not initialise the theme's font
 * cache, so load the bundled CJK face here. */
static void *g_cjk_data;
static size_t g_cjk_size;

static bool load_cjk_data(void)
{
    char env_path[512] = "";
    const char *env = getenv("TAIJI_ASSETS");
    if (env && *env)
        snprintf(env_path, sizeof(env_path), "%s/fonts/TaijiCJK.ttf", env);
    const char *paths[5];
    int np = 0;
    if (env_path[0]) paths[np++] = env_path;
    paths[np++] = "/usr/share/taiji/assets/fonts/TaijiCJK.ttf";
    paths[np++] = "/usr/local/share/taiji/assets/fonts/TaijiCJK.ttf";
    paths[np++] = "assets/fonts/TaijiCJK.ttf";
    paths[np] = NULL;
    for (int i = 0; paths[i]; i++) {
        int fd = open(paths[i], O_RDONLY | O_CLOEXEC);
        if (fd < 0) continue;
        struct stat st;
        if (fstat(fd, &st) != 0 || st.st_size <= 0) { close(fd); continue; }
        void *data = mmap(NULL, (size_t)st.st_size, PROT_READ, MAP_PRIVATE,
                          fd, 0);
        close(fd);
        if (data == MAP_FAILED) continue;
        g_cjk_data = data;
        g_cjk_size = (size_t)st.st_size;
        return true;
    }
    return false;
}

/* Pick the closest built-in symbol font for a scaled size. */
static lv_font_t *sym_font(int base_px)
{
    int want = SC(base_px);
    static const struct { int px; const lv_font_t *f; } tab[] = {
        {14, &lv_font_montserrat_14}, {16, &lv_font_montserrat_16},
        {20, &lv_font_montserrat_20}, {24, &lv_font_montserrat_24},
        {28, &lv_font_montserrat_28}, {32, &lv_font_montserrat_32},
        {40, &lv_font_montserrat_40},
    };
    const lv_font_t *best = tab[0].f;
    int bestd = 1 << 30;
    for (size_t i = 0; i < sizeof(tab) / sizeof(tab[0]); i++) {
        int d = tab[i].px > want ? tab[i].px - want : want - tab[i].px;
        if (d < bestd) { bestd = d; best = tab[i].f; }
    }
    return (lv_font_t *)best;
}

static lv_font_t *load_cjk_font(int px, lv_font_t *fallback)
{
    if (!g_cjk_data && !load_cjk_data()) return fallback;
    lv_font_t *f = lv_tiny_ttf_create_data_ex(g_cjk_data, g_cjk_size, px,
                                              LV_FONT_KERNING_NONE, 512);
    if (!f) return fallback;
    f->fallback = fallback;
    return f;
}

struct shm_buf {
    struct wl_buffer *buffer;
    void *data;
    size_t size;
    bool busy;
};
static struct shm_buf g_bufs[1];
static int g_buf_idx;

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void on_signal(int sig) { (void)sig; g_stop = 1; }
static uint32_t tick_cb(void) { return (uint32_t)now_ms(); }

static void buf_release(void *data, struct wl_buffer *buffer)
{
    (void)buffer;
    struct shm_buf *b = data;
    b->busy = false;
}

static const struct wl_buffer_listener buf_listener = { .release = buf_release };

static bool make_buf(struct shm_buf *b)
{
    int fd = memfd_create("taiji-control", MFD_CLOEXEC);
    if (fd < 0) return false;
    size_t stride = (size_t)g_w * 4u;
    size_t size = stride * (size_t)g_h;
    if (ftruncate(fd, (off_t)size) != 0) { close(fd); return false; }
    void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) { close(fd); return false; }
    struct wl_shm_pool *pool = wl_shm_create_pool(g_shm, fd, (int32_t)size);
    struct wl_buffer *buffer = wl_shm_pool_create_buffer(
        pool, 0, g_w, g_h, (int32_t)stride, WL_SHM_FORMAT_ARGB8888);
    wl_shm_pool_destroy(pool);
    close(fd);
    if (!buffer) { munmap(data, size); return false; }
    memset(b, 0, sizeof(*b));
    b->buffer = buffer;
    b->data = data;
    b->size = size;
    wl_buffer_add_listener(buffer, &buf_listener, b);
    return true;
}

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *layer,
                            uint32_t serial, uint32_t w, uint32_t h)
{
    (void)data; (void)w; (void)h;
    zwlr_layer_surface_v1_ack_configure(layer, serial);
    g_configured = true;
}

static void layer_closed(void *data, struct zwlr_layer_surface_v1 *layer)
{
    (void)data; (void)layer;
    g_stop = 1;
}

static const struct zwlr_layer_surface_v1_listener layer_listener = {
    .configure = layer_configure,
    .closed = layer_closed,
};

/* Fallback output size.  The preferred source is output_live from the
 * compositor; if that file is missing (stale compositor) read the wl_output
 * mode so the panel can never fall back to a 1.0 scale on a small display. */
static struct wl_output *g_out;
static int g_out_mode_w, g_out_mode_h, g_out_transform = -1;

static void out_geometry(void *d, struct wl_output *o, int32_t x, int32_t y,
                         int32_t pw, int32_t ph, int32_t subpixel,
                         const char *make, const char *model, int32_t transform)
{
    (void)d; (void)o; (void)x; (void)y; (void)pw; (void)ph;
    (void)subpixel; (void)make; (void)model;
    g_out_transform = transform;
}

static void out_mode(void *d, struct wl_output *o, uint32_t flags,
                     int32_t w, int32_t h, int32_t refresh)
{
    (void)d; (void)o; (void)refresh;
    if (flags & WL_OUTPUT_MODE_CURRENT) {
        g_out_mode_w = w;
        g_out_mode_h = h;
    }
}

static void out_done(void *d, struct wl_output *o) { (void)d; (void)o; }
static void out_scale(void *d, struct wl_output *o, int32_t f)
{ (void)d; (void)o; (void)f; }

static const struct wl_output_listener output_listener = {
    .geometry = out_geometry,
    .mode = out_mode,
    .done = out_done,
    .scale = out_scale,
};

static void output_fallback_size(int *w, int *h)
{
    if (!w || !h) return;
    *w = 0; *h = 0;
    if (g_out_mode_w <= 0 || g_out_mode_h <= 0) return;
    *w = g_out_mode_w;
    *h = g_out_mode_h;
    if (g_out_transform == WL_OUTPUT_TRANSFORM_90 ||
        g_out_transform == WL_OUTPUT_TRANSFORM_270 ||
        g_out_transform == WL_OUTPUT_TRANSFORM_FLIPPED_90 ||
        g_out_transform == WL_OUTPUT_TRANSFORM_FLIPPED_270) {
        int t = *w;
        *w = *h;
        *h = t;
    }
}

static void registry_global(void *data, struct wl_registry *reg, uint32_t name,
                            const char *iface, uint32_t version)
{
    (void)data; (void)version;
    if (strcmp(iface, wl_output_interface.name) == 0 && !g_out) {
        g_out = wl_registry_bind(reg, name, &wl_output_interface, 2);
        wl_output_add_listener(g_out, &output_listener, NULL);
    } else if (strcmp(iface, wl_compositor_interface.name) == 0)
        g_comp = wl_registry_bind(reg, name, &wl_compositor_interface, 4);
    else if (strcmp(iface, wl_shm_interface.name) == 0)
        g_shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0)
        g_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, 1);
    else if (strcmp(iface, wl_seat_interface.name) == 0 && !g_seat) {
        g_seat = wl_registry_bind(reg, name, &wl_seat_interface, 5);
        /* The seat's initial capabilities event is sent right after the bind.
         * Adding the listener after the registry roundtrip loses it, so the
         * overlay never learns the seat has touch (control centre touch dead). */
        wl_seat_add_listener(g_seat, &seat_listener, NULL);
    }
}

static void registry_remove(void *data, struct wl_registry *reg, uint32_t name)
{ (void)data; (void)reg; (void)name; }

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_remove,
};

static void flush_noop(lv_display_t *d, const lv_area_t *a, uint8_t *p)
{ (void)d; (void)a; (void)p; lv_display_flush_ready(d); }

static void send_cmdf(const char *fmt, ...)
{
    if (!fmt || !*fmt) return;
    char msg[160];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof(msg), fmt, ap);
    va_end(ap);
    if (g_cmd_fd < 0) {
        const char *rt = getenv("XDG_RUNTIME_DIR");
        if (!rt || !*rt) rt = "/tmp";
        char dir[512];
        snprintf(dir, sizeof(dir), "%s/taiji", rt);
        snprintf(g_cmd_path, sizeof(g_cmd_path), "%s/control-cmd.sock", dir);
        g_cmd_fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (g_cmd_fd < 0) return;
    }
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", g_cmd_path);
    sendto(g_cmd_fd, msg, strlen(msg), 0, (struct sockaddr *)&addr, sizeof(addr));
}

static void add_tap(lv_obj_t *obj, const char *cmd, int vmin, int vmax)
{
    if (!obj || g_tap_count >= CTRL_TAP_MAX) return;
    TapRegion *t = &g_taps[g_tap_count++];
    t->obj = obj;
    snprintf(t->cmd, sizeof(t->cmd), "%s", cmd ? cmd : "");
    t->vmin = vmin;
    t->vmax = vmax;
}

static bool point_in_obj(lv_obj_t *obj, int x, int y)
{
    if (!obj || !lv_obj_is_valid(obj)) return false;
    lv_area_t a;
    lv_obj_get_coords(obj, &a);
    return x >= a.x1 && x <= a.x2 && y >= a.y1 && y <= a.y2;
}

static void activate_at(int x, int y)
{
    if (!g_visible) return;
    for (int i = g_tap_count - 1; i >= 0; i--) {
        TapRegion *t = &g_taps[i];
        if (!point_in_obj(t->obj, x, y)) continue;
        if (t->vmin >= 0) {
            lv_area_t a;
            lv_obj_get_coords(t->obj, &a);
            int w = a.x2 - a.x1;
            if (w < 1) w = 1;
            int v = t->vmin + (int)(((long)(x - a.x1) * (t->vmax - t->vmin) +
                                    w / 2) / w);
            if (v < t->vmin) v = t->vmin;
            if (v > t->vmax) v = t->vmax;
            send_cmdf(t->cmd, v);
        } else {
            send_cmdf("%s", t->cmd);
        }
        return;
    }
}

static void pointer_enter(void *data, struct wl_pointer *p, uint32_t serial,
                          struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y)
{ (void)data; (void)p; (void)serial; (void)surface; (void)x; (void)y; }
static void pointer_leave(void *data, struct wl_pointer *p, uint32_t serial,
                          struct wl_surface *surface)
{ (void)data; (void)p; (void)serial; (void)surface; }
static void pointer_motion(void *data, struct wl_pointer *p, uint32_t time,
                           wl_fixed_t x, wl_fixed_t y)
{ (void)data; (void)p; (void)time; (void)x; (void)y; }
static void render_for(int ms);
static int g_ptr_x, g_ptr_y;
static bool g_touch_drag;
static int g_touch_id = -1;
static int g_touch_start_x, g_touch_start_y, g_touch_last_y;

static bool point_in_detail(int x, int y)
{
    return g_detail && x >= SC(g_pane_x - 10) &&
           x <= SC(g_pane_x + g_pane_w + 10) &&
           y >= SC(g_pane_y - 10) && y <= SC(g_pane_y + g_pane_h + 10);
}

static lv_obj_t *g_drag_scroll_obj;

static lv_obj_t *scroll_target_at(int x, int y)
{
    if (point_in_obj(g_list_obj, x, y)) return g_list_obj;
    if (g_detail && point_in_detail(x, y)) return g_detail;
    return NULL;
}

static void detail_scroll_by(int dy)
{
    lv_obj_t *o = g_drag_scroll_obj ? g_drag_scroll_obj : g_detail;
    if (!o || dy == 0) return;
    int cur = lv_obj_get_scroll_y(o);
    lv_obj_scroll_to_y(o, cur - dy, LV_ANIM_OFF);
    render_for(200);
}

static void pointer_axis(void *data, struct wl_pointer *p, uint32_t time,
                         uint32_t axis, wl_fixed_t value)
{
    (void)data; (void)p; (void)time;
    if (axis != 0) return;
    if (!point_in_detail(g_ptr_x, g_ptr_y)) return;
    int d = wl_fixed_to_int(value) * 6;
    g_drag_scroll_obj = scroll_target_at(g_ptr_x, g_ptr_y);
    detail_scroll_by(-d);
}
static void pointer_frame(void *data, struct wl_pointer *p)
{ (void)data; (void)p; }
static void pointer_axis_source(void *data, struct wl_pointer *p, uint32_t s)
{ (void)data; (void)p; (void)s; }
static void pointer_axis_stop(void *data, struct wl_pointer *p, uint32_t t, uint32_t a)
{ (void)data; (void)p; (void)t; (void)a; }
static void pointer_axis_discrete(void *data, struct wl_pointer *p, uint32_t a, int32_t d)
{ (void)data; (void)p; (void)a; (void)d; }

static void pointer_motion_abs(void *data, struct wl_pointer *p, uint32_t time,
                               wl_fixed_t x, wl_fixed_t y)
{
    (void)data; (void)p; (void)time;
    g_ptr_x = wl_fixed_to_int(x);
    g_ptr_y = wl_fixed_to_int(y);
}
static void pointer_button_click(void *data, struct wl_pointer *p, uint32_t serial,
                                 uint32_t time, uint32_t button, uint32_t state)
{
    (void)data; (void)p; (void)serial; (void)time; (void)button;
    if (state == WL_POINTER_BUTTON_STATE_PRESSED) activate_at(g_ptr_x, g_ptr_y);
}

static const struct wl_pointer_listener pointer_listener = {
    .enter = pointer_enter,
    .leave = pointer_leave,
    .motion = pointer_motion_abs,
    .button = pointer_button_click,
    .axis = pointer_axis,
    .frame = pointer_frame,
    .axis_source = pointer_axis_source,
    .axis_stop = pointer_axis_stop,
    .axis_discrete = pointer_axis_discrete,
};

static void touch_down(void *data, struct wl_touch *t, uint32_t serial,
                       uint32_t time, struct wl_surface *surface, int32_t id,
                       wl_fixed_t x, wl_fixed_t y)
{
    (void)data; (void)t; (void)serial; (void)time; (void)surface;
    g_touch_id = id;
    g_touch_drag = false;
    g_touch_start_x = wl_fixed_to_int(x);
    g_touch_start_y = wl_fixed_to_int(y);
    g_touch_last_y = g_touch_start_y;
    g_drag_scroll_obj = scroll_target_at(g_touch_start_x, g_touch_start_y);
    /* Outside the scrolling pane a tap can fire immediately; inside it wait
     * for the release so a drag does not also activate a row. */
    if (!point_in_detail(g_touch_start_x, g_touch_start_y)) {
        activate_at(g_touch_start_x, g_touch_start_y);
        g_touch_drag = true;
    }
}
static void touch_up(void *data, struct wl_touch *t, uint32_t serial,
                     uint32_t time, int32_t id)
{
    (void)data; (void)t; (void)serial; (void)time;
    if (id != g_touch_id) return;
    g_touch_id = -1;
    if (!g_touch_drag) activate_at(g_touch_start_x, g_touch_start_y);
}
static void touch_motion(void *data, struct wl_touch *t, uint32_t time,
                         int32_t id, wl_fixed_t x, wl_fixed_t y)
{
    (void)data; (void)t; (void)time; (void)x;
    if (id != g_touch_id) return;
    int yy = wl_fixed_to_int(y);
    if (!g_touch_drag) {
        if (abs(yy - g_touch_start_y) < 12) return;
        g_touch_drag = true;
    }
    if (g_drag_scroll_obj)
        detail_scroll_by(yy - g_touch_last_y);
    g_touch_last_y = yy;
}
static void touch_frame(void *data, struct wl_touch *t)
{ (void)data; (void)t; }
static void touch_cancel(void *data, struct wl_touch *t)
{ (void)data; (void)t; }
static void touch_shape(void *data, struct wl_touch *t, int32_t id,
                        wl_fixed_t major, wl_fixed_t minor)
{ (void)data; (void)t; (void)id; (void)major; (void)minor; }
static void touch_orientation(void *data, struct wl_touch *t, int32_t id,
                              wl_fixed_t orientation)
{ (void)data; (void)t; (void)id; (void)orientation; }

static const struct wl_touch_listener touch_listener = {
    .down = touch_down,
    .up = touch_up,
    .motion = touch_motion,
    .frame = touch_frame,
    .cancel = touch_cancel,
    .shape = touch_shape,
    .orientation = touch_orientation,
};

static void seat_capabilities(void *data, struct wl_seat *seat, uint32_t caps)
{
    (void)data;
    if ((caps & WL_SEAT_CAPABILITY_POINTER) && !g_pointer) {
        g_pointer = wl_seat_get_pointer(seat);
        wl_pointer_add_listener(g_pointer, &pointer_listener, NULL);
    }
    if ((caps & WL_SEAT_CAPABILITY_TOUCH) && !g_touch) {
        g_touch = wl_seat_get_touch(seat);
        wl_touch_add_listener(g_touch, &touch_listener, NULL);
    }
}

static void seat_name(void *data, struct wl_seat *seat, const char *name)
{ (void)data; (void)seat; (void)name; }

static const struct wl_seat_listener seat_listener = {
    .capabilities = seat_capabilities,
    .name = seat_name,
};

/* ── drawing helpers (thin aliases over the shared UI kit) ─────────────── */

static lv_obj_t *pane_label(lv_obj_t *parent, const char *text, lv_font_t *font,
                            uint32_t color, int x, int y, int w, int h)
{
    return uik_label(parent, tr(text), font, color, SC(x), SC(y), SC(w), SC(h));
}

/* Scaled scrollbar with an inner right gutter so it never overlaps values. */
static void pane_scrollbar_style(lv_obj_t *obj)
{
    if (!obj) return;
    uik_scrollbar_style(obj);
    int w = SC(5);
    if (w < 3) w = 3;
    lv_obj_set_style_width(obj, w, LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_right(obj, SC(4), LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_top(obj, SC(6), LV_PART_SCROLLBAR);
    lv_obj_set_style_pad_bottom(obj, SC(6), LV_PART_SCROLLBAR);
    lv_obj_set_style_border_width(obj, 0, LV_PART_SCROLLBAR);
    lv_obj_set_style_shadow_width(obj, SC(2), LV_PART_SCROLLBAR);
}

static lv_obj_t *pane_label_right(lv_obj_t *parent, const char *text,
                                  lv_font_t *font, uint32_t color,
                                  int x, int y, int w, int h)
{
    lv_obj_t *l = pane_label(parent, text, font, color, x, y, w, h);
    lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_RIGHT, 0);
    return l;
}

/* Wrapped text height in design units (the reverse of SC) for sub-panes that
 * grow with larger fonts. */
/* Single-line text width in panel design units (the inverse of SC). */
static int text_width_design(const char *text, lv_font_t *font)
{
    if (!text || !*text || !font) return 0;
    lv_point_t sz = {0, 0};
    lv_txt_get_size(&sz, text, font, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
    if (g_ui_scale > 0.01f)
        return (int)ceil((double)sz.x / (double)g_ui_scale);
    return (int)sz.x;
}

static int wrapped_h_design(const char *text, lv_font_t *font, int w_design,
                            int min_h_design)
{
    lv_point_t sz = {0, 0};
    lv_txt_get_size(&sz, tr(text ? text : ""), font, 0, 0, SC(w_design),
                    LV_TEXT_FLAG_NONE);
    int dh = (g_ui_scale > 0.01f) ? (int)lround((double)sz.y / (double)g_ui_scale) : sz.y;
    dh += 4;
    return dh > min_h_design ? dh : min_h_design;
}

static lv_obj_t *pane_box(lv_obj_t *parent, int x, int y, int w, int h,
                          int radius, uint32_t color, int opa)
{
    lv_obj_t *b = uik_box(parent, SC(x), SC(y), SC(w), SC(h), SC(radius),
                          color, opa);
    if (g_iisu && radius >= 12) {
        lv_obj_set_style_border_width(b, 1, 0);
        lv_obj_set_style_border_color(b, lv_color_hex(0xFFFFFFFF), 0);
        lv_obj_set_style_border_opa(b, g_glass_outline
            ? (PAL.is_light ? 150 : 42) : 0, 0);
    }
    return b;
}

/* Faint static base under the animated rainbow frame used by the power pane.
 * Returns the marker object so the global focus frame can follow it. */
static lv_obj_t *pane_focus_marker(lv_obj_t *parent, int x, int y, int w, int h,
                                   int radius)
{
    return uik_focus_marker(parent, SC(x), SC(y), SC(w), SC(h), SC(radius));
}

static void pane_divider(lv_obj_t *parent, int x, int y, int w)
{
    (void)uik_divider(parent, SC(x), SC(y), SC(w));
}

/* A slider track with fill and knob.  Returns a transparent hit object on top
 * so a tap maps to a value.  When cmd is non-NULL the hit is registered. */
static lv_obj_t *pane_slider(lv_obj_t *parent, int x, int y, int w,
                             int pct, const char *cmd, int vmin, int vmax)
{
    lv_obj_t *hit = uik_slider(parent, SC(x), SC(y), SC(w), pct);
    if (cmd && *cmd) add_tap(hit, cmd, vmin, vmax);
    return hit;
}

/* ── flowing focus frame ────────────────────────────────────────────────── */

/* The main UI's focus frame is not an LVGL border: the presenter draws a thin
 * anti-aliased band (3 px inset, ~4.8 px wide) whose hue is a function of the
 * angle around the frame centre, and the whole gradient rotates slowly.  A
 * uniform colour border looks like flashing by comparison, so the overlay
 * paints the same angular rainbow into a canvas each frame. */

typedef struct {
    int32_t x, y, w, h, r;
} FocusRect;

#define RING_INSET 3.0f
#define RING_HALF_W 2.4f
#define RING_ALPHA 0.97f

static FocusRect g_fr;
static FocusRect g_fr_from;
static FocusRect g_fr_to;
static int32_t g_fr_prog;
static bool g_fr_shown;
static bool g_focus_scroll_pending;
static lv_timer_t *g_focus_settle_timer;
static uint32_t g_ring_pal[360];
static bool g_damage_full = true;
static FocusRect g_dmg_prev;
static bool g_dmg_prev_valid;

static uint32_t ctrl_color_mix(uint32_t a, uint32_t b, float t)
{
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    int ar = (int)((a >> 16) & 0xFF), ag = (int)((a >> 8) & 0xFF), ab = (int)(a & 0xFF);
    int br = (int)((b >> 16) & 0xFF), bg = (int)((b >> 8) & 0xFF), bb = (int)(b & 0xFF);
    int r = (int)lroundf((float)ar + ((float)br - (float)ar) * t);
    int g = (int)lroundf((float)ag + ((float)bg - (float)ag) * t);
    int bl = (int)lroundf((float)ab + ((float)bb - (float)ab) * t);
    if (r < 0) r = 0;
    if (r > 255) r = 255;
    if (g < 0) g = 0;
    if (g > 255) g = 255;
    if (bl < 0) bl = 0;
    if (bl > 255) bl = 255;
    return (a & 0xFF000000u) | ((uint32_t)r << 16) | ((uint32_t)g << 8) | (uint32_t)bl;
}

static uint32_t ctrl_tint_color(int idx)
{
    switch (idx) {
        case 1: return 0xFF4FC3FF;
        case 2: return 0xFF9B6BFF;
        case 3: return 0xFFFF79B8;
        case 4: return 0xFF4FE3A1;
        case 5: return 0xFFFFC56B;
        default: return 0;
    }
}

static uint32_t ctrl_tint_panel(uint32_t base, int idx, bool light)
{
    uint32_t tint = ctrl_tint_color(idx);
    if (!tint) return base;
    return ctrl_color_mix(base, tint, light ? 0.16f : 0.28f);
}

static int ctrl_glass_alpha(int percent)
{
    if (percent < 20) percent = 20;
    if (percent > 100) percent = 100;
    int a = (percent * 255 + 50) / 100;
    if (a < 30) a = 30;
    if (a > 255) a = 255;
    return a;
}

static void ctrl_focus_set(int idx)
{
    static const uint32_t c1[5] = {0x63D8FF, 0xFF4FD8, 0xFFB84C, 0x4DE3A2, 0xFFFFFF};
    static const uint32_t c2[5] = {0xB27BFF, 0x45D7FF, 0xFF5C8A, 0x4DB8FF, 0xFFFFFF};
    if (idx < 0 || idx > 4) idx = 4;
    g_focus_c1 = c1[idx];
    g_focus_c2 = c2[idx];
    g_focus_rainbow = idx == 4;
}

static void ring_palette_init(void)
{
    for (int i = 0; i < 360; i++) {
        uint32_t c;
        if (g_focus_rainbow) {
            lv_color_t hc = lv_color_hsv_to_rgb((uint16_t)i, 90, 100);
            c = ((uint32_t)0xFFu << 24) |
                ((uint32_t)hc.red << 16) |
                ((uint32_t)hc.green << 8) |
                (uint32_t)hc.blue;
        } else {
            float ang = (float)i * 6.2831853f / 360.0f;
            float t = 0.5f + 0.5f * sinf(ang);
            c = ctrl_color_mix(0xFF000000u | g_focus_c1,
                               0xFF000000u | g_focus_c2, t);
        }
        g_ring_pal[i] = c;
    }
}

static void render_for(int ms)
{
    int64_t until = now_ms() + ms;
    if (until > g_render_until) g_render_until = until;
    g_damage_full = true;
}

/* Draw the flowing ring straight into the presented ARGB pixels.  The base
 * frame is rendered by LVGL only when the UI changes; steady frames never go
 * through a full-screen LVGL repaint. */
static void ring_composite(uint8_t *dst)
{
    if (!dst || !g_fr_shown || g_fr.w < 12 || g_fr.h < 12) return;
    int w = g_fr.w, h = g_fr.h;
    float phase = (float)(fmod((double)now_ms() / 1000.0 * 0.35, 1.0));
    float cx = (float)w * 0.5f, cy = (float)h * 0.5f;
    float inset = RING_INSET * g_ui_scale;
    float halfw = RING_HALF_W * g_ui_scale;
    float hw = cx - inset;
    float hh = cy - inset;
    if (hw < 1.0f) hw = 1.0f;
    if (hh < 1.0f) hh = 1.0f;
    float rad = (float)g_fr.r - inset + 1.0f;
    if (rad < 0.0f) rad = 0.0f;
    if (rad > hw) rad = hw;
    if (rad > hh) rad = hh;

    for (int y = 0; y < h; y++) {
        float dy = (float)y + 0.5f - cy;
        int py = g_fr.y + y;
        if (py < 0 || py >= g_h) continue;
        for (int x = 0; x < w; x++) {
            int px = g_fr.x + x;
            if (px < 0 || px >= g_w) continue;
            float dx = (float)x + 0.5f - cx;
            float qx = fabsf(dx) - hw + rad;
            float qy = fabsf(dy) - hh + rad;
            float ax = qx > 0.0f ? qx : 0.0f;
            float ay = qy > 0.0f ? qy : 0.0f;
            float sd = sqrtf(ax * ax + ay * ay) +
                       fminf(fmaxf(qx, qy), 0.0f) - rad;
            float ad = fabsf(sd);
            if (ad > halfw + 0.5f) continue;
            float t = ad - (halfw - 0.5f);
            if (t < 0.0f) t = 0.0f;
            if (t > 1.0f) t = 1.0f;
            float cov = 1.0f - t * t * (3.0f - 2.0f * t);
            float ang = atan2f(dy, dx) / 6.2831853f;
            float hu = ang + phase;
            hu -= floorf(hu);
            int seg = (int)(hu * 360.0f);
            if (seg < 0) seg = 0;
            if (seg > 359) seg = 359;
            int a = (int)(cov * RING_ALPHA * 255.0f);
            if (a <= 0) continue;
            uint32_t c = g_ring_pal[seg];
            int sr = ((int)((c >> 16) & 0xFF) * a) / 255;
            int sg = ((int)((c >> 8) & 0xFF) * a) / 255;
            int sb = ((int)(c & 0xFF) * a) / 255;
            uint32_t *dp = (uint32_t *)(dst + ((size_t)py * (size_t)g_w + px) * 4u);
            uint32_t d = *dp;
            int inv = 255 - a;
            int dr = (int)(d & 0xFF), dg = (int)((d >> 8) & 0xFF);
            int db = (int)((d >> 16) & 0xFF), da = (int)((d >> 24) & 0xFF);
            int orr = sr + dr * inv / 255;
            int ogg = sg + dg * inv / 255;
            int obb = sb + db * inv / 255;
            int oa = a + da * inv / 255;
            *dp = ((uint32_t)oa << 24) | ((uint32_t)orr << 16) |
                  ((uint32_t)ogg << 8) | (uint32_t)obb;
        }
    }
}

static void focus_pos_cb(void *var, int32_t v)
{
    (void)var;
    g_damage_full = true;
    g_fr_prog = v;
    int64_t p = v;
    g_fr.x = g_fr_from.x + (g_fr_to.x - g_fr_from.x) * p / 100;
    g_fr.y = g_fr_from.y + (g_fr_to.y - g_fr_from.y) * p / 100;
    g_fr.w = g_fr_from.w + (g_fr_to.w - g_fr_from.w) * p / 100;
    g_fr.h = g_fr_from.h + (g_fr_to.h - g_fr_from.h) * p / 100;
    g_fr.r = g_fr_from.r + (g_fr_to.r - g_fr_from.r) * p / 100;
}

static void focus_frame_init(void)
{
    ring_palette_init();
}

static void focus_move_to(const FocusRect *target, bool animate)
{
    if (!target) {
        g_fr_shown = false;
        return;
    }
    if (!g_fr_shown || !animate || g_reduce_motion) {
        g_fr = *target;
        g_fr_shown = true;
        lv_anim_del(&g_fr_prog, focus_pos_cb);
        return;
    }
    if (g_fr_to.x == target->x && g_fr_to.y == target->y &&
        g_fr_to.w == target->w && g_fr_to.h == target->h &&
        g_fr_to.r == target->r)
        return;
    g_fr_from = g_fr;
    g_fr_to = *target;
    lv_anim_del(&g_fr_prog, focus_pos_cb);
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &g_fr_prog);
    lv_anim_set_exec_cb(&a, focus_pos_cb);
    lv_anim_set_values(&a, 0, 100);
    lv_anim_set_duration(&a, 110);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
    render_for(240);
}

/* Follow the current focus target, expressed in panel coordinates.  Because
 * the target can live inside the scrolling detail pane, resolve its live
 * coordinates rather than caching a rect. */
static void focus_frame_refresh(bool animate)
{
    if (!g_focus_obj || !lv_obj_is_valid(g_focus_obj)) {
        focus_move_to(NULL, false);
        return;
    }
    lv_area_t a, p;
    lv_obj_get_coords(g_focus_obj, &a);
    lv_obj_get_coords(g_panel, &p);
    FocusRect r = {
        .x = a.x1 - p.x1,
        .y = a.y1 - p.y1,
        .w = a.x2 - a.x1 + 1,
        .h = a.y2 - a.y1 + 1,
        .r = g_focus_radius > 0 ? g_focus_radius : 16,
    };
    focus_move_to(&r, animate);
}

/* The device/volume lists use an animated scroll_to_view, so a target row's
 * final coordinates are only known after that scroll settles.  Wait for it
 * instead of parking the ring on the row's pre-scroll position. */
static void focus_settle_cb(lv_timer_t *t)
{
    g_focus_settle_timer = NULL;
    lv_timer_delete(t);
    if (g_detail) lv_obj_update_layout(g_detail);
    if (g_list_obj) lv_obj_update_layout(g_list_obj);
    focus_frame_refresh(true);
}

static void focus_schedule_settle(void)
{
    if (g_focus_settle_timer) {
        lv_timer_delete(g_focus_settle_timer);
        g_focus_settle_timer = NULL;
    }
    /* Scrolling is now instant; settle on the next frame instead of waiting
     * for an old animated-scroll tail. */
    g_focus_settle_timer = lv_timer_create(focus_settle_cb, 1, NULL);
    if (g_focus_settle_timer) {
        lv_timer_set_repeat_count(g_focus_settle_timer, 1);
        render_for(200);
    }
}

/* ── detail pane slide ──────────────────────────────────────────────────── */

static int32_t g_pane_off;

static void pane_slide_cb(void *var, int32_t v)
{
    (void)var;
    g_damage_full = true;
    g_pane_off = v;
    lv_obj_set_x(g_detail, SC(g_pane_x + v));
}

static void pane_slide_start(void)
{
    if (!g_detail) return;
    lv_anim_del(&g_pane_off, pane_slide_cb);
    lv_obj_set_x(g_detail, SC(g_pane_x));
    if (g_reduce_motion) {
        g_pane_off = 0;
        g_damage_full = true;
        return;
    }
    lv_anim_t a;
    lv_anim_init(&a);
    lv_anim_set_var(&a, &g_pane_off);
    lv_anim_set_exec_cb(&a, pane_slide_cb);
    lv_anim_set_values(&a, 12, 0);
    lv_anim_set_duration(&a, 140);
    lv_anim_set_path_cb(&a, lv_anim_path_ease_out);
    lv_anim_start(&a);
}

static void pane_slide_reset(void)
{
    if (!g_detail) return;
    lv_anim_del(&g_pane_off, pane_slide_cb);
    g_pane_off = 0;
    lv_obj_set_x(g_detail, SC(g_pane_x));
}


static void update_ui(void)
{
    bool wifi = g_wifi_conn;
    bool bt = g_bt_conn;
    snprintf(g_state[0], sizeof(g_state[0]), "%s",
             wifi ? (g_wifi_ssid[0] ? g_wifi_ssid : tr("已连接")) : tr("未连接"));
    snprintf(g_state[1], sizeof(g_state[1]), "%s",
             bt ? (g_bt_name[0] ? g_bt_name : tr("已连接")) : tr("未连接"));
    if (g_batt >= 0) {
        if (g_flat)
            snprintf(g_state[2], sizeof(g_state[2]), "%d%%", g_batt);
        else
            snprintf(g_state[2], sizeof(g_state[2]), "%d%%  %s", g_batt,
                     tr(g_charging ? "充电中" : "使用电池"));
    } else
        snprintf(g_state[2], sizeof(g_state[2]), "%s", tr("未检测到电池"));
    if (!g_vol_avail)
        snprintf(g_state[3], sizeof(g_state[3]), "%s", tr("不可用"));
    else if (g_vol_muted)
        snprintf(g_state[3], sizeof(g_state[3]), "%s", tr("静音"));
    else
        snprintf(g_state[3], sizeof(g_state[3]), "%d%%", g_vol);
    if (g_gpad_switching)
        snprintf(g_state[4], sizeof(g_state[4]), "%s", tr("切换中…"));
    else if (g_gpad_current >= 0 && g_gpad_current < 5)
        snprintf(g_state[4], sizeof(g_state[4]), "%s",
                 tr(GPAD_SHORT[g_gpad_current]));
    else
        snprintf(g_state[4], sizeof(g_state[4]), "%s", tr("未检测到"));
    if (!g_jl_avail)
        snprintf(g_state[5], sizeof(g_state[5]), "%s", tr("不支持"));
    else if (!g_jl_on)
        snprintf(g_state[5], sizeof(g_state[5]), "%s", tr("已关闭"));
    else if (strcmp(g_jl_mode, "effect") == 0) {
        if (g_flat)
            snprintf(g_state[5], sizeof(g_state[5]), "%s",
                     g_jl_effect[0] ? tr(g_jl_effect) : tr("灯效"));
        else
            snprintf(g_state[5], sizeof(g_state[5]), "%s / %d%%",
                     g_jl_effect[0] ? tr(g_jl_effect) : tr("灯效"), g_jl_bright);
    } else if (g_flat) {
        snprintf(g_state[5], sizeof(g_state[5]), "%s",
                 g_jl_color[0] ? g_jl_color : "#2be0d8");
    } else {
        snprintf(g_state[5], sizeof(g_state[5]), "%s / %d%%",
                 g_jl_color[0] ? g_jl_color : "#2be0d8", g_jl_bright);
    }

    if (g_flat && g_title_hint && lv_obj_is_valid(g_title_hint)) {
        const char *hint;
        if (g_focus == 0 || g_focus == 1) {
            hint = g_col == 1 ? "A 连接  B 返回  X 开关  Y 刷新"
                              : "A 进入  B 返回  X 开关  Y 刷新";
        } else if (g_focus == 2) {
            hint = g_col == 1 ? "A 应用  B 返回  X 调节  Y 菜单"
                              : "A 进入  B 返回  X 调节  Y 菜单";
        } else if (g_focus == 3) {
            hint = g_col == 1 ? "A 选择  B 返回  X 调节  Y 静音"
                              : "A 进入  B 返回  X 调节  Y 静音";
        } else if (g_focus == 5) {
            hint = g_col == 1 ? "A 切换/确认  B 返回  Y 刷新"
                              : "A 进入  B 返回  Y 刷新";
        } else {
            hint = g_col == 1 ? "A 切换  B 返回  Y 刷新"
                              : "A 进入  B 返回  Y 刷新";
        }
        char thint[192], phint[224];
        snprintf(thint, sizeof(thint), "%s", tr(hint));
        pad_hints_apply(pad_hints_read_family(), thint, phint, sizeof(phint));
        lv_label_set_text(g_title_hint, phint);
    }
    for (int i = 0; i < CTRL_ROWS; i++) {
        if (!g_cards[i]) continue;
        bool selected = i == g_focus;
        if (g_iisu) {
            lv_obj_set_style_bg_opa(g_cards[i],
                selected ? (PAL.is_light ? 205 : 175)
                         : (PAL.is_light ? 130 : 92), 0);
            lv_obj_set_style_border_opa(g_cards[i],
                g_glass_outline
                    ? (selected ? (PAL.is_light ? 225 : 125)
                                : (PAL.is_light ? 165 : 55))
                    : 0, 0);
        } else if (g_flat) {
            /* static tab/card border is already drawn; focus ring only */
        } else {
            lv_obj_set_style_border_color(g_cards[i], lv_color_hex(uik.line), 0);
            lv_obj_set_style_border_opa(g_cards[i], selected ? 46 : 24, 0);
            lv_obj_set_style_border_width(g_cards[i], 1, 0);
        }
        if (g_values[i]) lv_label_set_text(g_values[i], g_state[i]);
    }
}

/* ── detail panes ───────────────────────────────────────────────────────── */

static void detail_ensure_visible(lv_obj_t *obj);

static int g_detail_viewkey = -1;
static int g_last_section = -1;
static int g_restore_list_y = -1;
static int g_restore_detail_y = -1;
static lv_obj_t *g_dev_rows[CTRL_LIST_MAX];
static bool g_dev_row_conn[CTRL_LIST_MAX];
static int g_dev_rows_n;
static lv_obj_t *g_vol_rows[64];
static bool g_vol_row_sub[64];
static int g_vol_rows_n;
static lv_obj_t *g_gpad_rows[5];
static int g_gpad_rows_n;
static lv_obj_t *g_pill_nodes[2][4];
static lv_obj_t *g_power_labels[2];
static lv_obj_t *g_power_mark[4]; /* brightness, fan, persist, adv */
static lv_obj_t *g_adv_mark[12];
static lv_obj_t *g_adv_btn[2]; /* restore auto, persist */

/* Is obj fully inside the clip area of parent (scroll aware)? */
static bool obj_visible_in(lv_obj_t *parent, lv_obj_t *obj)
{
    lv_area_t pa, oa;
    lv_obj_get_coords(parent, &pa);
    lv_obj_get_coords(obj, &oa);
    return oa.y1 >= pa.y1 && oa.y2 <= pa.y2;
}


static void build_device_pane(void)
{
    bool is_bt = g_focus == 1;
    int pad = 14;
    int cw = g_pane_w - pad * 2;
    char title[64];
    snprintf(title, sizeof(title), "%s  %d",
             tr(is_bt ? "蓝牙设备" : "可用网络"), g_dev_count);
    pane_label(g_detail, title, g_font_name, uik.text, pad, 2,
               cw, 42);

    lv_obj_t *list = lv_obj_create(g_detail);
    lv_obj_remove_style_all(list);
    lv_obj_set_pos(list, SC(pad), SC(50));
    lv_obj_set_size(list, SC(cw), SC(g_pane_h - 72));
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    pane_scrollbar_style(list);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);

    if (g_dev_count == 0) {
        const char *msg;
        if (is_bt) {
            if (!g_bt_avail) msg = "BlueZ 不可用";
            else if (g_bt_scanning) msg = "扫描中...";
            else if (!g_bt_enabled) msg = "蓝牙已关闭";
            else msg = "未发现设备";
        } else {
            if (!g_wifi_avail) msg = "NetworkManager 不可用";
            else if (g_wifi_scanning) msg = "扫描中...";
            else if (!g_wifi_enabled) msg = "Wi-Fi 已关闭";
            else msg = "未发现网络";
        }
        if (g_iisu) {
            int sz = 84;
            int bx = (cw - sz) / 2;
            uint32_t c1 = is_bt ? 0xFF7BA8FFu : 0xFF5CD6FFu;
            uint32_t c2 = is_bt ? 0xFFB27BFFu : 0xFF4D8BFFu;
            (void)uik_gradient_badge(list, SC(bx), SC(48), SC(sz), c1, c2,
                                     is_bt ? LV_SYMBOL_BLUETOOTH
                                           : LV_SYMBOL_WIFI,
                                     sym_font(40));
            lv_obj_t *t = pane_label(list, tr(msg), g_font_name, PAL.text,
                                     0, 156, cw, 46);
            lv_obj_set_style_text_align(t, LV_TEXT_ALIGN_CENTER, 0);
        } else {
            pane_label(list, tr(msg),
                       g_font_small, uik.text, 10, 8, cw - 30, 36);
        }
        return;
    }

    int row_w = cw - 16;
    int name_x = g_iisu ? 74 : 50;
    lv_obj_t *focus_row = NULL;
    for (int i = 0; i < g_dev_count; i++) {
        int idx = g_item_first + i;
        bool focused = g_col == 1 && g_item_focus == idx;
        bool connected = (g_dev_flags[i] & 1) != 0;
        int y = i * (CTRL_LIST_ROW_H + 4);
        lv_obj_t *row = pane_box(list, 0, y, row_w,
                                 CTRL_LIST_ROW_H, 20, uik.row,
                                 focused ? 58 : (connected ? 48 : 38));
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_border_color(row,
            lv_color_hex(connected ? uik.ok : uik.line), 0);
        lv_obj_set_style_border_opa(row, focused ? 30 : (connected ? 95 : 22), 0);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        add_tap(row, is_bt ? "bt %d" : "wifi %d", idx, idx);
        g_dev_rows[i] = row;
        g_dev_row_conn[i] = connected;
        if (focused) {
            focus_row = row;
            g_focus_obj = row;
            g_focus_radius = 20;
        }

        int ty = (CTRL_LIST_ROW_H - 40) / 2;
        int iy = (CTRL_LIST_ROW_H - 36) / 2;
        if (g_iisu) {
            int bsz = 52;
            uint32_t c1 = is_bt ? 0xFF7BA8FFu : 0xFF5CD6FFu;
            uint32_t c2 = is_bt ? 0xFFB27BFFu : 0xFF4D8BFFu;
            (void)uik_gradient_badge(row, SC(8),
                                     SC((CTRL_LIST_ROW_H - bsz) / 2),
                                     SC(bsz), c1, c2,
                                     is_bt ? LV_SYMBOL_BLUETOOTH
                                           : LV_SYMBOL_WIFI,
                                     sym_font(26));
        } else {
            pane_label(row, is_bt ? LV_SYMBOL_BLUETOOTH : LV_SYMBOL_WIFI,
                       g_font_small, connected ? uik.ok : uik.text,
                       14, iy, 34, 36);
        }
        char meta[64] = "";
        if (is_bt) {
            if (connected) snprintf(meta, sizeof(meta), "已连接");
            else if (g_dev_flags[i] & 2) snprintf(meta, sizeof(meta), "已配对");
        } else {
            /* Wi-Fi rows keep only the signal strength on the right.  The
             * connected state is already shown by the green row rim and
             * signal colour; repeating "已连接" pushed the signal text left
             * and stole a large part of the SSID line on 3:2 / 4:3 panels. */
            if (g_dev_signal[i] > 0)
                snprintf(meta, sizeof(meta), "%d%%", g_dev_signal[i]);
            else if (connected) snprintf(meta, sizeof(meta), "已连接");
        }
        /* Reserve only the actual width of the right-hand signal/status text
         * plus a small gap.  The old fixed 48 % meta column truncated even
         * short SSIDs to a few characters on narrow (3:2 / 4:3) panels. */
        int meta_w = meta[0] ? text_width_design(tr(meta), g_font_small) + 2 : 0;
        int right_pad = 14;
        int name_gap = 8;
        int max_meta_w = row_w - right_pad - name_x - name_gap - 28;
        if (max_meta_w < 0) max_meta_w = 0;
        if (meta_w > max_meta_w) meta_w = max_meta_w;
        int meta_x = row_w - right_pad - meta_w;
        int name_w = meta_x - name_x - (meta_w > 0 ? name_gap : 0);
        if (name_w < 20) name_w = 20;
        lv_obj_t *nm = pane_label(row, g_dev_name[i], g_font_small,
                                 uik.text,
                                 name_x, ty, name_w, 40);
        lv_label_set_long_mode(nm, LV_LABEL_LONG_DOT);
        if (meta[0] && meta_w > 0) {
            lv_obj_t *m = pane_label_right(row, meta, g_font_small,
                                           connected ? uik.ok : uik.text,
                                           meta_x, ty, meta_w, 40);
            lv_label_set_long_mode(m, LV_LABEL_LONG_DOT);
        }
    }
    g_dev_rows_n = g_dev_count;
    lv_obj_update_layout(list);
    g_list_obj = list;
    if (g_restore_list_y >= 0) {
        lv_obj_scroll_to_y(list, g_restore_list_y, LV_ANIM_OFF);
        g_restore_list_y = -1;
    }
    if (focus_row && !obj_visible_in(list, focus_row)) {
        lv_obj_scroll_to_view(focus_row, LV_ANIM_OFF);
        g_focus_scroll_pending = true;
    }
}

static void build_power_pane(void)
{
    int pad = 18;
    int cw = g_pane_w - pad * 2;
    int y = 2;
    pane_label(g_detail, "电源", g_font_name, uik.text, pad, y, 120, 44);
    y += 50;

    /* Battery hero. */
    char big[32], sub[96], health[96];
    if (g_batt >= 0) snprintf(big, sizeof(big), "%d%%", g_batt);
    else snprintf(big, sizeof(big), "AC");
    snprintf(sub, sizeof(sub), "%s  /  %s",
             g_charging ? "充电中" : "使用电池",
             g_batt >= 0 && g_batt <= 15 ? "电量偏低" : "电量正常");
    if (g_health >= 0) {
        if (g_health_label[0])
            snprintf(health, sizeof(health), "电池健康度 %d%%  /  %s",
                     g_health, g_health_label);
        else
            snprintf(health, sizeof(health), "电池健康度 %d%%", g_health);
    } else {
        snprintf(health, sizeof(health), "电池健康度 未知");
    }
    int hero_w = cw * 45 / 100;
    if (hero_w > 200) hero_w = 200;
    if (hero_w < 130) hero_w = 130;
    pane_label(g_detail, big, g_font_big, uik.text, pad, y, hero_w, 80);
    lv_obj_t *sub_l = pane_label(g_detail, sub, g_font_small, uik.text,
                                 pad + hero_w, y + 4, cw - hero_w, 36);
    lv_label_set_long_mode(sub_l, LV_LABEL_LONG_DOT);
    lv_obj_t *health_l = pane_label(g_detail, health, g_font_tiny,
               g_health >= 80 ? uik.ok : (g_health >= 60 ? uik.warn : uik.dim),
               pad + hero_w, y + 42, cw - hero_w, 32);
    lv_label_set_long_mode(health_l, LV_LABEL_LONG_DOT);
    y += 86;
    pane_divider(g_detail, pad, y, cw);
    y += 8;

    /* CPU/GPU mode pills. */
    for (int m = 0; m < 2; m++) {
        bool gpu = m == 1;
        int avail = gpu ? g_gpu_avail : g_perf_avail;
        int count = gpu ? g_gpu_count : g_perf_count;
        int mode = gpu ? g_gpu_mode : g_perf_mode;
        if (!avail || count <= 0) continue;
        bool section_focus = g_col == 1 &&
            ((gpu && g_power_row == 1) || (!gpu && g_power_row == 0));
        g_power_labels[m] = pane_label(g_detail, gpu ? "GPU" : "CPU",
                   g_font_small, section_focus ? uik.accent2 : uik.text,
                   pad, y, 62, 40);
        int gap = 8;
        int bx = pad + 58;
        int bw = (cw - 58 - (count - 1) * gap) / count;
        if (bw > 142) bw = 142;
        if (bw < 58) bw = 58;
        for (int i = 0; i < count; i++) {
            int mv = gpu ? g_gpu_modes[i] : g_perf_modes[i];
            bool current = mode == mv;
            bool focused = section_focus && g_item_focus == i;
            int px = bx + i * (bw + gap);
            if (px + bw > pad + cw) bw = pad + cw - px;
            lv_obj_t *pill = pane_box(g_detail, px, y - 4, bw, 44, 22,
                                      current ? uik.accent : uik.pill,
                                      current ? 150 : 235);
            lv_obj_set_style_border_width(pill, 1, 0);
            lv_obj_set_style_border_color(pill, lv_color_hex(uik.line), 0);
            lv_obj_set_style_border_opa(pill, 26, 0);
            lv_obj_add_flag(pill, LV_OBJ_FLAG_CLICKABLE);
            add_tap(pill, gpu ? "gmode %d" : "cmode %d", mv, mv);
            g_pill_nodes[m][i] = pill;
            if (focused) {
                g_focus_obj = pill;
                g_focus_radius = 22;
            }
            const char *lab = gpu ? g_gpu_labels[i] : g_perf_labels[i];
            lv_obj_t *l = pane_label(pill, lab, g_font_tiny,
                                     current ? 0xFFFFFFu : uik.text,
                                     0, 7, bw, 32);
            lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        }
        y += 50;
    }
    pane_divider(g_detail, pad, y, cw);
    y += 8;

    /* Brightness. */
    char bpct[24];
    if (g_bright_avail) snprintf(bpct, sizeof(bpct), "%d%%", g_bright);
    else snprintf(bpct, sizeof(bpct), "--");
    g_power_mark[0] = pane_focus_marker(g_detail, pad - 4, y - 6, cw + 8, 70, 12);
    if (g_col == 1 && g_power_row == 2) {
        g_focus_obj = g_power_mark[0];
        g_focus_radius = 12;
    }
    pane_label(g_detail, "亮度", g_font_small, uik.text, pad, y, 120, 36);
    pane_label_right(g_detail, bpct, g_font_small, uik.text,
                     pad + cw - 98, y, 90, 36);
    pane_slider(g_detail, pad, y + 32, cw - 10, g_bright,
                g_bright_avail ? "bright %d" : NULL, 1, 100);
    y += 62;
    pane_divider(g_detail, pad, y, cw);
    y += 8;

    /* Fan. */
    char fan_s[96];
    if (!g_fan_avail) {
        snprintf(fan_s, sizeof(fan_s), "不可用");
    } else if (!g_fan_manual) {
        snprintf(fan_s, sizeof(fan_s), "自动");
    } else {
        snprintf(fan_s, sizeof(fan_s), "手动 %d%%", g_fan_pct);
    }
    if (g_fan_temp > 0) {
        char t[32];
        snprintf(t, sizeof(t), "  %d°C", g_fan_temp);
        strncat(fan_s, t, sizeof(fan_s) - strlen(fan_s) - 1);
    }
    g_power_mark[1] = pane_focus_marker(g_detail, pad - 4, y - 6, cw + 8, 72, 12);
    if (g_col == 1 && g_power_row == 3) {
        g_focus_obj = g_power_mark[1];
        g_focus_radius = 12;
    }
    pane_label(g_detail, "风扇", g_font_small, uik.text, pad, y, 78, 36);
    pane_label(g_detail, fan_s, g_font_small, uik.text, pad + 72, y,
               cw - 220, 36);
    lv_obj_t *ftog = pane_box(g_detail, pad + cw - 96, y - 4, 96, 40, 20,
                               g_fan_manual ? uik.accent : uik.pill, 235);
    lv_obj_set_style_border_width(ftog, 1, 0);
    lv_obj_set_style_border_color(ftog, lv_color_hex(uik.line), 0);
    lv_obj_set_style_border_opa(ftog, 30, 0);
    lv_obj_add_flag(ftog, LV_OBJ_FLAG_CLICKABLE);
    add_tap(ftog, "fantoggle", -1, -1);
    lv_obj_t *ftl = pane_label(ftog, g_fan_manual ? "手动" : "自动",
                               g_font_tiny,
                               g_fan_manual ? 0xFFFFFFu : uik.text,
                               0, 5, 96, 32);
    lv_obj_set_style_text_align(ftl, LV_TEXT_ALIGN_CENTER, 0);
    int fan_pct = g_fan_pct < 5 ? 5 : (g_fan_pct > 100 ? 100 : g_fan_pct);
    pane_slider(g_detail, pad, y + 34, cw - 10, fan_pct,
                g_fan_avail ? "fan %d" : NULL, 5, 100);
    y += 68;
    g_power_mark[2] = pane_focus_marker(g_detail, pad - 4, y - 2, cw + 8, 42, 10);
    if (g_col == 1 && g_power_row == 4) {
        g_focus_obj = g_power_mark[2];
        g_focus_radius = 10;
    }
    lv_obj_t *fpersist = pane_box(g_detail, pad, y, cw, 42, 12,
                                  uik.row, 40);
    lv_obj_add_flag(fpersist, LV_OBJ_FLAG_CLICKABLE);
    add_tap(fpersist, "fanpersist", -1, -1);
    pane_label(fpersist, g_fan_persist ? "持久化风扇: 开" : "持久化风扇: 关",
               g_font_small, g_fan_persist ? uik.accent2 : uik.text,
               12, 4, cw - 24, 34);
    y += 48;
    pane_divider(g_detail, pad, y, cw);
    y += 8;

    /* Advanced frequency. */
    lv_obj_t *advhead = pane_box(g_detail, pad, y, cw, 42, 10, uik.row, 0);
    lv_obj_add_flag(advhead, LV_OBJ_FLAG_CLICKABLE);
    add_tap(advhead, "advtoggle", -1, -1);
    g_power_mark[3] = pane_focus_marker(g_detail, pad, y, cw, 42, 10);
    if (g_col == 1 && g_power_row == 5 && (!g_adv_open || g_adv_focus < 0)) {
        g_focus_obj = g_power_mark[3];
        g_focus_radius = 10;
    }
    pane_label(advhead, "高级频率", g_font_small, uik.text, 6, 4, 260, 34);
    lv_obj_t *chev = pane_label(advhead, g_adv_open ? LV_SYMBOL_UP : LV_SYMBOL_DOWN,
                                g_font_tiny, uik.text, cw - 40, 6, 30, 30);
    (void)chev;
    y += 46;
    if (g_adv_open) {
        for (int i = 0; i < g_adv_count; i++) {
            AdvRow *a = &g_adv[i];
            g_adv_mark[i] = pane_focus_marker(g_detail, pad, y - 2, cw, 78, 8);
            if (g_col == 1 && g_power_row == 5 && g_adv_focus == i) {
                g_focus_obj = g_adv_mark[i];
                g_focus_radius = 8;
            }
            char lab[96];
            if (a->gpu && a->unit[0] && strcmp(a->unit, "level") == 0)
                snprintf(lab, sizeof(lab), "%s  %d/%d", a->label,
                         a->cur + 1, a->max + 1);
            else
                snprintf(lab, sizeof(lab), "%s  %d MHz", a->label, a->display);
            pane_label(g_detail, lab, g_font_name, uik.text, pad + 4, y, cw - 8, 44);
            char cmd[64];
            snprintf(cmd, sizeof(cmd), a->gpu ? "advgpu %%d" : "advcpu %d %%d",
                     a->cluster);
            pane_slider(g_detail, pad + 6, y + 46, cw - 18,
                        a->max > 0 ? a->cur * 100 / a->max : 0,
                        cmd, 0, a->max);
            y += 78;
        }
        int bw = (cw - 8) / 2;
        lv_obj_t *rst = pane_box(g_detail, pad, y, bw, 50, 12, uik.pill, 235);
        lv_obj_add_flag(rst, LV_OBJ_FLAG_CLICKABLE);
        add_tap(rst, "advrestore", -1, -1);
        g_adv_btn[0] = rst;
        lv_obj_t *rl = pane_label(rst, "恢复自动", g_font_small, uik.text,
                                  0, 7, bw, 40);
        lv_obj_set_style_text_align(rl, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_t *fp = pane_box(g_detail, pad + bw + 8, y, bw, 50, 12,
                                uik.pill, 235);
        lv_obj_add_flag(fp, LV_OBJ_FLAG_CLICKABLE);
        add_tap(fp, "freqpersist", -1, -1);
        g_adv_btn[1] = fp;
        char fpl[40];
        snprintf(fpl, sizeof(fpl), "持久化: %s", g_freq_persist ? "开" : "关");
        lv_obj_t *fl = pane_label(fp, fpl, g_font_small,
                                  g_freq_persist ? uik.accent2 : uik.text,
                                  0, 7, bw, 40);
        lv_obj_set_style_text_align(fl, LV_TEXT_ALIGN_CENTER, 0);
        if (g_col == 1 && g_power_row == 5 && g_adv_open) {
            if (g_adv_focus == g_adv_count) {
                g_focus_obj = g_adv_btn[0];
                g_focus_radius = 12;
            } else if (g_adv_focus == g_adv_count + 1) {
                g_focus_obj = g_adv_btn[1];
                g_focus_radius = 12;
            }
        }
        y += 58;
    }

    /* CPU scheduler (sched_ext / SCX) entry row. */
    pane_divider(g_detail, pad, y, cw);
    y += 8;
    lv_obj_t *scxrow = pane_box(g_detail, pad, y, cw, 42, 12, uik.row, 40);
    lv_obj_add_flag(scxrow, LV_OBJ_FLAG_CLICKABLE);
    add_tap(scxrow, "scxopen", -1, -1);
    g_scx_mark = pane_focus_marker(g_detail, pad, y, cw, 42, 12);
    if (g_col == 1 && g_power_row == 6) {
        g_focus_obj = g_scx_mark;
        g_focus_radius = 12;
    }
    pane_label(scxrow, "CPU 调度器", g_font_small, uik.text, 12, 4, 170, 34);
    char scxv[128];
    if (!g_scx_available)
        snprintf(scxv, sizeof(scxv), "不可用");
    else if (g_scx_busy)
        snprintf(scxv, sizeof(scxv), "切换中…");
    else
        snprintf(scxv, sizeof(scxv), "%s",
                 g_scx_status[0] ? g_scx_status : "默认（EEVDF）");
    lv_obj_t *sv = pane_label_right(scxrow, scxv, g_font_tiny,
                                    g_scx_warn[0] ? uik.warn : uik.accent2,
                                    180, 6, cw - 192, 30);
    lv_label_set_long_mode(sv, LV_LABEL_LONG_DOT);
    y += 48;

    if (!g_flat) {
        const char *raw = g_col == 1 ? "A 应用   B 返回"
                                     : "右键进入电源调节   B 返回";
        char thint[160], phint[192];
        snprintf(thint, sizeof(thint), "%s", tr(raw));
        pad_hints_apply(pad_hints_read_family(), thint, phint, sizeof(phint));
        lv_obj_t *hint = pane_label(g_detail, phint, g_font_tiny, uik.text,
                                    pad, y + 2, cw, 30);
        (void)hint;
    }

    lv_obj_update_layout(g_detail);
    int cur = lv_obj_get_scroll_y(g_detail);
    if (g_restore_detail_y >= 0) {
        cur = g_restore_detail_y;
        lv_obj_scroll_to_y(g_detail, cur, LV_ANIM_OFF);
        g_restore_detail_y = -1;
    }
    /* Keep the focused control visible when the advanced list is expanded,
     * but never yank the pane back to the top on every key press. */
    if (g_col == 1 && g_focus_obj) {
        detail_ensure_visible(g_focus_obj);
    } else if (g_col != 1) {
        lv_obj_scroll_to_y(g_detail, 0, LV_ANIM_OFF);
    }
    (void)cur;
}

static void build_volume_pane(void)
{
    int pad = 14;
    int cw = g_pane_w - pad * 2;
    int y = 2;
    pane_label(g_detail, "音量", g_font_name, uik.text, pad, y, 120, 48);
    char top[64];
    if (!g_vol_avail) snprintf(top, sizeof(top), "系统音量不可用");
    else if (g_vol_muted) snprintf(top, sizeof(top), "主音量 静音");
    else snprintf(top, sizeof(top), "主音量 %d%%", g_vol);
    int top_w = cw * 55 / 100;
    if (top_w > 240) top_w = 240;
    if (top_w < 110) top_w = 110;
    pane_label_right(g_detail, top, g_font_small, uik.text,
                     pad + cw - top_w, y + 8, top_w, 40);
    y += 56;

    lv_obj_t *list = lv_obj_create(g_detail);
    lv_obj_remove_style_all(list);
    lv_obj_set_pos(list, SC(pad), SC(y));
    lv_obj_set_size(list, SC(cw), SC(g_pane_h - y - 22));
    lv_obj_set_style_pad_all(list, 0, 0);
    lv_obj_set_style_bg_opa(list, LV_OPA_TRANSP, 0);
    lv_obj_set_scroll_dir(list, LV_DIR_VER);
    pane_scrollbar_style(list);
    lv_obj_add_flag(list, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *focus_row = NULL;
    int ry = 0;
    for (int i = 0; i < g_volrow_count; i++) {
        VolRowView *r = &g_volrows[i];
        bool sub = r->kind == 2 || r->kind == 4 || r->kind == 8;
        bool focused = g_col == 1 && g_item_focus == i;
        int row_h = 60;
        int x = sub ? 14 : 0;
        int w = cw - 16 - (sub ? 14 : 0);
        lv_obj_t *row = pane_box(list, x, ry, w, row_h, 12, uik.row,
                                 focused ? 46 : (sub ? 28 : 36));
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(uik.line), 0);
        lv_obj_set_style_border_opa(row, focused ? 30 : 20, 0);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        add_tap(row, "volact %d", i, i);
        g_vol_rows[i] = row;
        g_vol_row_sub[i] = sub;
        if (focused) {
            focus_row = row;
            g_focus_obj = row;
            g_focus_radius = 12;
        }

        int tx = 14;
        if (r->selected) {
            pane_label(row, LV_SYMBOL_OK, g_font_tiny, uik.ok, 12, 14, 26, 30);
            tx = 34;
        }
        int val_w = cw * 42 / 100;
        if (val_w > 210) val_w = 210;
        if (val_w < 84) val_w = 84;
        /* Leave room for the expand chevron on the right of sub rows. */
        int val_right = r->expandable ? 44 : 14;
        lv_obj_t *lab = pane_label(row, r->label, g_font_small, uik.text,
                                   tx, 6, w - tx - val_w - val_right - 6, 40);
        lv_label_set_long_mode(lab, LV_LABEL_LONG_DOT);
        char val[96];
        snprintf(val, sizeof(val), "%s", r->value);
        if (r->pct >= 0 && !val[0])
            snprintf(val, sizeof(val), "%s%d%%", r->muted ? "静音 " : "", r->pct);
        if (val[0]) {
            lv_obj_t *v = pane_label_right(row, val, g_font_small,
                                           r->selected ? uik.accent2 : uik.text,
                                           w - val_w - val_right, 6, val_w, 40);
            lv_label_set_long_mode(v, LV_LABEL_LONG_DOT);
        }
        if (r->expandable)
            pane_label(row, r->expanded ? LV_SYMBOL_UP : LV_SYMBOL_DOWN,
                       g_font_tiny, uik.text, w - 30, 12, 26, 30);
        if (r->pct >= 0) {
            char cmd[40];
            snprintf(cmd, sizeof(cmd), "volset %d %%d", i);
            pane_slider(list, x + 14, ry + row_h - 11, w - 28, r->pct,
                        cmd, 0, 100);
        }
        ry += row_h + 7;
    }
    g_vol_rows_n = g_volrow_count;
    lv_obj_update_layout(list);
    g_list_obj = list;
    if (g_restore_list_y >= 0) {
        lv_obj_scroll_to_y(list, g_restore_list_y, LV_ANIM_OFF);
        g_restore_list_y = -1;
    }
    if (focus_row && !obj_visible_in(list, focus_row)) {
        lv_obj_scroll_to_view(focus_row, LV_ANIM_OFF);
        g_focus_scroll_pending = true;
    }
}

static void build_gamepad_pane(void)
{
    int pad = 14;
    int cw = g_pane_w - pad * 2;
    int y = 2;
    pane_label(g_detail, "手柄", g_font_name, uik.text, pad, y, 150, 48);

    lv_obj_t *rf = pane_box(g_detail, pad + cw - 104, y + 4, 104, 40, 20,
                            uik.pill, 225);
    lv_obj_set_style_border_width(rf, 1, 0);
    lv_obj_set_style_border_color(rf, lv_color_hex(uik.line), 0);
    lv_obj_set_style_border_opa(rf, 28, 0);
    lv_obj_add_flag(rf, LV_OBJ_FLAG_CLICKABLE);
    add_tap(rf, "gpadrefresh", -1, -1);
    lv_obj_t *rl = pane_label(rf, LV_SYMBOL_REFRESH " 刷新", g_font_tiny,
                              uik.text, 0, 5, 104, 30);
    lv_obj_set_style_text_align(rl, LV_TEXT_ALIGN_CENTER, 0);
    y += 54;

    char cur[96];
    if (g_gpad_switching)
        snprintf(cur, sizeof(cur), "%s", tr("正在切换手柄预设…"));
    else if (g_gpad_current >= 0 && g_gpad_current < 5)
        snprintf(cur, sizeof(cur), "%s", tr(GPAD_LABELS[g_gpad_current]));
    else
        snprintf(cur, sizeof(cur), "%s", tr("未检测到手柄后端"));
    int status_h = g_gpad_status[0] ? 30 : 0;
    int card_h = 10 + 42 + (status_h ? 2 + status_h : 0) + 6;
    lv_obj_t *card = pane_box(g_detail, pad, y, cw, card_h, 16, uik.row, 44);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(uik.line), 0);
    lv_obj_set_style_border_opa(card, 22, 0);
    pane_label(card, "当前预设", g_font_small, uik.subtext, 14, 2, 150, 40);
    lv_obj_t *cv = pane_label_right(card, cur, g_font_small,
                                    g_gpad_switching ? uik.accent2 : uik.text,
                                    150, 2, cw - 164, 40);
    lv_label_set_long_mode(cv, LV_LABEL_LONG_DOT);
    if (g_gpad_status[0]) {
        lv_obj_t *st = pane_label(card, g_gpad_status, g_font_tiny, uik.subtext,
                                  14, 44, cw - 28, status_h);
        lv_label_set_long_mode(st, LV_LABEL_LONG_DOT);
    }
    y += card_h + 8;

    if (g_gpad_msg[0]) {
        int msg_h = wrapped_h_design(g_gpad_msg, g_font_tiny, cw, 32);
        bool is_err = strncmp(g_gpad_msg, "error", 5) == 0;
        lv_obj_t *ml = pane_label(g_detail, g_gpad_msg, g_font_tiny,
                                  is_err ? uik.warn : uik.accent2,
                                  pad, y, cw, msg_h);
        lv_label_set_long_mode(ml, LV_LABEL_LONG_WRAP);
        y += msg_h + 4;
    }

    g_gpad_rows_n = 0;
    memset(g_gpad_rows, 0, sizeof(g_gpad_rows));
    int rh = 72, rg = 8;
    for (int i = 0; i < 5; i++) {
        bool focused = g_col == 1 && g_item_focus == i;
        bool current = g_gpad_current == i;
        lv_obj_t *row = pane_box(g_detail, pad, y, cw, rh, 14, uik.row,
                                 focused ? 58 : 38);
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(uik.line), 0);
        lv_obj_set_style_border_opa(row, focused ? 34 : 20, 0);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        add_tap(row, "gprofile %d", i, i);
        g_gpad_rows[i] = row;
        g_gpad_rows_n = i + 1;
        if (focused) {
            g_focus_obj = row;
            g_focus_radius = 14;
        }
        int bd = 44;
        int bx = 12;
        int by = (rh - bd) / 2;
        uik_pad_profile_badge(row, SC(bx), SC(by), SC(bd), i, g_font_tiny);
        int tx = bx + bd + 12;
        int right = current ? 46 : 18;
        if (current)
            pane_label(row, LV_SYMBOL_OK, g_font_small, uik.ok,
                       cw - 34, 16, 28, 36);
        lv_obj_t *lab = pane_label(row, GPAD_LABELS[i], g_font_name, uik.text,
                                   tx, 3, cw - tx - right, 40);
        lv_label_set_long_mode(lab, LV_LABEL_LONG_DOT);
        lv_obj_t *ds = pane_label(row, GPAD_DESC[i], g_font_tiny, uik.subtext,
                                  tx, 38, cw - tx - right, 30);
        lv_label_set_long_mode(ds, LV_LABEL_LONG_DOT);
        y += rh + rg;
    }
    if (!g_flat) {
        char thint[128], phint[160];
        snprintf(thint, sizeof(thint), "%s", tr("A 切换   B 返回"));
        pad_hints_apply(pad_hints_read_family(), thint, phint, sizeof(phint));
        lv_obj_t *hint = pane_label(g_detail, phint, g_font_tiny, uik.text,
                                    pad, y + 2, cw, 32);
        (void)hint;
    }
    lv_obj_update_layout(g_detail);
    if (g_col == 1 && g_focus_obj) detail_ensure_visible(g_focus_obj);
}

static uint32_t jl_ctrl_hex(const char *s)
{
    if (!s) return 0x2be0d8;
    if (*s == '#') s++;
    char *end = NULL;
    unsigned long v = strtoul(s, &end, 16);
    if (!end || end == s) return 0x2be0d8;
    return (uint32_t)(v & 0xFFFFFFu);
}

static void build_light_pane(void)
{
    int pad = 20;
    int cw = g_pane_w - pad * 2;
    int y = 4;
    g_light_rows_n = 0;
    memset(g_light_rows, 0, sizeof(g_light_rows));

    lv_obj_t *title = pane_label(g_detail,
                                 g_jl_dev[0] ? g_jl_dev : "摇杆灯",
                                 g_font_name, uik.text, pad, y, cw - 190, 48);
    lv_label_set_long_mode(title, LV_LABEL_LONG_DOT);
    char st[128];
    if (!g_jl_avail) snprintf(st, sizeof(st), "不支持");
    else if (!g_jl_on) snprintf(st, sizeof(st), "已关闭");
    else if (strcmp(g_jl_mode, "effect") == 0)
        snprintf(st, sizeof(st), "灯效: %s", g_jl_effect[0] ? g_jl_effect : "灯效");
    else snprintf(st, sizeof(st), "静态: %s", g_jl_color);
    lv_obj_t *sv = pane_label_right(g_detail, st, g_font_tiny,
                                    g_jl_on ? uik.ok : uik.dim,
                                    pad + cw - 190, y + 4, 190, 42);
    lv_label_set_long_mode(sv, LV_LABEL_LONG_DOT);
    y += 58;

    if (!g_jl_avail) {
        lv_obj_t *card = pane_box(g_detail, pad, y, cw, 148, 18, uik.row, 42);
        lv_obj_t *msg = pane_label(card, "当前设备不支持摇杆灯",
                                   g_font_small, uik.subtext, 16, 30,
                                   cw - 32, 42);
        lv_obj_set_style_text_align(msg, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_t *sub = pane_label(card,
                                   "未检测到匹配的摇杆灯设备 profile",
                                   g_font_tiny, uik.dim, 16, 82,
                                   cw - 32, 36);
        lv_obj_set_style_text_align(sub, LV_TEXT_ALIGN_CENTER, 0);
        return;
    }

    /* 0: power toggle */
    {
        bool focused = g_col == 1 && g_item_focus == 0;
        lv_obj_t *row = pane_box(g_detail, pad, y, cw, 72, 16, uik.row,
                                 focused ? 58 : 38);
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(uik.line), 0);
        lv_obj_set_style_border_opa(row, focused ? 34 : 20, 0);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        add_tap(row, "lighttoggle", -1, -1);
        g_light_rows[0] = row;
        g_light_rows_n = 1;
        if (focused) { g_focus_obj = row; g_focus_radius = 16; }
        pane_label(row, "摇杆灯", g_font_small, uik.text, 18, 15, 200, 40);
        int sw_w = 72, sw_h = 38;
        int sw_x = cw - sw_w - 18;
        lv_obj_t *sw = pane_box(row, sw_x, (72 - sw_h) / 2, sw_w, sw_h,
                                sw_h / 2,
                                g_jl_on ? uik.ok : uik.pill,
                                g_jl_on ? 230 : 235);
        lv_obj_remove_flag(sw, LV_OBJ_FLAG_CLICKABLE);
        pane_box(sw, g_jl_on ? sw_w - sw_h + 4 : 4, 4, sw_h - 8, sw_h - 8,
                 (sw_h - 8) / 2, g_jl_on ? 0xFFFFFFu : uik.subtext, 255);
        pane_label_right(row, g_jl_on ? "开启" : "关闭", g_font_small,
                         g_jl_on ? uik.ok : uik.subtext,
                         sw_x - 104, 15, 94, 40);
    }
    y += 84;

    /* 1: brightness slider */
    {
        bool focused = g_col == 1 && g_item_focus == 1;
        lv_obj_t *row = pane_box(g_detail, pad, y, cw, 94, 16, uik.row,
                                 focused ? 58 : 38);
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(uik.line), 0);
        lv_obj_set_style_border_opa(row, focused ? 34 : 20, 0);
        g_light_rows[1] = row;
        g_light_rows_n = 2;
        if (focused) { g_focus_obj = row; g_focus_radius = 16; }
        pane_label(row, "亮度", g_font_small, uik.text, 18, 12, 160, 38);
        char bbuf[24];
        snprintf(bbuf, sizeof(bbuf), "%d%%", g_jl_bright);
        pane_label_right(row, bbuf, g_font_small, uik.text,
                         cw - 110, 12, 92, 38);
        pane_slider(row, 18, 58, cw - 44, g_jl_bright,
                    "lightbright %d", 0, 100);
    }
    y += 104;

    /* 2..7: quick static colors (responsive grid) */
    pane_label(g_detail, "快捷颜色", g_font_tiny, uik.subtext,
               pad, y, cw, 30);
    y += 32;
    {
        static const char *const sw[6] = {
            "#ffffff", "#ff0000", "#00ff00", "#0000ff", "#ffff00", "#2be0d8"
        };
        int cols = cw < 520 ? 3 : 6;
        int gap = 10;
        int bw = (cw - gap * (cols - 1)) / cols;
        if (bw < 52) bw = 52;
        int bh = 56;
        for (int i = 0; i < 6; i++) {
            int r = i / cols, c = i % cols;
            int bx = pad + c * (bw + gap);
            int by = y + r * (bh + gap);
            bool focused = g_col == 1 && g_item_focus == 2 + i;
            bool active = g_jl_on && strcmp(g_jl_mode, "effect") != 0 &&
                          strcasecmp(g_jl_color, sw[i]) == 0;
            lv_obj_t *box = pane_box(g_detail, bx, by,
                                     bw, bh, 14, uik.row, focused ? 70 : 40);
            lv_obj_set_style_border_width(box, active || focused ? 2 : 1, 0);
            lv_obj_set_style_border_color(box, lv_color_hex(active ? uik.ok : uik.line), 0);
            lv_obj_set_style_border_opa(box, active ? 220 : (focused ? 140 : 26), 0);
            lv_obj_add_flag(box, LV_OBJ_FLAG_CLICKABLE);
            char cmd[48];
            snprintf(cmd, sizeof(cmd), "lightcolor %s", sw[i]);
            add_tap(box, cmd, -1, -1);
            g_light_rows[2 + i] = box;
            if (focused) { g_focus_obj = box; g_focus_radius = 14; }
            int d = 28;
            lv_obj_t *dot = pane_box(box, (bw - d) / 2, (bh - d) / 2, d, d,
                                     d / 2, jl_ctrl_hex(sw[i]), 255);
            lv_obj_remove_flag(dot, LV_OBJ_FLAG_CLICKABLE);
        }
        g_light_rows_n = 8;
        y += ((6 + cols - 1) / cols) * (bh + gap) + 6;
    }

    /* 8..11: quick effects (responsive grid) */
    pane_label(g_detail, "快捷灯效", g_font_tiny, uik.subtext,
               pad, y, cw, 30);
    y += 32;
    {
        static const char *const names[4] = {"rainbow", "breath", "chase", "fire"};
        static const char *const labels[4] = {"彩虹流动", "单色呼吸", "跑马灯", "火焰渐变"};
        int cols = cw < 520 ? 2 : 4;
        int gap = 10;
        int bw = (cw - gap * (cols - 1)) / cols;
        if (bw < 96) bw = 96;
        int bh = 58;
        for (int i = 0; i < 4; i++) {
            int r = i / cols, c = i % cols;
            int px = pad + c * (bw + gap);
            int py = y + r * (bh + gap);
            bool focused = g_col == 1 && g_item_focus == 8 + i;
            bool active = g_jl_on && strcmp(g_jl_mode, "effect") == 0 &&
                          (strcmp(g_jl_effect, labels[i]) == 0 ||
                           strcmp(g_jl_effect, names[i]) == 0);
            lv_obj_t *pill = pane_box(g_detail, px, py, bw, bh, 16,
                                      active ? uik.accent : uik.pill,
                                      active ? 150 : 235);
            lv_obj_set_style_border_width(pill, active || focused ? 2 : 1, 0);
            lv_obj_set_style_border_color(pill, lv_color_hex(active ? uik.ok : uik.line), 0);
            lv_obj_set_style_border_opa(pill, active ? 200 : (focused ? 150 : 28), 0);
            lv_obj_add_flag(pill, LV_OBJ_FLAG_CLICKABLE);
            char cmd[48];
            snprintf(cmd, sizeof(cmd), "lighteffect %s", names[i]);
            add_tap(pill, cmd, -1, -1);
            g_light_rows[8 + i] = pill;
            if (focused) { g_focus_obj = pill; g_focus_radius = 16; }
            lv_obj_t *l = pane_label(pill, labels[i], g_font_small,
                                     active ? 0xFFFFFFu : uik.text,
                                     0, (bh - 40) / 2, bw, 40);
            lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
        }
        g_light_rows_n = 12;
        y += ((4 + cols - 1) / cols) * (bh + gap) + 4;
    }

    /* 12: open full Settings lighting category */
    {
        bool focused = g_col == 1 && g_item_focus == 12;
        lv_obj_t *row = pane_box(g_detail, pad, y, cw, 64, 16, uik.row,
                                 focused ? 58 : 38);
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(uik.line), 0);
        lv_obj_set_style_border_opa(row, focused ? 34 : 20, 0);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        add_tap(row, "lightsettings", -1, -1);
        g_light_rows[12] = row;
        g_light_rows_n = 13;
        if (focused) { g_focus_obj = row; g_focus_radius = 16; }
        pane_label(row, "更多灯效与预设", g_font_small, uik.text,
                   18, 14, cw - 170, 38);
        pane_label_right(row, "打开设置 >", g_font_tiny, uik.accent2,
                         cw - 174, 14, 156, 38);
    }
    y += 78;

    if (!g_flat) {
        char thint[128], phint[160];
        snprintf(thint, sizeof(thint), "%s", tr("A 切换/确认   B 返回   左右调节亮度"));
        pad_hints_apply(pad_hints_read_family(), thint, phint, sizeof(phint));
        lv_obj_t *hint = pane_label(g_detail, phint, g_font_tiny, uik.subtext,
                                    pad, y, cw, 36);
        lv_label_set_long_mode(hint, LV_LABEL_LONG_WRAP);
    }
    lv_obj_update_layout(g_detail);
    if (g_col == 1 && g_focus_obj) detail_ensure_visible(g_focus_obj);
}

static void build_scx_pane(void)
{
    int pad = 14;
    int cw = g_pane_w - pad * 2;
    int y = 2;
    lv_obj_t *back = pane_box(g_detail, pad, y + 2, 112, 44, 12, uik.pill, 235);
    lv_obj_add_flag(back, LV_OBJ_FLAG_CLICKABLE);
    add_tap(back, "scxback", -1, -1);
    lv_obj_t *bl = pane_label(back, LV_SYMBOL_LEFT " 返回", g_font_small,
                              uik.text, 0, 5, 112, 36);
    lv_obj_set_style_text_align(bl, LV_TEXT_ALIGN_CENTER, 0);
    char scx_title[128];
    if (g_scx_pane == 2) {
        const char *sl = (g_scx_pane_sched >= 0 &&
                          g_scx_pane_sched < g_scx_sched_rows_n &&
                          g_scx_sched_rows[g_scx_pane_sched].label[0])
                             ? g_scx_sched_rows[g_scx_pane_sched].label
                             : "调度器";
        snprintf(scx_title, sizeof(scx_title), "%s", sl);
    } else {
        snprintf(scx_title, sizeof(scx_title), "CPU 调度器");
    }
    pane_label(g_detail, scx_title,
               g_font_name, uik.text, pad + 124, y + 2, cw - 124, 46);
    y += 58;

    char phase_s[64];
    if (!g_scx_available) {
        snprintf(phase_s, sizeof(phase_s), "内核不支持 sched_ext");
    } else {
        static const char *pn[] = {
            "未启用（EEVDF）", "正在启用…", "已启用", "正在停止…", "状态未知"
        };
        int pi = (g_scx_phase >= 0 && g_scx_phase < 5) ? g_scx_phase : 4;
        snprintf(phase_s, sizeof(phase_s), "%s", pn[pi]);
    }
    int warn_h = g_scx_warn[0] ? wrapped_h_design(g_scx_warn, g_font_small,
                                                  cw - 32, 44) : 0;
    int card_h = 8 + 42 + 2 + 44 + (g_scx_warn[0] ? 4 + warn_h : 0) + 4;
    lv_obj_t *card = pane_box(g_detail, pad, y, cw, card_h, 16, uik.row, 44);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(uik.line), 0);
    lv_obj_set_style_border_opa(card, 22, 0);
    pane_label(card, "当前生效", g_font_small, uik.subtext, 14, 4, 150, 42);
    lv_obj_t *pv = pane_label_right(card, phase_s, g_font_small, uik.text,
                                    164, 4, cw - 178, 42);
    (void)pv;
    int status_y = 4 + 42 + 2;
    lv_obj_t *st = pane_label(card, g_scx_status[0] ? g_scx_status : "默认（EEVDF）",
                              g_font_name, uik.accent2, 14, status_y,
                              cw - 28, 46);
    lv_label_set_long_mode(st, LV_LABEL_LONG_DOT);
    if (g_scx_warn[0]) {
        lv_obj_t *wl = pane_label(card, g_scx_warn, g_font_small, uik.warn,
                                  14, status_y + 44 + 4,
                                  cw - 28, warn_h);
        lv_label_set_long_mode(wl, LV_LABEL_LONG_WRAP);
    }
    y += card_h + 10;

    const char *note_s =
        "实验性/性能取向功能，可能影响帧率、发热和续航。\n"
        "停止或出错会自动回退到内核默认 EEVDF。\n"
        "推荐首选 scx_lavd，备选 scx_bpfland。";
    int note_h = wrapped_h_design(note_s, g_font_small, cw, 44);
    lv_obj_t *note = pane_label(g_detail, note_s, g_font_small, uik.subtext,
                                pad, y, cw, note_h);
    lv_label_set_long_mode(note, LV_LABEL_LONG_WRAP);
    y += note_h + 12;

    g_scx_rows_n = 0;
    memset(g_scx_rows, 0, sizeof(g_scx_rows));
    const ScxRowView *rows = g_scx_pane == 2 ? g_scx_mode_rows : g_scx_sched_rows;
    int rn = g_scx_pane == 2 ? g_scx_mode_rows_n : g_scx_sched_rows_n;
    int focus = g_scx_pane == 2 ? g_scx_mode_focus : g_scx_sched_focus;
    for (int i = 0; i < rn && i < 8; i++) {
        const ScxRowView *r = &rows[i];
        bool focused = g_col == 1 && focus == i;
        int rh = 68;
        lv_obj_t *row = pane_box(g_detail, pad, y, cw, rh, 12,
                                 uik.row, focused ? 58 : 38);
        lv_obj_set_style_border_width(row, 1, 0);
        lv_obj_set_style_border_color(row, lv_color_hex(uik.line), 0);
        lv_obj_set_style_border_opa(row, focused ? 34 : 20, 0);
        lv_obj_add_flag(row, LV_OBJ_FLAG_CLICKABLE);
        add_tap(row, g_scx_pane == 2 ? "scxmode %d" : "scxsched %d", i, i);
        g_scx_rows[i] = row;
        g_scx_rows_n = i + 1;
        if (focused) {
            g_focus_obj = row;
            g_focus_radius = 12;
        }
        int tx = 14;
        if (r->selected) {
            pane_label(row, LV_SYMBOL_OK, g_font_small, uik.ok, 12, 16, 28, 36);
            tx = 42;
        }
        int lw = cw - tx - (r->note[0] ? 190 : 24);
        lv_obj_t *lab = pane_label(row, r->label, g_font_name, uik.text,
                                   tx, 10, lw, 46);
        lv_label_set_long_mode(lab, LV_LABEL_LONG_DOT);
        if (r->note[0]) {
            lv_obj_t *nv = pane_label_right(row, r->note, g_font_small, uik.subtext,
                                            cw - 184, 12, 168, 42);
            lv_label_set_long_mode(nv, LV_LABEL_LONG_DOT);
        }
        y += rh + 8;
    }
    if (!g_flat) {
        char thint[128], phint[160];
        snprintf(thint, sizeof(thint), "%s", tr("A 选择   B 返回"));
        pad_hints_apply(pad_hints_read_family(), thint, phint, sizeof(phint));
        lv_obj_t *hint = pane_label(g_detail, phint, g_font_small,
                                    uik.text, pad, y + 4, cw, 42);
        (void)hint;
    }
    lv_obj_update_layout(g_detail);
    if (g_col == 1 && g_focus_obj) detail_ensure_visible(g_focus_obj);
}

/* Scroll the detail pane just enough to bring obj into view. */
static void detail_ensure_visible(lv_obj_t *obj)
{
    if (!obj || !lv_obj_is_valid(obj) || !g_detail) return;
    lv_area_t oa, da;
    lv_obj_get_coords(obj, &oa);
    lv_obj_get_coords(g_detail, &da);
    int dy = 0;
    if (oa.y1 < da.y1 + 10) dy = oa.y1 - (da.y1 + 10);
    else if (oa.y2 > da.y2 - 10) dy = oa.y2 - (da.y2 - 10);
    if (dy == 0) return;
    int cur = lv_obj_get_scroll_y(g_detail);
    lv_obj_scroll_to_y(g_detail, cur + dy, LV_ANIM_OFF);
    lv_obj_update_layout(g_detail);
    g_focus_scroll_pending = true;
    render_for(180);
}

/* Focus-only state update: reuse the widgets built for the current section
 * instead of destroying and rebuilding the whole pane on every D-pad step.
 * Avoids both the relayout spike and the visible content blink. */
static void update_focus_only(void)
{
    bool scroll_pending = false;
    g_focus_scroll_pending = false;
    g_damage_full = true;
    g_focus_obj = NULL;
    g_focus_radius = 0;

    if (g_col == 1) {
        if (g_focus == 0 || g_focus == 1) {
            for (int i = 0; i < g_dev_rows_n; i++) {
                int idx = g_item_first + i;
                bool focused = g_item_focus == idx;
                lv_obj_set_style_border_opa(g_dev_rows[i],
                    focused ? 30 : (g_dev_row_conn[i] ? 95 : 22), 0);
                lv_obj_set_style_bg_opa(g_dev_rows[i],
                    focused ? 58 : (g_dev_row_conn[i] ? 48 : 38), 0);
                if (focused) {
                    g_focus_obj = g_dev_rows[i];
                    g_focus_radius = 20;
                }
            }
            if (g_focus_obj && g_list_obj &&
                !obj_visible_in(g_list_obj, g_focus_obj)) {
                lv_obj_scroll_to_view(g_focus_obj, LV_ANIM_OFF);
                scroll_pending = true;
            }
        } else if (g_focus == 4) {
            for (int i = 0; i < g_gpad_rows_n; i++) {
                if (!g_gpad_rows[i]) continue;
                bool focused = g_item_focus == i;
                lv_obj_set_style_border_opa(g_gpad_rows[i], focused ? 34 : 20, 0);
                lv_obj_set_style_bg_opa(g_gpad_rows[i], focused ? 58 : 38, 0);
                if (focused) {
                    g_focus_obj = g_gpad_rows[i];
                    g_focus_radius = 14;
                }
            }
            if (g_focus_obj) {
                detail_ensure_visible(g_focus_obj);
                scroll_pending = g_focus_scroll_pending;
            }
        } else if (g_focus == 3) {
            for (int i = 0; i < g_vol_rows_n; i++) {
                bool focused = g_item_focus == i;
                lv_obj_set_style_border_opa(g_vol_rows[i], focused ? 30 : 20, 0);
                lv_obj_set_style_bg_opa(g_vol_rows[i],
                    focused ? 46 : (g_vol_row_sub[i] ? 28 : 36), 0);
                if (focused) {
                    g_focus_obj = g_vol_rows[i];
                    g_focus_radius = 12;
                }
            }
            if (g_focus_obj && g_list_obj &&
                !obj_visible_in(g_list_obj, g_focus_obj)) {
                lv_obj_scroll_to_view(g_focus_obj, LV_ANIM_OFF);
                scroll_pending = true;
            }
        } else if (g_focus == 2) {
            if (g_scx_pane > 0) {
                int focus = g_scx_pane == 2 ? g_scx_mode_focus : g_scx_sched_focus;
                for (int i = 0; i < g_scx_rows_n; i++) {
                    if (!g_scx_rows[i]) continue;
                    bool focused = g_col == 1 && focus == i;
                    lv_obj_set_style_bg_opa(g_scx_rows[i], focused ? 58 : 38, 0);
                    lv_obj_set_style_border_opa(g_scx_rows[i], focused ? 34 : 20, 0);
                    if (focused) {
                        g_focus_obj = g_scx_rows[i];
                        g_focus_radius = 12;
                    }
                }
                if (g_focus_obj) {
                    detail_ensure_visible(g_focus_obj);
                    scroll_pending = g_focus_scroll_pending;
                }
            } else {
            if (g_power_labels[0])
                lv_obj_set_style_text_color(g_power_labels[0],
                    lv_color_hex(g_power_row == 0 ? uik.accent2 : uik.text), 0);
            if (g_power_labels[1])
                lv_obj_set_style_text_color(g_power_labels[1],
                    lv_color_hex(g_power_row == 1 ? uik.accent2 : uik.text), 0);

            if (g_power_row == 0 || g_power_row == 1) {
                int m = g_power_row;
                if (g_item_focus >= 0 && g_item_focus < 4 &&
                    g_pill_nodes[m][g_item_focus]) {
                    g_focus_obj = g_pill_nodes[m][g_item_focus];
                    g_focus_radius = 23;
                }
            } else if (g_power_row == 2) {
                g_focus_obj = g_power_mark[0];
                g_focus_radius = 12;
            } else if (g_power_row == 3) {
                g_focus_obj = g_power_mark[1];
                g_focus_radius = 12;
            } else if (g_power_row == 4) {
                g_focus_obj = g_power_mark[2];
                g_focus_radius = 10;
            } else if (g_power_row == 6) {
                g_focus_obj = g_scx_mark;
                g_focus_radius = 12;
            } else if (g_power_row == 5) {
                if (g_adv_open && g_adv_focus >= 0 && g_adv_focus < g_adv_count) {
                    g_focus_obj = g_adv_mark[g_adv_focus];
                    g_focus_radius = 8;
                } else if (g_adv_open && g_adv_focus == g_adv_count) {
                    g_focus_obj = g_adv_btn[0];
                    g_focus_radius = 12;
                } else if (g_adv_open && g_adv_focus == g_adv_count + 1) {
                    g_focus_obj = g_adv_btn[1];
                    g_focus_radius = 12;
                } else {
                    g_focus_obj = g_power_mark[3];
                    g_focus_radius = 10;
                }
            }
            if (g_focus_obj) {
                detail_ensure_visible(g_focus_obj);
                scroll_pending = g_focus_scroll_pending;
            }
            }
        } else if (g_focus == 5) {
            if (g_item_focus >= 0 && g_item_focus < g_light_rows_n &&
                g_light_rows[g_item_focus]) {
                g_focus_obj = g_light_rows[g_item_focus];
                g_focus_radius = g_item_focus == 0 ? 14 :
                                 (g_item_focus == 1 ? 14 : 12);
                detail_ensure_visible(g_focus_obj);
                scroll_pending = g_focus_scroll_pending;
            }
        }
    }
    if (!g_focus_obj && g_focus >= 0 && g_focus < CTRL_ROWS) {
        g_focus_obj = g_cards[g_focus];
        g_focus_radius = 28;
    }
    if (scroll_pending) focus_schedule_settle();
    else focus_frame_refresh(true);
}

static void build_detail(void)
{
    if (!g_detail) return;
    int section = g_focus;
    bool same_section = section == g_last_section;
    g_last_section = section;
    g_restore_list_y = (same_section && g_list_obj && lv_obj_is_valid(g_list_obj))
                           ? lv_obj_get_scroll_y(g_list_obj) : -1;
    g_restore_detail_y = same_section ? lv_obj_get_scroll_y(g_detail) : -1;
    g_list_obj = NULL;
    g_dev_rows_n = 0;
    g_vol_rows_n = 0;
    memset(g_pill_nodes, 0, sizeof(g_pill_nodes));
    memset(g_power_labels, 0, sizeof(g_power_labels));
    memset(g_power_mark, 0, sizeof(g_power_mark));
    memset(g_adv_mark, 0, sizeof(g_adv_mark));
    memset(g_adv_btn, 0, sizeof(g_adv_btn));
    memset(g_scx_rows, 0, sizeof(g_scx_rows));
    g_scx_rows_n = 0;
    g_scx_mark = NULL;
    memset(g_gpad_rows, 0, sizeof(g_gpad_rows));
    g_gpad_rows_n = 0;
    memset(g_light_rows, 0, sizeof(g_light_rows));
    g_light_rows_n = 0;
    g_tap_count = 0;
    lv_obj_clean(g_detail);
    for (int i = 0; i < CTRL_ROWS; i++)
        add_tap(g_cards[i], "row %d", i, i);

    g_focus_obj = NULL;
    g_focus_radius = 0;
    g_focus_scroll_pending = false;
    if (g_focus == 2) {
        if (g_scx_pane > 0) build_scx_pane();
        else build_power_pane();
    }
    else if (g_focus == 4) build_gamepad_pane();
    else if (g_focus == 5) build_light_pane();
    else if (g_focus == 3) build_volume_pane();
    else build_device_pane();

    /* On the left column the ring follows the card; if a list is empty there
     * is no row to wrap, so keep the ring on the card as a fallback. */
    if (!g_focus_obj && g_focus >= 0 && g_focus < CTRL_ROWS) {
        g_focus_obj = g_cards[g_focus];
        g_focus_radius = 28;
    }

    bool slide = !same_section;
    g_detail_viewkey = g_focus;
    g_damage_full = true;

    bool pending_scroll = g_focus_scroll_pending;
    g_focus_scroll_pending = false;
    if (g_focus_settle_timer) {
        lv_timer_delete(g_focus_settle_timer);
        g_focus_settle_timer = NULL;
    }

    /* Resolve the ring against the final (non-slid) pane position, then let
     * the pane slide in underneath it.  If a list/scroll animation is still
     * running, wait for it to settle before resolving the row rect. */
    pane_slide_reset();
    render_for(220);
    if (pending_scroll) focus_schedule_settle();
    else focus_frame_refresh(true);
    if (slide) pane_slide_start();
}

/* ── message parsing ────────────────────────────────────────────────────── */

static void copy_field(char *dst, size_t cap, const char *src)
{
    if (!src) src = "";
    snprintf(dst, cap, "%s", src);
}

static int split_fields(char *line, char **out, int max)
{
    int n = 0;
    char *p = line;
    while (n < max) {
        out[n++] = p;
        char *s = strchr(p, 0x1f);
        if (!s) break;
        *s = '\0';
        p = s + 1;
    }
    return n;
}

static int atoi_field(char **f, int n, int i, int def)
{
    return i < n && f[i] ? atoi(f[i]) : def;
}

static void make_sig(const char *s, char *dst, size_t cap)
{
    size_t o = 0;
    if (!s) s = "";
    const char *p = s;
    while (*p && o + 2 < cap) {
        const char *nl = strchr(p, '\n');
        size_t len = nl ? (size_t)(nl - p) : strlen(p);
        if (len >= 2 && p[0] == 'H' && p[1] == 0x1f) {
            int idx = 0;
            const char *q = p, *end = p + len;
            while (q <= end) {
                const char *sep = NULL;
                for (const char *r = q; r < end; r++)
                    if (*r == 0x1f) { sep = r; break; }
                size_t flen = sep ? (size_t)(sep - q) : (size_t)(end - q);
                if (idx == 2 || idx == 3 || idx == 27 || idx == 29 ||
                    idx == 37 || idx == 38) {
                    if (o + 2 < cap) dst[o++] = '0';
                } else {
                    if (o + flen + 2 >= cap) break;
                    memcpy(dst + o, q, flen);
                    o += flen;
                }
                if (!sep) break;
                if (o + 2 < cap) dst[o++] = 0x1f;
                q = sep + 1;
                idx++;
            }
        } else {
            if (o + len + 2 >= cap) break;
            memcpy(dst + o, p, len);
            o += len;
        }
        if (nl) {
            if (o + 2 < cap) dst[o++] = '\n';
            p = nl + 1;
        } else {
            break;
        }
    }
    dst[o] = 0;
}

static char g_layout_name[128];

static void read_layout_mode(void)
{
    Config cfg;
    config_init(&cfg);
    config_load(&cfg);
    snprintf(g_layout_name, sizeof(g_layout_name), "%s", cfg.layout_name);
    config_free(&cfg);
    theme_reload_files();
    theme_set_preset(0);
    if (g_layout_name[0]) theme_apply_layout(g_layout_name);
    g_flat = theme_style()->layout_ui.flat_ui;
}

static int overlay_theme_preset(const Config *cfg)
{
    if (cfg->theme_auto)
        return theme_auto_is_dark(cfg->auto_dark_min,
                                  cfg->auto_light_min) ? 0 : 1;
    if (cfg->theme_name[0]) {
        int named = theme_find(cfg->theme_name);
        if (named >= 0) return named;
    }
    int preset = cfg->theme;
    if (preset < 0 || preset >= theme_preset_count()) preset = 0;
    return preset;
}

static bool refresh_theme(void)
{
    /* The app pushes state several times per second; reading config.ini from
     * disk on every header is unnecessary.  Poll it at most once a second. */
    static uint32_t last_theme_poll;
    uint32_t now = lv_tick_get();
    if (last_theme_poll && now - last_theme_poll < 1000) return false;
    last_theme_poll = now ? now : 1;
    Config cfg;
    config_init(&cfg);
    config_load(&cfg);
    int preset = overlay_theme_preset(&cfg);
    int lang = cfg.language == 1 ? 1 : 0;
    char lname[128];
    snprintf(lname, sizeof(lname), "%s", cfg.layout_name);
    int glass_opacity = cfg.glass_opacity;
    int glass_tint = cfg.glass_tint;
    int bg_dim = cfg.bg_dim;
    bool glass_outline = cfg.glass_outline;
    int focus_gradient = cfg.focus_gradient;
    g_reduce_motion = cfg.reduce_motion;
    config_free(&cfg);
    bool style_changed = glass_opacity != g_glass_opacity ||
                         glass_tint != g_glass_tint ||
                         bg_dim != g_bg_dim ||
                         glass_outline != g_glass_outline ||
                         focus_gradient != g_focus_gradient;
    g_glass_opacity = glass_opacity;
    g_glass_tint = glass_tint;
    g_bg_dim = bg_dim;
    g_glass_outline = glass_outline;
    g_focus_gradient = focus_gradient;
    ctrl_focus_set(g_focus_gradient);
    bool changed = style_changed;
    bool layout_changed = strcmp(lname, g_layout_name) != 0;
    bool flat = g_flat;
    if (preset != g_theme_preset || layout_changed) {
        g_theme_preset = preset;
        snprintf(g_layout_name, sizeof(g_layout_name), "%s", lname);
        theme_set_preset(preset);
        if (lname[0]) theme_apply_layout(lname);
        uik_apply_palette(&PAL);
        flat = theme_style()->layout_ui.flat_ui;
        g_iisu = strcmp(theme_style()->layout_ui.home_engine, "iisu") == 0;
        changed = true;
    }
    if (flat != g_flat) {
        g_flat = flat;
        g_layout_changed = true;
        changed = true;
    }
    if (lang != g_ui_lang) {
        g_ui_lang = lang;
        i18n_set_language(lang);
        changed = true;
    }
    return changed;
}

static void parse_state(const char *s)
{
    if (refresh_theme()) {
        if (g_layout_changed) {
            g_layout_changed = false;
            control_rebuild_layout();
        } else {
            build_ui();
        }
        g_last_state_sig[0] = 0;
    }
    g_dev_count = 0;
    g_adv_count = 0;
    g_volrow_count = 0;
    g_perf_count = 0;
    g_gpu_count = 0;
    g_scx_sched_rows_n = 0;
    g_scx_mode_rows_n = 0;

    char *copy = strdup(s ? s : "");
    if (!copy) return;
    char *save = NULL;
    for (char *line = strtok_r(copy, "\n", &save); line;
         line = strtok_r(NULL, "\n", &save)) {
        if (!line[0]) continue;
        char *f[80];
        int n = split_fields(line, f, 80);
        char type = f[0] && f[0][0] ? f[0][0] : '?';
        if (type == 'H' && n >= 30) {
            g_focus = atoi_field(f, n, 1, 0);
            g_col = atoi_field(f, n, 2, 0);
            g_item_focus = atoi_field(f, n, 3, 0);
            g_wifi_conn = atoi_field(f, n, 4, 0);
            g_bt_conn = atoi_field(f, n, 5, 0);
            g_batt = atoi_field(f, n, 6, -1);
            g_vol = atoi_field(f, n, 7, 0);
            g_item_first = atoi_field(f, n, 8, 0);
            g_charging = atoi_field(f, n, 10, 0);
            g_health = atoi_field(f, n, 11, -1);
            copy_field(g_health_label, sizeof(g_health_label), f[12]);
            g_bright = atoi_field(f, n, 13, 0);
            g_bright_avail = atoi_field(f, n, 14, 0);
            g_fan_avail = atoi_field(f, n, 15, 0);
            g_fan_manual = atoi_field(f, n, 16, 0);
            g_fan_pct = atoi_field(f, n, 17, 0);
            g_fan_temp = atoi_field(f, n, 18, -1);
            g_fan_persist = atoi_field(f, n, 19, 0);
            g_perf_avail = atoi_field(f, n, 20, 0);
            g_perf_mode = atoi_field(f, n, 21, -1);
            g_gpu_avail = atoi_field(f, n, 23, 0);
            g_gpu_mode = atoi_field(f, n, 24, -1);
            g_power_module = atoi_field(f, n, 26, 0);
            g_power_row = atoi_field(f, n, 27, 0);
            g_adv_open = atoi_field(f, n, 28, 0);
            g_adv_focus = atoi_field(f, n, 29, -1);
            g_freq_persist = atoi_field(f, n, 30, 0);
            g_vol_avail = atoi_field(f, n, 31, 0);
            g_vol_muted = atoi_field(f, n, 32, 0);
            copy_field(g_wifi_ssid, sizeof(g_wifi_ssid), f[33]);
            copy_field(g_bt_name, sizeof(g_bt_name), f[34]);
            if (n > 35) g_scx_available = atoi_field(f, n, 35, 0);
            if (n > 36) g_scx_pane = atoi_field(f, n, 36, 0);
            if (n > 37) g_scx_sched_focus = atoi_field(f, n, 37, 0);
            if (n > 38) g_scx_mode_focus = atoi_field(f, n, 38, 0);
            if (n > 39) g_scx_saved_sched = atoi_field(f, n, 39, 0);
            if (n > 40) g_scx_saved_mode = atoi_field(f, n, 40, 0);
            if (n > 41) g_scx_actual_sched = atoi_field(f, n, 41, -1);
            if (n > 42) g_scx_actual_mode = atoi_field(f, n, 42, -1);
            if (n > 43) g_scx_phase = atoi_field(f, n, 43, 4);
            if (n > 44) g_scx_busy = atoi_field(f, n, 44, 0);
            if (n > 45) g_scx_pane_sched = atoi_field(f, n, 45, 0);
            if (n > 46) copy_field(g_scx_status, sizeof(g_scx_status), f[46]);
            if (n > 47) copy_field(g_scx_warn, sizeof(g_scx_warn), f[47]);
            g_wifi_scanning = n > 48 ? atoi_field(f, n, 48, 0) : 0;
            g_bt_scanning = n > 49 ? atoi_field(f, n, 49, 0) : 0;
            g_wifi_avail = n > 50 ? atoi_field(f, n, 50, 1) : 1;
            g_wifi_enabled = n > 51 ? atoi_field(f, n, 51, 1) : 1;
            g_bt_avail = n > 52 ? atoi_field(f, n, 52, 1) : 1;
            g_bt_enabled = n > 53 ? atoi_field(f, n, 53, 1) : 1;
            g_gpad_current = n > 54 ? atoi_field(f, n, 54, -1) : -1;
            g_gpad_switching = n > 55 ? atoi_field(f, n, 55, 0) : 0;
            if (n > 56) copy_field(g_gpad_status, sizeof(g_gpad_status), f[56]);
            else g_gpad_status[0] = '\0';
            if (n > 57) copy_field(g_gpad_msg, sizeof(g_gpad_msg), f[57]);
            else g_gpad_msg[0] = '\0';
            g_jl_avail = n > 58 ? atoi_field(f, n, 58, 0) : 0;
            g_jl_on = n > 59 ? atoi_field(f, n, 59, 0) : 0;
            g_jl_bright = n > 60 ? atoi_field(f, n, 60, 0) : 0;
            if (n > 61) copy_field(g_jl_color, sizeof(g_jl_color), f[61]);
            else g_jl_color[0] = '\0';
            if (n > 62) copy_field(g_jl_effect, sizeof(g_jl_effect), f[62]);
            else g_jl_effect[0] = '\0';
            if (n > 63) copy_field(g_jl_mode, sizeof(g_jl_mode), f[63]);
            else g_jl_mode[0] = '\0';
            if (n > 64) copy_field(g_jl_dev, sizeof(g_jl_dev), f[64]);
            else g_jl_dev[0] = '\0';
        } else if (type == 'X' && n >= 6) {
            int idx = atoi_field(f, n, 2, -1);
            if (idx < 0 || idx >= 8) continue;
            ScxRowView *rv = NULL;
            if (f[1] && f[1][0] == 'S') {
                rv = &g_scx_sched_rows[idx];
                if (idx + 1 > g_scx_sched_rows_n) g_scx_sched_rows_n = idx + 1;
            } else if (f[1] && f[1][0] == 'M') {
                rv = &g_scx_mode_rows[idx];
                if (idx + 1 > g_scx_mode_rows_n) g_scx_mode_rows_n = idx + 1;
            }
            if (rv) {
                copy_field(rv->label, sizeof(rv->label), f[3]);
                copy_field(rv->note, sizeof(rv->note), f[4]);
                rv->selected = atoi_field(f, n, 5, 0);
            }
        } else if (type == 'I' && n >= 4) {
            if (g_dev_count >= CTRL_LIST_MAX) continue;
            copy_field(g_dev_name[g_dev_count], sizeof(g_dev_name[0]), f[1]);
            g_dev_flags[g_dev_count] = atoi_field(f, n, 2, 0);
            g_dev_signal[g_dev_count] = atoi_field(f, n, 3, 0);
            g_dev_count++;
        } else if (type == 'P' && n >= 4) {
            bool gpu = strcmp(f[1], "gpu") == 0;
            int *count = gpu ? &g_gpu_count : &g_perf_count;
            *count = 0;
            for (int i = 2; i + 1 < n && *count < 4; i += 2) {
                copy_field(gpu ? g_gpu_labels[*count] : g_perf_labels[*count],
                           sizeof(g_perf_labels[0]), f[i]);
                (gpu ? g_gpu_modes : g_perf_modes)[*count] = atoi(f[i + 1]);
                (*count)++;
            }
        } else if (type == 'A' && n >= 8) {
            if (g_adv_count >= 12) continue;
            AdvRow *a = &g_adv[g_adv_count++];
            a->gpu = atoi_field(f, n, 1, 0);
            a->cluster = atoi_field(f, n, 2, 0);
            copy_field(a->label, sizeof(a->label), f[3]);
            a->cur = atoi_field(f, n, 4, 0);
            a->max = atoi_field(f, n, 5, 0);
            a->display = atoi_field(f, n, 6, 0);
            copy_field(a->unit, sizeof(a->unit), f[7]);
        } else if (type == 'V' && n >= 10) {
            if (g_volrow_count >= 64) continue;
            VolRowView *r = &g_volrows[g_volrow_count++];
            r->kind = atoi_field(f, n, 1, 0);
            r->index = atoi_field(f, n, 2, 0);
            r->pct = atoi_field(f, n, 3, -1);
            r->muted = atoi_field(f, n, 4, 0);
            r->selected = atoi_field(f, n, 5, 0);
            r->expandable = atoi_field(f, n, 6, 0);
            r->expanded = atoi_field(f, n, 7, 0);
            copy_field(r->label, sizeof(r->label), f[8]);
            copy_field(r->value, sizeof(r->value), f[9]);
        }
    }
    char sig[8192];
    make_sig(s, sig, sizeof(sig));
    bool need_rebuild = strcmp(g_last_state_sig, sig) != 0;
    if (need_rebuild)
        snprintf(g_last_state_sig, sizeof(g_last_state_sig), "%s", sig);
    free(copy);
    update_ui();
    if (need_rebuild) build_detail();
    else update_focus_only();
}

/* ── panel lifecycle ────────────────────────────────────────────────────── */

/* ── frame pacing ──────────────────────────────────────────────────────────
 * The overlay follows Taiji's own UI refresh setting (config.ini refresh_hz:
 * 0 = auto, otherwise the chosen panel refresh rate).  It is re-read every
 * couple of seconds so changing the setting takes effect without restarting
 * this process. */
static int frame_interval_ms(void)
{
    static int cached = 8;
    static int64_t checked = -100000;
    int64_t now = now_ms();
    if (now - checked < 2000) return cached;
    checked = now;
    const char *dir = getenv("TAIJI_CONFIG_DIR");
    char path[512];
    if (dir && *dir) {
        snprintf(path, sizeof(path), "%s/config.ini", dir);
    } else {
        const char *xdg = getenv("XDG_CONFIG_HOME");
        if (xdg && *xdg)
            snprintf(path, sizeof(path), "%s/taiji/config.ini", xdg);
        else {
            const char *home = getenv("HOME");
            snprintf(path, sizeof(path), "%s/.config/taiji/config.ini",
                     home ? home : ".");
        }
    }
    int hz = 0;
    FILE *f = fopen(path, "r");
    if (f) {
        char line[256];
        while (fgets(line, sizeof(line), f))
            if (sscanf(line, "refresh_hz=%d", &hz) == 1) break;
        fclose(f);
    }
    if (hz > 0) {
        cached = 1000 / hz;
        if (cached < 4) cached = 4;
        if (cached > 40) cached = 40;
        return cached;
    }
    /* Auto: follow the compositor's published output refresh (mHz). */
    int mhz = 0;
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (rt && *rt) {
        char rp[520];
        snprintf(rp, sizeof(rp), "%s/taiji/refresh_live", rt);
        FILE *rf = fopen(rp, "r");
        if (rf) {
            if (fscanf(rf, "%d", &mhz) != 1) mhz = 0;
            fclose(rf);
        }
    }
    if (mhz > 1000) {
        cached = (int)(1000000 / mhz);
        if (cached < 4) cached = 4;
        if (cached > 40) cached = 40;
    } else {
        cached = 8; /* no compositor info: assume the 120 Hz panel */
    }
    return cached;
}

static void present(void)
{
    if (!g_visible || !g_configured || !g_surface) return;
    bool rerender = g_damage_full || now_ms() < g_render_until;
    if (rerender) {
        /* FULL render mode: LVGL repaints every object, so start from a
         * cleared transparent buffer (otherwise translucent glass blends on
         * top of the previous frame and flickers). */
        memset(g_base, 0, g_buf_size);
        /* FULL mode only repaints invalidated areas; force the whole screen
         * so a frame that was cleared above is actually rebuilt. */
        lv_obj_t *scr = lv_screen_active();
        if (scr) lv_obj_invalidate(scr);
        lv_timer_handler();
        lv_refr_now(NULL);
        g_damage_full = false;
    }

    struct shm_buf *b = &g_bufs[0];
    if (b->busy) return;
    memcpy(b->data, g_base, g_buf_size);
    ring_composite(b->data);
    b->busy = true;
    wl_surface_attach(g_surface, b->buffer, 0, 0);
    if (rerender || !g_fr_shown) {
        wl_surface_damage_buffer(g_surface, 0, 0, g_w, g_h);
    } else {
        /* Only the flowing ring changes on steady frames: damage the union of
         * the previous and current ring rects so the compositor can leave the
         * rest of the output (and its blur) alone. */
        int x1 = g_fr.x, y1 = g_fr.y;
        int x2 = g_fr.x + g_fr.w, y2 = g_fr.y + g_fr.h;
        if (g_dmg_prev_valid) {
            if (g_dmg_prev.x < x1) x1 = g_dmg_prev.x;
            if (g_dmg_prev.y < y1) y1 = g_dmg_prev.y;
            if (g_dmg_prev.x + g_dmg_prev.w > x2) x2 = g_dmg_prev.x + g_dmg_prev.w;
            if (g_dmg_prev.y + g_dmg_prev.h > y2) y2 = g_dmg_prev.y + g_dmg_prev.h;
        }
        x1 -= 10; y1 -= 10; x2 += 10; y2 += 10;
        if (x1 < 0) x1 = 0;
        if (y1 < 0) y1 = 0;
        if (x2 > g_w) x2 = g_w;
        if (y2 > g_h) y2 = g_h;
        if (x2 > x1 && y2 > y1)
            wl_surface_damage_buffer(g_surface, x1, y1, x2 - x1, y2 - y1);
    }
    g_dmg_prev = g_fr;
    g_dmg_prev_valid = g_fr_shown;
    wl_surface_commit(g_surface);
    wl_display_flush(g_dpy);
    g_buf_idx = 0;
}

static void show_panel(void)
{
    if (!g_dpy || !g_comp || !g_shm || !g_shell) return;
    if (!g_surface) {
        g_surface = wl_compositor_create_surface(g_comp);
        g_layer = zwlr_layer_shell_v1_get_layer_surface(
            g_shell, g_surface, NULL, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
            "taiji-control");
        zwlr_layer_surface_v1_add_listener(g_layer, &layer_listener, NULL);
        if (g_flat) {
            zwlr_layer_surface_v1_set_anchor(
                g_layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                         ZWLR_LAYER_SURFACE_V1_ANCHOR_BOTTOM |
                         ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
            zwlr_layer_surface_v1_set_margin(g_layer, 0, 0, 0, 0);
        } else {
            zwlr_layer_surface_v1_set_anchor(
                g_layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                         ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
            zwlr_layer_surface_v1_set_margin(g_layer, SC(76), SC(CTRL_MARGIN), 0, 0);
        }
        zwlr_layer_surface_v1_set_size(g_layer, g_w, g_h);
        zwlr_layer_surface_v1_set_exclusive_zone(g_layer, 0);
        zwlr_layer_surface_v1_set_keyboard_interactivity(
            g_layer, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
        /* Accept touch/pointer inside the card sheet.  The main app keeps
         * keyboard focus; taps are translated into control commands. */
        struct wl_region *input = wl_compositor_create_region(g_comp);
        wl_region_add(input, 0, 0, g_w, g_h);
        wl_surface_set_input_region(g_surface, input);
        wl_region_destroy(input);
        g_configured = false;
        wl_surface_commit(g_surface);
        wl_display_flush(g_dpy);
    }
    g_visible = true;
    g_damage_full = true;
    g_dmg_prev_valid = false;
    if (g_configured) present();
}

static void hide_panel(void)
{
    g_visible = false;
    if (g_layer) { zwlr_layer_surface_v1_destroy(g_layer); g_layer = NULL; }
    if (g_surface) { wl_surface_destroy(g_surface); g_surface = NULL; }
    g_configured = false;
    wl_display_flush(g_dpy);
}

/* Size the whole panel from the output: 50% of the width, at most 82% of the
 * height, keeping the 960x740 design's proportions. */
static void compute_ui_scale(void)
{
    double sc = 1.0;
    const char *env = getenv("TAIJI_CONTROL_SCALE");
    if (env && *env) {
        double v = atof(env);
        if (v > 0.3 && v < 3.0) sc = v;
    } else {
        const char *rt = getenv("XDG_RUNTIME_DIR");
        int ow = 0, oh = 0, orf = 0;
        if (rt && *rt) {
            char p[520];
            snprintf(p, sizeof(p), "%s/taiji/output_live", rt);
            FILE *f = fopen(p, "r");
            if (f) {
                if (fscanf(f, "%d %d %d", &ow, &oh, &orf) != 3) {
                    ow = oh = 0;
                }
                fclose(f);
            }
        }
        if (ow <= 200 || oh <= 200) {
            output_fallback_size(&ow, &oh);
            if (ow > 200 && oh > 200)
                fprintf(stderr, "[control] output_live missing; wl_output %dx%d\n",
                        ow, oh);
        }
        if (ow > 200 && oh > 200) {
            /* Follow Taiji's own font scale buckets (ui.c) so the control
             * centre keeps the same readable physical size on 4:3 / 3:2
             * panels instead of shrinking with the pixel resolution.  The
             * 1080p reference keeps the previous ~0.992 scale. */
            double old_sx = (double)ow * 0.60 / (double)CTRL_W;
            double old_sy = (double)oh * 0.68 / (double)CTRL_H;
            double old_sc = old_sx < old_sy ? old_sx : old_sy;
            double fs = 1.5 * (double)oh / 1080.0;
            if (fs < 0.70) fs = 0.70;
            double target = 0.6616 * fs;
            /* Still fit the sheet on screen with its top/right margins. */
            double max_w = (double)ow / (double)(CTRL_W + CTRL_MARGIN + 8);
            double max_h = (double)oh / (double)(CTRL_H + 76 + 8);
            if (target > max_w) target = max_w;
            if (target > max_h) target = max_h;
            /* Midpoint between the old width-limited scale and the main-UI
             * font scale: readable on 4:3/3:2 without feeling oversized. */
            sc = (old_sc + target) * 0.5;
        }
    }
    if (sc < 0.10) sc = 0.10;
    g_ui_scale = (float)(g_flat ? sc * 1.12 : sc);
    g_w = (int)lround((double)CTRL_W * sc);
    g_h = (int)lround((double)CTRL_H * sc);
    if (g_flat) {
        int ow = 0, oh = 0;
        const char *rt = getenv("XDG_RUNTIME_DIR");
        if (rt && *rt) {
            char p[520];
            snprintf(p, sizeof(p), "%s/taiji/output_live", rt);
            FILE *f = fopen(p, "r");
            if (f) {
                if (fscanf(f, "%d %d %d", &ow, &oh, &(int){0}) != 3)
                    ow = oh = 0;
                fclose(f);
            }
        }
        if (ow <= 200 || oh <= 200) output_fallback_size(&ow, &oh);
        if (ow > 200 && oh > 200) {
            g_w = (int)lround((double)ow * 0.46);
            if (g_w < 360) g_w = 360;
            if (g_w > ow) g_w = ow;
            g_h = oh;
        }
    }
}

static void build_ui(void)
{
    if (!g_font_title) {
        g_font_title = load_cjk_font(SC(48), sym_font(28));
        g_font_name = load_cjk_font(SC(34), sym_font(20));
        g_font_small = load_cjk_font(SC(30), sym_font(16));
        g_font_tiny = load_cjk_font(SC(26), sym_font(16));
        g_font_big = load_cjk_font(SC(66), sym_font(28));
    }

    if (!g_scr) {
        g_scr = lv_obj_create(NULL);
        lv_obj_remove_style_all(g_scr);
        lv_obj_set_size(g_scr, g_w, g_h);
        lv_obj_set_style_bg_opa(g_scr, LV_OPA_TRANSP, 0);
        lv_obj_remove_flag(g_scr, LV_OBJ_FLAG_SCROLLABLE);
        lv_screen_load(g_scr);
    } else {
        lv_obj_clean(g_scr);
    }
    g_tap_count = 0;
    g_title_hint = NULL;
    g_focus_obj = NULL;
    g_focus_radius = 0;
    g_last_section = -1;
    g_detail_viewkey = -1;
    lv_obj_t *scr = g_scr;
    g_pane_x = CTRL_PANE_X;
    g_pane_y = CTRL_PANE_Y;
    g_pane_w = CTRL_PANE_W;
    g_pane_h = CTRL_PANE_H;

    if (g_flat && g_iisu) {
        int Wd = (int)lround((double)g_w / (double)g_ui_scale);
        int Hd = (int)lround((double)g_h / (double)g_ui_scale);
        bool light = PAL.is_light;
        int pad = 18, gap = 12;
        int top = 102;
        int left_w = (int)(Wd * 0.35f);
        if (left_w < 200) left_w = 200;
        if (left_w > 260) left_w = 260;
        if (left_w > Wd - pad * 2 - gap - 180)
            left_w = Wd - pad * 2 - gap - 180;
        if (left_w < 120) left_w = 120;
        int detail_x = pad + left_w + gap;
        int detail_y = top;
        int detail_w = Wd - detail_x - pad;
        if (detail_w < 180) detail_w = 180;
        int detail_h = Hd - detail_y - pad;
        if (detail_h < 220) detail_h = 220;
        g_pane_x = detail_x;
        g_pane_y = detail_y;
        g_pane_w = detail_w;
        g_pane_h = detail_h;

        uint32_t panel_base = light ? 0xFFFFFFFFu : 0xFF111A31u;
        uint32_t panel_col = ctrl_tint_panel(panel_base, g_glass_tint, light);
        int panel_opa = ctrl_glass_alpha(g_glass_opacity);
        if (panel_opa < 130) panel_opa = 130;
        int border_opa = g_glass_outline ? (light ? 235 : 80) : 0;

        /* Match the compositor's left-only frosted card radius.  The panel is
         * wider than the surface so its right rounded corners sit off-screen:
         * only the left corners are rounded and the right edge stays flush. */
        int panel_r = (int)lround(30.0 * (double)g_w / 960.0);
        if (panel_r < 12) panel_r = 12;
        if (panel_r > 90) panel_r = 90;
        lv_obj_t *panel = lv_obj_create(scr);
        lv_obj_remove_style_all(panel);
        lv_obj_set_pos(panel, 0, 0);
        lv_obj_set_size(panel, g_w + panel_r, g_h);
        lv_obj_set_style_radius(panel, panel_r, 0);
        lv_obj_set_style_bg_color(panel, lv_color_hex(panel_col), 0);
        lv_obj_set_style_bg_opa(panel, (lv_opa_t)panel_opa, 0);
        lv_obj_set_style_border_width(panel, 1, 0);
        lv_obj_set_style_border_color(panel, lv_color_hex(0xFFFFFFFF), 0);
        lv_obj_set_style_border_opa(panel, (lv_opa_t)border_opa, 0);
        lv_obj_set_style_clip_corner(panel, true, 0);
        lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
        g_panel = panel;

        /* iiSU / Wii U signature rounded-square mosaic peeking behind cards */
        const uint32_t ac1 = light ? 0xFF2E9BFF : 0xFF63D8FF;
        const uint32_t ac2 = light ? 0xFF8A6BFF : 0xFFB27BFF;
        int mopa = light ? 26 : 22;
        int ms = Wd / 5;
        if (ms < 110) ms = 110;
        (void)uik_box(panel, SC(Wd - ms), SC(-ms / 5), SC(ms), SC(ms),
                      SC(ms / 5), ac1, mopa);
        (void)uik_box(panel, SC(-ms / 2), SC(Hd - ms * 2), SC(ms * 2),
                      SC(ms * 2), SC(ms * 2 / 5), ac2, mopa - 6);
        (void)uik_box(panel, SC(Wd - ms * 2), SC(Hd - ms - ms / 2), SC(ms),
                      SC(ms), SC(ms / 5), ac2, mopa);
        (void)uik_box(panel, SC(Wd / 3), SC(Hd / 3), SC(ms * 2 / 3),
                      SC(ms * 2 / 3), SC(ms / 8), ac1, mopa - 8);

        int title_w = left_w;
        int title_h = 70;
        int hy = 14;
        lv_obj_t *tp = uik_box(panel, SC(pad), SC(hy), SC(title_w), SC(title_h),
                               SC(title_h / 2), panel_col, light ? 195 : 175);
        lv_obj_set_style_border_width(tp, 1, 0);
        lv_obj_set_style_border_color(tp, lv_color_hex(0xFFFFFFFF), 0);
        lv_obj_set_style_border_opa(tp, (lv_opa_t)border_opa, 0);
        lv_obj_set_style_shadow_width(tp, SC(18), 0);
        lv_obj_set_style_shadow_color(tp, lv_color_hex(0x000000), 0);
        lv_obj_set_style_shadow_opa(tp, light ? 30 : 55, 0);
        lv_obj_set_style_shadow_offset_y(tp, SC(5), 0);
        g_title = uik_label(tp, tr("控制中心"), g_font_title, PAL.text, 0, 0,
                            SC(title_w), lv_font_get_line_height(g_font_title));
        lv_obj_set_style_text_align(g_title, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(g_title, LV_ALIGN_CENTER, 0, 0);

        int hint_w = Wd - pad * 2 - title_w - gap;
        if (hint_w < 160) hint_w = 160;
        int hint_x = Wd - pad - hint_w;
        lv_obj_t *hp = uik_box(panel, SC(hint_x), SC(hy + 4), SC(hint_w),
                               SC(title_h - 8), SC((title_h - 8) / 2),
                               panel_col, light ? 180 : 155);
        lv_obj_set_style_border_width(hp, 1, 0);
        lv_obj_set_style_border_color(hp, lv_color_hex(0xFFFFFFFF), 0);
        lv_obj_set_style_border_opa(hp, (lv_opa_t)border_opa, 0);
        g_title_hint = uik_label(hp, "", g_font_small, PAL.text2, 0, 0,
                                 SC(hint_w - 28),
                                 lv_font_get_line_height(g_font_small));
        lv_obj_set_style_text_align(g_title_hint, LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_align(g_title_hint, LV_ALIGN_CENTER, 0, 0);

        lv_obj_t *rail = uik_box(panel, SC(pad), SC(top), SC(left_w),
                                 SC(Hd - top - pad), 0, panel_col,
                                 LV_OPA_TRANSP);
        lv_obj_set_style_border_width(rail, 0, 0);

        static const char *names[CTRL_ROWS] = {"Wi-Fi", "蓝牙", "电源", "音量", "手柄", "灯效"};
        static const char *syms[CTRL_ROWS] = {
            LV_SYMBOL_WIFI, LV_SYMBOL_BLUETOOTH, LV_SYMBOL_CHARGE,
            LV_SYMBOL_VOLUME_MAX, LV_SYMBOL_GPS, LV_SYMBOL_EYE_OPEN
        };
        static const uint32_t gcol1[CTRL_ROWS] = {
            0xFF5CD6FF, 0xFF7BA8FF, 0xFF5CE3B0, 0xFFFFC46B, 0xFFFF6F91,
            0xFF8BE9FF
        };
        static const uint32_t gcol2[CTRL_ROWS] = {
            0xFF4D8BFF, 0xFFB27BFF, 0xFF4DB8FF, 0xFFFF86B7, 0xFFB07BFF,
            0xFF7A7BFF
        };
        uint32_t card_base = light ? 0xFFFFFFFFu : 0xFF1B2744u;
        uint32_t card_col = ctrl_tint_panel(card_base, g_glass_tint, light);
        int rp = 0, rg = 14, rh = 132;
        int rw = left_w;
        int rail_h = Hd - top - pad;
        int max_rh = (rail_h - (CTRL_ROWS - 1) * rg) / CTRL_ROWS;
        if (rh > max_rh) rh = max_rh;
        if (rh < 84) {
            rg = 8;
            rh = (rail_h - (CTRL_ROWS - 1) * rg) / CTRL_ROWS;
        }
        if (rh < 64) rh = 64;
        int rows_total = CTRL_ROWS * rh + (CTRL_ROWS - 1) * rg;
        int rows_y0 = (rail_h - rows_total) / 2;
        if (rows_y0 < 0) rows_y0 = 0;
        for (int i = 0; i < CTRL_ROWS; i++) {
            lv_obj_t *c = lv_obj_create(rail);
            lv_obj_remove_style_all(c);
            lv_obj_set_pos(c, SC(rp), SC(rows_y0 + i * (rh + rg)));
            lv_obj_set_size(c, SC(rw), SC(rh));
            lv_obj_set_style_radius(c, SC(24), 0);
            lv_obj_set_style_bg_color(c, lv_color_hex(card_col), 0);
            lv_obj_set_style_bg_opa(c, (lv_opa_t)(light ? 135 : 100), 0);
            lv_obj_set_style_border_width(c, 1, 0);
            lv_obj_set_style_border_color(c, lv_color_hex(0xFFFFFFFF), 0);
            lv_obj_set_style_border_opa(c, (lv_opa_t)(g_glass_outline
                ? (light ? 180 : 55) : 0), 0);
            lv_obj_set_style_shadow_width(c, SC(16), 0);
            lv_obj_set_style_shadow_color(c, lv_color_hex(0x000000), 0);
            lv_obj_set_style_shadow_opa(c, light ? 30 : 60, 0);
            lv_obj_set_style_shadow_offset_y(c, SC(4), 0);
            lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
            g_cards[i] = c;
            int bsz = rh - 56;
            if (bsz < 44) bsz = 44;
            if (bsz > 72) bsz = 72;
            (void)uik_gradient_badge(c, SC(14), SC((rh - bsz) / 2), SC(bsz),
                                     gcol1[i], gcol2[i], syms[i],
                                     sym_font(bsz / 2 + 2));
            int tx = 98;
            int ny = (rh - 86) / 2;
            lv_obj_t *nm = uik_label(c, tr(names[i]), g_font_name, PAL.text,
                                     SC(tx), SC(ny), SC(rw - tx - 16), SC(46));
            lv_label_set_long_mode(nm, LV_LABEL_LONG_DOT);
            lv_obj_t *val = uik_label(c, "", g_font_small, PAL.text2,
                                      SC(tx), SC(ny + 52), SC(rw - tx - 16),
                                      SC(40));
            lv_label_set_long_mode(val, LV_LABEL_LONG_DOT);
            g_values[i] = val;
            add_tap(c, "row %d", i, i);
        }

        uint32_t sub_base = light ? 0xFFFFFFFFu : 0xFF0C1528u;
        uint32_t sub_col = ctrl_tint_panel(sub_base, g_glass_tint, light);
        lv_obj_t *card = lv_obj_create(panel);
        lv_obj_remove_style_all(card);
        lv_obj_set_pos(card, SC(detail_x), SC(detail_y));
        lv_obj_set_size(card, SC(detail_w), SC(detail_h));
        lv_obj_set_style_radius(card, SC(28), 0);
        lv_obj_set_style_bg_color(card, lv_color_hex(sub_col), 0);
        lv_obj_set_style_bg_opa(card, (lv_opa_t)(light ? 150 : 125), 0);
        lv_obj_set_style_border_width(card, 1, 0);
        lv_obj_set_style_border_color(card, lv_color_hex(0xFFFFFFFF), 0);
        lv_obj_set_style_border_opa(card, (lv_opa_t)(g_glass_outline
            ? (light ? 190 : 48) : 0), 0);
        lv_obj_set_style_clip_corner(card, true, 0);
        lv_obj_set_style_pad_all(card, 0, 0);
        lv_obj_set_style_pad_top(card, SC(14), 0);
        lv_obj_set_scroll_dir(card, LV_DIR_VER);
        pane_scrollbar_style(card);
        lv_obj_add_flag(card, LV_OBJ_FLAG_SCROLLABLE);
        g_detail = card;

        focus_frame_init();
        update_ui();
        return;
    }

    if (g_flat) {
        int Wd = (int)lround((double)g_w / (double)g_ui_scale);
        int Hd = (int)lround((double)g_h / (double)g_ui_scale);
        int pad = 16, top = 82, gap = 10;
        int left_w = (int)(Wd * 0.36f);
        if (left_w < 180) left_w = 180;
        if (left_w > 240) left_w = 240;
        if (left_w > Wd - pad * 2 - gap - 180) left_w = Wd - pad * 2 - gap - 180;
        if (left_w < 120) left_w = 120;
        int detail_x = pad + left_w + gap;
        int detail_y = top;
        int detail_w = Wd - detail_x - pad;
        if (detail_w < 180) detail_w = 180;
        int detail_h = Hd - detail_y - pad;
        if (detail_h < 220) detail_h = 220;
        g_pane_x = detail_x;
        g_pane_y = detail_y;
        g_pane_w = detail_w;
        g_pane_h = detail_h;

        lv_obj_t *panel = lv_obj_create(scr);
        lv_obj_remove_style_all(panel);
        lv_obj_set_pos(panel, 0, 0);
        lv_obj_set_size(panel, g_w, g_h);
        lv_obj_set_style_bg_color(panel, lv_color_hex(PAL.bg), 0);
        int calpha = theme_style()->layout_ui.control_alpha;
        if (calpha < 0 || calpha > 255) calpha = 188;
        lv_obj_set_style_bg_opa(panel, (lv_opa_t)calpha, 0);
        lv_obj_set_style_border_width(panel, 1, 0);
        lv_obj_set_style_border_side(panel, LV_BORDER_SIDE_LEFT, 0);
        lv_obj_set_style_border_color(panel, lv_color_hex(PAL.border), 0);
        lv_obj_set_style_border_opa(panel, 180, 0);
        lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);
        g_panel = panel;

        g_title = lv_label_create(panel);
        lv_obj_remove_style_all(g_title);
        lv_label_set_text(g_title, tr("控制中心"));
        lv_obj_set_style_text_font(g_title, g_font_title, 0);
        lv_obj_set_style_text_color(g_title, lv_color_hex(PAL.text), 0);
        lv_obj_set_pos(g_title, SC(pad), SC(16));

        g_title_hint = lv_label_create(panel);
        lv_obj_remove_style_all(g_title_hint);
        lv_obj_set_style_text_font(g_title_hint, g_font_small, 0);
        lv_obj_set_style_text_color(g_title_hint, lv_color_hex(PAL.text2), 0);
        lv_obj_set_style_text_align(g_title_hint, LV_TEXT_ALIGN_RIGHT, 0);
        lv_obj_set_pos(g_title_hint, SC(pad), SC(24));
        lv_obj_set_size(g_title_hint, SC(Wd - pad * 2), SC(40));
        lv_label_set_long_mode(g_title_hint, LV_LABEL_LONG_CLIP);

        lv_obj_t *rail = uik_box(panel, SC(pad), SC(top), SC(left_w),
                                 SC(Hd - top - pad), SC(0), PAL.card,
                                 LV_OPA_TRANSP);
        lv_obj_set_style_border_width(rail, 0, 0);

        lv_obj_t *vsep = uik_box(panel, SC(pad + left_w + gap / 2), SC(top),
                                 SC(1), SC(Hd - top - pad), 0, PAL.border, 150);
        (void)vsep;

        static const char *names[CTRL_ROWS] = {"Wi-Fi", "蓝牙", "电源", "音量", "手柄", "灯效"};
        static const char *syms[CTRL_ROWS] = {
            LV_SYMBOL_WIFI, LV_SYMBOL_BLUETOOTH, LV_SYMBOL_CHARGE,
            LV_SYMBOL_VOLUME_MAX, LV_SYMBOL_GPS, LV_SYMBOL_EYE_OPEN
        };
        uint32_t colors[CTRL_ROWS] = {
            uik.accent, uik.accent, uik.ok, uik.accent, uik.accent2, uik.accent2
        };
        int rp = 4, rg = 14, rh = 128;
        int rw = left_w - rp * 2;
        int rail_h = Hd - top - pad;
        int max_rh = (rail_h - (CTRL_ROWS - 1) * rg) / CTRL_ROWS;
        if (rh > max_rh) rh = max_rh;
        if (rh < 84) {
            rg = 8;
            rh = (rail_h - (CTRL_ROWS - 1) * rg) / CTRL_ROWS;
        }
        if (rh < 64) rh = 64;
        int rows_total = CTRL_ROWS * rh + (CTRL_ROWS - 1) * rg;
        int rows_y0 = (rail_h - rows_total) / 2;
        if (rows_y0 < rp) rows_y0 = rp;
        for (int i = 0; i < CTRL_ROWS; i++) {
            lv_obj_t *c = lv_obj_create(rail);
            lv_obj_remove_style_all(c);
            lv_obj_set_pos(c, SC(rp), SC(rows_y0 + i * (rh + rg)));
            lv_obj_set_size(c, SC(rw), SC(rh));
            lv_obj_set_style_bg_opa(c, LV_OPA_TRANSP, 0);
            lv_obj_set_style_border_width(c, 0, 0);
            lv_obj_set_style_radius(c, SC(18), 0);
            lv_obj_add_flag(c, LV_OBJ_FLAG_CLICKABLE);
            lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
            g_cards[i] = c;
            int bsz = rh - 56;
            if (bsz < 40) bsz = 40;
            if (bsz > 56) bsz = 56;
            (void)uik_badge(c, SC(8), SC((rh - bsz) / 2), SC(bsz),
                            colors[i], syms[i], sym_font(bsz - 20));
            int tx = 72;
            int ny = (rh - 88) / 2;
            lv_obj_t *nm = uik_label(c, tr(names[i]), g_font_name, PAL.text,
                                     SC(tx), SC(ny), SC(rw - tx - 4), SC(46));
            lv_label_set_long_mode(nm, LV_LABEL_LONG_DOT);
            lv_obj_t *val = uik_label(c, "", g_font_small, PAL.text2,
                                      SC(tx), SC(ny + 50), SC(rw - tx - 4),
                                      SC(40));
            lv_label_set_long_mode(val, LV_LABEL_LONG_DOT);
            g_values[i] = val;
            add_tap(c, "row %d", i, i);
        }

        lv_obj_t *card = lv_obj_create(panel);
        lv_obj_remove_style_all(card);
        lv_obj_set_pos(card, SC(detail_x), SC(detail_y));
        lv_obj_set_size(card, SC(detail_w), SC(detail_h));
        lv_obj_set_style_radius(card, 0, 0);
        lv_obj_set_style_bg_opa(card, LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(card, 0, 0);
        lv_obj_set_style_clip_corner(card, true, 0);
        lv_obj_set_style_pad_all(card, 0, 0);
        lv_obj_set_style_pad_top(card, SC(14), 0);
        lv_obj_set_scroll_dir(card, LV_DIR_VER);
        pane_scrollbar_style(card);
        lv_obj_add_flag(card, LV_OBJ_FLAG_SCROLLABLE);
        g_detail = card;

        focus_frame_init();
        update_ui();
        return;
    }

    /* The compositor supplies the frosted backdrop; only a faint rim and the
     * text are drawn here. */
    lv_obj_t *panel = uik_glass_panel(scr, 0, 0, g_w, g_h,
                                      SC(uik.radius_panel), 62);
    g_panel = panel;

    g_title = lv_label_create(panel);
    lv_label_set_text(g_title, tr("控制中心"));
    lv_obj_set_style_text_font(g_title, g_font_title, 0);
    lv_obj_set_style_text_color(g_title, lv_color_hex(uik.text), 0);
    lv_obj_set_pos(g_title, SC(32), SC(18));

    static const char *names[CTRL_ROWS] = {"Wi-Fi", "蓝牙", "电源", "音量", "手柄", "灯效"};
    static const char *syms[CTRL_ROWS] = {
        LV_SYMBOL_WIFI, LV_SYMBOL_BLUETOOTH, LV_SYMBOL_CHARGE,
        LV_SYMBOL_VOLUME_MAX, LV_SYMBOL_GPS, LV_SYMBOL_EYE_OPEN
    };
    uint32_t colors[CTRL_ROWS] = {
        uik.accent, uik.accent, uik.ok, uik.accent, uik.accent2, uik.accent2
    };
    int cg = 12;
    int ch = (CTRL_H - CTRL_CARD_Y - 18 - (CTRL_ROWS - 1) * cg) / CTRL_ROWS;
    if (ch > CTRL_CARD_H) ch = CTRL_CARD_H;
    if (ch < 82) {
        cg = 8;
        ch = (CTRL_H - CTRL_CARD_Y - 12 - (CTRL_ROWS - 1) * cg) / CTRL_ROWS;
    }
    if (ch < 70) ch = 70;
    for (int i = 0; i < CTRL_ROWS; i++) {
        int cy = CTRL_CARD_Y + i * (ch + cg);
        lv_obj_t *c = uik_glass_card(panel, SC(CTRL_CARD_X),
            SC(cy), SC(CTRL_CARD_W), SC(ch));
        g_cards[i] = c;

        int bsz = ch - 50;
        if (bsz < 44) bsz = 44;
        if (bsz > 64) bsz = 64;
        (void)uik_badge(c, SC(16), SC((ch - bsz) / 2), SC(bsz),
                        colors[i], syms[i], sym_font(bsz / 2 + 8));

        lv_obj_t *name = uik_label(c, tr(names[i]), g_font_name, uik.text,
                                   SC(88), SC(18), SC(CTRL_CARD_W - 120),
                                   SC(42));
        (void)name;

        int vy = ch - 48;
        if (vy < 56) vy = 56;
        lv_obj_t *val = uik_label(c, "", g_font_small, uik.subtext,
                                  SC(88), SC(vy), SC(196), SC(36));
        g_values[i] = val;

        (void)uik_chevron(c, SC(CTRL_CARD_W - 48), SC((ch - 32) / 2),
                          sym_font(16));
        add_tap(c, "row %d", i, i);
    }

    /* Right-hand detail pane. */
    g_detail = uik_detail_pane(panel, SC(g_pane_x), SC(g_pane_y),
                               SC(g_pane_w), SC(g_pane_h));
    /* Detail panes carry their own inner margins and reserve a right gutter
     * for the scrollbar; no unscaled padding here that shifts children under
     * the scrollbar on 4:3 sheets. */
    lv_obj_set_style_pad_left(g_detail, 0, 0);
    lv_obj_set_style_pad_right(g_detail, 0, 0);
    lv_obj_set_style_pad_top(g_detail, SC(14), 0);
    pane_scrollbar_style(g_detail);

    /* The ring is the topmost child of the panel: it follows cards and rows
     * without being clipped by the scrolling detail pane. */
    focus_frame_init();
    update_ui();
}

static void control_rebuild_layout(void)
{
    if (!g_disp || !g_shm) return;
    hide_panel();
    for (int i = 0; i < 1; i++) {
        if (g_bufs[i].buffer) {
            wl_buffer_destroy(g_bufs[i].buffer);
            g_bufs[i].buffer = NULL;
        }
        if (g_bufs[i].data && g_bufs[i].data != MAP_FAILED) {
            munmap(g_bufs[i].data, g_bufs[i].size);
            g_bufs[i].data = NULL;
        }
        g_bufs[i].busy = false;
    }
    compute_ui_scale();
    size_t need = (size_t)g_w * (size_t)g_h * 4u;
    uint8_t *nb = calloc(1, need);
    if (nb) {
        lv_display_set_resolution(g_disp, g_w, g_h);
        lv_display_set_buffers(g_disp, nb, NULL, (uint32_t)need,
                               LV_DISPLAY_RENDER_MODE_FULL);
        free(g_base);
        g_base = nb;
        g_buf_size = need;
    }
    build_ui();
    make_buf(&g_bufs[0]);
    g_buf_idx = 0;
    g_damage_full = true;
}

static int open_socket(void)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) rt = "/tmp";
    char dir[512];
    snprintf(dir, sizeof(dir), "%s/taiji", rt);
    mkdir(dir, 0700);
    snprintf(g_sock_path, sizeof(g_sock_path), "%s/control.sock", dir);
    unlink(g_sock_path);
    g_sock = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (g_sock < 0) return -1;
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", g_sock_path);
    if (bind(g_sock, (struct sockaddr *)&addr, sizeof(addr)) != 0) return -1;
    chmod(g_sock_path, 0600);
    return 0;
}

static void handle(const char *msg)
{
    if (strncmp(msg, "show", 4) == 0 || msg[0] == 'H') {
        parse_state(msg[0] == 'H' ? msg : msg + 4);
        show_panel();
    } else if (strncmp(msg, "hide", 4) == 0) {
        hide_panel();
    }
}

int main(void)
{
#ifdef __linux__
    /* Many short-lived GTK/Pango/audio threads would otherwise create one
     * 64 MB malloc arena each; keep the arena count small to cut RSS/PSS. */
    mallopt(M_ARENA_MAX, 2);
#endif

    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);
    if (open_socket() != 0) return 1;

    g_dpy = wl_display_connect(NULL);
    if (!g_dpy) return 1;
    struct wl_registry *reg = wl_display_get_registry(g_dpy);
    wl_registry_add_listener(reg, &registry_listener, NULL);
    wl_display_roundtrip(g_dpy);
    /* Second roundtrip: wl_output was bound during the first one, so its
     * geometry/mode events arrive here.  The centring fallback needs them. */
    wl_display_roundtrip(g_dpy);
    if (!g_comp || !g_shm || !g_shell) return 1;

    read_layout_mode();
    compute_ui_scale();
    lv_init();
    lv_tick_set_cb(tick_cb);
    theme_init();
    refresh_theme();
    g_disp = lv_display_create(g_w, g_h);
    g_buf_size = (size_t)g_w * g_h * 4u;
    g_base = calloc(1, g_buf_size);
    if (!g_base) return 1;
    lv_display_set_color_format(g_disp, LV_COLOR_FORMAT_ARGB8888_PREMULTIPLIED);
    lv_display_set_buffers(g_disp, g_base, NULL, (uint32_t)g_buf_size,
                           LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(g_disp, flush_noop);
    build_ui();
    if (!make_buf(&g_bufs[0])) return 1;

    int wl_fd = wl_display_get_fd(g_dpy);
    int64_t next = 0;
    while (!g_stop) {
        struct pollfd fds[2] = {
            { .fd = g_sock, .events = POLLIN },
            { .fd = wl_fd, .events = POLLIN },
        };
        int timeout = 50;
        if (g_visible && g_configured) {
            int64_t now = now_ms();
            bool busy = g_damage_full || now < g_render_until;
            bool ring = g_fr_shown;
            if (now >= next) {
                if (busy || ring) {
                    next = now + (busy ? frame_interval_ms() : 33);
                    present();
                } else {
                    next = now + 50;
                }
            }
            int64_t rem = next - now_ms();
            if (rem < 4) rem = 4;
            if (rem > 33) rem = 33;
            timeout = (int)rem;
        }
        int rc = poll(fds, 2, timeout);
        if (rc < 0 && errno != EINTR) break;
        if (fds[0].revents & POLLIN) {
            char msg[32768];
            ssize_t n = recv(g_sock, msg, sizeof(msg) - 1, 0);
            if (n > 0) {
                msg[n] = 0;
                handle(msg);
                next = 0; /* react to a new state on the next loop */
            }
        }
        if (fds[1].revents & (POLLIN | POLLERR)) {
            if (wl_display_dispatch(g_dpy) < 0) break;
        }
    }
    hide_panel();
    if (g_bufs[0].buffer) wl_buffer_destroy(g_bufs[0].buffer);
    wl_display_disconnect(g_dpy);
    if (g_sock >= 0) close(g_sock);
    unlink(g_sock_path);
    if (g_cmd_fd >= 0) close(g_cmd_fd);
    return 0;
}

// SPDX-License-Identifier: GPL-3.0-or-later
/* Taiji dialog overlay.
 *
 * The app editor (and later other dialogs) is drawn on its own layer-shell
 * surface instead of inside the app window.  The compositor captures the live
 * scene behind this surface and runs it through the liquid-glass shader
 * (namespace "taiji-dialog"), exactly like macOS NSVisualEffectView or
 * Android RenderEffect: the blur happens at composite time, never in the
 * client.  This client only draws the rows and text.
 *
 * Protocol: the main app sends one datagram per frame while the dialog is
 * open ("show" / "hide").  Every datagram carries the title, the row count,
 * the selected row and one line per row separated by 0x1f:
 *
 *   show<RS>title<RS>selected<RS>label<US>value<RS>label<US>value<RS>...
 *
 * Geometry follows the app: the layer is CENTER-anchored and sized to the
 * sheet the app reports, so it tracks the layout-derived dialog size.
 */
#define _GNU_SOURCE
#include "protocol/wlr-layer-shell-unstable-v1-client-protocol.h"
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

#define DLG_MAX_W 3000
#define DLG_MAX_H 2400
#define DLG_ROWS 64
#define DLG_SEP "\x1f"
#define DLG_FIELD "\x1e"
#define DLG_MAX_BUF (DLG_MAX_W * DLG_MAX_H * 4)

static volatile sig_atomic_t g_stop;
static struct wl_display *g_dpy;
static struct wl_compositor *g_comp;
static struct wl_shm *g_shm;
static struct zwlr_layer_shell_v1 *g_shell;
static struct wl_surface *g_surface;
static struct zwlr_layer_surface_v1 *g_layer;
static struct wl_seat *g_seat;
static struct wl_pointer *g_pointer;
static struct wl_touch *g_touch;
static int g_cmd_fd = -1;
static char g_cmd_path[PATH_MAX];
static int g_ptr_x, g_ptr_y;
static int g_touch_id = -1;
static int g_touch_x, g_touch_y, g_touch_last_y;
static bool g_power;                       /* full-screen four-button menu */
static bool g_confirm;                     /* two-button liquid-glass confirm */
static bool g_flat;                        /* non-glass skin for new layouts */
static int g_flat_alpha = 228;
static int g_flat_row_alpha = 225;
static int g_power_row_w;                  /* width set by fit_panel */
static bool g_touch_drag;
static const struct wl_seat_listener seat_listener;
static bool g_visible;
static bool g_configured;
static bool g_damage_full = true;
static bool g_first_configure = true;

static int g_w = 820;
static int g_h = 640;
/* The sheet keeps its tuned 998-px design width; everything inside scales
 * with the sheet so a 4K output does not get tiny text. */
static float g_ui_scale = 1.0f;
static float g_built_scale;
static int g_theme_preset = -1;
static char g_layout_name[128];
static int g_ui_lang = -1;
static inline int SC(int v) { return (int)lround((double)v * (double)g_ui_scale); }
static size_t g_buf_cap;
static int g_out_w = 0, g_out_h = 0;  /* compositor output */
static int g_kb_offset;                     /* lift above the on-screen keyboard */
static bool g_need_resize;    /* compositor reconfigured to a new size */
static int g_layer_w, g_layer_h;
static int64_t g_hidden_at;   /* ms; drops stale shows racing a close */

static lv_display_t *g_disp;
static uint8_t *g_buf;
static size_t g_buf_size;

static lv_font_t *g_font_title;
static lv_font_t *g_font_row;
static lv_font_t *g_font_small;
static lv_font_t *g_font_tiny;
static lv_font_t *g_font_power;
static int g_power_font_px;

static lv_obj_t *g_panel;
static lv_obj_t *g_list;   /* scrollable rows viewport inside the sheet */
static lv_obj_t *g_input_box;    /* single-line text field (search / text) */
static lv_obj_t *g_input_label;
static lv_obj_t *g_spinner;      /* scan progress */
static lv_obj_t *g_prog_label;
static lv_obj_t *g_image;        /* cover / controller diagram */
static lv_obj_t *g_block;        /* wrapped multi-line text */
static bool g_has_input;
static bool g_has_progress;
static bool g_has_image;
static bool g_has_block;
static bool g_has_actions;         /* text form: show Cancel / Confirm */
static lv_obj_t *g_btn_cancel;
static lv_obj_t *g_btn_ok;
static lv_obj_t *g_btn_cancel_label;
static lv_obj_t *g_btn_ok_label;
static lv_obj_t *g_title;
static lv_obj_t *g_hint;
static lv_obj_t *g_foot;
static lv_obj_t *g_rows[DLG_ROWS];
static lv_obj_t *g_row_labels[DLG_ROWS];
static lv_obj_t *g_row_values[DLG_ROWS];
static lv_obj_t *g_row_thumbs[DLG_ROWS];
static lv_obj_t *g_row_thumb_imgs[DLG_ROWS];
static lv_obj_t *g_row_sym_labels[DLG_ROWS];
static char g_row_thumb_paths[DLG_ROWS][256];
static char g_row_symbols[DLG_ROWS][24];
static bool g_row_has_thumb[DLG_ROWS];
static bool g_grid;
static int g_row_count;
static int g_selected;

static void *g_cjk_data;
static size_t g_cjk_size;

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void on_signal(int sig) { (void)sig; g_stop = 1; }
static uint32_t tick_cb(void) { return (uint32_t)now_ms(); }

/* ── fonts ───────────────────────────────────────────────────────────────── */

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
        void *data = malloc((size_t)st.st_size);
        if (!data) { close(fd); continue; }
        size_t got = 0;
        while (got < (size_t)st.st_size) {
            ssize_t n = read(fd, (char *)data + got, (size_t)st.st_size - got);
            if (n < 0 && errno == EINTR) continue;
            if (n <= 0) break;
            got += (size_t)n;
        }
        close(fd);
        if (got != (size_t)st.st_size) { free(data); continue; }
        g_cjk_data = data;
        g_cjk_size = got;
        return true;
    }
    return false;
}

static lv_font_t *load_cjk_font(int px, lv_font_t *fallback)
{
    if (!g_cjk_data && !load_cjk_data()) return fallback;
    lv_font_t *f = lv_tiny_ttf_create_data_ex(g_cjk_data, g_cjk_size, px,
                                              LV_FONT_KERNING_NONE, 768);
    if (!f) return fallback;
    f->fallback = fallback;
    return f;
}

/* ── wayland plumbing ────────────────────────────────────────────────────── */

struct shm_buf {
    struct wl_buffer *buffer;
    void *data;
    size_t size;
    bool busy;
};
static struct shm_buf g_bufs[2];
static int g_buf_idx;

static void buf_release(void *data, struct wl_buffer *buffer)
{
    (void)buffer;
    struct shm_buf *b = data;
    b->busy = false;
}

static const struct wl_buffer_listener buf_listener = { .release = buf_release };

static void free_bufs(void)
{
    for (int i = 0; i < 2; i++) {
        if (g_bufs[i].buffer) { wl_buffer_destroy(g_bufs[i].buffer); g_bufs[i].buffer = NULL; }
        if (g_bufs[i].data) { munmap(g_bufs[i].data, g_bufs[i].size); g_bufs[i].data = NULL; }
        g_bufs[i].busy = false;
    }
}

static bool make_bufs(void)
{
    free_bufs();
    size_t stride = (size_t)g_w * 4u;
    size_t size = stride * (size_t)g_h;
    for (int i = 0; i < 2; i++) {
        struct shm_buf *b = &g_bufs[i];
        int fd = memfd_create("taiji-dialog", MFD_CLOEXEC);
        if (fd < 0) return false;
        if (ftruncate(fd, (off_t)size) != 0) { close(fd); return false; }
        void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
        if (data == MAP_FAILED) { close(fd); return false; }
        struct wl_shm_pool *pool = wl_shm_create_pool(g_shm, fd, (int32_t)size);
        struct wl_buffer *buffer = wl_shm_pool_create_buffer(
            pool, 0, g_w, g_h, (int32_t)stride, WL_SHM_FORMAT_ARGB8888);
        wl_shm_pool_destroy(pool);
        close(fd);
        if (!buffer) { munmap(data, size); return false; }
        b->buffer = buffer;
        b->data = data;
        b->size = size;
        wl_buffer_add_listener(buffer, &buf_listener, b);
    }
    return true;
}

static void layer_configure(void *data, struct zwlr_layer_surface_v1 *layer,
                            uint32_t serial, uint32_t w, uint32_t h)
{
    (void)data;
    zwlr_layer_surface_v1_ack_configure(layer, serial);
    /* The compositor is authoritative: it may clamp the sheet to the area
     * left between the bars.  Rendering at the requested size would leave
     * the last rows and the footer outside the surface. */
    if (w > 0 && h > 0 && ((int)w != g_w || (int)h != g_h)) {
        int cw = (int)w, ch = (int)h;
        if (cw > DLG_MAX_W) cw = DLG_MAX_W;
        if (ch > DLG_MAX_H) ch = DLG_MAX_H;
        g_w = cw;
        g_h = ch;
        g_need_resize = true;
    }
    g_configured = true;
    g_damage_full = true;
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

/* Fallback output size for centring when output_live is unavailable. */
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
    (void)data;
    (void)version;
    if (strcmp(iface, wl_output_interface.name) == 0 && !g_out) {
        g_out = wl_registry_bind(reg, name, &wl_output_interface, 2);
        wl_output_add_listener(g_out, &output_listener, NULL);
    } else if (strcmp(iface, wl_compositor_interface.name) == 0)
        g_comp = wl_registry_bind(reg, name, &wl_compositor_interface, 4);
    else if (strcmp(iface, wl_shm_interface.name) == 0)
        g_shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0)
        g_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface,
                                   version < 4 ? version : 4);
    else if (strcmp(iface, wl_seat_interface.name) == 0 && !g_seat) {
        g_seat = wl_registry_bind(reg, name, &wl_seat_interface,
                                  version < 7 ? version : 7);
        wl_seat_add_listener(g_seat, &seat_listener, NULL);
    }
}

static void registry_remove(void *data, struct wl_registry *reg, uint32_t name)
{ (void)data; (void)reg; (void)name; }

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
};

static void flush_noop(lv_display_t *d, const lv_area_t *a, uint8_t *p)
{ (void)d; (void)a; (void)p; lv_display_flush_ready(d); }

/* ── touch / pointer ─────────────────────────────────────────────────────── */

/* The sheet is a layer surface, so touches land here and never reach the app
 * page behind it.  Taps are forwarded to the app as row activations on a
 * datagram socket; the app owns the state and rebuilds the sheet. */
static void send_cmd(const char *fmt, ...)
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
        mkdir(dir, 0700);
        snprintf(g_cmd_path, sizeof(g_cmd_path), "%s/dialog-cmd.sock", dir);
        g_cmd_fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
        if (g_cmd_fd < 0) return;
    }
    struct sockaddr_un addr = { .sun_family = AF_UNIX };
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", g_cmd_path);
    sendto(g_cmd_fd, msg, strlen(msg), 0,
           (struct sockaddr *)&addr, sizeof(addr));
}

static bool obj_hit(lv_obj_t *o, int x, int y)
{
    if (!o || lv_obj_has_flag(o, LV_OBJ_FLAG_HIDDEN)) return false;
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    return x >= a.x1 && x <= a.x2 && y >= a.y1 && y <= a.y2;
}

static void dialog_activate_at(int x, int y)
{
    if (!g_visible) return;
    if (g_has_actions) {
        if (obj_hit(g_btn_cancel, x, y)) { send_cmd("cancel"); return; }
        if (obj_hit(g_btn_ok, x, y)) { send_cmd("confirm"); return; }
    }
    if (!g_list || g_row_count <= 0) return;
    lv_area_t la;
    lv_obj_get_coords(g_list, &la);
    if (x < la.x1 || x > la.x2 || y < la.y1 || y > la.y2) return;
    for (int i = 0; i < g_row_count; i++) {
        lv_obj_t *r = g_rows[i];
        if (!r) continue;
        lv_area_t a;
        lv_obj_get_coords(r, &a);
        if (x >= a.x1 && x <= a.x2 && y >= a.y1 && y <= a.y2) {
            send_cmd("tap %d", i);
            return;
        }
    }
}

static void pointer_enter(void *data, struct wl_pointer *p, uint32_t serial,
                          struct wl_surface *surface, wl_fixed_t x, wl_fixed_t y)
{
    (void)data; (void)p; (void)serial; (void)surface;
    g_ptr_x = wl_fixed_to_int(x);
    g_ptr_y = wl_fixed_to_int(y);
}

static void pointer_leave(void *data, struct wl_pointer *p, uint32_t serial,
                          struct wl_surface *surface)
{ (void)data; (void)p; (void)serial; (void)surface; }

static void pointer_motion(void *data, struct wl_pointer *p, uint32_t time,
                           wl_fixed_t x, wl_fixed_t y)
{
    (void)data; (void)p; (void)time;
    g_ptr_x = wl_fixed_to_int(x);
    g_ptr_y = wl_fixed_to_int(y);
}

static void pointer_button(void *data, struct wl_pointer *p, uint32_t serial,
                           uint32_t time, uint32_t button, uint32_t state)
{
    (void)data; (void)p; (void)serial; (void)time; (void)button;
    if (state == WL_POINTER_BUTTON_STATE_PRESSED)
        dialog_activate_at(g_ptr_x, g_ptr_y);
}

static void pointer_axis(void *data, struct wl_pointer *p, uint32_t time,
                         uint32_t axis, wl_fixed_t value)
{ (void)data; (void)p; (void)time; (void)axis; (void)value; }
static void pointer_frame(void *data, struct wl_pointer *p)
{ (void)data; (void)p; }
static void pointer_axis_source(void *data, struct wl_pointer *p, uint32_t s)
{ (void)data; (void)p; (void)s; }
static void pointer_axis_stop(void *data, struct wl_pointer *p, uint32_t t,
                              uint32_t axis)
{ (void)data; (void)p; (void)t; (void)axis; }
static void pointer_axis_discrete(void *data, struct wl_pointer *p,
                                  uint32_t axis, int32_t d)
{ (void)data; (void)p; (void)axis; (void)d; }

static const struct wl_pointer_listener pointer_listener = {
    .enter = pointer_enter,
    .leave = pointer_leave,
    .motion = pointer_motion,
    .button = pointer_button,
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
    if (!g_visible) return;
    g_touch_id = id;
    g_touch_drag = false;
    g_touch_x = wl_fixed_to_int(x);
    g_touch_y = g_touch_last_y = wl_fixed_to_int(y);
}

static void touch_up(void *data, struct wl_touch *t, uint32_t serial,
                     uint32_t time, int32_t id)
{
    (void)data; (void)t; (void)serial; (void)time;
    if (id != g_touch_id) return;
    g_touch_id = -1;
    if (!g_touch_drag) dialog_activate_at(g_touch_x, g_touch_y);
}

static void touch_motion(void *data, struct wl_touch *t, uint32_t time,
                         int32_t id, wl_fixed_t x, wl_fixed_t y)
{
    (void)data; (void)t; (void)time; (void)x;
    if (id != g_touch_id) return;
    int yy = wl_fixed_to_int(y);
    if (!g_touch_drag) {
        if (abs(yy - g_touch_y) < 14) return;
        g_touch_drag = true;
    }
    if (g_list)
        lv_obj_scroll_by(g_list, 0, g_touch_last_y - yy, LV_ANIM_OFF);
    g_touch_last_y = yy;
}

static void touch_frame(void *data, struct wl_touch *t)
{ (void)data; (void)t; }
static void touch_cancel(void *data, struct wl_touch *t)
{ (void)data; (void)t; g_touch_id = -1; }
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

/* ── ui ──────────────────────────────────────────────────────────────────── */

/* Power menu: size from the screen height, not the dialog's width-derived
 * scale, so the four buttons and their labels stay large and readable on
 * 4:3 / 3:2 panels too (they used to be ~30% smaller than on 16:9). */
/* Tell the compositor which pill rects need their own glass lens.  The
 * dialog is a layer-shell client, so the compositor owns the backdrop blur;
 * sending the four power buttons lets it draw each pill as real liquid glass
 * on the background plane instead of one flat full-screen frost. */
static int g_cards_sent_n = -1;
static int g_cards_sent[16 * 5];

static void dialog_cards_send(const int *rects, int n)
{
    if (n == g_cards_sent_n) {
        bool same = true;
        for (int i = 0; i < n * 5; i++)
            if (rects[i] != g_cards_sent[i]) { same = false; break; }
        if (same) return;
    }
    g_cards_sent_n = n;
    for (int i = 0; i < n * 5; i++)
        g_cards_sent[i] = rects[i];

    char cmd[1024];
    int used;
    if (n <= 0) {
        used = snprintf(cmd, sizeof(cmd), "dialog-cards 0\n");
    } else {
        used = snprintf(cmd, sizeof(cmd), "dialog-cards %d", n);
        for (int i = 0; i < n && used > 0 && used < (int)sizeof(cmd) - 48; i++) {
            used += snprintf(cmd + used, sizeof(cmd) - (size_t)used,
                             " %d %d %d %d %d",
                             rects[i * 5 + 0], rects[i * 5 + 1],
                             rects[i * 5 + 2], rects[i * 5 + 3],
                             rects[i * 5 + 4]);
        }
        if (used > 0 && used < (int)sizeof(cmd) - 1) {
            cmd[used++] = '\n';
            cmd[used] = '\0';
        }
    }
    char path[PATH_MAX];
    const char *sock = getenv("TAIJI_COMPOSITOR_SOCKET");
    if (sock && *sock) {
        if (sock[0] == '/') {
            snprintf(path, sizeof(path), "%s", sock);
        } else {
            const char *rt = getenv("XDG_RUNTIME_DIR");
            snprintf(path, sizeof(path), "%s/%s", rt && *rt ? rt : "/tmp", sock);
        }
    } else {
        const char *rt = getenv("XDG_RUNTIME_DIR");
        snprintf(path, sizeof(path), "%s/taiji-compositor.sock",
                 rt && *rt ? rt : "/tmp");
    }
    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) == 0) {
        size_t off = 0;
        while (off < (size_t)used) {
            ssize_t w = write(fd, cmd + off, (size_t)used - off);
            if (w <= 0) break;
            off += (size_t)w;
        }
        /* Drain the one-line reply before closing: closing first made the
         * compositor's reply hit EPIPE/SIGPIPE. */
        char reply[128];
        (void)read(fd, reply, sizeof(reply));
    }
    close(fd);
}

static void power_metrics(int *rh, int *gap)
{
    int h = (int)lround((double)g_h * 0.124);
    int g = (int)lround((double)g_h * 0.0167);
    if (h < 44) h = 44;
    if (g < 8) g = 8;
    if (rh) *rh = h;
    if (gap) *gap = g;
}

static void style_flat_row(lv_obj_t *r, int radius);

static void layout_rows(void)
{
    int lh = lv_font_get_line_height(g_power ? g_font_power : g_font_row);
    if (g_confirm) {
        int margin = SC(32);
        int gap = SC(18);
        int btn_h = SC(76);
        if (btn_h < 44) btn_h = 44;
        int bw = (g_w - margin * 2 - gap) / 2;
        if (bw < 60) bw = 60;
        int by = g_h - SC(26) - btn_h;
        for (int i = 0; i < g_row_count; i++) {
            lv_obj_t *r = g_rows[i];
            if (!r) continue;
            if (i >= 2) {
                lv_obj_add_flag(r, LV_OBJ_FLAG_HIDDEN);
                continue;
            }
            lv_obj_set_pos(r, margin + i * (bw + gap), by);
            lv_obj_set_size(r, bw, btn_h);
            if (g_flat) style_flat_row(r, btn_h / 2);
            else uik_style_glass_pill(r, btn_h / 2);
            if (g_row_labels[i]) {
                lv_obj_set_pos(g_row_labels[i], 0, (btn_h - lh) / 2);
                lv_obj_set_size(g_row_labels[i], bw, lh);
                lv_obj_set_style_text_align(g_row_labels[i],
                                            LV_TEXT_ALIGN_CENTER, 0);
            }
            if (g_row_values[i]) {
                lv_obj_set_pos(g_row_values[i], g_w, 0);
                lv_obj_set_size(g_row_values[i], 1, 1);
            }
        }
        return;
    }
    int vh = lv_font_get_line_height(g_font_tiny);
    if (g_grid && g_row_count > 0) {
        int cols = 4;
        int rw = g_w - SC(44);
        if (rw < 120) rw = g_w - 20;
        int gapx = SC(14), gapy = SC(8);
        int cell_w = (rw - gapx * (cols - 1)) / cols;
        if (cell_w < 40) cell_w = 40;
        int th = SC(136);
        if (th < vh + SC(8)) th = vh + SC(8);
        int pad_top = SC(8);
        int cell_h = pad_top + th + SC(4) + vh + SC(10);
        for (int i = 0; i < g_row_count; i++) {
            lv_obj_t *r = g_rows[i];
            if (!r) continue;
            int row_start = (i / cols) * cols;
            int row_end = row_start + cols;
            if (row_end > g_row_count) row_end = g_row_count;
            int cnt = row_end - row_start;
            int total = cnt * cell_w + (cnt - 1) * gapx;
            int sx = (rw - total) / 2;
            if (sx < 0) sx = 0;
            int col = i - row_start;
            int x = sx + col * (cell_w + gapx);
            int y = (i / cols) * (cell_h + gapy);
            lv_obj_set_pos(r, x, y);
            lv_obj_set_size(r, cell_w, cell_h);
            lv_obj_set_style_radius(r, SC(18), 0);
            bool action_row = !g_row_has_thumb[i];
            lv_obj_set_style_bg_color(r,
                lv_color_hex(uik.light ? uik.card_top : 0xFFFFFF), 0);
            lv_obj_set_style_bg_opa(r, action_row ? LV_OPA_TRANSP
                                      : (uik.light ? 118 : 26), 0);
            lv_obj_set_style_border_width(r, action_row ? 0 : 1, 0);
            lv_obj_set_style_border_color(r, lv_color_hex(uik.line), 0);
            lv_obj_set_style_border_opa(r, uik.light ? 110 : 70, 0);
            lv_obj_set_style_shadow_width(r, 0, 0);
            int tx = (cell_w - th) / 2;
            int ty = pad_top;
            if (g_row_thumbs[i]) {
                lv_obj_set_pos(g_row_thumbs[i], tx, ty);
                lv_obj_set_size(g_row_thumbs[i], th, th);
                lv_obj_set_style_radius(g_row_thumbs[i], th / 2, 0);
            }
            if (g_row_thumb_imgs[i]) {
                lv_obj_set_pos(g_row_thumb_imgs[i], 0, 0);
                lv_obj_set_size(g_row_thumb_imgs[i], th, th);
            }
            if (g_row_sym_labels[i]) {
                lv_obj_set_style_text_font(g_row_sym_labels[i], g_font_row, 0);
                lv_obj_set_pos(g_row_sym_labels[i], 0, (th - lh) / 2);
                lv_obj_set_size(g_row_sym_labels[i], th, lh);
            }
            if (g_row_labels[i]) {
                lv_obj_set_style_text_font(g_row_labels[i], g_font_tiny, 0);
                lv_label_set_long_mode(g_row_labels[i], LV_LABEL_LONG_DOT);
                lv_obj_set_style_text_align(g_row_labels[i],
                                            LV_TEXT_ALIGN_CENTER, 0);
                lv_obj_set_pos(g_row_labels[i], SC(4), ty + th + SC(4));
                lv_obj_set_size(g_row_labels[i], cell_w - SC(8), vh);
            }
            if (g_row_values[i]) {
                lv_obj_set_pos(g_row_values[i], g_w, 0);
                lv_obj_set_size(g_row_values[i], 1, 1);
            }
        }
        if (g_selected >= 0 && g_selected < g_row_count && g_rows[g_selected])
            lv_obj_scroll_to_view(g_rows[g_selected], LV_ANIM_OFF);
        return;
    }
    /* Row height follows the type size, not the available space: the list is
     * the only scrollable part, so rows keep a comfortable touch height and
     * the selection is scrolled into view instead of shrinking to fit. */
    /* Row height is 120 px at the reference 1080p output, with the type
     * centred in it; the list scrolls, the sheet height is fixed.  Never go
     * below the text plus its padding if the font metrics differ. */
    int rh = SC(120);
    int gap = SC(8);
    if (g_power) {
        power_metrics(&rh, &gap);
        int min_rh = lh + SC(20);
        if (rh < min_rh) rh = min_rh;
    } else {
        int min_rh = (lh > vh ? lh : vh) + SC(24);
        if (rh < min_rh) rh = min_rh;
    }
    /* Derive the row width from the sheet, not lv_obj_get_width(g_list):
     * on the first layout after a resize the list still reports its previous
     * (larger) width, which pushed the right-hand value column outside the
     * sheet and made descriptions disappear on small outputs. */
    int rw = g_power ? g_power_row_w : (g_w - SC(44));
    if (rw < 10) rw = (g_w > 54) ? g_w - 44 : g_w;
    for (int i = 0; i < g_row_count; i++) {
        lv_obj_t *r = g_rows[i];
        if (!r) continue;
        lv_obj_set_pos(r, 0, i * (rh + gap));
        lv_obj_set_size(r, rw, rh);
        if (!g_power) {
            lv_obj_set_style_radius(r, SC(uik.radius_card), 0);
            lv_obj_set_style_bg_opa(r, LV_OPA_TRANSP, 0);
            lv_obj_set_style_border_width(r, 0, 0);
            lv_obj_set_style_shadow_width(r, 0, 0);
        }
        if (g_power) {
            /* Pure glass: transparent body + a faint neutral rim, no tinted
             * gradient fill; the compositor supplies the blur/refraction. */
            if (g_flat) {
                style_flat_row(r, rh / 2);
            } else {
                uik_style_glass_pill(r, rh / 2);
                lv_obj_set_style_bg_opa(r, LV_OPA_TRANSP, 0);
                lv_obj_set_style_bg_grad_dir(r, LV_GRAD_DIR_NONE, 0);
                lv_obj_set_style_border_width(r, 1, 0);
                lv_obj_set_style_border_color(r, lv_color_hex(uik.line), 0);
                lv_obj_set_style_border_opa(r, 26, 0);
                lv_obj_set_style_shadow_width(r, 0, 0);
                lv_obj_set_style_shadow_opa(r, 0, 0);
            }
        }
        if (g_row_labels[i]) {
            if (g_power) {
                lv_obj_set_pos(g_row_labels[i], 0, (rh - lh) / 2);
                lv_obj_set_size(g_row_labels[i], rw, lh);
                lv_obj_set_style_text_align(g_row_labels[i],
                                            LV_TEXT_ALIGN_CENTER, 0);
            } else {
                lv_obj_set_style_text_font(g_row_labels[i], g_font_row, 0);
                lv_obj_set_style_text_align(g_row_labels[i],
                                            LV_TEXT_ALIGN_LEFT, 0);
                int th = g_row_has_thumb[i] ? SC(76) : 0;
                if (th > rh - SC(12)) th = rh - SC(12);
                int lx = SC(20);
                int lw = rw * 40 / 100;
                if (th > 0) {
                    int tx = SC(14);
                    int ty = (rh - th) / 2;
                    if (g_row_thumbs[i]) {
                        lv_obj_set_pos(g_row_thumbs[i], tx, ty);
                        lv_obj_set_size(g_row_thumbs[i], th, th);
                        lv_obj_set_style_radius(g_row_thumbs[i], th / 2, 0);
                    }
                    if (g_row_thumb_imgs[i]) {
                        lv_obj_set_pos(g_row_thumb_imgs[i], 0, 0);
                        lv_obj_set_size(g_row_thumb_imgs[i], th, th);
                    }
                    lx = tx + th + SC(16);
                    lw = rw - lx - SC(20);
                    if (lw < SC(60)) lw = SC(60);
                }
                lv_obj_set_pos(g_row_labels[i], lx, (rh - lh) / 2);
                lv_obj_set_size(g_row_labels[i], lw, lh);
            }
        }
        if (g_row_values[i]) {
            lv_obj_set_pos(g_row_values[i], rw * 42 / 100, (rh - vh) / 2);
            lv_obj_set_size(g_row_values[i], rw - (rw * 42 / 100) - SC(20), vh);
        }
    }
    /* Keep the focused row on screen; the list scrolls, the sheet does not. */
    if (g_selected >= 0 && g_selected < g_row_count && g_rows[g_selected])
        lv_obj_scroll_to_view(g_rows[g_selected], LV_ANIM_OFF);
}

/* Sheet width drives the scale: the app derives it from the same layout, so
 * 998 px (the tuned width at 1080p) means 1.0 and a 4K sheet is ~2x. */
static float dialog_scale_for(int sheet_w)
{
    const char *env = getenv("TAIJI_DIALOG_SCALE");
    double sc;
    if (env && *env) {
        sc = atof(env);
    } else {
        sc = (sheet_w > 200) ? (double)sheet_w / 998.0 : 1.0;
    }
    /* The sheet width already comes from the resolution-independent app
     * layout; do not pin it to a fixed minimum designed for 1080p. */
    /* Readability floor for the smallest supported panel (640x480): below
     * this the CJK hint text becomes too small to read.  The sheet itself
     * still comes from the app layout, so this is a font floor, not a fixed
     * device resolution. */
    if (sc < 0.50) sc = 0.50;
    return (float)sc;
}

/* Pull only the sheet width/height out of a show message. */
static bool peek_size(const char *msg, int *w, int *h)
{
    char buf[256];
    size_t n = strlen(msg);
    if (n > sizeof(buf) - 1) n = sizeof(buf) - 1;
    memcpy(buf, msg, n);
    buf[n] = 0;
    char *save = NULL;
    int f = 0, ww = 0, hh = 0;
    for (char *t = strtok_r(buf, DLG_SEP, &save); t;
         t = strtok_r(NULL, DLG_SEP, &save)) {
        if (f == 3) ww = atoi(t);
        else if (f == 4) { hh = atoi(t); break; }
        f++;
    }
    if (ww < 200 || hh < 200) return false;
    *w = ww;
    *h = hh;
    return true;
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

static bool g_reduce_motion;
static bool refresh_theme(void)
{
    Config cfg;
    config_init(&cfg);
    config_load(&cfg);
    int preset = overlay_theme_preset(&cfg);
    int lang = cfg.language == 1 ? 1 : 0;
    g_reduce_motion = cfg.reduce_motion;
    char lname[128];
    snprintf(lname, sizeof(lname), "%s", cfg.layout_name);
    config_free(&cfg);
    bool changed = false;
    bool layout_changed = strcmp(lname, g_layout_name) != 0;
    if (preset != g_theme_preset || layout_changed) {
        g_theme_preset = preset;
        snprintf(g_layout_name, sizeof(g_layout_name), "%s", lname);
        theme_set_preset(preset);
        if (lname[0]) theme_apply_layout(lname);
        uik_apply_palette(&PAL);
        changed = true;
    }
    if (lang != g_ui_lang) {
        g_ui_lang = lang;
        i18n_set_language(lang);
        changed = true;
    }
    return changed;
}

static void build_ui(void)
{
    g_built_scale = g_ui_scale;
    g_font_title = load_cjk_font(SC(52), (lv_font_t *)&lv_font_montserrat_28);
    g_font_row = load_cjk_font(SC(38), (lv_font_t *)&lv_font_montserrat_24);
    g_font_small = load_cjk_font(SC(30), (lv_font_t *)&lv_font_montserrat_20);
    g_font_tiny = load_cjk_font(SC(28), (lv_font_t *)&lv_font_montserrat_20);

    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr);
    lv_obj_set_size(scr, DLG_MAX_W, DLG_MAX_H);
    lv_obj_set_style_bg_opa(scr, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_screen_load(scr);

    /* The frosted backdrop comes from the compositor; only a faint rim is
     * drawn here so the sheet edge reads against bright pages. */
    /* Same panel recipe as the control centre (see control_overlay.c): the
     * compositor supplies the frost, this only adds the identical tint/rim. */
    g_panel = uik_glass_panel(scr, 0, 0, g_w, g_h, SC(uik.radius_panel), 62);
    if (g_panel) lv_obj_add_flag(g_panel, LV_OBJ_FLAG_OVERFLOW_VISIBLE);
    if (!g_panel) return;

    g_title = uik_label(g_panel, tr("应用设置"), g_font_title, uik.white,
                        SC(22), SC(12), g_w - SC(44),
                        lv_font_get_line_height(g_font_title));
    char dthint[128], dphint[160];
    snprintf(dthint, sizeof(dthint), "%s", tr("A 编辑 / B 取消"));
    pad_hints_apply(pad_hints_read_family(), dthint, dphint, sizeof(dphint));
    g_hint = uik_label(g_panel, dphint, g_font_small,
                       uik.white, SC(22), 0, g_w - SC(44),
                       lv_font_get_line_height(g_font_small));
    snprintf(dthint, sizeof(dthint), "%s", tr("A 编辑 / B 保存"));
    pad_hints_apply(pad_hints_read_family(), dthint, dphint, sizeof(dphint));
    g_foot = uik_label(g_panel, dphint, g_font_small,
                       uik.white, SC(22), 0, g_w - SC(44),
                       lv_font_get_line_height(g_font_small));

    g_list = uik_list(g_panel, SC(22), 0, g_w - SC(44), 100);
    if (!g_list) return;
    uik_scrollbar_style(g_list);

    g_input_box = uik_glass_card(g_panel, 0, 0, 10, 10);
    g_input_label = uik_label(g_input_box, "", g_font_row, uik.white,
                              SC(18), 0, 10, lv_font_get_line_height(g_font_row));
    lv_obj_add_flag(g_input_box, LV_OBJ_FLAG_HIDDEN);

    g_btn_cancel = lv_obj_create(g_panel);
    lv_obj_remove_style_all(g_btn_cancel);
    lv_obj_remove_flag(g_btn_cancel, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(g_btn_cancel,
        lv_color_hex(uik.light ? uik.card_top : 0xEAF2FF), 0);
    lv_obj_set_style_bg_opa(g_btn_cancel, uik.light ? 130 : 44, 0);
    lv_obj_set_style_border_width(g_btn_cancel, 1, 0);
    lv_obj_set_style_border_color(g_btn_cancel,
        lv_color_hex(uik.light ? uik.line : 0xFFFFFF), 0);
    lv_obj_set_style_border_opa(g_btn_cancel, uik.light ? 90 : 60, 0);
    g_btn_cancel_label = uik_label(g_btn_cancel, tr("取消"), g_font_small,
                                   uik.white, 0, 0, 10, 10);
    lv_obj_set_style_text_align(g_btn_cancel_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_add_flag(g_btn_cancel, LV_OBJ_FLAG_HIDDEN);

    g_btn_ok = lv_obj_create(g_panel);
    lv_obj_remove_style_all(g_btn_ok);
    lv_obj_remove_flag(g_btn_ok, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_set_style_bg_color(g_btn_ok, lv_color_hex(uik.accent), 0);
    lv_obj_set_style_bg_opa(g_btn_ok, 235, 0);
    lv_obj_set_style_border_width(g_btn_ok, 1, 0);
    lv_obj_set_style_border_color(g_btn_ok, lv_color_hex(uik.accent), 0);
    lv_obj_set_style_border_opa(g_btn_ok, 240, 0);
    g_btn_ok_label = uik_label(g_btn_ok, tr("确定"), g_font_small,
                               0xFFFFFF, 0, 0, 10, 10);
    lv_obj_set_style_text_align(g_btn_ok_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_add_flag(g_btn_ok, LV_OBJ_FLAG_HIDDEN);

    g_spinner = lv_spinner_create(g_panel);
    lv_obj_set_size(g_spinner, SC(64), SC(64));
    lv_obj_set_style_arc_width(g_spinner, SC(5), LV_PART_MAIN);
    lv_obj_set_style_arc_width(g_spinner, SC(5), LV_PART_INDICATOR);
    g_prog_label = uik_label(g_panel, "", g_font_small, uik.white,
                             0, 0, 10, lv_font_get_line_height(g_font_small));
    lv_obj_set_style_text_align(g_prog_label, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_add_flag(g_spinner, LV_OBJ_FLAG_HIDDEN);
    lv_obj_add_flag(g_prog_label, LV_OBJ_FLAG_HIDDEN);

    g_image = lv_image_create(g_panel);
    lv_obj_remove_style_all(g_image);
    lv_image_set_inner_align(g_image, LV_IMAGE_ALIGN_CONTAIN);
    lv_obj_add_flag(g_image, LV_OBJ_FLAG_HIDDEN);

    g_block = uik_label(g_panel, "", g_font_small, uik.subtext, 0, 0, 10, 10);
    lv_label_set_long_mode(g_block, LV_LABEL_LONG_WRAP);
    lv_obj_add_flag(g_block, LV_OBJ_FLAG_HIDDEN);

    for (int i = 0; i < DLG_ROWS; i++) {
        /* List rows are plain transparent hit/geometry boxes.  Drawing a
         * bordered glass card per row put a second rounded outline just
         * inside the sheet border (very visible on the right/bottom as
         * overlapping frames); the sheet owns the only border, and the
         * rainbow focus ring marks the selected row. */
        g_rows[i] = lv_obj_create(g_list);
        lv_obj_remove_style_all(g_rows[i]);
        lv_obj_set_style_bg_opa(g_rows[i], LV_OPA_TRANSP, 0);
        lv_obj_set_style_border_width(g_rows[i], 0, 0);
        lv_obj_set_style_shadow_width(g_rows[i], 0, 0);
        lv_obj_remove_flag(g_rows[i], LV_OBJ_FLAG_SCROLLABLE);
        g_row_labels[i] = uik_label(g_rows[i], "", g_font_row, uik.white,
                                    0, 0, 10, 10);
        g_row_values[i] = uik_label(g_rows[i], "", g_font_tiny, uik.white,
                                    0, 0, 10, 10);
        lv_obj_set_style_text_align(g_row_values[i], LV_TEXT_ALIGN_RIGHT, 0);
        g_row_thumbs[i] = lv_obj_create(g_rows[i]);
        lv_obj_remove_style_all(g_row_thumbs[i]);
        lv_obj_remove_flag(g_row_thumbs[i],
                           LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_style_bg_color(g_row_thumbs[i],
                                  lv_color_hex(uik.accent), 0);
        lv_obj_set_style_bg_opa(g_row_thumbs[i], LV_OPA_COVER, 0);
        lv_obj_set_style_clip_corner(g_row_thumbs[i], true, 0);
        lv_obj_add_flag(g_row_thumbs[i], LV_OBJ_FLAG_HIDDEN);
        g_row_thumb_imgs[i] = lv_image_create(g_row_thumbs[i]);
        lv_obj_remove_style_all(g_row_thumb_imgs[i]);
        lv_obj_remove_flag(g_row_thumb_imgs[i],
                           LV_OBJ_FLAG_CLICKABLE | LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_set_pos(g_row_thumb_imgs[i], 0, 0);
        lv_image_set_inner_align(g_row_thumb_imgs[i], LV_IMAGE_ALIGN_COVER);
        g_row_sym_labels[i] = uik_label(g_row_thumbs[i], "", g_font_row,
                                        uik.white, 0, 0, 10, 10);
        lv_obj_set_style_text_align(g_row_sym_labels[i],
                                    LV_TEXT_ALIGN_CENTER, 0);
        lv_obj_add_flag(g_row_sym_labels[i], LV_OBJ_FLAG_HIDDEN);
        lv_obj_add_flag(g_rows[i], LV_OBJ_FLAG_HIDDEN);
    }
    lv_obj_set_pos(g_hint, SC(22),
                   SC(12) + lv_font_get_line_height(g_font_title) + SC(6));
}

static void restyle_rows(void)
{
    /* Dialog text is white for legibility over the heavy frost; the flowing
     * ring is the only selection cue.  A destructive action keeps the
     * semantic danger colour: "delete app" is red, never white/grey. */
    if (g_flat && !g_power && !g_confirm && !g_grid) {
        for (int i = 0; i < DLG_ROWS; i++) {
            lv_obj_t *r = g_rows[i];
            if (!r) continue;
            if (i == g_selected && i < g_row_count) {
                lv_obj_set_style_bg_color(r, lv_color_hex(uik.accent), 0);
                lv_obj_set_style_bg_opa(r, 44, 0);
                lv_obj_set_style_radius(r, SC(uik.radius_row), 0);
            } else {
                lv_obj_set_style_bg_opa(r, 0, 0);
            }
        }
    }
    if (g_grid && !g_power && !g_confirm) {
        for (int i = 0; i < DLG_ROWS; i++) {
            lv_obj_t *r = g_rows[i];
            if (!r) continue;
            if (!g_row_has_thumb[i]) {
                lv_obj_set_style_bg_opa(r, LV_OPA_TRANSP, 0);
                lv_obj_set_style_border_width(r, 0, 0);
            } else if (i == g_selected && i < g_row_count) {
                lv_obj_set_style_bg_color(r, lv_color_hex(uik.accent), 0);
                lv_obj_set_style_bg_opa(r, 46, 0);
            } else {
                lv_obj_set_style_bg_color(r,
                    lv_color_hex(uik.light ? uik.card_top : 0xFFFFFF), 0);
                lv_obj_set_style_bg_opa(r, uik.light ? 118 : 26, 0);
            }
        }
    }
    for (int i = 0; i < DLG_ROWS; i++) {
        uint32_t col = uik.white;
        const char *t = g_row_labels[i] ? lv_label_get_text(g_row_labels[i])
                                        : NULL;
        if (t && (strcmp(t, "删除应用") == 0 ||
                  strcmp(t, tr("删除应用")) == 0)) col = uik.danger;
        if (g_row_labels[i])
            lv_obj_set_style_text_color(g_row_labels[i],
                                        lv_color_hex(col), 0);
        if (g_row_values[i])
            lv_obj_set_style_text_color(g_row_values[i],
                                        lv_color_hex(col), 0);
    }
}

static void style_flat_row(lv_obj_t *r, int radius)
{
    if (!r) return;
    lv_obj_set_style_radius(r, radius, 0);
    lv_obj_set_style_bg_color(r, lv_color_hex(uik.card_top), 0);
    lv_obj_set_style_bg_opa(r, (lv_opa_t)g_flat_row_alpha, 0);
    lv_obj_set_style_bg_grad_dir(r, LV_GRAD_DIR_NONE, 0);
    lv_obj_set_style_border_width(r, 1, 0);
    lv_obj_set_style_border_color(r, lv_color_hex(uik.line), 0);
    lv_obj_set_style_border_opa(r, 150, 0);
    lv_obj_set_style_shadow_width(r, 0, 0);
}

static void apply_flat_panel(void)
{
    if (!g_panel || !g_flat) return;
    if (g_power) {
        lv_obj_set_style_bg_color(g_panel, lv_color_hex(uik.bg), 0);
        lv_obj_set_style_bg_opa(g_panel, (lv_opa_t)g_flat_alpha, 0);
        lv_obj_set_style_border_width(g_panel, 0, 0);
        return;
    }
    lv_obj_set_style_bg_color(g_panel, lv_color_hex(uik.bg), 0);
    /* Layout-driven semi-transparent sheet, not liquid glass. */
    lv_obj_set_style_bg_opa(g_panel, (lv_opa_t)g_flat_alpha, 0);
    lv_obj_set_style_bg_grad_dir(g_panel, LV_GRAD_DIR_NONE, 0);
    lv_obj_set_style_border_width(g_panel, 1, 0);
    lv_obj_set_style_border_color(g_panel, lv_color_hex(uik.line), 0);
    lv_obj_set_style_border_opa(g_panel, 200, 0);
    lv_obj_set_style_shadow_width(g_panel, 0, 0);
}

static void fit_panel(void)
{
    lv_obj_set_size(g_panel, g_w, g_h);
    if (g_power) {
        /* Full-screen frost; only the four rounded buttons are drawn.  Keep
         * the sheet itself fully transparent so it never shifts the hue. */
        lv_obj_set_style_radius(g_panel, 0, 0);
        lv_obj_set_style_border_width(g_panel, 0, 0);
        lv_obj_set_style_bg_opa(g_panel, LV_OPA_TRANSP, 0);
        int px = (int)lround((double)g_h * 0.045);
        if (px < 24) px = 24;
        if (!g_font_power || g_power_font_px != px) {
            g_font_power = load_cjk_font(px, (lv_font_t *)&lv_font_montserrat_28);
            g_power_font_px = px;
        }
        for (int i = 0; i < DLG_ROWS; i++)
            if (g_row_labels[i])
                lv_obj_set_style_text_font(g_row_labels[i], g_font_power, 0);
        int lh = lv_font_get_line_height(g_font_power);
        int rh = 0, gap = 0;
        power_metrics(&rh, &gap);
        int min_rh = lh + SC(20);
        if (rh < min_rh) rh = min_rh;
        int text_w = 0;
        for (int i = 0; i < g_row_count; i++) {
            if (!g_row_labels[i]) continue;
            lv_point_t sz = {0, 0};
            lv_txt_get_size(&sz, lv_label_get_text(g_row_labels[i]),
                            g_font_power, 0, 0, LV_COORD_MAX, LV_TEXT_FLAG_NONE);
            if (sz.x > text_w) text_w = sz.x;
        }
        int rw = (int)lround((double)rh * 2.65);
        if (rw < text_w + 2 * SC(32)) rw = text_w + 2 * SC(32);
        int max_w = (int)((float)g_w * 0.64f);
        if (rw > max_w) rw = max_w;
        int stack = g_row_count * (rh + gap) - gap;
        int ly = (g_h - stack) / 2;
        if (ly < SC(16)) ly = SC(16);
        int list_x = (g_w - rw) / 2;
        lv_obj_set_pos(g_list, list_x, ly);
        lv_obj_set_size(g_list, rw, stack);
        g_power_row_w = rw;
        layout_rows();
        restyle_rows();
        {
            int rects[16 * 5];
            int n = g_row_count < 16 ? g_row_count : 16;
            if (n < 0) n = 0;
            for (int i = 0; i < n; i++) {
                rects[i * 5 + 0] = list_x;
                rects[i * 5 + 1] = ly + i * (rh + gap);
                rects[i * 5 + 2] = rw;
                rects[i * 5 + 3] = rh;
                rects[i * 5 + 4] = rh / 2;
            }
            dialog_cards_send(rects, n);
        }
        return;
    }
    dialog_cards_send(NULL, 0);
    for (int i = 0; i < DLG_ROWS; i++)
        if (g_row_labels[i])
            lv_obj_set_style_text_font(g_row_labels[i], g_font_row, 0);
    lv_obj_set_style_radius(g_panel, SC(uik.radius_panel), 0);
    lv_obj_set_style_border_width(g_panel, 1, 0);
    /* New liquid glass: the compositor supplies the subtle blur; the sheet is
     * pure transparent with only a faint rim, never a tinted plate. */
    lv_obj_set_style_bg_opa(g_panel, LV_OPA_TRANSP, 0);
    if (g_confirm) {
        int margin = SC(32);
        int title_h = lv_font_get_line_height(g_font_title);
        int sub_h = lv_font_get_line_height(g_font_small);
        lv_obj_set_pos(g_title, margin, SC(22));
        lv_obj_set_size(g_title, g_w - margin * 2, title_h);
        lv_obj_remove_flag(g_title, LV_OBJ_FLAG_HIDDEN);
        lv_label_set_long_mode(g_title, LV_LABEL_LONG_DOT);
        int body_y = SC(22) + title_h + SC(18);
        int btn_top = g_h - SC(26) - SC(76);
        int body_h = btn_top - body_y - SC(10);
        if (body_h < sub_h * 2 + 4) body_h = sub_h * 2 + 4;
        lv_obj_set_pos(g_hint, margin, body_y);
        lv_label_set_long_mode(g_hint, LV_LABEL_LONG_WRAP);
        lv_obj_set_size(g_hint, g_w - margin * 2, body_h);
        if (g_hint) {
            const char *ht = lv_label_get_text(g_hint);
            if (ht && ht[0]) lv_obj_remove_flag(g_hint, LV_OBJ_FLAG_HIDDEN);
            else lv_obj_add_flag(g_hint, LV_OBJ_FLAG_HIDDEN);
        }
        if (g_foot) lv_obj_add_flag(g_foot, LV_OBJ_FLAG_HIDDEN);
        lv_obj_set_pos(g_list, 0, 0);
        lv_obj_set_size(g_list, g_w, g_h);
        lv_obj_set_scroll_dir(g_list, LV_DIR_NONE);
        layout_rows();
        restyle_rows();
        return;
    }
    int title_h = lv_font_get_line_height(g_font_title);
    int sub_h = lv_font_get_line_height(g_font_small);
    bool hint_shown = g_hint &&
                      !lv_obj_has_flag(g_hint, LV_OBJ_FLAG_HIDDEN);
    lv_obj_set_pos(g_title, SC(22), SC(12));
    lv_obj_set_size(g_title, g_w - SC(44), title_h);
    lv_obj_set_pos(g_hint, SC(22), SC(12) + title_h + SC(6));
    lv_obj_set_size(g_hint, g_w - SC(44), sub_h);
    if (g_foot) lv_obj_add_flag(g_foot, LV_OBJ_FLAG_HIDDEN);
    int top = SC(12) + title_h + (hint_shown ? SC(6) + sub_h : 0) + SC(12);
    int act_h = SC(48);
    int act_gap = SC(12);
    int act_margin = SC(22);
    int bottom = SC(12) + (g_has_actions ? act_h + SC(10) : 0);
    int content_h = g_h - top - bottom;
    if (content_h < SC(60)) content_h = SC(60);
    if (g_image) {
        if (g_has_image) {
            int ih = content_h * 38 / 100;
            if (ih < SC(80)) ih = SC(80);
            lv_obj_set_pos(g_image, SC(22), top);
            lv_obj_set_size(g_image, g_w - SC(44), ih);
            top += ih + SC(10);
            content_h = g_h - top - bottom;
            if (content_h < SC(60)) content_h = SC(60);
        }
    }
    if (g_block && g_has_block) {
        int bh = content_h * 26 / 100;
        if (bh < SC(50)) bh = SC(50);
        lv_obj_set_pos(g_block, SC(22), top);
        lv_obj_set_size(g_block, g_w - SC(44), bh);
        top += bh + SC(8);
        content_h = g_h - top - bottom;
        if (content_h < SC(60)) content_h = SC(60);
    }
    if (g_input_box) {
        lv_obj_set_pos(g_input_box, SC(22), top);
        lv_obj_set_size(g_input_box, g_w - SC(44), SC(64));
        if (g_input_label) {
            lv_obj_set_size(g_input_label, g_w - SC(44) - SC(36),
                            lv_font_get_line_height(g_font_row));
            lv_obj_set_pos(g_input_label, SC(18), (SC(64) -
                            lv_font_get_line_height(g_font_row)) / 2);
        }
        /* Only dialogs with a text field pay for its row; a hidden box used
         * to push the list ~50 px down and left a gap under the title. */
        if (g_has_input) top += SC(64) + SC(12);
    }
    if (g_btn_cancel && g_btn_ok) {
        int bw = SC(132);
        int ok_x = g_w - act_margin - bw;
        int cancel_x = ok_x - act_gap - bw;
        int by = g_h - SC(12) - act_h;
        lv_obj_set_pos(g_btn_cancel, cancel_x, by);
        lv_obj_set_size(g_btn_cancel, bw, act_h);
        lv_obj_set_style_radius(g_btn_cancel, act_h / 2, 0);
        lv_obj_set_pos(g_btn_ok, ok_x, by);
        lv_obj_set_size(g_btn_ok, bw, act_h);
        lv_obj_set_style_radius(g_btn_ok, act_h / 2, 0);
        int lh = lv_font_get_line_height(g_font_small);
        if (g_btn_cancel_label) {
            lv_obj_set_size(g_btn_cancel_label, bw, lh);
            lv_obj_set_pos(g_btn_cancel_label, 0, (act_h - lh) / 2);
        }
        if (g_btn_ok_label) {
            lv_obj_set_size(g_btn_ok_label, bw, lh);
            lv_obj_set_pos(g_btn_ok_label, 0, (act_h - lh) / 2);
        }
        if (g_has_actions) {
            lv_obj_remove_flag(g_btn_cancel, LV_OBJ_FLAG_HIDDEN);
            lv_obj_remove_flag(g_btn_ok, LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(g_btn_cancel, LV_OBJ_FLAG_HIDDEN);
            lv_obj_add_flag(g_btn_ok, LV_OBJ_FLAG_HIDDEN);
        }
    }
    if (g_list) {
        lv_obj_set_scroll_dir(g_list, LV_DIR_VER);
        int list_h = g_h - top - bottom;
        if (list_h < SC(60)) list_h = SC(60);
        int ly = top;
        if (g_has_progress) list_h = 1;   /* hidden effectively */
        lv_obj_set_pos(g_list, SC(22), ly);
        lv_obj_set_size(g_list, g_w - SC(44), list_h);
    }
    if (g_spinner) {
        lv_obj_align(g_spinner, LV_ALIGN_CENTER, 0, SC(-24));
    }
    if (g_prog_label) {
        lv_obj_set_width(g_prog_label, g_w - SC(88));
        lv_obj_align(g_prog_label, LV_ALIGN_CENTER, 0, SC(40));
    }
    layout_rows();
    restyle_rows();
}

/* ── protocol ────────────────────────────────────────────────────────────── */

static void apply_state(char *msg)
{
    /* show<RS>title<RS>selected<RS>w<RS>h<RS>row<RS>... */
    char *save = NULL;
    char *tok = strtok_r(msg, DLG_SEP, &save);
    int field = 0;
    char *title = NULL;
    bool foot_set = false;
    bool hint_set = false;
    g_confirm = false;
    g_flat = false;
    g_has_input = false;
    g_has_actions = false;
    g_has_progress = false;
    g_has_image = false;
    g_has_block = false;
    g_kb_offset = 0;
    g_row_count = 0;
    g_selected = 0;
    g_grid = false;
    for (int i = 0; i < DLG_ROWS; i++) {
        g_row_has_thumb[i] = false;
        g_row_thumb_paths[i][0] = '\0';
        g_row_symbols[i][0] = '\0';
    }
    while (tok) {
        switch (field++) {
        case 0: break;                     /* "show" */
        case 1: title = tok; break;
        case 2: g_selected = atoi(tok); break;
        case 3: g_w = atoi(tok); if (g_w < 200) g_w = 200; break;
        case 4: g_h = atoi(tok); if (g_h < 200) g_h = 200; break;
        default: {
            char *fsave = NULL;
            char *lab = strtok_r(tok, DLG_FIELD, &fsave);
            char *val = strtok_r(NULL, DLG_FIELD, &fsave);
            char *extra = strtok_r(NULL, DLG_FIELD, &fsave);
            /* Optional metadata rows, not list entries. */
            if (lab && strcmp(lab, "@thumb") == 0) {
                int idx = val ? atoi(val) : -1;
                if (extra && idx >= 0 && idx < DLG_ROWS) {
                    snprintf(g_row_thumb_paths[idx],
                             sizeof(g_row_thumb_paths[idx]), "%s", extra);
                    g_row_has_thumb[idx] = true;
                }
                break;
            }
            if (lab && strcmp(lab, "@sym") == 0) {
                int idx = val ? atoi(val) : -1;
                if (extra && idx >= 0 && idx < DLG_ROWS) {
                    snprintf(g_row_symbols[idx], sizeof(g_row_symbols[idx]),
                             "%s", extra);
                }
                break;
            }
            if (lab && strcmp(lab, "@grid") == 0) {
                g_grid = val && atoi(val) != 0;
                break;
            }
            if (lab && strcmp(lab, "@confirm") == 0) {
                g_confirm = true;
                break;
            }
            if (lab && strcmp(lab, "@flat") == 0) {
                int a = 228, ra = 225, flag = 1;
                int got = val ? sscanf(val, "%d,%d,%d", &a, &ra, &flag) : 0;
                if (got >= 3) {
                    g_flat = flag != 0;
                    g_flat_alpha = a;
                    g_flat_row_alpha = ra;
                } else if (got == 1) {
                    g_flat = a != 0;
                } else {
                    g_flat = true;
                }
                break;
            }
            if (lab && strcmp(lab, "@body") == 0) {
                if (val) { lv_label_set_text(g_hint, tr(val)); hint_set = true; }
                break;
            }
            if (lab && strcmp(lab, "@hint") == 0) {
                /* Bottom key hints are intentionally ignored: the main UI's
                 * footer pill already carries the button legend. */
                foot_set = false;
                break;
            }
            if (lab && strcmp(lab, "@input") == 0) {
                g_has_input = true;
                if (val) lv_label_set_text(g_input_label, tr(val));
                break;
            }
            if (lab && strcmp(lab, "@progress") == 0) {
                g_has_progress = true;
                if (val) lv_label_set_text(g_prog_label, tr(val));
                break;
            }
            if (lab && strcmp(lab, "@image") == 0) {
                g_has_image = true;
                if (val && g_image) lv_image_set_src(g_image, val);
                break;
            }
            if (lab && strcmp(lab, "@block") == 0) {
                g_has_block = true;
                if (val) lv_label_set_text(g_block, tr(val));
                break;
            }
            if (lab && strcmp(lab, "@offset") == 0) {
                if (val) g_kb_offset = atoi(val);
                break;
            }
            if (lab && strcmp(lab, "@actions") == 0) {
                g_has_actions = true;
                break;
            }
            if (g_row_count >= DLG_ROWS) break;
            if (g_row_labels[g_row_count])
                lv_label_set_text(g_row_labels[g_row_count],
                                  lab ? tr(lab) : "");
            /* Clear stale right-hand text when a row has no value (menus used
             * to keep values from the previous dialog, e.g. the app editor). */
            if (g_row_values[g_row_count])
                lv_label_set_text(g_row_values[g_row_count],
                                  val ? tr(val) : "");
            lv_obj_remove_flag(g_rows[g_row_count], LV_OBJ_FLAG_HIDDEN);
            g_row_count++;
            break;
        }
        }
        tok = strtok_r(NULL, DLG_SEP, &save);
    }
    for (int i = g_row_count; i < DLG_ROWS; i++)
        lv_obj_add_flag(g_rows[i], LV_OBJ_FLAG_HIDDEN);
    for (int i = 0; i < DLG_ROWS; i++) {
        if (!g_row_thumbs[i] || !g_row_thumb_imgs[i]) continue;
        bool has_thumb = i < g_row_count && g_row_has_thumb[i] &&
                         g_row_thumb_paths[i][0];
        bool has_sym = i < g_row_count && g_row_symbols[i][0];
        if (has_thumb) {
            lv_image_set_src(g_row_thumb_imgs[i], g_row_thumb_paths[i]);
            lv_obj_remove_flag(g_row_thumb_imgs[i], LV_OBJ_FLAG_HIDDEN);
        } else {
            lv_obj_add_flag(g_row_thumb_imgs[i], LV_OBJ_FLAG_HIDDEN);
        }
        if (g_row_sym_labels[i]) {
            if (has_sym && !has_thumb) {
                lv_label_set_text(g_row_sym_labels[i], g_row_symbols[i]);
                lv_obj_remove_flag(g_row_sym_labels[i], LV_OBJ_FLAG_HIDDEN);
            } else {
                lv_label_set_text(g_row_sym_labels[i], "");
                lv_obj_add_flag(g_row_sym_labels[i], LV_OBJ_FLAG_HIDDEN);
            }
        }
        if (has_thumb || (has_sym && !has_thumb))
            lv_obj_remove_flag(g_row_thumbs[i], LV_OBJ_FLAG_HIDDEN);
        else
            lv_obj_add_flag(g_row_thumbs[i], LV_OBJ_FLAG_HIDDEN);
    }
    layout_rows();
    restyle_rows();
    if (title) {
        lv_label_set_text(g_title, tr(title));
        bool power = strcmp(title, "电源菜单") == 0 ||
                     strcmp(title, tr("电源菜单")) == 0;
        g_power = power;
        if (g_title) {
            if (power) lv_obj_add_flag(g_title, LV_OBJ_FLAG_HIDDEN);
            else lv_obj_remove_flag(g_title, LV_OBJ_FLAG_HIDDEN);
        }
        /* No key legend inside the sheet: the app's footer pill carries the
         * button hints.  The line under the title is only a body/subtitle. */
        if (g_hint) {
            const char *ht = lv_label_get_text(g_hint);
            bool has_body = hint_set && ht && ht[0];
            if (power || !has_body) {
                lv_obj_add_flag(g_hint, LV_OBJ_FLAG_HIDDEN);
                if (!power && !hint_set) lv_label_set_text(g_hint, "");
            } else {
                lv_obj_remove_flag(g_hint, LV_OBJ_FLAG_HIDDEN);
            }
        }
        if (g_foot) lv_obj_add_flag(g_foot, LV_OBJ_FLAG_HIDDEN);
        (void)foot_set;
    }
    if (g_input_box) {
        if (g_has_input) lv_obj_remove_flag(g_input_box, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(g_input_box, LV_OBJ_FLAG_HIDDEN);
    }
    if (g_spinner) {
        if (g_has_progress) lv_obj_remove_flag(g_spinner, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(g_spinner, LV_OBJ_FLAG_HIDDEN);
    }
    if (g_prog_label) {
        if (g_has_progress) lv_obj_remove_flag(g_prog_label, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(g_prog_label, LV_OBJ_FLAG_HIDDEN);
    }
    if (g_image) {
        if (g_has_image) lv_obj_remove_flag(g_image, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(g_image, LV_OBJ_FLAG_HIDDEN);
    }
    if (g_block) {
        if (g_has_block) lv_obj_remove_flag(g_block, LV_OBJ_FLAG_HIDDEN);
        else lv_obj_add_flag(g_block, LV_OBJ_FLAG_HIDDEN);
    }
    g_damage_full = true;
    if (g_w > DLG_MAX_W) g_w = DLG_MAX_W;
    if (g_h > DLG_MAX_H) g_h = DLG_MAX_H;
}

/* ── focus ring ────────────────────────────────────────────────────────────
 * The dialog is a shm layer client, so like taiji-control it composites the
 * flowing rainbow ring into the presented pixels.  Same palette, same shader
 * math: the ring is one visual language across every surface. */
#define RING_INSET 3.0f
#define RING_HALF_W 2.4f
#define RING_ALPHA 0.97f
static uint32_t g_ring_pal[360];

static void ring_palette_init(void)
{
    for (int i = 0; i < 360; i++) {
        lv_color_t c = lv_color_hsv_to_rgb((uint16_t)i, 90, 100);
        g_ring_pal[i] = ((uint32_t)0xFFu << 24) |
                        ((uint32_t)c.red << 16) |
                        ((uint32_t)c.green << 8) |
                        (uint32_t)c.blue;
    }
}

static void ring_composite(uint8_t *dst)
{
    if (!dst || g_selected < 0 || g_selected >= g_row_count) return;
    lv_obj_t *row = g_rows[g_selected];
    if (!row || !lv_obj_is_valid(row) ||
        lv_obj_has_flag(row, LV_OBJ_FLAG_HIDDEN))
        return;
    lv_area_t a;
    lv_obj_get_coords(row, &a);
    int rx = (int)a.x1, ry = (int)a.y1;
    int w = (int)(a.x2 - a.x1 + 1), h = (int)(a.y2 - a.y1 + 1);
    if (w < 12 || h < 12) return;
    float phase = g_reduce_motion
                      ? 0.0f
                      : (float)(fmod((double)now_ms() / 1000.0 * 0.35, 1.0));
    float cx = (float)w * 0.5f, cy = (float)h * 0.5f;
    float inset = RING_INSET * g_ui_scale;
    float halfw = RING_HALF_W * g_ui_scale;
    float hw = cx - inset;
    float hh = cy - inset;
    if (hw < 1.0f) hw = 1.0f;
    if (hh < 1.0f) hh = 1.0f;
    float rad = (float)lv_obj_get_style_radius(row, 0) - inset + 1.0f;
    if (rad < 0.0f) rad = 0.0f;
    if (rad > hw) rad = hw;
    if (rad > hh) rad = hh;

    /* The ring follows the scrolled row, so clip it to the list viewport:
     * a half-row at the top must not paint over the header. */
    int cx1 = rx, cy1 = ry, cx2 = rx + w - 1, cy2 = ry + h - 1;
    if (g_list) {
        lv_area_t la;
        lv_obj_get_coords(g_list, &la);
        if (cx1 < la.x1) cx1 = la.x1;
        if (cy1 < la.y1) cy1 = la.y1;
        if (cx2 > la.x2) cx2 = la.x2;
        if (cy2 > la.y2) cy2 = la.y2;
    }
    if (cx1 < 0) cx1 = 0;
    if (cy1 < 0) cy1 = 0;
    if (cx2 >= g_w) cx2 = g_w - 1;
    if (cy2 >= g_h) cy2 = g_h - 1;
    for (int py = cy1; py <= cy2; py++) {
        float dy = (float)(py - ry) + 0.5f - cy;
        for (int px = cx1; px <= cx2; px++) {
            float dx = (float)(px - rx) + 0.5f - cx;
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
            int alpha = (int)(cov * RING_ALPHA * 255.0f);
            if (alpha <= 0) continue;
            uint32_t c = g_ring_pal[seg];
            int sr = ((int)((c >> 16) & 0xFF) * alpha) / 255;
            int sg = ((int)((c >> 8) & 0xFF) * alpha) / 255;
            int sb = ((int)(c & 0xFF) * alpha) / 255;
            uint32_t *dp = (uint32_t *)(dst + ((size_t)py * (size_t)g_w +
                                                 (size_t)px) * 4u);
            uint32_t d = *dp;
            int inv = 255 - alpha;
            int dr = (int)(d & 0xFF), dg = (int)((d >> 8) & 0xFF);
            int db = (int)((d >> 16) & 0xFF), da = (int)((d >> 24) & 0xFF);
            int orr = sr + dr * inv / 255;
            int ogg = sg + dg * inv / 255;
            int obb = sb + db * inv / 255;
            int oa = alpha + da * inv / 255;
            *dp = ((uint32_t)oa << 24) | ((uint32_t)orr << 16) |
                  ((uint32_t)ogg << 8) | (uint32_t)obb;
        }
    }
}

static bool ensure_buf(void)
{
    size_t need = (size_t)g_w * (size_t)g_h * 4u;
    if (need > g_buf_cap) {
        uint8_t *nb = realloc(g_buf, need);
        if (!nb) return false;
        g_buf = nb;
        g_buf_cap = need;
    }
    g_buf_size = need;
    return true;
}

/* Rebuild the display and shm buffers after the compositor chose a size. */
static void apply_size(void)
{
    if (!g_need_resize) return;
    g_need_resize = false;
    if (!ensure_buf()) return;
    if (!make_bufs()) return;
    lv_display_set_resolution(g_disp, g_w, g_h);
    lv_display_set_buffers(g_disp, g_buf, NULL, (uint32_t)g_buf_size,
                           LV_DISPLAY_RENDER_MODE_FULL);
    lv_obj_set_size(lv_screen_active(), g_w, g_h);
    fit_panel();
    apply_flat_panel();
    struct wl_region *input = wl_compositor_create_region(g_comp);
    wl_region_add(input, 0, 0, g_w, g_h);
    wl_surface_set_input_region(g_surface, input);
    wl_region_destroy(input);
    g_damage_full = true;
}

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
    apply_size();
    struct shm_buf *b = &g_bufs[g_buf_idx];
    if (b->busy) {
        g_buf_idx ^= 1;
        b = &g_bufs[g_buf_idx];
        if (b->busy) return;
    }
    if (g_has_progress) g_damage_full = true;
    if (g_damage_full) {
        memset(g_buf, 0, g_buf_size);
        lv_obj_t *scr = lv_screen_active();
        if (scr) lv_obj_invalidate(scr);
        lv_timer_handler();
        lv_refr_now(NULL);
        g_damage_full = false;
    }
    size_t copy = b->size < g_buf_size ? b->size : g_buf_size;
    memcpy(b->data, g_buf, copy);
    if (b->size > copy) memset((uint8_t *)b->data + copy, 0, b->size - copy);
    ring_composite((uint8_t *)b->data);
    b->busy = true;
    wl_surface_attach(g_surface, b->buffer, 0, 0);
    wl_surface_damage_buffer(g_surface, 0, 0, g_w, g_h);
    wl_surface_commit(g_surface);
    wl_display_flush(g_dpy);
    g_buf_idx ^= 1;
}

static void hide_panel(void);

static void show_panel(void)
{
    if (!g_dpy || !g_comp || !g_shm || !g_shell) return;
    /* Sizes may have changed between opens: rebuild the shm buffers first. */
    make_bufs();
    if (!ensure_buf()) return;
    lv_display_set_default(g_disp);
    lv_display_set_resolution(g_disp, g_w, g_h);
    lv_display_set_buffers(g_disp, g_buf, NULL, (uint32_t)g_buf_size,
                           LV_DISPLAY_RENDER_MODE_FULL);
    fit_panel();
    apply_flat_panel();
    lv_obj_set_size(lv_screen_active(), g_w, g_h);
    /* Create/rebuild the layer at the sheet size the app reported.  It is
     * re-created only when the size changed so the compositor re-runs its
     * backdrop capture on the new rect. */
    /* Never destroy the surface just to resize it: that left an empty frame
     * while the compositor re-configured.  set_size + commit re-runs the
     * backdrop capture at the new rect while the old frame stays valid. */
    g_layer_w = g_w;
    g_layer_h = g_h;
    if (!g_surface) {
        g_surface = wl_compositor_create_surface(g_comp);
        g_layer = zwlr_layer_shell_v1_get_layer_surface(
            g_shell, g_surface, NULL, ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY,
            "taiji-dialog");
        zwlr_layer_surface_v1_add_listener(g_layer, &layer_listener, NULL);
        zwlr_layer_surface_v1_set_anchor(
            g_layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                     ZWLR_LAYER_SURFACE_V1_ANCHOR_LEFT);
        zwlr_layer_surface_v1_set_exclusive_zone(g_layer, 0);
        zwlr_layer_surface_v1_set_keyboard_interactivity(
            g_layer, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
        struct wl_region *input = wl_compositor_create_region(g_comp);
        wl_region_add(input, 0, 0, g_w, g_h);
        wl_surface_set_input_region(g_surface, input);
        wl_region_destroy(input);
        g_configured = false;
    }
    zwlr_layer_surface_v1_set_size(g_layer, g_w, g_h);
    /* Centre the sheet; when the on-screen keyboard is up, lift it above the
     * keyboard instead of covering the input with the keys. */
    int mx = (g_out_w - g_w) / 2;
    int my = (g_out_h - g_h) / 2 - g_kb_offset;
    if (mx < 0) mx = 0;
    if (my < 0) my = 0;
    zwlr_layer_surface_v1_set_margin(g_layer, my, 0, 0, mx);
    /* Exactly one commit per state change, like taiji-control: the initial
     * commit produces the configure, and present() commits frames afterwards.
     * Committing twice before configure made the compositor drop the surface. */
    wl_surface_commit(g_surface);
    wl_display_flush(g_dpy);
    g_visible = true;
    g_damage_full = true;
    if (g_configured) present();
}

static void hide_panel(void)
{
    dialog_cards_send(NULL, 0);
    g_visible = false;
    g_configured = false;
    g_first_configure = true;
    g_hidden_at = now_ms();
    if (g_layer) { zwlr_layer_surface_v1_destroy(g_layer); g_layer = NULL; }
    if (g_surface) { wl_surface_destroy(g_surface); g_surface = NULL; }
    g_configured = false;
    wl_display_flush(g_dpy);
}

static int open_socket(void)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) rt = "/tmp";
    char dir[512];
    snprintf(dir, sizeof(dir), "%s/taiji", rt);
    mkdir(dir, 0700);
    static char path[600];
    snprintf(path, sizeof(path), "%s/dialog.sock", dir);
    unlink(path);
    static struct sockaddr_un addr = { .sun_family = AF_UNIX };
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    int fd = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return -1;
    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) { close(fd); return -1; }
    chmod(path, 0600);
    return fd;
}

int main(void)
{
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);
    int sock = open_socket();
    if (sock < 0) return 1;

    g_dpy = wl_display_connect(NULL);
    if (!g_dpy) return 1;
    struct wl_registry *reg = wl_display_get_registry(g_dpy);
    wl_registry_add_listener(reg, &registry_listener, NULL);
    wl_display_roundtrip(g_dpy);
    /* Second roundtrip: wl_output was bound during the first one, so its
     * geometry/mode events arrive here.  The centring fallback needs them. */
    wl_display_roundtrip(g_dpy);
    if (!g_comp || !g_shm || !g_shell) return 1;

    {
        const char *rt = getenv("XDG_RUNTIME_DIR");
        if (rt && *rt) {
            char p[520];
            snprintf(p, sizeof(p), "%s/taiji/output_live", rt);
            FILE *f = fopen(p, "r");
            if (f) {
                int ow = 0, oh = 0, orf = 0;
                if (fscanf(f, "%d %d %d", &ow, &oh, &orf) == 3 &&
                    ow > 200 && oh > 200) {
                    g_out_w = ow;
                    g_out_h = oh;
                }
                fclose(f);
            }
        }
    }
    if (g_out_w <= 200 || g_out_h <= 200) {
        int fw = 0, fh = 0;
        output_fallback_size(&fw, &fh);
        if (fw > 200 && fh > 200) {
            g_out_w = fw;
            g_out_h = fh;
            fprintf(stderr, "[dialog] output_live missing; wl_output %dx%d\n",
                    fw, fh);
        }
    }
    lv_init();
    lv_tick_set_cb(tick_cb);
    theme_init();
    refresh_theme();
    g_disp = lv_display_create(g_w, g_h);
    g_buf_cap = 0;
    g_buf = NULL;
    if (!ensure_buf()) return 1;
    lv_display_set_color_format(g_disp, LV_COLOR_FORMAT_ARGB8888_PREMULTIPLIED);
    lv_display_set_buffers(g_disp, g_buf, NULL, (uint32_t)g_buf_size,
                           LV_DISPLAY_RENDER_MODE_FULL);
    lv_display_set_flush_cb(g_disp, flush_noop);
    ring_palette_init();
    build_ui();
    if (!make_bufs()) return 1;

    int wl_fd = wl_display_get_fd(g_dpy);
    int64_t next = 0;
    while (!g_stop) {
        struct pollfd fds[2] = {
            { .fd = sock, .events = POLLIN },
            { .fd = wl_fd, .events = POLLIN },
        };
        int timeout = 50;
        if (g_visible && g_configured) {
            int64_t now = now_ms();
            bool busy = g_damage_full || g_has_progress;
            bool ring = g_row_count > 0 && g_selected >= 0 &&
                        g_selected < g_row_count;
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
            static char msg[32768];
            ssize_t n = recv(sock, msg, sizeof(msg) - 1, 0);
            if (n > 0) {
                msg[n] = 0;
                if (strncmp(msg, "hide", 4) == 0) {
                    hide_panel();
                } else {
                    /* Datagrams are ordered: a show that follows a hide is a
                     * real reopen (text dialog -> app editor, confirm ->
                     * detail, …).  The old 300 ms post-hide guard silently
                     * dropped those reopens, leaving the previous page and
                     * hiding the glass. */
                    int pw = 0, ph = 0;
                    float want = g_built_scale;
                    if (peek_size(msg, &pw, &ph))
                        want = dialog_scale_for(pw);
                    bool theme_changed = refresh_theme();
                    bool was_visible = g_visible;
                    int prev_w = g_w, prev_h = g_h;
                    bool prev_power = g_power;
                    int64_t now_rcv = now_ms();
                    if (fabsf(want - g_built_scale) > 0.05f || theme_changed) {
                        /* New output scale: rebuild the sheet content so the
                         * fonts and paddings match the new sheet size. */
                        static char copy[32768];
                        size_t n2 = strlen(msg);
                        if (n2 > sizeof(copy) - 1) n2 = sizeof(copy) - 1;
                        memcpy(copy, msg, n2);
                        copy[n2] = 0;
                        g_ui_scale = want;
                        lv_obj_t *old = lv_screen_active();
                        if (old) lv_obj_delete(old);
                        g_panel = NULL;
                        g_list = NULL;
                        g_btn_cancel = NULL;
                        g_btn_ok = NULL;
                        g_btn_cancel_label = NULL;
                        g_btn_ok_label = NULL;
                        for (int i = 0; i < DLG_ROWS; i++) {
                            g_rows[i] = NULL;
                            g_row_labels[i] = NULL;
                            g_row_values[i] = NULL;
                        }
                        g_row_count = 0;
                        build_ui();
                        apply_state(copy);
                    } else {
                        apply_state(msg);
                    }
                    apply_flat_panel();
                    /* Focus-only updates (D-pad / tap on the power menu)
                     * arrive as a full show datagram every key press.  The
                     * layer, shm buffers and the compositor glass rects have
                     * not changed, so repaint the existing surface instead of
                     * tearing down/recreating 10 MB of shm buffers and
                     * recommitting the layer on every press. */
                    if (was_visible && g_configured &&
                        prev_w == g_w && prev_h == g_h &&
                        prev_power == g_power && !g_need_resize) {
                        lv_obj_set_size(lv_screen_active(), g_w, g_h);
                        fit_panel();
                        apply_flat_panel();
                        present();
                        next = now_rcv + 33;
                    } else {
                        show_panel();
                        next = 0;
                    }
                }
            }
        }
        if (fds[1].revents & (POLLIN | POLLERR)) {
            if (wl_display_dispatch(g_dpy) < 0) break;
        }
        /* frame pacing is driven from the poll timeout above */
    }
    hide_panel();
    free_bufs();
    wl_display_disconnect(g_dpy);
    close(sock);
    free(g_buf);
    return 0;
}

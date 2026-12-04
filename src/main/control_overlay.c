// SPDX-License-Identifier: GPL-3.0-or-later
/* Taiji control-centre overlay.
 *
 * A separate layer-shell client, like taiji-osd.  The compositor blurs the
 * live scene behind this surface (namespace taiji-control); this client only
 * draws the cards, icons, text and rim highlights.  It never captures the
 * screen and never touches the main app's page.
 */
#define _GNU_SOURCE
#include "protocol/wlr-layer-shell-unstable-v1-client-protocol.h"
#include "src/libs/tiny_ttf/lv_tiny_ttf.h"

#include <errno.h>
#include <fcntl.h>
#include <lvgl.h>
#include <poll.h>
#include <signal.h>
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

#define CTRL_W 1000
#define CTRL_H 520
#define CTRL_MARGIN 24
#define CTRL_ROWS 4
#define CTRL_LIST_MAX 24
#define CTRL_LIST_ROW_H 48
#define CTRL_ITEM_FS 0x1f
#define CTRL_ITEM_RS 0x1e

static volatile sig_atomic_t g_stop;
static struct wl_display *g_dpy;
static struct wl_compositor *g_comp;
static struct wl_shm *g_shm;
static struct zwlr_layer_shell_v1 *g_shell;
static struct wl_surface *g_surface;
static struct zwlr_layer_surface_v1 *g_layer;
static bool g_configured;
static bool g_visible;
static int g_sock = -1;
static char g_sock_path[512];

static lv_display_t *g_disp;
static uint8_t *g_buf;
static size_t g_buf_size;
static lv_obj_t *g_cards[CTRL_ROWS];
static lv_obj_t *g_values[CTRL_ROWS];
static lv_obj_t *g_title;
static lv_obj_t *g_list_title;
static lv_obj_t *g_list;
static lv_obj_t *g_list_rows[CTRL_LIST_MAX];
static lv_font_t *g_font_title;
static lv_font_t *g_font_name;
static lv_font_t *g_font_small;
static int g_focus;
static int g_col;
static int g_item_focus;
static int g_item_first;
static char g_state[4][64];

/* The overlay is a separate binary and does not initialise the theme's font
 * cache, so load the bundled CJK face here.  LVGL's lv_tiny_ttf file API goes
 * through the lv_fs drive layer, which has no plain-path driver in this build,
 * so read the asset ourselves and hand tiny_ttf the data. */
static void *g_cjk_data;
static size_t g_cjk_size;

static bool load_cjk_data(void)
{
    static const char *paths[] = {
        "/usr/share/taiji/assets/fonts/TaijiCJK.ttf",
        "/usr/local/share/taiji/assets/fonts/TaijiCJK.ttf",
        "assets/fonts/TaijiCJK.ttf",
        NULL,
    };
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
static struct shm_buf g_bufs[2];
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
    size_t stride = (size_t)CTRL_W * 4u;
    size_t size = stride * (size_t)CTRL_H;
    if (ftruncate(fd, (off_t)size) != 0) { close(fd); return false; }
    void *data = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (data == MAP_FAILED) { close(fd); return false; }
    struct wl_shm_pool *pool = wl_shm_create_pool(g_shm, fd, (int32_t)size);
    struct wl_buffer *buffer = wl_shm_pool_create_buffer(
        pool, 0, CTRL_W, CTRL_H, (int32_t)stride, WL_SHM_FORMAT_ARGB8888);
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

static void registry_global(void *data, struct wl_registry *reg, uint32_t name,
                            const char *iface, uint32_t version)
{
    (void)data; (void)version;
    if (strcmp(iface, wl_compositor_interface.name) == 0)
        g_comp = wl_registry_bind(reg, name, &wl_compositor_interface, 4);
    else if (strcmp(iface, wl_shm_interface.name) == 0)
        g_shm = wl_registry_bind(reg, name, &wl_shm_interface, 1);
    else if (strcmp(iface, zwlr_layer_shell_v1_interface.name) == 0)
        g_shell = wl_registry_bind(reg, name, &zwlr_layer_shell_v1_interface, 1);
}

static void registry_remove(void *data, struct wl_registry *reg, uint32_t name)
{ (void)data; (void)reg; (void)name; }

static const struct wl_registry_listener registry_listener = {
    .global = registry_global,
    .global_remove = registry_remove,
};

static void flush_noop(lv_display_t *d, const lv_area_t *a, uint8_t *p)
{ (void)d; (void)a; (void)p; lv_display_flush_ready(d); }

static void update_ui(void)
{
    for (int i = 0; i < CTRL_ROWS; i++) {
        if (!g_cards[i]) continue;
        bool focus = i == g_focus;
        lv_obj_set_style_border_color(g_cards[i],
            lv_color_hex(focus ? 0x0A84FF : 0xFFFFFF), 0);
        lv_obj_set_style_border_opa(g_cards[i], focus ? 255 : 28, 0);
        lv_obj_set_style_border_width(g_cards[i], focus ? 2 : 1, 0);
        if (g_values[i])
            lv_label_set_text(g_values[i], g_state[i]);
    }
}

static void build_ui(void)
{
    g_font_title = load_cjk_font(28, (lv_font_t *)&lv_font_montserrat_28);
    g_font_name = load_cjk_font(20, (lv_font_t *)&lv_font_montserrat_20);
    g_font_small = load_cjk_font(16, (lv_font_t *)&lv_font_montserrat_16);

    lv_obj_t *scr = lv_obj_create(NULL);
    lv_obj_remove_style_all(scr);
    lv_obj_set_size(scr, CTRL_W, CTRL_H);
    lv_obj_set_style_bg_opa(scr, LV_OPA_TRANSP, 0);
    lv_obj_remove_flag(scr, LV_OBJ_FLAG_SCROLLABLE);
    lv_screen_load(scr);

    /* The compositor supplies the frosted backdrop; only a faint rim and the
     * text are drawn here. */
    lv_obj_t *panel = lv_obj_create(scr);
    lv_obj_remove_style_all(panel);
    lv_obj_set_pos(panel, 0, 0);
    lv_obj_set_size(panel, CTRL_W, CTRL_H);
    lv_obj_set_style_radius(panel, 30, 0);
    lv_obj_set_style_bg_color(panel, lv_color_hex(0x0A0F18), 0);
    lv_obj_set_style_bg_opa(panel, 70, 0);
    lv_obj_set_style_border_width(panel, 1, 0);
    lv_obj_set_style_border_color(panel, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(panel, 36, 0);
    lv_obj_remove_flag(panel, LV_OBJ_FLAG_SCROLLABLE);

    g_title = lv_label_create(panel);
    lv_label_set_text(g_title, "控制中心");
    lv_obj_set_style_text_font(g_title, g_font_title, 0);
    lv_obj_set_style_text_color(g_title, lv_color_hex(0xEAF2FF), 0);
    lv_obj_set_pos(g_title, 30, 22);

    static const char *names[CTRL_ROWS] = {"Wi-Fi", "蓝牙", "电源", "音量"};
    static const char *syms[CTRL_ROWS] = {
        LV_SYMBOL_WIFI, LV_SYMBOL_BLUETOOTH, LV_SYMBOL_CHARGE,
        LV_SYMBOL_VOLUME_MAX
    };
    static const uint32_t colors[CTRL_ROWS] = {
        0x0A84FF, 0x0A84FF, 0x30D158, 0x0A84FF
    };
    for (int i = 0; i < CTRL_ROWS; i++) {
        lv_obj_t *c = lv_obj_create(panel);
        lv_obj_remove_style_all(c);
        lv_obj_set_pos(c, 30, 76 + i * 104);
        lv_obj_set_size(c, 400, 92);
        lv_obj_set_style_radius(c, 46, 0);
        lv_obj_set_style_bg_color(c, lv_color_hex(0x0A0F18), 0);
        lv_obj_set_style_bg_opa(c, 40, 0);
        lv_obj_set_style_border_width(c, 1, 0);
        lv_obj_set_style_border_color(c, lv_color_hex(0xFFFFFF), 0);
        lv_obj_set_style_border_opa(c, 28, 0);
        lv_obj_remove_flag(c, LV_OBJ_FLAG_SCROLLABLE);
        g_cards[i] = c;

        lv_obj_t *badge = lv_obj_create(c);
        lv_obj_remove_style_all(badge);
        lv_obj_set_pos(badge, 14, 18);
        lv_obj_set_size(badge, 56, 56);
        lv_obj_set_style_radius(badge, LV_RADIUS_CIRCLE, 0);
        lv_obj_set_style_bg_color(badge, lv_color_hex(colors[i]), 0);
        lv_obj_set_style_bg_opa(badge, 235, 0);
        lv_obj_remove_flag(badge, LV_OBJ_FLAG_SCROLLABLE);

        lv_obj_t *icon = lv_label_create(badge);
        lv_label_set_text(icon, syms[i]);
        lv_obj_set_style_text_font(icon, &lv_font_montserrat_20, 0);
        lv_obj_set_style_text_color(icon, lv_color_hex(0xFFFFFF), 0);
        lv_obj_center(icon);

        lv_obj_t *name = lv_label_create(c);
        lv_label_set_text(name, names[i]);
        lv_obj_set_style_text_font(name, g_font_name, 0);
        lv_obj_set_style_text_color(name, lv_color_hex(0xEAF2FF), 0);
        lv_obj_set_pos(name, 86, 18);

        lv_obj_t *val = lv_label_create(c);
        lv_label_set_text(val, "");
        lv_obj_set_style_text_font(val, g_font_small, 0);
        lv_obj_set_style_text_color(val, lv_color_hex(0xAEB8C8), 0);
        lv_obj_set_pos(val, 86, 50);
        g_values[i] = val;

        lv_obj_t *chev = lv_label_create(c);
        lv_label_set_text(chev, LV_SYMBOL_RIGHT);
        lv_obj_set_style_text_font(chev, &lv_font_montserrat_16, 0);
        lv_obj_set_style_text_color(chev, lv_color_hex(0x9AA6B8), 0);
        lv_obj_set_pos(chev, 400 - 34, 34);
    }
    /* Right-hand detail/list pane. */
    lv_obj_t *lp = lv_obj_create(panel);
    lv_obj_remove_style_all(lp);
    lv_obj_set_pos(lp, 450, 76);
    lv_obj_set_size(lp, CTRL_W - 480, CTRL_H - 106);
    lv_obj_set_style_radius(lp, 24, 0);
    lv_obj_set_style_bg_color(lp, lv_color_hex(0x0A0F18), 0);
    lv_obj_set_style_bg_opa(lp, 40, 0);
    lv_obj_set_style_border_width(lp, 1, 0);
    lv_obj_set_style_border_color(lp, lv_color_hex(0xFFFFFF), 0);
    lv_obj_set_style_border_opa(lp, 22, 0);
    lv_obj_remove_flag(lp, LV_OBJ_FLAG_SCROLLABLE);

    g_list_title = lv_label_create(lp);
    lv_label_set_text(g_list_title, "可用网络");
    lv_obj_set_style_text_font(g_list_title, g_font_name, 0);
    lv_obj_set_style_text_color(g_list_title, lv_color_hex(0xEAF2FF), 0);
    lv_obj_set_pos(g_list_title, 18, 12);

    g_list = lv_obj_create(lp);
    lv_obj_remove_style_all(g_list);
    lv_obj_set_pos(g_list, 10, 48);
    lv_obj_set_size(g_list, CTRL_W - 500, CTRL_H - 170);
    lv_obj_set_style_bg_opa(g_list, LV_OPA_TRANSP, 0);
    lv_obj_set_scroll_dir(g_list, LV_DIR_VER);
    lv_obj_set_scrollbar_mode(g_list, LV_SCROLLBAR_MODE_OFF);
    lv_obj_add_flag(g_list, LV_OBJ_FLAG_SCROLLABLE);
    update_ui();
}

static void present(void)
{
    if (!g_visible || !g_configured || !g_surface) return;
    lv_timer_handler();
    lv_refr_now(NULL);

    struct shm_buf *b = &g_bufs[g_buf_idx];
    if (b->busy) {
        g_buf_idx ^= 1;
        b = &g_bufs[g_buf_idx];
        if (b->busy) return;
    }
    memcpy(b->data, g_buf, g_buf_size);
    b->busy = true;
    wl_surface_attach(g_surface, b->buffer, 0, 0);
    wl_surface_damage_buffer(g_surface, 0, 0, CTRL_W, CTRL_H);
    wl_surface_commit(g_surface);
    wl_display_flush(g_dpy);
    g_buf_idx ^= 1;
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
        zwlr_layer_surface_v1_set_anchor(
            g_layer, ZWLR_LAYER_SURFACE_V1_ANCHOR_TOP |
                     ZWLR_LAYER_SURFACE_V1_ANCHOR_RIGHT);
        zwlr_layer_surface_v1_set_margin(g_layer, 76, CTRL_MARGIN, 0, 0);
        zwlr_layer_surface_v1_set_size(g_layer, CTRL_W, CTRL_H);
        zwlr_layer_surface_v1_set_exclusive_zone(g_layer, 0);
        zwlr_layer_surface_v1_set_keyboard_interactivity(
            g_layer, ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE);
        struct wl_region *empty = wl_compositor_create_region(g_comp);
        wl_surface_set_input_region(g_surface, empty);
        wl_region_destroy(empty);
        g_configured = false;
        wl_surface_commit(g_surface);
        wl_display_flush(g_dpy);
    }
    g_visible = true;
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

static void list_clear(void)
{
    if (!g_list) return;
    lv_obj_clean(g_list);
    for (int i = 0; i < CTRL_LIST_MAX; i++) g_list_rows[i] = NULL;
    g_item_first = 0;
}

static void list_add(int idx, const char *name, const char *meta,
                     bool focused, bool connected)
{
    if (!g_list || idx < 0 || idx >= CTRL_LIST_MAX) return;
    lv_obj_t *r = lv_obj_create(g_list);
    lv_obj_remove_style_all(r);
    lv_obj_set_pos(r, 0, idx * CTRL_LIST_ROW_H);
    lv_obj_set_size(r, CTRL_W - 520, 42);
    lv_obj_set_style_radius(r, 21, 0);
    lv_obj_set_style_bg_color(r, lv_color_hex(0x0A0F18), 0);
    lv_obj_set_style_bg_opa(r, connected ? 55 : 35, 0);
    lv_obj_set_style_border_width(r, 1, 0);
    lv_obj_set_style_border_color(r,
        lv_color_hex(focused ? 0x0A84FF :
                     (connected ? 0x30D158 : 0xFFFFFF)), 0);
    lv_obj_set_style_border_opa(r, focused ? 235 : (connected ? 110 : 22), 0);
    lv_obj_remove_flag(r, LV_OBJ_FLAG_SCROLLABLE);

    lv_obj_t *l = lv_label_create(r);
    lv_label_set_text(l, name ? name : "");
    lv_obj_set_style_text_font(l, g_font_small, 0);
    lv_obj_set_style_text_color(l, lv_color_hex(
        focused ? 0xEAF2FF : (connected ? 0xB8F5CE : 0xC2CCDA)), 0);
    lv_obj_set_pos(l, 16, 12);
    lv_label_set_long_mode(l, LV_LABEL_LONG_DOT);
    lv_obj_set_width(l, CTRL_W - 680);

    if (meta && *meta) {
        lv_obj_t *m = lv_label_create(r);
        lv_label_set_text(m, meta);
        lv_obj_set_style_text_font(m, g_font_small, 0);
        lv_obj_set_style_text_color(m, lv_color_hex(
            connected ? 0x30D158 : 0x9AA6B8), 0);
        lv_obj_set_pos(m, CTRL_W - 680, 12);
        lv_obj_set_width(m, 140);
        lv_obj_set_style_text_align(m, LV_TEXT_ALIGN_RIGHT, 0);
        lv_label_set_long_mode(m, LV_LABEL_LONG_DOT);
    }
    g_list_rows[idx] = r;
}

static void parse_state(const char *s)
{
    int row = 0, col = 0, focus = 0, wifi = 0, bt = 0;
    int batt = 0, vol = 0, first = 0, count = 0, used = 0;
    int n = sscanf(s, "%d %d %d %d %d %d %d %d %d %n",
                   &row, &col, &focus, &wifi, &bt, &batt, &vol,
                   &first, &count, &used);
    if (n < 9) return;
    g_focus = row < 0 ? 0 : (row > 3 ? 3 : row);
    g_col = col;
    g_item_focus = focus;
    snprintf(g_state[0], sizeof(g_state[0]), "%s", wifi ? "已连接" : "未连接");
    snprintf(g_state[1], sizeof(g_state[1]), "%s", bt ? "已连接" : "未连接");
    snprintf(g_state[2], sizeof(g_state[2]), "%d%%", batt);
    snprintf(g_state[3], sizeof(g_state[3]), "%d%%", vol);
    update_ui();

    list_clear();
    if (!g_list_title) return;
    if (g_focus == 2) {
        lv_label_set_text(g_list_title, "电源");
        char b[32]; snprintf(b, sizeof(b), "%d%%", batt);
        list_add(0, b, "", false, false);
    } else if (g_focus == 3) {
        lv_label_set_text(g_list_title, "音量");
        char b[32]; snprintf(b, sizeof(b), "%d%%", vol);
        list_add(0, b, "", false, false);
    } else {
        bool is_bt = g_focus == 1;
        lv_label_set_text(g_list_title, is_bt ? "蓝牙设备" : "可用网络");
        if (count > CTRL_LIST_MAX) count = CTRL_LIST_MAX;
        if (count < 0) count = 0;
        g_item_first = first < 0 ? 0 : first;
        const char *p = s + used;
        for (int i = 0; i < count; i++) {
            const char *end = strchr(p, CTRL_ITEM_RS);
            size_t len = end ? (size_t)(end - p) : strlen(p);
            char item[512];
            if (len >= sizeof(item)) len = sizeof(item) - 1;
            memcpy(item, p, len);
            item[len] = '\0';

            char *f1 = strchr(item, CTRL_ITEM_FS);
            int flags = 0, signal = 0;
            if (f1) {
                *f1 = '\0';
                char *f2 = strchr(f1 + 1, CTRL_ITEM_FS);
                if (f2) {
                    *f2 = '\0';
                    signal = atoi(f2 + 1);
                }
                flags = atoi(f1 + 1);
            }
            bool connected = (flags & 1) != 0;
            char meta[48] = "";
            if (is_bt) {
                if (connected) snprintf(meta, sizeof(meta), "已连接");
                else if (flags & 2) snprintf(meta, sizeof(meta), "已配对");
            } else {
                if (connected) {
                    if (signal > 0)
                        snprintf(meta, sizeof(meta), "%d%%  已连接", signal);
                    else
                        snprintf(meta, sizeof(meta), "已连接");
                } else if (signal > 0) {
                    snprintf(meta, sizeof(meta), "%d%%", signal);
                }
            }
            bool focused = (g_col == 1 && g_item_focus == g_item_first + i);
            list_add(i, item[0] ? item : (is_bt ? "未知设备" : "隐藏网络"),
                     meta, focused, connected);
            if (!end) break;
            p = end + 1;
        }
        if (count == 0)
            list_add(0, is_bt ? "未发现设备" : "未发现网络", "", false, false);
        /* Keep the focused row inside the viewport as the window advances. */
        int frow = g_item_focus - g_item_first;
        if (g_col == 1 && frow >= 0 && frow < count && g_list_rows[frow]) {
            lv_obj_update_layout(g_list);
            lv_obj_scroll_to_view(g_list_rows[frow], LV_ANIM_OFF);
            lv_obj_update_layout(g_list);
        }
    }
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
    if (strncmp(msg, "show", 4) == 0) {
        parse_state(msg + 4);
        show_panel();
    } else if (strncmp(msg, "hide", 4) == 0) {
        hide_panel();
    }
}

int main(void)
{
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);
    if (open_socket() != 0) return 1;

    g_dpy = wl_display_connect(NULL);
    if (!g_dpy) return 1;
    struct wl_registry *reg = wl_display_get_registry(g_dpy);
    wl_registry_add_listener(reg, &registry_listener, NULL);
    wl_display_roundtrip(g_dpy);
    if (!g_comp || !g_shm || !g_shell) return 1;

    lv_init();
    lv_tick_set_cb(tick_cb);
    g_disp = lv_display_create(CTRL_W, CTRL_H);
    g_buf_size = (size_t)CTRL_W * CTRL_H * 4u;
    g_buf = calloc(1, g_buf_size);
    lv_display_set_color_format(g_disp, LV_COLOR_FORMAT_ARGB8888_PREMULTIPLIED);
    lv_display_set_buffers(g_disp, g_buf, NULL, (uint32_t)g_buf_size,
                           LV_DISPLAY_RENDER_MODE_DIRECT);
    lv_display_set_flush_cb(g_disp, flush_noop);
    build_ui();
    if (!make_buf(&g_bufs[0]) || !make_buf(&g_bufs[1])) return 1;

    int wl_fd = wl_display_get_fd(g_dpy);
    int64_t next = 0;
    while (!g_stop) {
        struct pollfd fds[2] = {
            { .fd = g_sock, .events = POLLIN },
            { .fd = wl_fd, .events = POLLIN },
        };
        int timeout = 16;
        int rc = poll(fds, 2, timeout);
        if (rc < 0 && errno != EINTR) break;
        if (fds[0].revents & POLLIN) {
            char msg[8192];
            ssize_t n = recv(g_sock, msg, sizeof(msg) - 1, 0);
            if (n > 0) { msg[n] = 0; handle(msg); }
        }
        if (fds[1].revents & (POLLIN | POLLERR)) {
            if (wl_display_dispatch(g_dpy) < 0) break;
        }
        if (g_visible && now_ms() >= next) {
            next = now_ms() + 33;
            present();
        }
    }
    hide_panel();
    if (g_bufs[0].buffer) wl_buffer_destroy(g_bufs[0].buffer);
    if (g_bufs[1].buffer) wl_buffer_destroy(g_bufs[1].buffer);
    wl_display_disconnect(g_dpy);
    if (g_sock >= 0) close(g_sock);
    unlink(g_sock_path);
    free(g_buf);
    return 0;
}

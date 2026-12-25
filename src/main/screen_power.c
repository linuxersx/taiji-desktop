// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Panel power for automatic screen-off.
 *
 * Taiji's compositor exposes "set-output-power off|on" over its control
 * socket (the same path armdeck-powerd uses for short-press screen-off).
 * That path also pauses frame commits so the idle UI goes quiet.  When the
 * compositor socket is unavailable (headless/development sessions) we fall
 * back to the sysfs backlight so the panel still blanks.
 */
#define _GNU_SOURCE
#include "screen_power.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <time.h>
#include <unistd.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

#define SP_MAX_BACKLIGHTS 8
#define SP_COMPOSITOR_TIMEOUT_MS 2000

typedef struct {
    char dir[PATH_MAX];
    int saved_brightness;
    bool bl_power_written;
    bool brightness_written;
} SpBacklight;

static SpBacklight g_bl[SP_MAX_BACKLIGHTS];
static int g_bl_count;
static bool g_bl_probed;
static bool g_compositor_off;
static bool g_fallback_off;
static bool g_blanked;

static uint32_t sp_now_ms(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (uint32_t)((uint64_t)ts.tv_sec * 1000u +
                      (uint64_t)ts.tv_nsec / 1000000u);
}

static int sp_read_int(const char *path)
{
    char buf[64];
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, sizeof(buf) - 1);
    close(fd);
    if (n <= 0) return -1;
    buf[n] = '\0';
    char *end = NULL;
    long v = strtol(buf, &end, 10);
    if (end == buf || v < 0) return -1;
    return (int)v;
}

static bool sp_read_text(const char *path, char *buf, size_t size)
{
    if (!buf || size == 0) return false;
    buf[0] = '\0';
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) return false;
    ssize_t n = read(fd, buf, size - 1);
    close(fd);
    if (n <= 0) return false;
    buf[n] = '\0';
    return true;
}

static bool sp_write_text(const char *path, const char *text)
{
    int fd = open(path, O_WRONLY | O_CLOEXEC);
    if (fd < 0) return false;
    size_t len = strlen(text), off = 0;
    bool ok = true;
    while (off < len) {
        ssize_t w = write(fd, text + off, len - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) {
            ok = false;
            break;
        }
        off += (size_t)w;
    }
    close(fd);
    return ok;
}

static bool sp_compositor_command(const char *cmd, char *reply,
                                  size_t reply_size, int timeout_ms)
{
    if (reply && reply_size) reply[0] = '\0';
    char path[PATH_MAX];
    const char *sock = getenv("TAIJI_COMPOSITOR_SOCKET");
    if (sock && *sock) {
        if (sock[0] == '/') {
            snprintf(path, sizeof(path), "%s", sock);
        } else {
            const char *rt = getenv("XDG_RUNTIME_DIR");
            snprintf(path, sizeof(path), "%s/%s",
                     rt && *rt ? rt : "/tmp", sock);
        }
    } else {
        const char *rt = getenv("XDG_RUNTIME_DIR");
        if (!rt || !*rt) return false;
        snprintf(path, sizeof(path), "%s/taiji-compositor.sock", rt);
    }

    int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) return false;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    if (strlen(path) >= sizeof(addr.sun_path)) {
        close(fd);
        return false;
    }
    snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", path);
    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        close(fd);
        return false;
    }

    char msg[128];
    int mlen = snprintf(msg, sizeof(msg), "%s\n", cmd);
    if (mlen <= 0 || mlen >= (int)sizeof(msg)) {
        close(fd);
        return false;
    }
    size_t off = 0;
    while (off < (size_t)mlen) {
        ssize_t w = write(fd, msg + off, (size_t)mlen - off);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) {
            close(fd);
            return false;
        }
        off += (size_t)w;
    }

    if (reply && reply_size > 1) {
        size_t used = 0;
        uint32_t deadline = sp_now_ms() + (uint32_t)timeout_ms;
        while (used + 1 < reply_size) {
            uint32_t now = sp_now_ms();
            int32_t left = (int32_t)(deadline - now);
            if (left <= 0) break;
            struct pollfd pfd;
            pfd.fd = fd;
            pfd.events = POLLIN;
            pfd.revents = 0;
            int pr = poll(&pfd, 1, left);
            if (pr < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (pr == 0) break;
            ssize_t n = read(fd, reply + used, reply_size - 1 - used);
            if (n < 0) {
                if (errno == EINTR) continue;
                break;
            }
            if (n == 0) break;
            used += (size_t)n;
            if (memchr(reply, '\n', used)) break;
        }
        reply[used] = '\0';
    }
    close(fd);
    return true;
}

static bool sp_compositor_set_power(bool on)
{
    char reply[192];
    const char *cmd = on ? "set-output-power on" : "set-output-power off";
    if (!sp_compositor_command(cmd, reply, sizeof(reply),
                               SP_COMPOSITOR_TIMEOUT_MS))
        return false;
    return strncmp(reply, "ok", 2) == 0;
}

static void sp_probe_backlights(void)
{
    if (g_bl_probed) return;
    const char *base = getenv("TAIJI_BACKLIGHT_DIR");
    if (!base || !*base) base = "/sys/class/backlight";
    DIR *d = opendir(base);
    if (!d) return;
    struct dirent *de;
    while ((de = readdir(d)) != NULL && g_bl_count < SP_MAX_BACKLIGHTS) {
        if (de->d_name[0] == '.') continue;
        char dir[PATH_MAX], bpath[PATH_MAX + 32];
        int n = snprintf(dir, sizeof(dir), "%s/%s", base, de->d_name);
        if (n <= 0 || n >= (int)sizeof(dir)) continue;
        snprintf(bpath, sizeof(bpath), "%s/brightness", dir);
        if (access(bpath, F_OK) != 0) continue;
        SpBacklight *b = &g_bl[g_bl_count];
        memset(b, 0, sizeof(*b));
        snprintf(b->dir, sizeof(b->dir), "%s", dir);
        b->saved_brightness = -1;
        g_bl_count++;
    }
    closedir(d);
    if (g_bl_count > 0) g_bl_probed = true;
}

/* Snapshot brightness before compositor blanking so a failed DPMS wake can
 * still restore the panel. */
static void sp_capture_backlights(void)
{
    sp_probe_backlights();
    for (int i = 0; i < g_bl_count; i++) {
        SpBacklight *b = &g_bl[i];
        char path[PATH_MAX + 32];
        snprintf(path, sizeof(path), "%s/brightness", b->dir);
        int br = sp_read_int(path);
        b->saved_brightness = br;
        b->bl_power_written = false;
        b->brightness_written = false;
    }
}

static bool sp_fallback_off(void)
{
    sp_probe_backlights();
    bool any = false;
    for (int i = 0; i < g_bl_count; i++) {
        SpBacklight *b = &g_bl[i];
        char path[PATH_MAX + 32];
        snprintf(path, sizeof(path), "%s/bl_power", b->dir);
        if (access(path, F_OK) == 0 && sp_write_text(path, "4\n")) {
            b->bl_power_written = true;
            any = true;
            continue;
        }
        if (b->saved_brightness > 0) {
            snprintf(path, sizeof(path), "%s/brightness", b->dir);
            if (sp_write_text(path, "0\n")) {
                b->brightness_written = true;
                any = true;
            }
        }
    }
    return any;
}

static void sp_fallback_on(void)
{
    for (int i = 0; i < g_bl_count; i++) {
        SpBacklight *b = &g_bl[i];
        char path[PATH_MAX + 32];
        if (b->bl_power_written) {
            snprintf(path, sizeof(path), "%s/bl_power", b->dir);
            sp_write_text(path, "0\n");
            b->bl_power_written = false;
        }
        if (b->brightness_written && b->saved_brightness > 0) {
            char buf[32];
            snprintf(path, sizeof(path), "%s/brightness", b->dir);
            snprintf(buf, sizeof(buf), "%d\n", b->saved_brightness);
            sp_write_text(path, buf);
            b->brightness_written = false;
        }
    }
}

static void sp_force_backlight_on(void)
{
    sp_probe_backlights();
    for (int i = 0; i < g_bl_count; i++) {
        SpBacklight *b = &g_bl[i];
        char path[PATH_MAX + 32];
        snprintf(path, sizeof(path), "%s/bl_power", b->dir);
        sp_write_text(path, "0\n");
        if (b->saved_brightness > 0) {
            char buf[32];
            snprintf(path, sizeof(path), "%s/brightness", b->dir);
            snprintf(buf, sizeof(buf), "%d\n", b->saved_brightness);
            sp_write_text(path, buf);
        }
    }
}

static bool sp_panel_looks_off(void)
{
    sp_probe_backlights();
    bool saw_off = false, saw_on = false;
    for (int i = 0; i < g_bl_count; i++) {
        SpBacklight *b = &g_bl[i];
        char path[PATH_MAX + 32];
        snprintf(path, sizeof(path), "%s/bl_power", b->dir);
        int v = sp_read_int(path);
        if (v >= 0) {
            if (v != 0) saw_off = true;
            else saw_on = true;
        }
        snprintf(path, sizeof(path), "%s/actual_brightness", b->dir);
        v = sp_read_int(path);
        if (v >= 0) {
            if (v == 0) saw_off = true;
            else saw_on = true;
        }
    }
    DIR *d = opendir("/sys/class/drm");
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            if (strncmp(de->d_name, "card0-", 6) != 0) continue;
            char path[PATH_MAX + 32], buf[64];
            int n = snprintf(path, sizeof(path), "/sys/class/drm/%s/dpms",
                             de->d_name);
            if (n <= 0 || n >= (int)sizeof(path)) continue;
            if (!sp_read_text(path, buf, sizeof(buf))) continue;
            if (strncmp(buf, "Off", 3) == 0) saw_off = true;
            else if (strncmp(buf, "On", 2) == 0) saw_on = true;
        }
        closedir(d);
    }
    if (saw_off) return true;
    if (saw_on) return false;
    return true; /* cannot tell; ask the compositor to restore */
}

bool screen_power_off(void)
{
    if (g_blanked) return true;
    sp_capture_backlights();
    if (sp_compositor_set_power(false)) {
        g_compositor_off = true;
        g_blanked = true;
        return true;
    }
    if (sp_fallback_off()) {
        g_fallback_off = true;
        g_blanked = true;
        return true;
    }
    return false;
}

void screen_power_wake(void)
{
    if (g_compositor_off) {
        if (sp_panel_looks_off()) {
            if (!sp_compositor_set_power(true))
                sp_force_backlight_on();
        }
        g_compositor_off = false;
    }
    if (g_fallback_off) {
        sp_fallback_on();
        g_fallback_off = false;
    }
    g_blanked = false;
}

bool screen_power_is_blanked(void)
{
    return g_blanked;
}

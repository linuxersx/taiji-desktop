// SPDX-License-Identifier: GPL-3.0-or-later
/* Taiji controller hotkey daemon.
 *
 * Reads evdev without grabbing the device, so the foreground application keeps
 * receiving input. Xbox Guide is usually BTN_MODE; several Switch drivers expose
 * Home as BTN_MODE or KEY_HOME. Both are handled.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/input.h>
#include <poll.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <limits.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef BTN_MODE
#define BTN_MODE 0x13c
#endif
#ifndef KEY_HOME
#define KEY_HOME 102
#endif
#ifndef KEY_POWER
#define KEY_POWER 116
#endif
#ifndef BTN_TRIGGER_HAPPY1
#define BTN_TRIGGER_HAPPY1 0x2c0
#endif
#ifndef BTN_DPAD_UP
#define BTN_DPAD_UP 0x220
#endif
#ifndef BTN_DPAD_DOWN
#define BTN_DPAD_DOWN 0x221
#endif
#ifndef ABS_HAT0Y
#define ABS_HAT0Y 0x11
#endif
#ifndef KEY_RECORD
#define KEY_RECORD 0x1a7
#endif
#ifndef BTN_SOUTH
#define BTN_SOUTH 0x130
#endif
#ifndef BTN_EAST
#define BTN_EAST 0x131
#endif
#ifndef BTN_TR2
#define BTN_TR2 0x139
#endif
#ifndef KEY_VOLUMEDOWN
#define KEY_VOLUMEDOWN 114
#endif
#ifndef KEY_VOLUMEUP
#define KEY_VOLUMEUP 115
#endif
#ifndef KEY_VOLUMEMUTE
#define KEY_VOLUMEMUTE 113
#endif
#define BRIGHTNESS_STEP 10
#define SHOT_LONG_MS 600
#define POWER_LONG_MS 1500
#define GUIDE_LONG_MS 450
#define LONG_BITS (sizeof(unsigned long) * 8)

#define MAX_DEVICES 32
#define DEBOUNCE_MS 300

typedef struct {
    int fd;
    char path[64];
    char name[128];
    char uniq[64];
    char phys[64];
    bool is_pad;
    bool is_touchpad;
    bool has_hat;
    bool has_dpad;
} Device;

static volatile sig_atomic_t g_stop = 0;
static Device g_devices[MAX_DEVICES];
static int g_count = 0;
static int64_t g_last_trigger = 0;
static int64_t g_power_down_at = 0;
static bool g_power_long_fired = false;
static int64_t g_guide_down_at = 0;
static bool g_guide_long_fired = false;
static bool g_select_down = false;
static bool g_share_held = false;
static int64_t g_shot_at;
static int g_share_source_fd = -1;
static int g_share_grabs[MAX_DEVICES];
static int g_share_grab_count = 0;
static int64_t g_share_down_at = 0;
static int64_t g_share_last_activity = 0;
static bool g_share_fn_used = false;
static bool g_share_control_fired = false;

static bool osk_visible(void)
{
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    const char *sid = getenv("XDG_SESSION_ID");
    const char *wd = getenv("WAYLAND_DISPLAY");
    char safe[96] = "default";
    if (wd && *wd) {
        size_t j = 0;
        if (sid && *sid) {
            for (const char *p = sid; *p && j + 1 < sizeof(safe); p++)
                safe[j++] = (*p == '/' || *p == ' ') ? '_' : *p;
            if (j + 1 < sizeof(safe)) safe[j++] = '-';
        }
        for (const char *p = wd; *p && j + 1 < sizeof(safe); p++)
            safe[j++] = (*p == '/' || *p == ' ') ? '_' : *p;
        safe[j] = 0;
    }
    char path[600];
    snprintf(path, sizeof(path), "%s/taiji/osk-%s.visible",
             runtime && *runtime ? runtime : "/tmp", safe);
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char c = 0;
    if (fread(&c, 1, 1, f) != 1) c = 0;
    fclose(f);
    return c == '1';
}

static int64_t now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (int64_t)ts.tv_sec * 1000 + ts.tv_nsec / 1000000;
}

static void on_signal(int sig)
{
    (void)sig;
    g_stop = 1;
}

static bool bit_is_set(const unsigned long *bits, int code)
{
    return ((bits[code / LONG_BITS] >> (code % LONG_BITS)) & 1UL) != 0;
}

static bool device_roles(int fd, const char *name, bool *is_pad,
                         bool *is_touchpad, bool *has_hat, bool *has_dpad)
{
    unsigned long evbit[(EV_MAX + LONG_BITS - 1) / LONG_BITS] = {0};
    unsigned long keybit[(KEY_MAX + LONG_BITS - 1) / LONG_BITS] = {0};
    unsigned long absbit[(ABS_MAX + LONG_BITS - 1) / LONG_BITS] = {0};
    if (ioctl(fd, EVIOCGBIT(0, sizeof(evbit)), evbit) < 0) return false;
    if (!bit_is_set(evbit, EV_KEY)) return false;
    if (ioctl(fd, EVIOCGBIT(EV_KEY, sizeof(keybit)), keybit) < 0) return false;
    (void)ioctl(fd, EVIOCGBIT(EV_ABS, sizeof(absbit)), absbit);

    bool volume_keys = bit_is_set(keybit, KEY_VOLUMEUP) ||
                       bit_is_set(keybit, KEY_VOLUMEDOWN) ||
                       bit_is_set(keybit, KEY_VOLUMEMUTE);
    bool pad = bit_is_set(keybit, BTN_MODE) ||
               bit_is_set(keybit, KEY_HOME) ||
               bit_is_set(keybit, KEY_POWER) ||
               bit_is_set(keybit, BTN_TRIGGER_HAPPY1) ||
               bit_is_set(keybit, BTN_DPAD_UP) ||
               bit_is_set(keybit, KEY_SYSRQ) ||
               bit_is_set(keybit, KEY_RECORD) ||
               bit_is_set(keybit, KEY_CAMERA) ||
               bit_is_set(absbit, ABS_HAT0Y) ||
               volume_keys;
    bool touchpad = false;
    if (name && (strcasestr(name, "touchpad") || strcasestr(name, "trackpad")))
        touchpad = true;
    else if (bit_is_set(keybit, BTN_LEFT) &&
             bit_is_set(absbit, ABS_MT_POSITION_X))
        touchpad = true;

    *is_pad = pad;
    *is_touchpad = touchpad;
    *has_hat = bit_is_set(absbit, ABS_HAT0Y);
    *has_dpad = bit_is_set(keybit, BTN_DPAD_UP) ||
                bit_is_set(absbit, ABS_HAT0Y);
    return pad || touchpad;
}

static void base_controller_name(const char *name, char *out, size_t out_size)
{
    snprintf(out, out_size, "%s", name ? name : "");
    char *p = strcasestr(out, " touchpad");
    if (p) *p = '\0';
    p = strcasestr(out, " trackpad");
    if (p) *p = '\0';
}

static bool same_controller(const Device *a, const Device *b)
{
    if (a->uniq[0] && b->uniq[0] && strcasecmp(a->uniq, b->uniq) == 0)
        return true;

    char na[128], nb[128];
    base_controller_name(a->name, na, sizeof(na));
    base_controller_name(b->name, nb, sizeof(nb));
    if (na[0] && nb[0] && strcasecmp(na, nb) == 0) return true;

    if (a->phys[0] && b->phys[0]) {
        char pa[64], pb[64];
        snprintf(pa, sizeof(pa), "%s", a->phys);
        snprintf(pb, sizeof(pb), "%s", b->phys);
        char *slash = strrchr(pa, '/');
        if (slash) *slash = '\0';
        slash = strrchr(pb, '/');
        if (slash) *slash = '\0';
        if (pa[0] && strcasecmp(pa, pb) == 0) return true;
    }
    return false;
}

static int find_pad_for(const Device *d)
{
    if (d->is_pad) return d->fd;
    for (int i = 0; i < g_count; i++) {
        if (g_devices[i].fd < 0 || !g_devices[i].is_pad) continue;
        if (same_controller(d, &g_devices[i])) return g_devices[i].fd;
    }
    return -1;
}

static bool is_share_code(const Device *d, int code)
{
    if (d->is_touchpad) return code == BTN_LEFT;
    if (code == KEY_RECORD || code == KEY_SYSRQ || code == KEY_CAMERA)
        return true;
    if (code != BTN_TRIGGER_HAPPY1) return false;
    /* Some xpad versions map the d-pad to HAPPY1..HAPPY4.  Only treat HAPPY1
     * as Share when the pad has a separate hat d-pad, or is a Switch pad. */
    if (d->has_hat) return true;
    return d->name[0] &&
           (strcasestr(d->name, "switch") || strcasestr(d->name, "nintendo"));
}

static void release_share(void)
{
    if (!g_share_held && g_share_grab_count == 0) return;
    for (int i = 0; i < g_share_grab_count; i++) {
        if (g_share_grabs[i] >= 0) ioctl(g_share_grabs[i], EVIOCGRAB, 0);
    }
    fprintf(stderr, "[taiji-hotkeyd] share release (%d pads)\n",
            g_share_grab_count);
    g_share_held = false;
    g_share_source_fd = -1;
    g_share_grab_count = 0;
    g_share_last_activity = 0;
    g_share_control_fired = false;
}

/* Grab every d-pad capable pad for the duration of the share/capture hold so
 * the foreground game does not also see the brightness d-pad presses. */
static int grab_share_pads(void)
{
    g_share_grab_count = 0;
    for (int i = 0; i < g_count && g_share_grab_count < MAX_DEVICES; i++) {
        Device *p = &g_devices[i];
        if (p->fd < 0 || !p->is_pad || p->is_touchpad || !p->has_dpad)
            continue;
        if (ioctl(p->fd, EVIOCGRAB, 1) == 0)
            g_share_grabs[g_share_grab_count++] = p->fd;
    }
    return g_share_grab_count;
}

static bool evdev_key_down(int fd, int code)
{
    if (fd < 0 || code < 0) return false;
    unsigned long keys[(KEY_MAX + LONG_BITS) / LONG_BITS];
    memset(keys, 0, sizeof(keys));
    if (ioctl(fd, EVIOCGKEY(sizeof(keys)), keys) < 0) return false;
    return bit_is_set(keys, code);
}

static bool any_pad_key_down(int code)
{
    for (int i = 0; i < g_count; i++) {
        Device *p = &g_devices[i];
        if (p->fd < 0 || !p->is_pad || p->is_touchpad) continue;
        if (evdev_key_down(p->fd, code)) return true;
    }
    return false;
}

static void close_device(Device *d)
{
    if (d->fd >= 0) {
        bool watched = d->fd == g_share_source_fd;
        for (int i = 0; i < g_share_grab_count && !watched; i++)
            if (g_share_grabs[i] == d->fd) watched = true;
        if (watched) release_share();
    }
    if (d->fd >= 0) close(d->fd);
    d->fd = -1;
}

static void scan_devices(void)
{
    for (int i = 0; i < 32 && g_count < MAX_DEVICES; i++) {
        char path[64];
        snprintf(path, sizeof(path), "/dev/input/event%d", i);
        bool already = false;
        for (int j = 0; j < g_count; j++) {
            if (g_devices[j].fd >= 0 && strcmp(g_devices[j].path, path) == 0) {
                already = true;
                break;
            }
        }
        if (already) continue;
        int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC);
        if (fd < 0) continue;
        char name[128] = "unknown";
        ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name);
        name[sizeof(name) - 1] = '\0';
        char uniq[64] = "";
        char phys[64] = "";
        ioctl(fd, EVIOCGUNIQ(sizeof(uniq) - 1), uniq);
        uniq[sizeof(uniq) - 1] = '\0';
        ioctl(fd, EVIOCGPHYS(sizeof(phys) - 1), phys);
        phys[sizeof(phys) - 1] = '\0';
        bool is_pad = false, is_touchpad = false, has_hat = false;
        bool has_dpad = false;
        if (!device_roles(fd, name, &is_pad, &is_touchpad, &has_hat,
                          &has_dpad)) {
            close(fd);
            continue;
        }
        fprintf(stderr, "[taiji-hotkeyd] watching %s (%s, %s%s)\n",
                path, name,
                is_pad ? "pad" : "",
                is_touchpad ? (is_pad ? "+touchpad" : "touchpad") : "");
        Device *dev = &g_devices[g_count];
        memset(dev, 0, sizeof(*dev));
        dev->fd = fd;
        snprintf(dev->path, sizeof(dev->path), "%s", path);
        snprintf(dev->name, sizeof(dev->name), "%s", name);
        snprintf(dev->uniq, sizeof(dev->uniq), "%s", uniq);
        snprintf(dev->phys, sizeof(dev->phys), "%s", phys);
        dev->is_pad = is_pad;
        dev->is_touchpad = is_touchpad;
        dev->has_hat = has_hat;
        dev->has_dpad = has_dpad;
        g_count++;
    }
}

static void trigger_return(void)
{
    int64_t t = now_ms();
    if (t - g_last_trigger < DEBOUNCE_MS) return;
    g_last_trigger = t;

    const char *cmd = getenv("TAIJI_RETURN_CMD");
    if (!cmd || !*cmd) cmd = "/usr/libexec/taiji/taiji-return";

    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
}

static void trigger_shot_preview(void)
{
    const char *cmd = getenv("TAIJI_SHOT_PREVIEW_CMD");
    if (!cmd || !*cmd) cmd = "/usr/libexec/taiji/taiji-shot-preview";
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
}

static void trigger_overview(void)
{
    const char *cmd = getenv("TAIJI_OVERVIEW_CMD");
    if (!cmd || !*cmd) cmd = "/usr/libexec/taiji/taiji-overview";

    fprintf(stderr, "[taiji-hotkeyd] guide long press -> overview\n");
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        _exit(127);
    }
}

static void trigger_power_request(void)
{
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    char dir[512];
    char path[600];
    if (runtime && *runtime) snprintf(dir, sizeof(dir), "%s/taiji", runtime);
    else snprintf(dir, sizeof(dir), "/tmp/taiji");
    mkdir(dir, 0700);
    snprintf(path, sizeof(path), "%s/power_request", dir);
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0600);
    if (fd >= 0) {
        (void)write(fd, "1\n", 2);
        close(fd);
    }
    fprintf(stderr, "[taiji-hotkeyd] power long press -> %s\n", path);
}

static void runtime_path(char *buf, size_t size, const char *name)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    snprintf(buf, size, "%s/taiji/%s", rt && *rt ? rt : "/tmp", name);
}

static void state_write(const char *name, const char *value)
{
    char dir[PATH_MAX];
    runtime_path(dir, sizeof(dir), "");
    if (dir[0]) mkdir(dir, 0700);
    char path[PATH_MAX + 32];
    runtime_path(path, sizeof(path), name);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fputs(value, f);
    fputc('\n', f);
    fclose(f);
}

static bool state_read(const char *name, char *out, size_t size)
{
    char path[PATH_MAX + 32];
    runtime_path(path, sizeof(path), name);
    FILE *f = fopen(path, "r");
    if (!f) return false;
    size_t n = fread(out, 1, size - 1, f);
    fclose(f);
    out[n] = '\0';
    char *nl = strchr(out, '\n');
    if (nl) *nl = '\0';
    return out[0] != '\0';
}

static bool osd_send(const char *msg)
{
    char path[PATH_MAX + 32];
    runtime_path(path, sizeof(path), "osd.sock");
    int fd = socket(AF_UNIX, SOCK_DGRAM, 0);
    if (fd < 0) return false;
    struct sockaddr_un addr;
    memset(&addr, 0, sizeof(addr));
    addr.sun_family = AF_UNIX;
    size_t plen = strlen(path);
    if (plen >= sizeof(addr.sun_path)) plen = sizeof(addr.sun_path) - 1;
    memcpy(addr.sun_path, path, plen);
    addr.sun_path[plen] = '\0';
    ssize_t n = sendto(fd, msg, strlen(msg), 0, (struct sockaddr *)&addr, sizeof(addr));
    close(fd);
    return n == (ssize_t)strlen(msg);
}

static void take_screenshot(void)
{
    const char *helper = getenv("TAIJI_SCREENSHOT_CMD");
    if (!helper || !*helper) helper = "/usr/libexec/taiji/taiji-screenshot";
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        execl(helper, helper, (char *)NULL);
        _exit(127);
    }
    if (pid < 0) return;
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    char line[PATH_MAX * 2 + 16];
    if (!state_read("last_shot", line, sizeof(line))) {
        fprintf(stderr, "[taiji-hotkeyd] screenshot produced no file\n");
        return;
    }
    char *tab = strchr(line, '\t');
    if (!tab) {
        fprintf(stderr, "[taiji-hotkeyd] screenshot state malformed\n");
        return;
    }
    *tab = '\0';
    char *thumb = tab + 1;
    char *tab2 = strchr(thumb, '\t');
    if (tab2) *tab2 = '\0';
    char msg[PATH_MAX * 2 + 16];
    snprintf(msg, sizeof(msg), "shot %s %s", line, thumb);
    bool sent = osd_send(msg);
    /* A new shot replaces any preview: the OSD shows the thumbnail card. */
    state_write("osd_state", sent ? "thumb" : "hidden");
    if (sent) g_shot_at = now_ms();
    fprintf(stderr, "[taiji-hotkeyd] screenshot -> %s (osd %s)\n", line,
            sent ? "shown" : "unavailable");
}

static void capture_press(void)
{
    char st[32] = "hidden";
    state_read("osd_state", st, sizeof(st));
    if (strcmp(st, "thumb") == 0 && g_shot_at &&
        now_ms() - g_shot_at <= 3000) {
        /* Second press within the thumbnail's 3 s lifetime opens the preview.  The layer-shell OSD cannot take
         * controller input, so the interactive delete/keep preview lives in
         * Taiji; the OSD card remains the visual fallback while Taiji comes
         * forward. */
        osd_send("shotpreview");
        state_write("osd_state", "preview");
        trigger_shot_preview();
        fprintf(stderr, "[taiji-hotkeyd] screenshot preview -> taiji\n");
        return;
    }
    take_screenshot();
}

static void dismiss_osd(void)
{
    char st[32] = "hidden";
    if (!state_read("osd_state", st, sizeof(st))) return;
    if (strcmp(st, "hidden") == 0) return;
    osd_send("hide");
    state_write("osd_state", "hidden");
    fprintf(stderr, "[taiji-hotkeyd] osd dismissed (was %s)\n", st);
}

static void trigger_brightness_request(int delta)
{
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    char dir[512];
    char path[600];
    if (runtime && *runtime) snprintf(dir, sizeof(dir), "%s/taiji", runtime);
    else snprintf(dir, sizeof(dir), "/tmp/taiji");
    mkdir(dir, 0700);
    snprintf(path, sizeof(path), "%s/brightness_request", dir);
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0600);
    if (fd >= 0) {
        char buf[32];
        int n = snprintf(buf, sizeof(buf), "%d\n", delta);
        if (n > 0) (void)write(fd, buf, (size_t)n);
        close(fd);
    }
    fprintf(stderr, "[taiji-hotkeyd] capture brightness %+d%% -> %s\n", delta, path);
}

static void trigger_control_center_request(void)
{
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    char dir[512];
    char path[600];
    if (runtime && *runtime) snprintf(dir, sizeof(dir), "%s/taiji", runtime);
    else snprintf(dir, sizeof(dir), "/tmp/taiji");
    mkdir(dir, 0700);
    snprintf(path, sizeof(path), "%s/control_center_request", dir);
    int fd = open(path, O_CREAT | O_WRONLY | O_TRUNC | O_CLOEXEC, 0600);
    if (fd >= 0) {
        ssize_t n = write(fd, "1\n", 2);
        (void)n;
        close(fd);
    }
    fprintf(stderr, "[taiji-hotkeyd] capture+R2 -> control centre\n");
}

static void share_watchdog(void)
{
    /* Safety net for a lost capture key-up only; while the user is adjusting
     * brightness the grab must stay held no matter how long they hold the
     * capture key. */
    if (g_share_held && g_share_down_at &&
        now_ms() - g_share_last_activity > 30000) {
        fprintf(stderr, "[taiji-hotkeyd] share grab watchdog release\n");
        release_share();
    }
}

/* Volume keys are owned by the Taiji overlay: forward them to the main app
 * so it adjusts system volume and shows the themed OSD even while another
 * application (e.g. RetroArch) has focus.  SIGUSR1=volume up, SIGUSR2=down,
 * SIGHUP=mute (handled by on_volume_signal in app.c). */
static pid_t find_taiji_pid(void)
{
    DIR *dir = opendir("/proc");
    if (!dir) return -1;
    pid_t found = -1;
    struct dirent *de;
    while ((de = readdir(dir)) != NULL) {
        if (de->d_name[0] < '1' || de->d_name[0] > '9') continue;
        char path[64], comm[32] = {0};
        snprintf(path, sizeof(path), "/proc/%s/comm", de->d_name);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        if (!fgets(comm, sizeof(comm), f)) { fclose(f); continue; }
        fclose(f);
        char *nl = strchr(comm, '\n');
        if (nl) *nl = 0;
        if (strcmp(comm, "taiji") == 0) {
            pid_t pid = (pid_t)atoi(de->d_name);
            if (pid > 1) { found = pid; break; }
        }
    }
    closedir(dir);
    return found;
}

static void trigger_volume_key(int code)
{
    int sig = 0;
    const char *name = "";
    if (code == KEY_VOLUMEUP) { sig = SIGUSR1; name = "volume up"; }
    else if (code == KEY_VOLUMEDOWN) { sig = SIGUSR2; name = "volume down"; }
    else if (code == KEY_VOLUMEMUTE) { sig = SIGHUP; name = "volume mute"; }
    else return;
    pid_t pid = find_taiji_pid();
    if (pid > 0 && kill(pid, sig) == 0) {
        fprintf(stderr, "[taiji-hotkeyd] %s -> taiji pid=%d\n", name, (int)pid);
    } else {
        fprintf(stderr, "[taiji-hotkeyd] %s (taiji not running)\n", name);
    }
}

static void handle_event(const struct input_event *ev, const Device *d)
{
    if (g_share_held && (d->is_pad || d->has_dpad))
        g_share_last_activity = now_ms();
    if (ev->type == EV_ABS) {
        if (ev->code == ABS_HAT0Y && g_share_held &&
            (d->is_pad || d->has_dpad)) {
            if (ev->value < 0) {
                g_share_fn_used = true;
                trigger_brightness_request(BRIGHTNESS_STEP);
            } else if (ev->value > 0) {
                g_share_fn_used = true;
                trigger_brightness_request(-BRIGHTNESS_STEP);
            }
        }
        return;
    }
    if (ev->type != EV_KEY) return;

    /* Hardware volume keys are global hotkeys: route them to Taiji even when
     * a fullscreen app owns keyboard focus. */
    if (ev->code == KEY_VOLUMEUP || ev->code == KEY_VOLUMEDOWN ||
        ev->code == KEY_VOLUMEMUTE) {
        if (ev->value == 1) trigger_volume_key(ev->code);
        return;
    }

    /* Switch Pro Capture, Xbox Share, or PS touchpad click.  The latter may be
     * on a separate evdev node, so grab the paired gamepad device instead. */
    if (is_share_code(d, ev->code)) {
        if (ev->value == 1) {
            if (!g_share_held) {
                g_share_held = true;
                g_share_down_at = now_ms();
                g_share_last_activity = g_share_down_at;
                g_share_fn_used = false;
                g_share_control_fired = false;
                g_share_source_fd = d->fd;
                int grabbed = grab_share_pads();
                if (grabbed > 0) {
                    fprintf(stderr,
                            "[taiji-hotkeyd] share grab via %s (%d pads)\n",
                            d->path, grabbed);
                } else {
                    /* Capture key on a standalone device (e.g. SYSRQ on a
                     * keyboard) or a pad without a separate d-pad node: keep
                     * the held state so any pad's d-pad can still drive
                     * brightness. */
                    fprintf(stderr,
                            "[taiji-hotkeyd] capture held via %s (no pad grab)\n",
                            d->path);
                }
                /* Support R2 being pressed just before capture: the grab
                 * keeps the held state, so check the current key state. */
                if (any_pad_key_down(BTN_TR2)) {
                    g_share_fn_used = true;
                    g_share_control_fired = true;
                    trigger_control_center_request();
                }
            }
        } else if (ev->value == 0 && g_share_held &&
                   d->fd == g_share_source_fd) {
            int64_t held = g_share_down_at ? now_ms() - g_share_down_at : 0;
            bool fn = g_share_fn_used;
            g_share_down_at = 0;
            g_share_fn_used = false;
            release_share();
            if (!fn && held < SHOT_LONG_MS) {
                fprintf(stderr, "[taiji-hotkeyd] capture short press (%lldms)\n",
                        (long long)held);
                capture_press();
            } else if (fn) {
                fprintf(stderr, "[taiji-hotkeyd] capture fn mode used, no screenshot\n");
            }
        }
        return;
    }

    if (d->is_touchpad) return;

    /* While the share key is held the paired pad is grabbed and all of its
     * keys are consumed by hotkeyd: only the d-pad adjusts brightness, and no
     * other key may trigger hotkeyd actions or leak to the foreground app. */
    if (g_share_held && (d->is_pad || d->has_dpad)) {
        if (ev->code == BTN_TR2 && ev->value == 1) {
            g_share_fn_used = true;
            if (!g_share_control_fired) {
                g_share_control_fired = true;
                trigger_control_center_request();
            }
        } else if (ev->code == BTN_DPAD_UP && ev->value == 1) {
            g_share_fn_used = true;
            trigger_brightness_request(BRIGHTNESS_STEP);
        } else if (ev->code == BTN_DPAD_DOWN && ev->value == 1) {
            g_share_fn_used = true;
            trigger_brightness_request(-BRIGHTNESS_STEP);
        }
        return;
    }

    /* B / Circle closes the screenshot OSD.  The event is only observed (the
     * pad is not grabbed), so the foreground application still receives it.
     * On Nintendo pads evdev BTN_SOUTH is the printed B; on Xbox/PS it is
     * BTN_EAST. */
    bool switch_pad = d->name[0] &&
        (strcasestr(d->name, "switch") || strcasestr(d->name, "nintendo") ||
         strcasestr(d->name, "joy-con") || strcasestr(d->name, "joycon"));
    int osd_back_code = switch_pad ? BTN_SOUTH : BTN_EAST;
    if (ev->code == osd_back_code && ev->value == 1) {
        dismiss_osd();
        return;
    }

    if (ev->code == KEY_POWER) {
        /* The power menu must never inherit a held share/capture grab. */
        if (g_share_held) release_share();
        if (ev->value == 1) {
            g_power_down_at = now_ms();
            g_power_long_fired = false;
        } else if (ev->value == 0) {
            g_power_down_at = 0;
            g_power_long_fired = false;
        }
        return;
    }
    if (ev->code == BTN_SELECT) {
        g_select_down = ev->value != 0;
        return;
    }
    if (ev->code != BTN_MODE && ev->code != KEY_HOME) return;
    if (ev->value == 0 && (g_select_down || osk_visible())) {
        g_guide_down_at = 0;
        g_guide_long_fired = false;
        return;
    }
    if (ev->value == 1) {
        g_guide_down_at = now_ms();
        g_guide_long_fired = false;
        return;
    }
    if (ev->value == 0 && g_guide_down_at) {
        int64_t held = now_ms() - g_guide_down_at;
        bool long_fired = g_guide_long_fired;
        g_guide_down_at = 0;
        g_guide_long_fired = false;
        if (long_fired) return;
        if (held >= GUIDE_LONG_MS) return;
        fprintf(stderr, "[taiji-hotkeyd] guide short press (%lldms) from %s\n",
                (long long)held, d->path);
        trigger_return();
    }
}

static int acquire_lock(void)
{
    const char *runtime = getenv("XDG_RUNTIME_DIR");
    char path[512];
    if (runtime && *runtime)
        snprintf(path, sizeof(path), "%s/taiji", runtime);
    else
        snprintf(path, sizeof(path), "/tmp/taiji");
    mkdir(path, 0700);
    snprintf(path, sizeof(path), "%s/taiji-hotkeyd.lock",
             runtime && *runtime ? runtime : "/tmp");
    int fd = open(path, O_CREAT | O_RDWR | O_CLOEXEC, 0600);
    if (fd < 0) return -1;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return -1;
    }
    return fd;
}

int main(void)
{
    int lock_fd = acquire_lock();
    if (lock_fd < 0) {
        fprintf(stderr, "[taiji-hotkeyd] another instance is already running\n");
        return 0;
    }
    signal(SIGINT, on_signal);
    signal(SIGTERM, on_signal);
    signal(SIGHUP, on_signal);
    signal(SIGCHLD, SIG_IGN);

    fprintf(stderr, "[taiji-hotkeyd] started\n");
    scan_devices();
    if (g_count == 0) {
        fprintf(stderr, "[taiji-hotkeyd] no controller with BTN_MODE/KEY_HOME found "
                        "(check input permissions / udev uaccess)\n");
    }

    int64_t last_scan = now_ms();
    struct pollfd pfds[MAX_DEVICES];
    Device active[MAX_DEVICES];

    while (!g_stop) {
        int n = 0;
        for (int i = 0; i < g_count; i++) {
            if (g_devices[i].fd < 0) continue;
            pfds[n].fd = g_devices[i].fd;
            pfds[n].events = POLLIN;
            pfds[n].revents = 0;
            active[n] = g_devices[i];
            n++;
        }

        share_watchdog();
        int rc = poll(pfds, (nfds_t)n, 100);
        if (rc > 0) {
            for (int i = 0; i < n; i++) {
                short re = pfds[i].revents;
                if (!re) continue;

                /* The event node can be destroyed and recreated (uinput,
                 * virtual pads, controller daemons).  The old fd then points
                 * to a deleted inode and poll() returns POLLHUP immediately.
                 * Without this branch the loop spins at 100% CPU and the new
                 * node is never opened because the path still looks present. */
                if (re & (POLLHUP | POLLERR | POLLNVAL)) {
                    close_device(&active[i]);
                    for (int j = 0; j < g_count; j++) {
                        if (strcmp(g_devices[j].path, active[i].path) == 0) {
                            g_devices[j].fd = -1;
                        }
                    }
                    last_scan = 0; /* rescan immediately */
                    continue;
                }

                if (!(re & POLLIN)) continue;
                struct input_event ev[32];
                ssize_t got;
                while ((got = read(active[i].fd, ev, sizeof(ev))) > 0) {
                    int count = (int)(got / (ssize_t)sizeof(ev[0]));
                    for (int k = 0; k < count; k++) handle_event(&ev[k], &active[i]);
                }
                if (got == 0 ||
                    (got < 0 && errno != EAGAIN && errno != EWOULDBLOCK)) {
                    close_device(&active[i]);
                    for (int j = 0; j < g_count; j++) {
                        if (strcmp(g_devices[j].path, active[i].path) == 0) {
                            g_devices[j].fd = -1;
                        }
                    }
                    last_scan = 0;
                }
            }
        }

        if (g_power_down_at && !g_power_long_fired &&
            now_ms() - g_power_down_at >= POWER_LONG_MS) {
            g_power_long_fired = true;
            trigger_power_request();
        }

        if (g_guide_down_at && !g_guide_long_fired &&
            now_ms() - g_guide_down_at >= GUIDE_LONG_MS) {
            g_guide_long_fired = true;
            trigger_overview();
        }

        if (now_ms() - last_scan > 3000) {
            last_scan = now_ms();
            for (int i = 0; i < g_count; ) {
                if (g_devices[i].fd < 0) {
                    g_devices[i] = g_devices[g_count - 1];
                    g_count--;
                } else {
                    i++;
                }
            }
            scan_devices();
        }
    }

    for (int i = 0; i < g_count; i++) close_device(&g_devices[i]);
    close(lock_fd);
    fprintf(stderr, "[taiji-hotkeyd] stopped\n");
    return 0;
}

// SPDX-License-Identifier: GPL-3.0-or-later
/* sched_ext (SCX) CPU scheduler control for the control centre.
 *
 * All privileged work goes through scx_loader's D-Bus API
 * (org.scx.Loader / org.scx.Loader); polkit authorises the active desktop
 * user through the narrow rule in packaging/polkit/50-taiji-system.rules.
 * Kernel state is read directly from /sys/kernel/sched_ext so status polling
 * never needs the service to be running.
 */
#define _GNU_SOURCE
#include "scx.h"
#include "app.h"
#include "backend.h"
#include "ui.h"
#include "util.h"

#include <errno.h>
#include <gio/gio.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define SCX_STATE_PATH "/sys/kernel/sched_ext/state"
#define SCX_OPS_PATH   "/sys/kernel/sched_ext/root/ops"
#define SCX_BUS_NAME   "org.scx.Loader"
#define SCX_OBJ_PATH   "/org/scx/Loader"
#define SCX_IFACE      "org.scx.Loader"

typedef struct {
    const char *id;
    const char *label;
    const char *note;
    int mode_count;
} ScxSchedDef;

typedef struct {
    const char *id;
    const char *label;
    int argc;
    const char *args[6];
} ScxModeDef;

static const ScxSchedDef g_scheds[SCX_SCHED_COUNT] = {
    { "default", "默认（EEVDF）", "恢复默认", 0 },
    { "scx_lavd", "延迟优先（scx_lavd）", "推荐", 4 },
    { "scx_bpfland", "均衡调度（scx_bpfland）", "备选", 3 },
    { "scx_rusty", "多核均衡（scx_rusty）", "稳定", 1 },
};

/* Modes come from each binary's --help / scx_loader's configured mode args.
 * A mode that is not meaningful for a scheduler is simply not listed. */
static const ScxModeDef g_lavd_modes[] = {
    { "auto",        "自动",   1, { "--autopilot" } },
    { "performance", "性能",   1, { "--performance" } },
    { "balanced",    "平衡",   1, { "--balanced" } },
    { "powersave",   "省电",   1, { "--powersave" } },
};
static const ScxModeDef g_bpfland_modes[] = {
    { "auto",        "自动",   2, { "-m", "auto" } },
    { "performance", "性能",   2, { "-m", "performance" } },
    { "powersave",   "省电",   4, { "-s", "20000", "-m", "powersave" } },
};
static const ScxModeDef g_rusty_modes[] = {
    { "default",     "默认参数", 0, { NULL } },
};

static const ScxModeDef *scx_modes_for(int sched_idx, int *count)
{
    if (count) *count = 0;
    if (sched_idx == SCX_SCHED_LAVD) {
        if (count) *count = (int)(sizeof(g_lavd_modes) / sizeof(g_lavd_modes[0]));
        return g_lavd_modes;
    }
    if (sched_idx == SCX_SCHED_BPFLAND) {
        if (count) *count = (int)(sizeof(g_bpfland_modes) / sizeof(g_bpfland_modes[0]));
        return g_bpfland_modes;
    }
    if (sched_idx == SCX_SCHED_RUSTY) {
        if (count) *count = (int)(sizeof(g_rusty_modes) / sizeof(g_rusty_modes[0]));
        return g_rusty_modes;
    }
    return NULL;
}

int scx_sched_count(void) { return SCX_SCHED_COUNT; }
const char *scx_sched_id(int idx)
{
    return (idx >= 0 && idx < SCX_SCHED_COUNT) ? g_scheds[idx].id : "default";
}
const char *scx_sched_label(int idx)
{
    return (idx >= 0 && idx < SCX_SCHED_COUNT) ? g_scheds[idx].label : "默认（EEVDF）";
}
const char *scx_sched_note(int idx)
{
    return (idx >= 0 && idx < SCX_SCHED_COUNT) ? g_scheds[idx].note : "";
}
int scx_sched_index_by_id(const char *id)
{
    if (!id || !*id) return -1;
    for (int i = 0; i < SCX_SCHED_COUNT; i++)
        if (strcmp(g_scheds[i].id, id) == 0) return i;
    return -1;
}

int scx_sched_mode_count(int sched_idx)
{
    int n = 0;
    scx_modes_for(sched_idx, &n);
    return n;
}
const char *scx_mode_id(int sched_idx, int mode_idx)
{
    int n = 0;
    const ScxModeDef *m = scx_modes_for(sched_idx, &n);
    return (m && mode_idx >= 0 && mode_idx < n) ? m[mode_idx].id : "default";
}
const char *scx_mode_label(int sched_idx, int mode_idx)
{
    int n = 0;
    const ScxModeDef *m = scx_modes_for(sched_idx, &n);
    return (m && mode_idx >= 0 && mode_idx < n) ? m[mode_idx].label : "";
}
int scx_mode_index_by_id(int sched_idx, const char *id)
{
    if (!id || !*id) return -1;
    int n = 0;
    const ScxModeDef *m = scx_modes_for(sched_idx, &n);
    for (int i = 0; m && i < n; i++)
        if (strcmp(m[i].id, id) == 0) return i;
    return -1;
}

/* ── small helpers ─────────────────────────────────────────────────────── */

static uint32_t monotonic_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t)((uint64_t)ts.tv_sec * 1000u +
                      (uint64_t)ts.tv_nsec / 1000000u);
}

static bool read_trim(const char *path, char *out, size_t cap)
{
    if (!out || cap == 0) return false;
    out[0] = 0;
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char buf[256] = "";
    bool ok = fgets(buf, sizeof(buf), f) != NULL;
    fclose(f);
    if (!ok) return false;
    size_t n = strlen(buf);
    while (n > 0 && (buf[n - 1] == '\n' || buf[n - 1] == '\r' ||
                     buf[n - 1] == ' ' || buf[n - 1] == '\t'))
        buf[--n] = 0;
    snprintf(out, cap, "%s", buf);
    return true;
}

static int map_ops_to_sched(const char *ops)
{
    if (!ops || !*ops) return -1;
    if (strcasestr(ops, "lavd")) return SCX_SCHED_LAVD;
    if (strcasestr(ops, "bpfland")) return SCX_SCHED_BPFLAND;
    if (strcasestr(ops, "rusty")) return SCX_SCHED_RUSTY;
    return -1;
}

static void scx_conf_path(char *out, size_t cap)
{
    snprintf(out, cap, "%s/scx.conf", taiji_config_dir());
}

static void scx_load_config(App *app)
{
    ScxState *s = &app->scx;
    s->saved_sched = SCX_SCHED_DEFAULT;
    s->saved_mode = 0;
    char path[PATH_MAX];
    scx_conf_path(path, sizeof(path));
    FILE *f = fopen(path, "r");
    if (!f) return;
    char line[256];
    char sched[32] = "";
    char mode[24] = "";
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        char *key = line;
        char *val = eq + 1;
        size_t kl = strlen(key);
        while (kl && (key[kl - 1] == ' ' || key[kl - 1] == '\t')) key[--kl] = 0;
        while (*val == ' ' || *val == '\t') val++;
        val[strcspn(val, "\r\n")] = 0;
        if (strcmp(key, "scheduler") == 0)
            snprintf(sched, sizeof(sched), "%s", val);
        else if (strcmp(key, "mode") == 0)
            snprintf(mode, sizeof(mode), "%s", val);
    }
    fclose(f);
    int si = scx_sched_index_by_id(sched);
    if (si <= 0) return; /* missing/invalid/default => safe EEVDF */
    int mi = scx_mode_index_by_id(si, mode);
    if (mi < 0) mi = 0;
    s->saved_sched = si;
    s->saved_mode = mi;
}

static void scx_save_config(App *app)
{
    ScxState *s = &app->scx;
    char path[PATH_MAX];
    scx_conf_path(path, sizeof(path));
    if (s->saved_sched <= SCX_SCHED_DEFAULT) {
        unlink(path);
        return;
    }
    mkdir_p(taiji_config_dir());
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s.tmp", path);
    FILE *f = fopen(tmp, "w");
    if (!f) return;
    fprintf(f, "scheduler=%s\nmode=%s\n",
            scx_sched_id(s->saved_sched),
            scx_mode_id(s->saved_sched, s->saved_mode));
    fclose(f);
    rename(tmp, path);
}

/* ── kernel status ─────────────────────────────────────────────────────── */

void scx_refresh_status(App *app)
{
    if (!app) return;
    ScxState *s = &app->scx;
    s->available = access(SCX_STATE_PATH, R_OK) == 0;
    if (!s->available) {
        snprintf(s->phase, sizeof(s->phase), "unavailable");
        s->kernel_enabled = false;
        s->ops[0] = 0;
        s->actual_sched = -1;
        s->actual_mode = -1;
        return;
    }
    char st[32] = "";
    if (!read_trim(SCX_STATE_PATH, st, sizeof(st)) || !st[0])
        snprintf(st, sizeof(st), "unknown");
    snprintf(s->phase, sizeof(s->phase), "%s", st);
    s->kernel_enabled = strcmp(s->phase, "enabled") == 0;
    s->ops[0] = 0;
    if (s->kernel_enabled)
        read_trim(SCX_OPS_PATH, s->ops, sizeof(s->ops));
    s->actual_sched = s->kernel_enabled ? map_ops_to_sched(s->ops) : -1;
    if (s->kernel_enabled && s->actual_sched == s->saved_sched &&
        s->actual_sched > 0)
        s->actual_mode = s->saved_mode;
    else if (s->kernel_enabled && s->actual_sched == SCX_SCHED_DEFAULT)
        s->actual_mode = 0;
    else
        s->actual_mode = -1;
}

void scx_status_text(App *app, char *status, size_t status_size,
                     char *warn, size_t warn_size)
{
    if (!app || !status || status_size == 0) return;
    ScxState *s = &app->scx;
    status[0] = 0;
    if (warn && warn_size) warn[0] = 0;
    if (!s->available) {
        snprintf(status, status_size, "内核不支持 sched_ext");
        return;
    }
    if (s->running) {
        snprintf(status, status_size, "正在切换 CPU 调度器…");
    } else if (strcmp(s->phase, "enabled") == 0) {
        if (s->actual_sched > 0) {
            if (s->actual_mode >= 0 && scx_sched_mode_count(s->actual_sched) > 0)
                snprintf(status, status_size, "%s / %s",
                         scx_sched_label(s->actual_sched),
                         scx_mode_label(s->actual_sched, s->actual_mode));
            else
                snprintf(status, status_size, "%s",
                         scx_sched_label(s->actual_sched));
        } else if (s->ops[0]) {
            snprintf(status, status_size, "已启用（%s）", s->ops);
        } else {
            snprintf(status, status_size, "已启用");
        }
    } else if (strcmp(s->phase, "disabled") == 0) {
        snprintf(status, status_size, "默认（EEVDF）");
    } else if (strcmp(s->phase, "enabling") == 0) {
        snprintf(status, status_size, "正在启用…");
    } else if (strcmp(s->phase, "disabling") == 0) {
        snprintf(status, status_size, "正在停止…");
    } else {
        snprintf(status, status_size, "%s", s->phase);
    }

    if (!warn || warn_size == 0) return;
    if (s->error[0]) {
        if (strcmp(s->phase, "disabled") == 0 ||
            strcmp(s->phase, "unavailable") == 0)
            snprintf(warn, warn_size, "上次切换失败：%s；已回退到默认 EEVDF",
                     s->error);
        else
            snprintf(warn, warn_size, "上次切换失败：%s", s->error);
    } else if (!s->running && strcmp(s->phase, "disabled") == 0 &&
               s->saved_sched > SCX_SCHED_DEFAULT) {
        snprintf(warn, warn_size,
                 "已回退到默认 EEVDF（%s 未运行，可能被 watchdog 停止或加载失败）",
                 scx_sched_id(s->saved_sched));
    } else if (!s->running && s->kernel_enabled &&
               s->saved_sched > SCX_SCHED_DEFAULT &&
               s->actual_sched >= 0 &&
               s->actual_sched != s->saved_sched) {
        snprintf(warn, warn_size, "当前运行的是 %s，与已保存的选择不一致",
                 scx_sched_id(s->actual_sched));
    } else if (!s->running && s->kernel_enabled &&
               s->saved_sched == SCX_SCHED_DEFAULT) {
        snprintf(warn, warn_size,
                 "当前由其他方式启用了 sched_ext；选择“默认（EEVDF）”可停止");
    }
}

/* ── D-Bus worker ──────────────────────────────────────────────────────── */

typedef struct {
    App *app;
    int sched;
    int mode;
    bool startup;
} ScxOp;

static void scx_err_text(const GError *err, char *out, size_t cap)
{
    const char *m = (err && err->message) ? err->message : "未知错误";
    if (strstr(m, "Not allowed") || strstr(m, "not allowed") ||
        strstr(m, "AccessDenied") || strstr(m, "Access denied") ||
        strstr(m, "InteractiveAuthorizationRequired") ||
        strstr(m, "not authorized")) {
        snprintf(out, cap, "权限不足（polkit 未授权）");
        return;
    }
    if (strstr(m, "ServiceUnknown") || strstr(m, "was not provided") ||
        strstr(m, "No such name")) {
        snprintf(out, cap, "scx_loader 服务不可用");
        return;
    }
    const char *p = strrchr(m, ':');
    if (p && p[1] == ' ') p += 2;
    else p = m;
    snprintf(out, cap, "%s", p);
}

static int wait_phase(const char *want, int timeout_ms)
{
    int loops = timeout_ms / 100;
    if (loops < 1) loops = 1;
    for (int i = 0; i < loops; i++) {
        char st[32] = "";
        if (read_trim(SCX_STATE_PATH, st, sizeof(st)) && strcmp(st, want) == 0)
            return 0;
        usleep(100000);
    }
    return -1;
}

/* Switching stops the old scheduler and starts the new one asynchronously.
 * "state == enabled" is briefly still true for the outgoing scheduler, so
 * wait until both the state is enabled and root/ops is the requested one. */
static int wait_scheduler(int sched, int timeout_ms)
{
    int loops = timeout_ms / 100;
    if (loops < 1) loops = 1;
    for (int i = 0; i < loops; i++) {
        char st[32] = "", ops[128] = "";
        if (read_trim(SCX_STATE_PATH, st, sizeof(st)) &&
            strcmp(st, "enabled") == 0 &&
            read_trim(SCX_OPS_PATH, ops, sizeof(ops)) &&
            map_ops_to_sched(ops) == sched)
            return 0;
        usleep(100000);
    }
    return -1;
}

static bool dbus_stop_scheduler(GDBusConnection *bus, GError **err)
{
    if (!bus) return false;
    GVariant *r = g_dbus_connection_call_sync(bus, SCX_BUS_NAME, SCX_OBJ_PATH,
                                              SCX_IFACE, "StopScheduler", NULL,
                                              NULL, G_DBUS_CALL_FLAGS_NONE,
                                              15000, NULL, err);
    if (!r) return false;
    g_variant_unref(r);
    return true;
}

static void scx_worker_publish(ScxOp *op, int rc, const char *err)
{
    App *app = op->app;
    ScxState *s = &app->scx;
    s->result = rc;
    snprintf(s->error, sizeof(s->error), "%s", err ? err : "");
    snprintf(s->applied_sched_id, sizeof(s->applied_sched_id), "%s",
             scx_sched_id(op->sched));
    snprintf(s->applied_mode_id, sizeof(s->applied_mode_id), "%s",
             scx_mode_id(op->sched, op->mode));
    s->last_startup = op->startup;
    __atomic_store_n(&s->done, true, __ATOMIC_RELEASE);
}

static void *scx_worker(void *arg)
{
    ScxOp *op = arg;
    int sched = op->sched;
    int mode = op->mode;
    int rc = -1;
    char err[192] = "";

    GError *e = NULL;
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &e);
    if (!bus) {
        char st[32] = "";
        bool off = read_trim(SCX_STATE_PATH, st, sizeof(st)) &&
                   strcmp(st, "disabled") == 0;
        if (!(sched == SCX_SCHED_DEFAULT && off)) {
            scx_err_text(e, err, sizeof(err));
            if (!err[0]) snprintf(err, sizeof(err), "无法连接系统 D-Bus");
        }
        g_clear_error(&e);
    }

    if (sched == SCX_SCHED_DEFAULT) {
        bool ok = true;
        if (bus) {
            GError *se = NULL;
            if (!dbus_stop_scheduler(bus, &se)) {
                char st[32] = "";
                bool off = read_trim(SCX_STATE_PATH, st, sizeof(st)) &&
                           strcmp(st, "disabled") == 0;
                if (!off) {
                    scx_err_text(se, err, sizeof(err));
                    ok = false;
                }
            }
            g_clear_error(&se);
        }
        if (ok && wait_phase("disabled", 4000) != 0) {
            snprintf(err, sizeof(err), "停止调度器超时，系统仍在切换中");
            ok = false;
        }
        if (ok) rc = 0;
    } else if (sched > SCX_SCHED_DEFAULT && sched < SCX_SCHED_COUNT) {
        const char *id = scx_sched_id(sched);
        char bin[128];
        snprintf(bin, sizeof(bin), "/usr/bin/%s", id);
        if (access(bin, X_OK) != 0) {
            snprintf(err, sizeof(err), "找不到调度器程序 /usr/bin/%s", id);
        } else if (!bus) {
            if (!err[0]) snprintf(err, sizeof(err), "无法连接系统 D-Bus");
        } else {
            int mc = 0;
            const ScxModeDef *modes = scx_modes_for(sched, &mc);
            if (!modes || mc <= 0) {
                snprintf(err, sizeof(err), "该调度器没有可用模式");
            } else {
                if (mode < 0 || mode >= mc) mode = 0;
                const ScxModeDef *md = &modes[mode];
                const gchar *args[8] = { NULL };
                for (int i = 0; i < md->argc && i < 7; i++)
                    args[i] = md->args[i];
                args[md->argc < 7 ? md->argc : 7] = NULL;
                GError *ce = NULL;
                GVariant *r = g_dbus_connection_call_sync(
                    bus, SCX_BUS_NAME, SCX_OBJ_PATH, SCX_IFACE,
                    "SwitchSchedulerWithArgs",
                    g_variant_new("(s^as)", id, args), NULL,
                    G_DBUS_CALL_FLAGS_NONE, 20000, NULL, &ce);
                if (!r) {
                    scx_err_text(ce, err, sizeof(err));
                } else {
                    g_variant_unref(r);
                    if (wait_scheduler(sched, 12000) != 0) {
                        char st[32] = "", ops[128] = "";
                        read_trim(SCX_STATE_PATH, st, sizeof(st));
                        read_trim(SCX_OPS_PATH, ops, sizeof(ops));
                        if (strcmp(st, "disabled") == 0)
                            snprintf(err, sizeof(err),
                                     "调度器启动失败，已回退到 EEVDF");
                        else
                            snprintf(err, sizeof(err),
                                     "等待调度器启用超时（%s / %s）",
                                     st[0] ? st : "unknown",
                                     ops[0] ? ops : "-");
                    } else {
                        /* Give the watchdog a moment to catch an immediate
                         * fault before declaring the switch successful. */
                        usleep(600000);
                        char st[32] = "", ops[128] = "";
                        read_trim(SCX_STATE_PATH, st, sizeof(st));
                        read_trim(SCX_OPS_PATH, ops, sizeof(ops));
                        if (strcmp(st, "enabled") != 0) {
                            snprintf(err, sizeof(err),
                                     "调度器被停止，已回退到 EEVDF");
                        } else if (map_ops_to_sched(ops) != sched) {
                            snprintf(err, sizeof(err),
                                     "实际运行的调度器异常（%s）",
                                     ops[0] ? ops : "unknown");
                        } else {
                            rc = 0;
                        }
                    }
                }
                g_clear_error(&ce);
            }
        }
        if (rc != 0) {
            /* Never leave the system half-loaded: force kernel EEVDF. */
            if (bus) {
                GError *se = NULL;
                if (!dbus_stop_scheduler(bus, &se))
                    g_clear_error(&se);
                g_clear_error(&se);
            }
            wait_phase("disabled", 3000);
        }
    } else {
        snprintf(err, sizeof(err), "无效的调度器选择");
    }

    if (bus) g_object_unref(bus);
    scx_worker_publish(op, rc, err);
    free(op);
    return NULL;
}

static bool scx_apply_async(App *app, int sched, int mode, bool startup)
{
    if (!app) return false;
    ScxState *s = &app->scx;
    if (s->running) return false;
    if (sched < 0 || sched >= SCX_SCHED_COUNT) sched = SCX_SCHED_DEFAULT;
    if (sched == SCX_SCHED_DEFAULT) {
        mode = 0;
    } else {
        int mc = scx_sched_mode_count(sched);
        if (mode < 0 || mode >= mc) mode = 0;
    }
    ScxOp *op = calloc(1, sizeof(*op));
    if (!op) {
        snprintf(s->error, sizeof(s->error), "内存不足");
        return false;
    }
    op->app = app;
    op->sched = sched;
    op->mode = mode;
    op->startup = startup;
    s->running = true;
    __atomic_store_n(&s->done, false, __ATOMIC_RELEASE);
    s->result = -1;
    s->error[0] = 0;
    s->last_startup = startup;
    snprintf(s->applied_sched_id, sizeof(s->applied_sched_id), "%s",
             scx_sched_id(sched));
    snprintf(s->applied_mode_id, sizeof(s->applied_mode_id), "%s",
             scx_mode_id(sched, mode));
    pthread_t th;
    if (pthread_create(&th, NULL, scx_worker, op) != 0) {
        free(op);
        s->running = false;
        snprintf(s->error, sizeof(s->error), "无法启动切换线程");
        s->result = -1;
        s->last_startup = startup;
        __atomic_store_n(&s->done, true, __ATOMIC_RELEASE);
        return false;
    }
    pthread_detach(th);
    return true;
}

void scx_startup(App *app)
{
    if (!app) return;
    ScxState *s = &app->scx;
    memset(s, 0, sizeof(*s));
    s->actual_sched = -1;
    s->actual_mode = -1;
    snprintf(s->phase, sizeof(s->phase), "unavailable");
    s->initialised = true;
    scx_load_config(app);
    scx_refresh_status(app);
    s->sched_focus = s->saved_sched;
    s->pane_sched = s->saved_sched > 0 ? s->saved_sched : SCX_SCHED_LAVD;
    s->mode_focus = s->saved_sched > 0 ? s->saved_mode : 0;
    if (!s->available) return;
    if (s->saved_sched > SCX_SCHED_DEFAULT) {
        bool already_running = s->kernel_enabled &&
                               s->actual_sched == s->saved_sched;
        if (!already_running)
            scx_apply_async(app, s->saved_sched, s->saved_mode, true);
    }
}

static int refresh_with_change(App *app)
{
    ScxState *s = &app->scx;
    char old_phase[24];
    char old_ops[96];
    bool old_enabled = s->kernel_enabled;
    int old_sched = s->actual_sched;
    int old_mode = s->actual_mode;
    snprintf(old_phase, sizeof(old_phase), "%s", s->phase);
    snprintf(old_ops, sizeof(old_ops), "%s", s->ops);
    scx_refresh_status(app);
    if (strcmp(old_phase, s->phase) != 0 ||
        strcmp(old_ops, s->ops) != 0 ||
        old_enabled != s->kernel_enabled ||
        old_sched != s->actual_sched ||
        old_mode != s->actual_mode)
        return 1;
    return 0;
}

int scx_poll(App *app)
{
    if (!app || !app->scx.initialised) return 0;
    ScxState *s = &app->scx;
    int ev = 0;
    if (__atomic_load_n(&s->done, __ATOMIC_ACQUIRE)) {
        __atomic_store_n(&s->done, false, __ATOMIC_RELEASE);
        s->running = false;
        if (s->result == 0) {
            int si = scx_sched_index_by_id(s->applied_sched_id);
            if (si < 0) si = SCX_SCHED_DEFAULT;
            s->saved_sched = si;
            if (si == SCX_SCHED_DEFAULT) {
                s->saved_mode = 0;
            } else {
                int mi = scx_mode_index_by_id(si, s->applied_mode_id);
                s->saved_mode = mi >= 0 ? mi : 0;
            }
            s->error[0] = 0;
            scx_save_config(app);
            ev |= SCX_POLL_OK;
        } else {
            ev |= SCX_POLL_FAIL;
        }
        ev |= refresh_with_change(app) ? SCX_POLL_CHANGED : 0;
        ev |= SCX_POLL_CHANGED;
        s->last_poll_ms = 0;
    }
    uint32_t now = monotonic_ms();
    if (s->last_poll_ms == 0 ||
        (uint32_t)(now - s->last_poll_ms) >= 500u || s->running) {
        s->last_poll_ms = now;
        if (refresh_with_change(app))
            ev |= SCX_POLL_CHANGED;
    }
    return ev;
}

/* ── control-centre sub-page state ─────────────────────────────────────── */

static bool scx_valid_sched(int idx)
{
    return idx >= 0 && idx < SCX_SCHED_COUNT;
}

bool scx_apply_choice(App *app, int sched, int mode)
{
    return scx_apply_async(app, sched, mode, false);
}

void scx_control_open(App *app)
{
    if (!app) return;
    ScxState *s = &app->scx;
    if (!s->available) {
        ui_toast(app, "内核不支持 sched_ext");
        return;
    }
    s->pane = 1;
    s->sched_focus = scx_valid_sched(s->saved_sched) ? s->saved_sched
                                                     : SCX_SCHED_DEFAULT;
    int ps = s->saved_sched > 0 ? s->saved_sched : SCX_SCHED_LAVD;
    int mc = scx_sched_mode_count(ps);
    s->pane_sched = ps;
    s->mode_focus = (s->saved_sched == ps && s->saved_mode >= 0 &&
                     s->saved_mode < mc) ? s->saved_mode : 0;
    app->control_row = 2;
    app->control_col = 1;
    app->power_row = 5;
    app->control_view = STATUS_WIFI;
}

void scx_control_back(App *app)
{
    if (!app) return;
    ScxState *s = &app->scx;
    if (s->pane == 2) {
        s->pane = 1;
        s->sched_focus = s->pane_sched;
    } else {
        s->pane = 0;
    }
}

void scx_control_choose_sched(App *app, int idx)
{
    if (!app) return;
    ScxState *s = &app->scx;
    if (!scx_valid_sched(idx)) return;
    s->sched_focus = idx;
    if (idx == SCX_SCHED_DEFAULT) {
        if (!s->running)
            scx_apply_async(app, SCX_SCHED_DEFAULT, 0, false);
        return;
    }
    int mc = scx_sched_mode_count(idx);
    s->pane = 2;
    s->pane_sched = idx;
    s->mode_focus = (s->saved_sched == idx && s->saved_mode >= 0 &&
                     s->saved_mode < mc) ? s->saved_mode : 0;
}

void scx_control_choose_mode(App *app, int idx)
{
    if (!app) return;
    ScxState *s = &app->scx;
    if (s->pane != 2 || s->running) return;
    int mc = scx_sched_mode_count(s->pane_sched);
    if (idx < 0 || idx >= mc) return;
    s->mode_focus = idx;
    scx_apply_async(app, s->pane_sched, idx, false);
}

bool scx_control_input(App *app, int action_raw)
{
    if (!app) return false;
    ScxState *s = &app->scx;
    if (s->pane <= 0) return false;
    InputAction action = (InputAction)action_raw;

    if (action == IN_CANCEL || action == IN_B || action == IN_LEFT) {
        scx_control_back(app);
        ui_refresh_control_modal(app);
        return true;
    }
    if (s->pane == 1) {
        int n = scx_sched_count();
        if (s->sched_focus < 0 || s->sched_focus >= n) s->sched_focus = 0;
        if (action == IN_UP) {
            if (s->sched_focus > 0) s->sched_focus--;
            ui_refresh_control_modal(app);
            return true;
        }
        if (action == IN_DOWN) {
            if (s->sched_focus + 1 < n) s->sched_focus++;
            ui_refresh_control_modal(app);
            return true;
        }
        if (action == IN_CONFIRM || action == IN_A || action == IN_RIGHT) {
            scx_control_choose_sched(app, s->sched_focus);
            ui_refresh_control_modal(app);
            return true;
        }
        return true;
    }
    if (s->pane == 2) {
        int n = scx_sched_mode_count(s->pane_sched);
        if (n < 1) n = 1;
        if (s->mode_focus < 0 || s->mode_focus >= n) s->mode_focus = 0;
        if (action == IN_UP) {
            if (s->mode_focus > 0) s->mode_focus--;
            ui_refresh_control_modal(app);
            return true;
        }
        if (action == IN_DOWN) {
            if (s->mode_focus + 1 < n) s->mode_focus++;
            ui_refresh_control_modal(app);
            return true;
        }
        if (action == IN_CONFIRM || action == IN_A) {
            scx_control_choose_mode(app, s->mode_focus);
            ui_refresh_control_modal(app);
            return true;
        }
        return true;
    }
    return true;
}

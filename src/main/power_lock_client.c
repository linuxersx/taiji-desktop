// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Client for armdeck-powerd's system-bus Lock1 interface.
 *
 * The D-Bus work is asynchronous (GDBus async calls + main-context callbacks
 * pumped from the Taiji main loop), so the LVGL/render loop never blocks.
 * The legacy $XDG_RUNTIME_DIR/taiji/lock_request file hook is always polled
 * and consumed as well, even after a D-Bus AckLock.
 */
#define _GNU_SOURCE
#include "power_lock_client.h"
#include "app.h"
#include "lockscreen.h"
#include "util.h"

#include <gio/gio.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define PLC_NAME  "org.armdeck.Power1"
#define PLC_PATH  "/org/armdeck/Power1/Lock1"
#define PLC_IFACE "org.armdeck.Power1.Lock1"
#define PLC_TIMEOUT_MS 1500

typedef struct {
    bool locked;
    uint32_t epoch;
    char mode[24];
    char phase[24];
    char ack[24];
    bool awake;
} PlcState;

typedef struct {
    App *app;
    GDBusConnection *conn;
    guint signal_id;
    guint watch_id;
    bool service_owned;
    bool have_state;
    PlcState st;
    uint32_t last_file_poll;
    uint32_t last_bus_try;
    uint32_t crt_epoch;     /* AckLock deferred until CRT off animation ends */
    uint32_t file_lock_wait_ms;
    bool pending_idle;      /* in-flight Lock requested by auto screen-off */
} PowerLockClient;

static PowerLockClient P;

static void plc_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    fprintf(stderr, "[power-lock] ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
}

static const char *plc_lock_request_path(char *out, size_t n)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (rt && *rt)
        snprintf(out, n, "%s/taiji/lock_request", rt);
    else
        snprintf(out, n, "/tmp/taiji/lock_request");
    return out;
}

static bool plc_decode_state(GVariant *rep, PlcState *out)
{
    if (!rep || !out || !g_variant_is_of_type(rep, G_VARIANT_TYPE("(bussbs)")))
        return false;
    gboolean locked = FALSE, awake = FALSE;
    guint32 epoch = 0;
    gchar *mode = NULL, *phase = NULL, *ack = NULL;
    g_variant_get(rep, "(bussbs)", &locked, &epoch, &mode, &phase, &awake, &ack);
    memset(out, 0, sizeof(*out));
    out->locked = locked != FALSE;
    out->epoch = (uint32_t)epoch;
    out->awake = awake != FALSE;
    snprintf(out->mode, sizeof(out->mode), "%s", mode ? mode : "");
    snprintf(out->phase, sizeof(out->phase), "%s", phase ? phase : "");
    snprintf(out->ack, sizeof(out->ack), "%s", ack ? ack : "");
    g_free(mode);
    g_free(phase);
    g_free(ack);
    return true;
}

static void plc_store_state(const PlcState *st)
{
    if (!st) return;
    P.st = *st;
    P.have_state = true;
}

static void plc_send_ack(App *app, uint32_t epoch);
static void plc_send_get_state(App *app);

static void plc_apply_state(App *app, bool wake_guard, bool ack_if_needed)
{
    if (!app) return;
    if (P.st.locked && P.st.epoch > 0) {
        bool already = lock_screen_ui_visible(app) &&
                       lock_screen_epoch(app) == P.st.epoch &&
                       !lock_screen_unlock_waiting(app);
        if (!already) {
            /* New epoch (or authoritative relock): show/reset lock UI. */
            lock_screen_enter_epoch(app, P.st.epoch);
        }
        if (wake_guard && lock_screen_is_active(app))
            lock_screen_wake(app);
        bool crt_hold_ack = P.crt_epoch == P.st.epoch &&
                            lock_screen_crt_playing(app);
        if (ack_if_needed && !crt_hold_ack &&
            (strcmp(P.st.ack, "ok") != 0 ||
             strcmp(P.st.phase, "locking") == 0))
            plc_send_ack(app, P.st.epoch);
    } else if (!P.st.locked) {
        lock_screen_force_clear(app);
    }
    if (P.crt_epoch && (!P.st.locked || P.st.epoch != P.crt_epoch)) {
        P.crt_epoch = 0;
        lock_screen_clear_crt(app);
    }
}

static void plc_on_get_state(GObject *source, GAsyncResult *res, gpointer user_data)
{
    App *app = (App *)user_data;
    GError *err = NULL;
    GVariant *rep = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source),
                                                  res, &err);
    if (!rep) {
        if (err) {
            plc_log("GetState failed: %s", err->message ? err->message : "error");
            g_clear_error(&err);
        }
        if (app && lock_screen_unlock_waiting(app))
            lock_screen_local_unlock_complete(app);
        return;
    }
    PlcState st;
    if (plc_decode_state(rep, &st)) {
        P.service_owned = true;
        plc_store_state(&st);
        plc_apply_state(app, false, true);
    }
    g_variant_unref(rep);
}

static void plc_send_get_state(App *app)
{
    if (!P.conn || !app) return;
    g_dbus_connection_call(P.conn, PLC_NAME, PLC_PATH, PLC_IFACE,
                           "GetState", NULL, G_VARIANT_TYPE("(bussbs)"),
                           G_DBUS_CALL_FLAGS_NONE, PLC_TIMEOUT_MS,
                           NULL, plc_on_get_state, app);
}

static void plc_on_ack(GObject *source, GAsyncResult *res, gpointer user_data)
{
    uint32_t *epochp = (uint32_t *)user_data;
    uint32_t epoch = epochp ? *epochp : 0;
    GError *err = NULL;
    GVariant *rep = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source),
                                                  res, &err);
    if (rep) {
        g_variant_unref(rep);
        if (P.st.locked && P.st.epoch == epoch) {
            snprintf(P.st.ack, sizeof(P.st.ack), "ok");
            if (strcmp(P.st.phase, "locking") == 0)
                snprintf(P.st.phase, sizeof(P.st.phase), "locked");
        }
    } else if (err) {
        gchar *remote = g_dbus_error_get_remote_error(err);
        bool stale = remote &&
            strcmp(remote, "org.armdeck.Power1.Error.StaleEpoch") == 0;
        g_dbus_error_strip_remote_error(err);
        plc_log("AckLock(%u) failed: %s%s", epoch,
                stale ? "StaleEpoch: " : "",
                err->message ? err->message : "error");
        g_free(remote);
        g_clear_error(&err);
        if (stale && P.app) plc_send_get_state(P.app);
    }
    free(epochp);
}

static void plc_send_ack(App *app, uint32_t epoch)
{
    if (!P.conn || !app || epoch == 0) return;
    uint32_t *ep = (uint32_t *)malloc(sizeof(*ep));
    if (!ep) return;
    *ep = epoch;
    g_dbus_connection_call(P.conn, PLC_NAME, PLC_PATH, PLC_IFACE,
                           "AckLock", g_variant_new("(u)", (guint32)epoch),
                           NULL, G_DBUS_CALL_FLAGS_NONE, PLC_TIMEOUT_MS,
                           NULL, plc_on_ack, ep);
}

typedef struct {
    App *app;
    uint32_t epoch;
} PlcUnlockCtx;

static void plc_on_unlock_gesture(GObject *source, GAsyncResult *res,
                                  gpointer user_data)
{
    PlcUnlockCtx *ctx = (PlcUnlockCtx *)user_data;
    App *app = ctx ? ctx->app : NULL;
    uint32_t epoch = ctx ? ctx->epoch : 0;
    GError *err = NULL;
    GVariant *rep = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source),
                                                  res, &err);
    if (rep) {
        g_variant_unref(rep);
        P.st.locked = false;
        P.st.epoch = 0;
        snprintf(P.st.phase, sizeof(P.st.phase), "unlocked");
        snprintf(P.st.ack, sizeof(P.st.ack), "none");
        P.st.awake = true;
        if (app) lock_screen_external_unlock(app, epoch);
    } else if (err) {
        gchar *remote = g_dbus_error_get_remote_error(err);
        bool stale = remote &&
            strcmp(remote, "org.armdeck.Power1.Error.StaleEpoch") == 0;
        g_dbus_error_strip_remote_error(err);
        plc_log("UnlockByGesture(%u,3) failed: %s%s", epoch,
                stale ? "StaleEpoch: " : "",
                err->message ? err->message : "error");
        g_free(remote);
        g_clear_error(&err);
        if (app) {
            if (!P.service_owned) {
                lock_screen_local_unlock_complete(app);
            } else {
                plc_send_get_state(app);
            }
        }
    }
    free(ctx);
}

bool power_lock_request_unlock(App *app, uint32_t epoch)
{
    if (!app || !P.conn || !P.service_owned || epoch == 0) return false;
    PlcUnlockCtx *ctx = (PlcUnlockCtx *)calloc(1, sizeof(*ctx));
    if (!ctx) return false;
    ctx->app = app;
    ctx->epoch = epoch;
    g_dbus_connection_call(P.conn, PLC_NAME, PLC_PATH, PLC_IFACE,
                           "UnlockByGesture",
                           g_variant_new("(uu)", (guint32)epoch, (guint32)3),
                           NULL, G_DBUS_CALL_FLAGS_NONE, PLC_TIMEOUT_MS,
                           NULL, plc_on_unlock_gesture, ctx);
    return true;
}

static void plc_on_lock_reply(GObject *source, GAsyncResult *res,
                              gpointer user_data)
{
    App *app = (App *)user_data;
    GError *err = NULL;
    bool idle_req = P.pending_idle;
    P.pending_idle = false;
    GVariant *rep = g_dbus_connection_call_finish(G_DBUS_CONNECTION(source),
                                                  res, &err);
    if (rep) {
        guint32 epoch = 0;
        g_variant_get(rep, "(u)", &epoch);
        g_variant_unref(rep);
        if (epoch > 0 && app) {
            P.service_owned = true;
            P.st.locked = true;
            P.st.epoch = (uint32_t)epoch;
            snprintf(P.st.phase, sizeof(P.st.phase), "locking");
            snprintf(P.st.ack, sizeof(P.st.ack), "none");
            P.st.awake = true;
            P.have_state = true;
            bool crt_active = P.crt_epoch == (uint32_t)epoch &&
                              (lock_screen_crt_playing(app) ||
                               app->lock.crt_hold);
            if (!crt_active) P.crt_epoch = 0;
            bool same_visible = lock_screen_ui_visible(app) &&
                                lock_screen_epoch(app) == (uint32_t)epoch;
            if (!same_visible)
                lock_screen_enter_epoch(app, (uint32_t)epoch);
            if (crt_active) {
                /* LockRequested already started the CRT collapse; AckLock is
                 * sent once the animation finishes. */
            } else if (idle_req && lock_screen_start_crt(app)) {
                P.crt_epoch = (uint32_t)epoch;
            } else {
                plc_send_ack(app, (uint32_t)epoch);
            }
        }
    } else if (err) {
        plc_log("Lock request failed: %s", err->message ? err->message : "error");
        g_clear_error(&err);
        /* Keep the local fallback lock screen shown. */
        if (app && !lock_screen_ui_visible(app))
            lock_screen_enter_epoch(app, 0);
    }
    return;
}

static void plc_send_lock(App *app, const char *reason)
{
    if (!P.conn || !app) return;
    g_dbus_connection_call(P.conn, PLC_NAME, PLC_PATH, PLC_IFACE,
                           "Lock",
                           g_variant_new("(s)", reason ? reason : "taiji"),
                           G_VARIANT_TYPE("(u)"), G_DBUS_CALL_FLAGS_NONE,
                           PLC_TIMEOUT_MS, NULL, plc_on_lock_reply, app);
}

bool power_lock_request_lock(struct App *app, const char *reason)
{
    if (!app) return false;
    if (P.conn && P.service_owned) {
        const char *why = (reason && *reason) ? reason : "taiji-user";
        P.pending_idle = strcmp(why, "idle") == 0;
        plc_send_lock(app, why);
        return true;
    }
    lock_screen_enter_epoch(app, 0);
    return false;
}

static void plc_handle_file_lock(App *app)
{
    if (lock_screen_ui_visible(app)) {
        /* CRT animation is showing; AckLock is deferred until it completes. */
        if (P.crt_epoch && lock_screen_crt_playing(app)) return;
        /* Already showing the lock screen: never create another epoch.
         * Align a local fallback epoch with powerd's epoch if we know it. */
        if (P.st.locked && P.st.epoch > 0) {
            if (lock_screen_epoch(app) != P.st.epoch)
                lock_screen_enter_epoch(app, P.st.epoch);
            if (strcmp(P.st.ack, "ok") != 0)
                plc_send_ack(app, P.st.epoch);
        } else if (P.conn && P.service_owned) {
            plc_send_get_state(app);
        }
        return;
    }
    if (P.st.locked && P.st.epoch > 0) {
        lock_screen_enter_epoch(app, P.st.epoch);
        plc_send_ack(app, P.st.epoch);
        return;
    }
    /* Epoch not known yet (signal not delivered / powerd unavailable):
     * show local fallback immediately, then sync from powerd. */
    lock_screen_enter_epoch(app, 0);
    if (P.conn && P.service_owned) plc_send_get_state(app);
}

static void plc_handle_file_wake(App *app)
{
    P.crt_epoch = 0;
    uint32_t epoch = (P.st.locked && P.st.epoch > 0) ? P.st.epoch : 0;
    if (!lock_screen_ui_visible(app)) {
        if (epoch > 0) lock_screen_enter_epoch(app, epoch);
        else lock_screen_enter_epoch(app, 0);
    } else if (epoch > 0 && lock_screen_epoch(app) != epoch) {
        lock_screen_enter_epoch(app, epoch);
    }
    if (lock_screen_is_active(app)) {
        if (lock_screen_unlock_waiting(app))
            lock_screen_enter_epoch(app, epoch ? epoch : lock_screen_epoch(app));
        lock_screen_wake(app);
    }
    if (!P.have_state && P.conn && P.service_owned)
        plc_send_get_state(app);
}

static void plc_file_path(char *out, size_t n)
{
    plc_lock_request_path(out, n);
}

static void plc_poll_request_file(App *app)
{
    char path[512];
    plc_file_path(path, sizeof(path));
    if (access(path, F_OK) != 0) {
        P.file_lock_wait_ms = 0;
        return;
    }
    size_t len = 0;
    char *data = read_file(path, &len);
    char *cmd = data ? str_trim(data) : NULL;
    if (!cmd || !*cmd) cmd = "lock";
    bool is_lock = !strcmp(cmd, "lock") || !strcmp(cmd, "lockwake");
    bool is_wake = !strcmp(cmd, "wake") || !strcmp(cmd, "lockwake");
    /* While the CRT animation runs keep the lock file until the animation is
     * complete; powerd treats file deletion as an implicit AckLock. */
    if (is_lock && P.crt_epoch && lock_screen_crt_playing(app)) {
        free(data);
        return;
    }
    /* Give LockRequested a brief chance to arrive before consuming a file-only
     * lock hook, so sleep requests can still animate. */
    if (is_lock && P.conn && P.service_owned && !P.st.locked &&
        !lock_screen_crt_playing(app)) {
        uint32_t now = lv_tick_get();
        if (!P.file_lock_wait_ms) P.file_lock_wait_ms = now ? now : 1;
        if (now - P.file_lock_wait_ms < 100) {
            free(data);
            return;
        }
    }
    P.file_lock_wait_ms = 0;
    /* Always consume/delete the file, even if D-Bus already acked. */
    unlink(path);
    if (is_lock) plc_handle_file_lock(app);
    if (is_wake) plc_handle_file_wake(app);
    free(data);
}

static void plc_on_signal(GDBusConnection *conn, const gchar *sender,
                          const gchar *object_path, const gchar *interface_name,
                          const gchar *signal_name, GVariant *parameters,
                          gpointer user_data)
{
    (void)conn; (void)sender;
    App *app = (App *)user_data;
    if (!app || !object_path || strcmp(object_path, PLC_PATH) != 0) return;
    if (!interface_name || strcmp(interface_name, PLC_IFACE) != 0) return;

    if (strcmp(signal_name, "LockRequested") == 0) {
        guint32 epoch = 0;
        const char *reason = "";
        g_variant_get(parameters, "(u&s)", &epoch, &reason);
        P.service_owned = true;
        P.st.locked = true;
        P.st.epoch = (uint32_t)epoch;
        snprintf(P.st.phase, sizeof(P.st.phase), "locking");
        snprintf(P.st.ack, sizeof(P.st.ack), "none");
        P.st.awake = true;
        P.have_state = true;
        bool crt_active = P.crt_epoch == (uint32_t)epoch &&
                          (lock_screen_crt_playing(app) ||
                           app->lock.crt_hold);
        if (!crt_active) P.crt_epoch = 0;
        plc_log("LockRequested epoch=%u reason=%s", epoch,
                reason && *reason ? reason : "unknown");
        lock_screen_enter_epoch(app, (uint32_t)epoch);
        bool sleep_like = reason &&
            (strcmp(reason, "power-key") == 0 ||
             strcmp(reason, "sleep") == 0 ||
             strcmp(reason, "idle") == 0);
        if (sleep_like) {
            if (crt_active) {
                /* Method reply arrived first and already started the CRT. */
            } else if (lock_screen_start_crt(app)) {
                P.crt_epoch = (uint32_t)epoch;
            } else {
                plc_send_ack(app, (uint32_t)epoch);
            }
        } else {
            plc_send_ack(app, (uint32_t)epoch);
        }
    } else if (strcmp(signal_name, "AboutToSleep") == 0) {
        guint32 epoch = 0;
        g_variant_get(parameters, "(u)", &epoch);
        if (epoch > 0 && (!lock_screen_ui_visible(app) ||
                          lock_screen_epoch(app) != epoch))
            lock_screen_enter_epoch(app, (uint32_t)epoch);
    } else if (strcmp(signal_name, "Resumed") == 0) {
        guint32 epoch = 0;
        g_variant_get(parameters, "(u)", &epoch);
        P.crt_epoch = 0;
        P.service_owned = true;
        P.st.locked = true;
        P.st.epoch = (uint32_t)epoch;
        P.st.awake = true;
        snprintf(P.st.phase, sizeof(P.st.phase), "locked");
        P.have_state = true;
        plc_log("Resumed epoch=%u", epoch);
        if (epoch > 0) {
            if (!lock_screen_ui_visible(app) ||
                lock_screen_epoch(app) != (uint32_t)epoch ||
                lock_screen_unlock_waiting(app))
                lock_screen_enter_epoch(app, (uint32_t)epoch);
            lock_screen_wake(app);
        }
    } else if (strcmp(signal_name, "Unlocked") == 0) {
        guint32 epoch = 0;
        g_variant_get(parameters, "(u)", &epoch);
        P.crt_epoch = 0;
        P.st.locked = false;
        P.st.epoch = 0;
        snprintf(P.st.phase, sizeof(P.st.phase), "unlocked");
        snprintf(P.st.ack, sizeof(P.st.ack), "none");
        P.st.awake = true;
        P.have_state = true;
        plc_log("Unlocked epoch=%u", epoch);
        lock_screen_external_unlock(app, (uint32_t)epoch);
    }
}

static void plc_on_name_appeared(GDBusConnection *conn, const gchar *name,
                                 const gchar *owner, gpointer user_data)
{
    (void)conn; (void)name; (void)owner;
    App *app = (App *)user_data;
    P.service_owned = true;
    plc_log("org.armdeck.Power1 appeared (%s)", owner ? owner : "?");
    if (app) plc_send_get_state(app);
}

static void plc_on_name_vanished(GDBusConnection *conn, const gchar *name,
                                 gpointer user_data)
{
    (void)conn; (void)name;
    App *app = (App *)user_data;
    P.service_owned = false;
    P.crt_epoch = 0;
    plc_log("org.armdeck.Power1 vanished; using file hook fallback");
    if (app && (lock_screen_crt_playing(app) || app->lock.crt_hold))
        lock_screen_clear_crt(app);
    if (app && lock_screen_unlock_waiting(app))
        lock_screen_local_unlock_complete(app);
}

static bool plc_setup_connection(App *app)
{
    if (P.conn) return true;
    GError *err = NULL;
    P.conn = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &err);
    if (!P.conn) {
        if (err)
            plc_log("system bus unavailable: %s", err->message);
        g_clear_error(&err);
        return false;
    }
    g_dbus_connection_set_exit_on_close(P.conn, FALSE);
    P.watch_id = g_bus_watch_name_on_connection(
        P.conn, PLC_NAME, G_BUS_NAME_WATCHER_FLAGS_NONE,
        plc_on_name_appeared, plc_on_name_vanished, app, NULL);
    P.signal_id = g_dbus_connection_signal_subscribe(
        P.conn, NULL, PLC_IFACE, NULL, PLC_PATH, NULL,
        G_DBUS_SIGNAL_FLAGS_NONE, plc_on_signal, app, NULL);
    return true;
}

static bool plc_start_locked_env(void)
{
    const char *e = getenv("TAIJI_START_LOCKED");
    return e && *e && strcmp(e, "0") != 0;
}

void power_lock_startup(App *app)
{
    if (!app) return;
    memset(&P, 0, sizeof(P));
    P.app = app;
    bool want_locked = plc_start_locked_env();
    if (!plc_setup_connection(app)) {
        if (want_locked) lock_screen_enter_epoch(app, 0);
        return;
    }
    /* Startup is the one allowed synchronous GetState so the lock screen is
     * correct before the first frame; runtime calls are all async. */
    GError *err = NULL;
    GVariant *rep = g_dbus_connection_call_sync(
        P.conn, PLC_NAME, PLC_PATH, PLC_IFACE, "GetState", NULL,
        G_VARIANT_TYPE("(bussbs)"), G_DBUS_CALL_FLAGS_NONE,
        PLC_TIMEOUT_MS, NULL, &err);
    if (!rep) {
        if (err) {
            plc_log("startup GetState failed: %s",
                    err->message ? err->message : "unavailable");
            g_clear_error(&err);
        }
        P.service_owned = false;
        if (want_locked) lock_screen_enter_epoch(app, 0);
        return;
    }
    PlcState st;
    if (plc_decode_state(rep, &st)) {
        P.service_owned = true;
        plc_store_state(&st);
        if (st.locked && st.epoch > 0) {
            lock_screen_enter_epoch(app, st.epoch);
            if (strcmp(st.ack, "ok") != 0 ||
                strcmp(st.phase, "locking") == 0)
                plc_send_ack(app, st.epoch);
        } else {
            lock_screen_force_clear(app);
            if (want_locked) {
                /* Show the fallback lock UI immediately, then request a real
                 * epoch from powerd without blocking startup. */
                lock_screen_enter_epoch(app, 0);
                plc_send_lock(app, "taiji-start-locked");
            }
        }
    }
    g_variant_unref(rep);
}

void power_lock_tick(App *app)
{
    if (!app || P.app != app) return;
    if (!P.conn) {
        uint32_t now = lv_tick_get();
        if (now - P.last_bus_try >= 5000) {
            P.last_bus_try = now;
            if (plc_setup_connection(app))
                plc_send_get_state(app);
        }
    }
    if (P.conn) {
        for (int i = 0; i < 32; i++) {
            if (!g_main_context_iteration(NULL, FALSE)) break;
        }
    }
    uint32_t now = lv_tick_get();
    if (P.crt_epoch != 0 && !lock_screen_crt_playing(app)) {
        uint32_t epoch = P.crt_epoch;
        P.crt_epoch = 0;
        if (P.st.locked && P.st.epoch == epoch) {
            char path[512];
            plc_file_path(path, sizeof(path));
            unlink(path); /* consume the hook file atomically with AckLock */
            plc_send_ack(app, epoch);
        }
    }
    if (now - P.last_file_poll >= 100) {
        P.last_file_poll = now;
        plc_poll_request_file(app);
    }
}

void power_lock_shutdown(App *app)
{
    (void)app;
    if (P.watch_id) {
        g_bus_unwatch_name(P.watch_id);
        P.watch_id = 0;
    }
    if (P.signal_id && P.conn) {
        g_dbus_connection_signal_unsubscribe(P.conn, P.signal_id);
        P.signal_id = 0;
    }
    if (P.conn) {
        g_object_unref(P.conn);
        P.conn = NULL;
    }
    P.service_owned = false;
    P.app = NULL;
}

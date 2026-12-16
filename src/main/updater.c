// SPDX-License-Identifier: GPL-3.0-or-later
/* Online update for Taiji: checks the latest GitHub Release and installs the
 * matching aarch64 package through the narrow privileged helper. */
#define _GNU_SOURCE
#include "app.h"
#include "ui.h"
#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef TAIJI_VERSION
#define TAIJI_VERSION "1.0.0"
#endif

#define TAIJI_RELEASE_API \
    "https://api.github.com/repos/linuxersx/taiji-desktop/releases/latest"
#define TAIJI_UPDATE_HELPER "/usr/libexec/taiji/taiji-update-helper"

static int version_build_number(const char *version)
{
    if (!version || !*version) return -1;
    const char *p = version;
    if (*p == 'v' || *p == 'V') p++;
    const char *last = NULL;
    for (const char *q = p; *q; q++)
        if (*q == '-' || *q == '.') last = q + 1;
    if (!last || !*last) return -1;
    int n = 0;
    for (const char *q = last; *q; q++) {
        if (!isdigit((unsigned char)*q)) return -1;
        if (n > 100000000) return -1;
        n = n * 10 + (*q - '0');
    }
    return n;
}

static bool version_safe(const char *v)
{
    if (!v || !*v || strlen(v) > 63) return false;
    for (const char *p = v; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (!(isalnum(c) || c == '.' || c == '-' || c == '_')) return false;
    }
    return true;
}

static bool json_string_field(const char *json, const char *key,
                              char *out, size_t out_size)
{
    if (!json || !key || !out || out_size == 0) return false;
    out[0] = '\0';
    const char *p = strstr(json, key);
    if (!p) return false;
    p += strlen(key);
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != ':') return false;
    p++;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    if (*p != '"') return false;
    p++;
    size_t n = 0;
    while (*p && *p != '"') {
        if (*p == '\\' && p[1]) p++;
        if (n + 1 < out_size) out[n++] = *p;
        p++;
    }
    if (*p != '"') return false;
    out[n] = '\0';
    return true;
}

static void *update_check_worker(void *ud)
{
    App *app = ud;
    char tag[96] = "";
    char err[160] = "";
    int latest = -1;
    char cmd[512];
    snprintf(cmd, sizeof(cmd),
             "/usr/bin/curl -q -fsSL --proto '=https' "
             "--connect-timeout 10 --max-time 20 "
             "-H 'Accept: application/vnd.github+json' "
             "-H 'User-Agent: taiji-updater' '%s' 2>/dev/null",
             TAIJI_RELEASE_API);
    FILE *f = popen(cmd, "r");
    if (!f) {
        snprintf(err, sizeof(err), "无法启动网络检查");
    } else {
        size_t cap = 262144, len = 0;
        char *buf = xmalloc(cap);
        char chunk[4096];
        while (len + 1 < cap) {
            size_t got = fread(chunk, 1, sizeof(chunk), f);
            if (got == 0) break;
            if (len + got + 1 > cap) got = cap - len - 1;
            memcpy(buf + len, chunk, got);
            len += got;
        }
        buf[len] = '\0';
        int rc = pclose(f);
        if (rc == -1 || !WIFEXITED(rc) || WEXITSTATUS(rc) != 0) {
            snprintf(err, sizeof(err), "检查更新失败，请检查网络连接");
        } else if (!json_string_field(buf, "\"tag_name\"", tag, sizeof(tag))) {
            snprintf(err, sizeof(err), "无法读取 GitHub Release 版本");
        } else {
            if (*tag == 'v' || *tag == 'V') memmove(tag, tag + 1, strlen(tag));
            if (!version_safe(tag)) {
                snprintf(err, sizeof(err), "发布版本格式无效");
            } else {
                latest = version_build_number(tag);
                if (latest < 0)
                    snprintf(err, sizeof(err), "发布版本号无法解析");
                else {
                    /* Require a SHA-256 digest for this release's package
                     * asset; the privileged helper verifies it before pacman. */
                    char asset[160];
                    snprintf(asset, sizeof(asset),
                             "taiji-bin-%s-aarch64.pkg.tar.zst", tag);
                    const char *ap = strstr(buf, asset);
                    const char *dp = ap ? strstr(ap, "\"digest\"") : NULL;
                    char digest[160] = "";
                    if (dp && dp - ap < 8192 &&
                        json_string_field(dp, "\"digest\"", digest, sizeof(digest)) &&
                        strncmp(digest, "sha256:", 7) == 0) {
                        const char *h = digest + 7;
                        bool ok = strlen(h) == 64;
                        for (int i = 0; ok && i < 64; i++)
                            if (!isxdigit((unsigned char)h[i])) ok = false;
                        if (ok)
                            snprintf(app->update_latest_sha256,
                                     sizeof(app->update_latest_sha256), "%s", h);
                        else
                            snprintf(err, sizeof(err), "发布包校验值无效");
                    } else {
                        snprintf(err, sizeof(err), "发布包缺少 SHA-256 校验值");
                    }
                }
            }
        }
        free(buf);
    }
    if (!err[0]) {
        int current = version_build_number(TAIJI_VERSION);
        app->update_check_ok = true;
        snprintf(app->update_latest_version, sizeof(app->update_latest_version),
                 "%s", tag);
        app->update_latest_build = latest;
        app->update_error[0] = '\0';
        if (current >= 0 && latest <= current)
            app->update_latest_build = current;
    } else {
        app->update_check_ok = false;
        app->update_latest_build = -1;
        app->update_latest_version[0] = '\0';
        app->update_latest_sha256[0] = '\0';
        snprintf(app->update_error, sizeof(app->update_error), "%s", err);
    }
    __sync_synchronize();
    app->update_check_done = true;
    return NULL;
}

void app_update_check_start(App *app)
{
    if (!app) return;
    if (app->update_checking) {
        ui_toast(app, "正在检查更新...");
        return;
    }
    if (app->update_installing) {
        ui_toast(app, "正在安装更新...");
        return;
    }
    app->update_checking = true;
    app->update_check_done = false;
    app->update_check_ok = false;
    app->update_latest_build = -1;
    app->update_latest_version[0] = '\0';
    app->update_latest_sha256[0] = '\0';
    app->update_error[0] = '\0';
    pthread_t th;
    if (pthread_create(&th, NULL, update_check_worker, app) != 0) {
        app->update_checking = false;
        ui_toast(app, "无法启动更新检查");
        return;
    }
    pthread_detach(th);
    ui_toast(app, "正在检查更新...");
    if (app->screen == SCREEN_SETTINGS && app->modal == MODAL_NONE)
        app_rebuild(app);
}

static const char *last_line_copy(const char *text, char *out, size_t out_size)
{
    if (!out || out_size == 0) return out;
    out[0] = '\0';
    if (!text) return out;
    const char *last = text;
    for (const char *p = text; *p; p++) {
        if (*p == '\n') {
            const char *q = p + 1;
            while (*q && (*q == '\r' || *q == '\n')) q++;
            if (*q) last = q;
        }
    }
    size_t n = 0;
    while (last[n] && last[n] != '\n' && last[n] != '\r' && n + 1 < out_size) {
        out[n] = last[n];
        n++;
    }
    out[n] = '\0';
    return out;
}

static void *update_install_worker(void *ud)
{
    App *app = ud;
    char cmd[512];
    snprintf(cmd, sizeof(cmd),
             "/usr/bin/pkexec %s install %s %s 2>&1",
             TAIJI_UPDATE_HELPER, app->update_latest_version,
             app->update_latest_sha256);
    FILE *f = popen(cmd, "r");
    char out[16384];
    size_t used = 0;
    out[0] = '\0';
    bool ok = false;
    if (f) {
        size_t got;
        while (used + 1 < sizeof(out) &&
               (got = fread(out + used, 1, sizeof(out) - 1 - used, f)) > 0) {
            used += got;
        }
        out[used] = '\0';
        int rc = pclose(f);
        ok = rc != -1 && WIFEXITED(rc) && WEXITSTATUS(rc) == 0;
    }
    char line[192];
    last_line_copy(out, line, sizeof(line));
    if (!line[0])
        snprintf(line, sizeof(line), "%s", ok ? "更新安装完成" : "无法安装更新");
    if (ok) {
        snprintf(app->update_install_msg, sizeof(app->update_install_msg),
                 "%s", line);
    } else {
        snprintf(app->update_install_msg, sizeof(app->update_install_msg),
                 "%s", line);
    }
    app->update_install_ok = ok;
    __sync_synchronize();
    app->update_install_done = true;
    return NULL;
}

void app_update_install_start(App *app)
{
    if (!app || app->update_installing || app->update_checking) return;
    if (!app->update_latest_version[0] ||
        !version_safe(app->update_latest_version) ||
        strlen(app->update_latest_sha256) != 64) {
        ui_toast(app, "没有可安装的更新");
        return;
    }
    if (access(TAIJI_UPDATE_HELPER, X_OK) != 0) {
        ui_toast(app, "更新助手未安装，请先升级到包含在线更新的版本");
        return;
    }
    app->update_installing = true;
    app->update_install_done = false;
    app->update_install_ok = false;
    app->update_install_msg[0] = '\0';
    pthread_t th;
    if (pthread_create(&th, NULL, update_install_worker, app) != 0) {
        app->update_installing = false;
        ui_toast(app, "无法启动更新安装");
        return;
    }
    pthread_detach(th);
    ui_toast(app, "正在下载并安装更新...");
    if (app->screen == SCREEN_SETTINGS && app->modal == MODAL_NONE)
        app_rebuild(app);
}

void app_update_restart_session(App *app)
{
    (void)app;
    if (access("/usr/bin/pkexec", X_OK) != 0 ||
        access(TAIJI_UPDATE_HELPER, X_OK) != 0) {
        if (app) ui_toast(app, "无法重启会话，请手动重启设备");
        return;
    }
    pid_t pid = fork();
    if (pid == 0) {
        setsid();
        execl("/usr/bin/pkexec", "pkexec", TAIJI_UPDATE_HELPER,
              "restart", (char *)NULL);
        _exit(127);
    }
}

void app_update_poll(App *app)
{
    if (!app) return;
    if (app->update_checking && app->update_check_done) {
        if (app->modal != MODAL_NONE) return;
        __sync_synchronize();
        app->update_checking = false;
        app->update_check_done = false;
        if (app->screen == SCREEN_SETTINGS) app_rebuild(app);
        if (!app->update_check_ok) {
            ui_toast(app, app->update_error[0] ? app->update_error
                                               : "检查更新失败，请检查网络连接");
        } else if (app->update_latest_build <= version_build_number(TAIJI_VERSION)) {
            char msg[128];
            snprintf(msg, sizeof(msg), "当前已是最新版本：%s", TAIJI_VERSION);
            ui_toast(app, msg);
        } else {
            char title[160], body[512];
            snprintf(title, sizeof(title), "发现新版本 v%s",
                     app->update_latest_version);
            snprintf(body, sizeof(body),
                     "当前版本：%s\n最新版本：v%s\n\n是否从 GitHub Release 下载并安装？",
                     TAIJI_VERSION, app->update_latest_version);
            app_open_confirm(app, CONFIRM_UPDATE_INSTALL, 0, title, body);
        }
        return;
    }
    if (app->update_installing && app->update_install_done) {
        if (app->modal != MODAL_NONE) return;
        __sync_synchronize();
        app->update_installing = false;
        app->update_install_done = false;
        if (app->screen == SCREEN_SETTINGS) app_rebuild(app);
        if (!app->update_install_ok) {
            char msg[320];
            snprintf(msg, sizeof(msg), "更新失败：%s",
                     app->update_install_msg[0] ? app->update_install_msg
                                                : "无法安装更新");
            ui_toast(app, msg);
        } else {
            char title[128], body[512];
            snprintf(title, sizeof(title), "更新已安装");
            snprintf(body, sizeof(body),
                     "太极 %s 已安装完成，重启太极会话后生效。\n\n现在重启？",
                     app->update_latest_version);
            app_open_confirm(app, CONFIRM_UPDATE_RESTART, 0, title, body);
        }
    }
}

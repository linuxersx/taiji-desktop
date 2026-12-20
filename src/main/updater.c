// SPDX-License-Identifier: GPL-3.0-or-later
/* Online update check for Taiji and the ArmDeck companion projects.  Checks
 * the latest GitHub Release of each project and installs the matching aarch64
 * packages through the narrow privileged helper. */
#define _GNU_SOURCE
#include "app.h"
#include "i18n.h"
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

#define TAIJI_UPDATE_HELPER "/usr/libexec/taiji/taiji-update-helper"
#define UPDATE_API_FMT \
    "https://api.github.com/repos/linuxersx/%s/releases/latest"

typedef struct {
    const char *id;
    const char *name;
    const char *repo;
    const char *package;
    const char *asset_prefix;
} UpdateDef;

static const UpdateDef k_update_defs[] = {
    {"taiji", "太极", "taiji-desktop", "taiji-bin", "taiji-bin"},
    {"armdeck-osk", "ArmDeck 屏幕键盘", "armdeck-osk", "armdeck-osk", "armdeck-osk"},
    {"armdeck-install-gui", "ArmDeck 安装器", "armdeck-install-gui",
     "armdeck-install-gui", "armdeck-install-gui"},
    {"armdeck-picker", "ArmDeck 启动选择器", "armdeck-picker",
     "armdeck-picker", "armdeck-picker"},
};

static int parse_version(const char *version, int *parts, int max_parts)
{
    if (!version || !*version) return 0;
    const char *p = version;
    if (*p == 'v' || *p == 'V') p++;
    int n = 0;
    while (*p && n < max_parts) {
        while (*p && !isdigit((unsigned char)*p)) p++;
        if (!*p) break;
        int value = 0;
        while (isdigit((unsigned char)*p)) {
            if (value > 100000000) return -1;
            value = value * 10 + (*p - '0');
            p++;
        }
        parts[n++] = value;
    }
    return n;
}

static int version_compare(const char *a, const char *b)
{
    int va[16] = {0}, vb[16] = {0};
    int na = parse_version(a, va, 16);
    int nb = parse_version(b, vb, 16);
    if (na <= 0 || nb <= 0) return 0;
    int n = na > nb ? na : nb;
    for (int i = 0; i < n; i++) {
        if (va[i] != vb[i]) return va[i] > vb[i] ? 1 : -1;
    }
    return 0;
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

static void read_installed_version(const char *id, const char *package,
                                   char *out, size_t out_size)
{
    if (!out || out_size == 0) return;
    out[0] = '\0';
    if (strcmp(id, "taiji") == 0) {
        snprintf(out, out_size, "%s", TAIJI_VERSION);
        return;
    }
    char cmd[256];
    snprintf(cmd, sizeof(cmd),
             "/usr/bin/pacman -Q -- %s 2>/dev/null", package);
    FILE *f = popen(cmd, "r");
    if (!f) return;
    char line[256] = "";
    if (fgets(line, sizeof(line), f)) {
        char *sp = strchr(line, ' ');
        if (sp) {
            sp++;
            while (*sp == ' ') sp++;
            sp[strcspn(sp, "\r\n")] = '\0';
            snprintf(out, out_size, "%s", sp);
        }
    }
    pclose(f);
}

static bool fetch_latest_release(const UpdateDef *def, char *version,
                                 size_t version_size, char *sha256,
                                 size_t sha256_size, char *err,
                                 size_t err_size)
{
    char url[256];
    snprintf(url, sizeof(url), UPDATE_API_FMT, def->repo);
    char cmd[640];
    snprintf(cmd, sizeof(cmd),
             "/usr/bin/curl -q -fsSL --proto '=https' "
             "--connect-timeout 8 --max-time 15 "
             "-H 'Accept: application/vnd.github+json' "
             "-H 'User-Agent: taiji-updater' '%s' 2>/dev/null",
             url);
    FILE *f = popen(cmd, "r");
    if (!f) {
        snprintf(err, err_size, "无法启动网络检查");
        return false;
    }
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
    bool ok = false;
    if (rc == -1 || !WIFEXITED(rc) || WEXITSTATUS(rc) != 0) {
        snprintf(err, err_size, "检查更新失败，请检查网络连接");
    } else {
        char tag[96] = "";
        if (!json_string_field(buf, "\"tag_name\"", tag, sizeof(tag))) {
            snprintf(err, err_size, "无法读取 GitHub Release 版本");
        } else {
            if (*tag == 'v' || *tag == 'V') memmove(tag, tag + 1, strlen(tag));
            if (!version_safe(tag)) {
                snprintf(err, err_size, "发布版本格式无效");
            } else {
                char asset[192];
                snprintf(asset, sizeof(asset), "%s-%s-aarch64.pkg.tar.zst",
                         def->asset_prefix, tag);
                const char *ap = strstr(buf, asset);
                const char *dp = ap ? strstr(ap, "\"digest\"") : NULL;
                char digest[160] = "";
                if (ap && dp && dp - ap < 8192 &&
                    json_string_field(dp, "\"digest\"", digest, sizeof(digest)) &&
                    strncmp(digest, "sha256:", 7) == 0) {
                    const char *h = digest + 7;
                    bool valid = strlen(h) == 64;
                    for (int i = 0; valid && i < 64; i++)
                        if (!isxdigit((unsigned char)h[i])) valid = false;
                    if (valid) {
                        snprintf(version, version_size, "%s", tag);
                        snprintf(sha256, sha256_size, "%s", h);
                        ok = true;
                    } else {
                        snprintf(err, err_size, "发布包校验值无效");
                    }
                } else {
                    snprintf(err, err_size, "发布包缺少 SHA-256 校验值");
                }
            }
        }
    }
    free(buf);
    return ok;
}

static void *update_check_worker(void *ud)
{
    App *app = ud;
    int count = (int)(sizeof(k_update_defs) / sizeof(k_update_defs[0]));
    if (count > UPDATE_MAX_COMPONENTS) count = UPDATE_MAX_COMPONENTS;
    app->update_component_count = count;
    for (int i = 0; i < count; i++) {
        UpdateComponent *c = &app->update_components[i];
        memset(c, 0, sizeof(*c));
        const UpdateDef *def = &k_update_defs[i];
        snprintf(c->id, sizeof(c->id), "%s", def->id);
        snprintf(c->name, sizeof(c->name), "%s", def->name);
        snprintf(c->repo, sizeof(c->repo), "%s", def->repo);
        snprintf(c->package, sizeof(c->package), "%s", def->package);
        snprintf(c->asset_prefix, sizeof(c->asset_prefix), "%s", def->asset_prefix);
        read_installed_version(def->id, def->package, c->installed,
                               sizeof(c->installed));
        char latest[64] = "", sha[65] = "", err[128] = "";
        if (fetch_latest_release(def, latest, sizeof(latest), sha, sizeof(sha),
                                 err, sizeof(err))) {
            c->checked = true;
            snprintf(c->latest, sizeof(c->latest), "%s", latest);
            snprintf(c->sha256, sizeof(c->sha256), "%s", sha);
            if (c->installed[0] && version_compare(latest, c->installed) > 0)
                c->has_update = true;
        } else {
            snprintf(c->error, sizeof(c->error), "%s", err);
        }
    }
    int checked = 0;
    for (int i = 0; i < count; i++)
        if (app->update_components[i].checked) checked++;
    app->update_check_ok = checked > 0;
    if (checked > 0) {
        app->update_error[0] = '\0';
    } else {
        snprintf(app->update_error, sizeof(app->update_error), "%s",
                 "检查更新失败，请检查网络连接");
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
    app->update_error[0] = '\0';
    for (int i = 0; i < UPDATE_MAX_COMPONENTS; i++)
        memset(&app->update_components[i], 0, sizeof(app->update_components[i]));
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
    bool any_failed = false;
    int installed_count = 0;
    char fail_msg[192] = "";
    for (int i = 0; i < app->update_component_count; i++) {
        UpdateComponent *c = &app->update_components[i];
        if (!c->checked || !c->has_update || !c->latest[0] ||
            !version_safe(c->latest) || strlen(c->sha256) != 64)
            continue;
        char cmd[1024];
        snprintf(cmd, sizeof(cmd),
                 "/usr/bin/pkexec %s install %s %s %s 2>&1",
                 TAIJI_UPDATE_HELPER, c->id, c->latest, c->sha256);
        FILE *f = popen(cmd, "r");
        char out[8192];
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
        if (ok) {
            installed_count++;
        } else {
            any_failed = true;
            char line[192];
            last_line_copy(out, line, sizeof(line));
            if (line[0])
                snprintf(fail_msg, sizeof(fail_msg), "%s", line);
            else
                snprintf(fail_msg, sizeof(fail_msg), "%s", "无法安装更新");
        }
    }
    if (!any_failed && installed_count > 0) {
        app->update_install_ok = true;
        snprintf(app->update_install_msg, sizeof(app->update_install_msg), "%s",
                 "更新安装完成");
    } else {
        app->update_install_ok = false;
        snprintf(app->update_install_msg, sizeof(app->update_install_msg), "%s",
                 fail_msg[0] ? fail_msg : "无法安装更新");
    }
    __sync_synchronize();
    app->update_install_done = true;
    return NULL;
}

void app_update_install_start(App *app)
{
    if (!app || app->update_installing || app->update_checking) return;
    bool any = false;
    for (int i = 0; i < app->update_component_count; i++) {
        UpdateComponent *c = &app->update_components[i];
        if (c->checked && c->has_update && c->latest[0] &&
            version_safe(c->latest) && strlen(c->sha256) == 64)
            any = true;
    }
    if (!any) {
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

static void tr_copy(const char *text, char *out, size_t out_size)
{
    if (!out || out_size == 0) return;
    snprintf(out, out_size, "%s", tr(text ? text : ""));
}

/* Build the multiline component summary.  Returns the number of components
 * with available updates; sets checked/failed counters as well. */
static int update_build_summary(App *app, char *out, size_t out_size,
                                int *checked_out, int *failed_out)
{
    if (!out || out_size == 0) return 0;
    out[0] = '\0';
    size_t used = 0;
    int updates = 0, checked = 0, failed = 0;
    char lbl_not_installed[64], lbl_up_to_date[64], lbl_failed[64];
    tr_copy("未安装", lbl_not_installed, sizeof(lbl_not_installed));
    tr_copy("已是最新", lbl_up_to_date, sizeof(lbl_up_to_date));
    tr_copy("检查失败", lbl_failed, sizeof(lbl_failed));
    for (int i = 0; i < app->update_component_count; i++) {
        UpdateComponent *c = &app->update_components[i];
        char name[128];
        tr_copy(c->name, name, sizeof(name));
        int n = 0;
        if (!c->checked) {
            failed++;
            n = snprintf(out + used, out_size - used, "• %s: %s\n",
                         name, lbl_failed);
        } else if (!c->installed[0]) {
            checked++;
            n = snprintf(out + used, out_size - used, "• %s: %s (v%s)\n",
                         name, lbl_not_installed, c->latest);
        } else if (c->has_update) {
            checked++;
            updates++;
            n = snprintf(out + used, out_size - used, "• %s: %s → v%s\n",
                         name, c->installed, c->latest);
        } else {
            checked++;
            n = snprintf(out + used, out_size - used, "• %s: %s (%s)\n",
                         name, c->installed, lbl_up_to_date);
        }
        if (n < 0) break;
        if ((size_t)n >= out_size - used) {
            used = out_size - 1;
            break;
        }
        used += (size_t)n;
    }
    if (checked_out) *checked_out = checked;
    if (failed_out) *failed_out = failed;
    return updates;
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
        char summary[1400];
        int checked = 0, failed = 0;
        int updates = update_build_summary(app, summary, sizeof(summary),
                                           &checked, &failed);
        if (checked == 0) {
            ui_toast(app, app->update_error[0] ? app->update_error
                                               : "检查更新失败，请检查网络连接");
        } else if (updates > 0) {
            char prompt[160];
            tr_copy("是否从 GitHub Release 下载并安装上述更新？", prompt,
                    sizeof(prompt));
            char body[1800];
            snprintf(body, sizeof(body), "%s\n%s", summary, prompt);
            char title[96];
            tr_copy("发现更新", title, sizeof(title));
            app_open_confirm(app, CONFIRM_UPDATE_INSTALL, 0, title, body);
        } else if (failed > 0) {
            ui_toast(app, "部分组件检查失败");
        } else {
            ui_toast(app, "所有组件均为最新版本");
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
            tr_copy("更新已安装", title, sizeof(title));
            tr_copy("更新已安装完成，重启太极会话后生效。\n\n现在重启？",
                    body, sizeof(body));
            app_open_confirm(app, CONFIRM_UPDATE_RESTART, 0, title, body);
        }
    }
}

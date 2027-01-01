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
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef TAIJI_VERSION
#define TAIJI_VERSION "1.0.4"
#endif

#define TAIJI_UPDATE_HELPER "/usr/libexec/taiji/taiji-update-helper"
#define ARMDECK_UPDATE_BIN "/usr/bin/armdeck-update"
#define UPDATE_API_FMT \
    "https://api.github.com/repos/linuxersx/%s/releases/latest"

static void armdeck_format_size(long long bytes, char *out, size_t out_size)
{
    if (!out || out_size == 0) return;
    if (bytes <= 0) snprintf(out, out_size, "-");
    else if (bytes >= 1073741824LL)
        snprintf(out, out_size, "%.1f GiB", (double)bytes / 1073741824.0);
    else if (bytes >= 1048576LL)
        snprintf(out, out_size, "%.1f MiB", (double)bytes / 1048576.0);
    else if (bytes >= 1024LL)
        snprintf(out, out_size, "%.1f KiB", (double)bytes / 1024.0);
    else
        snprintf(out, out_size, "%lld B", bytes);
}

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
                char pat[192];
                snprintf(pat, sizeof(pat), "%s-%s", def->asset_prefix, tag);
                const char *search = buf;
                const char *ap = NULL;
                while ((ap = strstr(search, pat)) != NULL) {
                    const char *q = ap + strlen(pat);
                    const char *suffix = NULL;
                    if (strncmp(q, "-aarch64.pkg.tar.zst", 20) == 0) {
                        suffix = q;
                    } else if (*q == '-') {
                        const char *d = q + 1;
                        while (isdigit((unsigned char)*d)) d++;
                        if (d > q + 1 &&
                            strncmp(d, "-aarch64.pkg.tar.zst", 20) == 0)
                            suffix = d;
                    }
                    if (suffix) break;
                    search = ap + strlen(pat);
                }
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

/* ── ArmDeck offline update ─────────────────────────────────────────────── */

static const char *json_value_for(const char *json, const char *key)
{
    if (!json || !key) return NULL;
    char pat[96];
    snprintf(pat, sizeof(pat), "\"%s\"", key);
    size_t plen = strlen(pat);
    const char *p = json;
    while ((p = strstr(p, pat)) != NULL) {
        const char *q = p + plen;
        while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
        if (*q == ':') {
            q++;
            while (*q == ' ' || *q == '\t' || *q == '\r' || *q == '\n') q++;
            return q;
        }
        p += plen;
    }
    return NULL;
}

static bool json_get_string(const char *json, const char *key,
                            char *out, size_t out_size)
{
    if (!out || out_size == 0) return false;
    out[0] = '\0';
    const char *v = json_value_for(json, key);
    if (!v || *v != '"') return false;
    v++;
    size_t n = 0;
    while (*v && *v != '"') {
        char c = *v;
        if (c == '\\' && v[1]) {
            v++;
            c = *v;
            if (c == 'n') c = '\n';
            else if (c == 'r') c = '\r';
            else if (c == 't') c = '\t';
            else if (c == 'u' && strlen(v) >= 5) {
                /* Keep non-ASCII escapes simple; paths/versions here are ASCII. */
                c = '?';
                v += 4;
            }
        }
        if (n + 1 < out_size) out[n++] = c;
        v++;
    }
    if (*v != '"') return false;
    out[n] = '\0';
    return true;
}

static bool json_get_bool(const char *json, const char *key, bool *out)
{
    if (!out) return false;
    const char *v = json_value_for(json, key);
    if (!v) return false;
    if (strncmp(v, "true", 4) == 0) { *out = true; return true; }
    if (strncmp(v, "false", 5) == 0) { *out = false; return true; }
    return false;
}

static bool json_get_int(const char *json, const char *key, int *out)
{
    if (!out) return false;
    const char *v = json_value_for(json, key);
    if (!v) return false;
    if (!isdigit((unsigned char)*v) && *v != '-' && *v != '+') return false;
    char *end = NULL;
    long val = strtol(v, &end, 10);
    if (!end || end == v) return false;
    *out = (int)val;
    return true;
}

static bool json_get_ll(const char *json, const char *key, long long *out)
{
    if (!out) return false;
    const char *v = json_value_for(json, key);
    if (!v) return false;
    if (!isdigit((unsigned char)*v) && *v != '-' && *v != '+') return false;
    char *end = NULL;
    long long val = strtoll(v, &end, 10);
    if (!end || end == v) return false;
    *out = val;
    return true;
}

static void parse_armdeck_status(App *app, const char *json)
{
    if (!app || !json) return;
    app->armdeck_update_status_state[0] = '\0';
    app->armdeck_update_status_mode[0] = '\0';
    app->armdeck_update_status_version[0] = '\0';
    app->armdeck_update_status_message[0] = '\0';
    app->armdeck_update_status_error[0] = '\0';
    app->armdeck_update_status_source[0] = '\0';
    app->armdeck_update_status_progress = 0;
    app->armdeck_update_status_reboot_required = false;
    app->armdeck_update_status_requires_recovery = false;
    json_get_string(json, "state", app->armdeck_update_status_state,
                    sizeof(app->armdeck_update_status_state));
    json_get_string(json, "mode", app->armdeck_update_status_mode,
                    sizeof(app->armdeck_update_status_mode));
    json_get_string(json, "version", app->armdeck_update_status_version,
                    sizeof(app->armdeck_update_status_version));
    json_get_string(json, "message", app->armdeck_update_status_message,
                    sizeof(app->armdeck_update_status_message));
    json_get_string(json, "source", app->armdeck_update_status_source,
                    sizeof(app->armdeck_update_status_source));
    if (!json_get_string(json, "error", app->armdeck_update_status_error,
                         sizeof(app->armdeck_update_status_error)) ||
        strcmp(app->armdeck_update_status_error, "null") == 0)
        app->armdeck_update_status_error[0] = '\0';
    json_get_int(json, "progress", &app->armdeck_update_status_progress);
    json_get_bool(json, "reboot_required",
                  &app->armdeck_update_status_reboot_required);
    json_get_bool(json, "requires_recovery",
                  &app->armdeck_update_status_requires_recovery);
}

static bool run_process_capture(char *const argv[], const char *exec_desc,
                                char *out, size_t out_cap,
                                char *err, size_t err_cap, int *rc_out)
{
    if (out && out_cap) out[0] = '\0';
    if (err && err_cap) err[0] = '\0';
    if (rc_out) *rc_out = 1;
    if (!argv || !argv[0]) return false;

    int outp[2] = {-1, -1}, errp[2] = {-1, -1};
    if (pipe(outp) != 0) {
        if (err && err_cap) snprintf(err, err_cap, "无法启动%s", exec_desc);
        return false;
    }
    if (pipe(errp) != 0) {
        close(outp[0]); close(outp[1]);
        if (err && err_cap) snprintf(err, err_cap, "无法启动%s", exec_desc);
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(outp[0]); close(outp[1]);
        close(errp[0]); close(errp[1]);
        if (err && err_cap) snprintf(err, err_cap, "无法启动%s", exec_desc);
        return false;
    }
    if (pid == 0) {
        close(outp[0]);
        close(errp[0]);
        dup2(outp[1], STDOUT_FILENO);
        dup2(errp[1], STDERR_FILENO);
        if (outp[1] > 2) close(outp[1]);
        if (errp[1] > 2) close(errp[1]);
        int nullfd = open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (nullfd >= 0) {
            dup2(nullfd, STDIN_FILENO);
            if (nullfd > 2) close(nullfd);
        }
        execv(argv[0], argv);
        dprintf(STDERR_FILENO, "无法执行%s: %s\n", exec_desc, strerror(errno));
        _exit(127);
    }
    close(outp[1]);
    close(errp[1]);
    bool oo = true, oe = true;
    while (oo || oe) {
        struct pollfd pfds[2];
        int map[2], n = 0;
        if (oo) {
            pfds[n].fd = outp[0];
            pfds[n].events = POLLIN | POLLHUP;
            pfds[n].revents = 0;
            map[n++] = 0;
        }
        if (oe) {
            pfds[n].fd = errp[0];
            pfds[n].events = POLLIN | POLLHUP;
            pfds[n].revents = 0;
            map[n++] = 1;
        }
        int pr = poll(pfds, (nfds_t)n, -1);
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        for (int i = 0; i < n; i++) {
            if (!(pfds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            char buf[2048];
            ssize_t r = read(pfds[i].fd, buf, sizeof(buf));
            if (r > 0) {
                if (map[i] == 0 && out && out_cap > 1) {
                    size_t used = strlen(out);
                    size_t room = out_cap - 1 - used;
                    size_t cp = (size_t)r < room ? (size_t)r : room;
                    memcpy(out + used, buf, cp);
                    out[used + cp] = '\0';
                } else if (map[i] == 1 && err && err_cap > 1) {
                    size_t used = strlen(err);
                    size_t room = err_cap - 1 - used;
                    size_t cp = (size_t)r < room ? (size_t)r : room;
                    memcpy(err + used, buf, cp);
                    err[used + cp] = '\0';
                }
            } else if (r == 0 || (r < 0 && errno != EINTR && errno != EAGAIN)) {
                if (map[i] == 0) { close(outp[0]); oo = false; }
                else { close(errp[0]); oe = false; }
            }
        }
    }
    if (oo) close(outp[0]);
    if (oe) close(errp[0]);
    int status = 0;
    pid_t wr;
    do {
        wr = waitpid(pid, &status, 0);
    } while (wr < 0 && errno == EINTR);
    int rc = 1;
    if (wr == pid) {
        if (WIFEXITED(status)) rc = WEXITSTATUS(status);
        else if (WIFSIGNALED(status)) rc = 128 + WTERMSIG(status);
    }
    if (rc_out) *rc_out = rc;
    if (err && err_cap) {
        char *nl = strrchr(err, '\n');
        if (nl && !nl[1]) *nl = '\0';
    }
    return true;
}

static bool run_armdeck_helper(const char *subcmd, const char *arg,
                               const char *arg2, char *out, size_t out_cap,
                               char *err, size_t err_cap, int *rc_out)
{
    if (out && out_cap) out[0] = '\0';
    if (err && err_cap) err[0] = '\0';
    if (rc_out) *rc_out = 1;
    if (!subcmd) return false;
    const bool root = geteuid() == 0;
    if (!root && access("/usr/bin/pkexec", X_OK) != 0) {
        if (err && err_cap) snprintf(err, err_cap, "%s", "无法启动更新助手");
        return false;
    }
    if (access(TAIJI_UPDATE_HELPER, X_OK) != 0) {
        if (err && err_cap)
            snprintf(err, err_cap, "%s",
                     "更新助手未安装，请先升级到包含在线更新的版本");
        return false;
    }
    char *argv[16];
    int k = 0;
    if (!root) argv[k++] = (char *)"/usr/bin/pkexec";
    argv[k++] = (char *)TAIJI_UPDATE_HELPER;
    argv[k++] = (char *)"armdeck";
    argv[k++] = (char *)subcmd;
    if (arg != NULL) argv[k++] = (char *)arg;
    if (arg2 && *arg2) argv[k++] = (char *)arg2;
    argv[k] = NULL;
    return run_process_capture(argv, "更新助手", out, out_cap, err, err_cap,
                               rc_out);
}

static int json_array_count(const char *v)
{
    if (!v) return -1;
    while (*v == ' ' || *v == '\t' || *v == '\r' || *v == '\n') v++;
    if (*v != '[') return -1;
    int depth = 0, count = 0;
    bool in_str = false, escaped = false, started = false;
    for (const char *p = v; *p; p++) {
        char ch = *p;
        if (in_str) {
            if (escaped) escaped = false;
            else if (ch == '\\') escaped = true;
            else if (ch == '"') in_str = false;
            continue;
        }
        if (ch == '"') { in_str = true; continue; }
        if (ch == '[' || ch == '{') {
            if (depth == 1 && !started) { count++; started = true; }
            depth++;
            if (depth == 1) started = false;
        } else if (ch == ']' || ch == '}') {
            depth--;
            if (depth == 0) break;
        } else if (depth == 1) {
            if (ch == ',') started = false;
            else if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
                if (!started) { count++; started = true; }
            }
        }
    }
    return count;
}

static bool parse_candidate_line(const char *line, ArmdeckUpdateCandidate *c)
{
    if (!line || !c) return false;
    while (*line == ' ' || *line == '\t' || *line == '\r' || *line == '\n') line++;
    if (*line != '{') return false;
    if (!json_value_for(line, "path") && !json_value_for(line, "valid") &&
        !json_value_for(line, "error"))
        return false;
    memset(c, 0, sizeof(*c));
    json_get_string(line, "path", c->path, sizeof(c->path));
    json_get_string(line, "url", c->url, sizeof(c->url));
    json_get_string(line, "filename", c->filename, sizeof(c->filename));
    json_get_string(line, "feed", c->feed, sizeof(c->feed));
    json_get_string(line, "mode", c->mode, sizeof(c->mode));
    json_get_string(line, "version", c->version, sizeof(c->version));
    json_get_string(line, "current_version", c->current_version,
                    sizeof(c->current_version));
    json_get_string(line, "sha256", c->sha256, sizeof(c->sha256));
    json_get_string(line, "notes", c->notes, sizeof(c->notes));
    json_get_string(line, "error", c->error, sizeof(c->error));
    json_get_ll(line, "size", &c->size);
    if (!json_get_int(line, "parts", &c->parts)) {
        int pcount = json_array_count(json_value_for(line, "parts"));
        if (pcount > 0) {
            c->parts = pcount;
            c->multipart = true;
        }
    }
    json_get_bool(line, "valid", &c->valid);
    json_get_bool(line, "disabled", &c->disabled);
    json_get_bool(line, "online", &c->online);
    json_get_bool(line, "has_script", &c->has_script);
    json_get_bool(line, "requires_usb", &c->requires_usb);
    json_get_bool(line, "multipart", &c->multipart);
    json_get_bool(line, "up_to_date", &c->up_to_date);
    json_get_bool(line, "download_only", &c->download_only);
    json_get_bool(line, "apply_enabled", &c->apply_enabled);
    if (strcmp(c->mode, "incremental") == 0)
        snprintf(c->mode, sizeof(c->mode), "armdecksys");
    else if (strcmp(c->mode, "boot") == 0)
        snprintf(c->mode, sizeof(c->mode), "esp");
    else if (strcmp(c->mode, "full") == 0)
        snprintf(c->mode, sizeof(c->mode), "image");
    if (c->online && strcmp(c->mode, "image") == 0 &&
        (c->download_only || c->requires_usb)) {
        c->download_only = true;
        if (!c->requires_usb) c->requires_usb = true;
    }
    if (c->online) {
        if (!c->url[0] && c->path[0] &&
            (strncmp(c->path, "http://", 7) == 0 ||
             strncmp(c->path, "https://", 8) == 0))
            snprintf(c->url, sizeof(c->url), "%s", c->path);
        if (!c->path[0] && c->url[0])
            snprintf(c->path, sizeof(c->path), "%s", c->url);
    }
    const char *lv = json_value_for(line, "layout");
    if (lv) {
        if (*lv == '"') {
            json_get_string(line, "layout", c->layout, sizeof(c->layout));
        } else {
            size_t n = 0;
            while (lv[n] && lv[n] != ',' && lv[n] != '}' && lv[n] != ' ' &&
                   lv[n] != '\r' && lv[n] != '\n' &&
                   n + 1 < sizeof(c->layout))
                n++;
            if (n > 0)
                snprintf(c->layout, sizeof(c->layout), "%.*s", (int)n, lv);
        }
    }
    return true;
}

static void *armdeck_scan_worker(void *ud)
{
    App *app = ud;
    app->armdeck_update_count = 0;
    app->armdeck_update_scan_ok = false;
    app->armdeck_update_scan_rc = 0;
    app->armdeck_update_error[0] = '\0';
    char *out = xmalloc(65536);
    char *err = xmalloc(4096);
    out[0] = '\0';
    err[0] = '\0';
    int rc = 0;
    if (run_armdeck_helper("status", NULL, NULL, out, 65536, err, 4096, &rc) &&
        out[0]) {
        parse_armdeck_status(app, out);
    }
    char source[ARMDECK_UPDATE_PATH_MAX];
    snprintf(source, sizeof(source), "%s",
             app->armdeck_update_scan_source[0]
                 ? app->armdeck_update_scan_source : "auto");
    out[0] = '\0';
    err[0] = '\0';
    rc = 0;
    bool ran = run_armdeck_helper("check", source, NULL, out, 65536, err, 4096,
                                  &rc);
    app->armdeck_update_scan_rc = rc;
    if (!ran) {
        snprintf(app->armdeck_update_error, sizeof(app->armdeck_update_error),
                 "%s", err[0] ? err : "无法启动更新助手");
        app->armdeck_update_scan_ok = false;
    } else {
        int count = 0;
        char *copy = xstrdup(out);
        char *save = NULL;
        for (char *line = strtok_r(copy, "\n", &save); line;
             line = strtok_r(NULL, "\n", &save)) {
            ArmdeckUpdateCandidate c;
            if (!parse_candidate_line(line, &c)) continue;
            if (count < ARMDECK_UPDATE_MAX_CANDIDATES)
                app->armdeck_updates[count++] = c;
        }
        free(copy);
        /* Group candidates by update mode: incremental, boot, image. */
        for (int i = 1; i < count; i++) {
            ArmdeckUpdateCandidate key = app->armdeck_updates[i];
            int rank = 3;
            if (strcmp(key.mode, "armdecksys") == 0) rank = 0;
            else if (strcmp(key.mode, "esp") == 0) rank = 1;
            else if (strcmp(key.mode, "image") == 0) rank = 2;
            int j = i - 1;
            while (j >= 0) {
                int r2 = 3;
                if (strcmp(app->armdeck_updates[j].mode, "armdecksys") == 0) r2 = 0;
                else if (strcmp(app->armdeck_updates[j].mode, "esp") == 0) r2 = 1;
                else if (strcmp(app->armdeck_updates[j].mode, "image") == 0) r2 = 2;
                if (r2 <= rank) break;
                app->armdeck_updates[j + 1] = app->armdeck_updates[j];
                j--;
            }
            app->armdeck_updates[j + 1] = key;
        }
        app->armdeck_update_count = count;
        bool has_usable = false, has_up_to_date = false;
        bool has_error_candidate = false;
        const char *first_candidate_err = "";
        for (int i = 0; i < count; i++) {
            const ArmdeckUpdateCandidate *c = &app->armdeck_updates[i];
            if (c->up_to_date) {
                has_up_to_date = true;
            } else if (c->valid && !c->disabled) {
                has_usable = true;
            } else if (c->error[0] || c->online) {
                has_error_candidate = true;
                if (!first_candidate_err[0] && c->error[0])
                    first_candidate_err = c->error;
            }
        }
        bool empty_ok = (count == 0 && (rc == 0 || rc == 3));
        /* A local disabled/invalid candidate must not fail an otherwise
         * successful scan (for example online up_to_date + a disabled local
         * image).  Any usable or up-to-date result wins. */
        if (has_usable || has_up_to_date ||
            (!has_error_candidate && empty_ok)) {
            app->armdeck_update_scan_ok = true;
            app->armdeck_update_error[0] = '\0';
        } else {
            snprintf(app->armdeck_update_error,
                     sizeof(app->armdeck_update_error), "%s",
                     first_candidate_err[0] ? first_candidate_err
                                            : (err[0] ? err : "检查更新失败"));
            app->armdeck_update_scan_ok = false;
        }
    }
    free(out);
    free(err);
    __sync_synchronize();
    app->armdeck_update_scan_done = true;
    return NULL;
}

static void *armdeck_status_poll_worker(void *ud)
{
    App *app = ud;
    char *out = xmalloc(65536);
    char *err = xmalloc(4096);
    while (!app->armdeck_update_status_poll_stop &&
           app->armdeck_update_installing) {
        out[0] = '\0';
        err[0] = '\0';
        int rc = 0;
        if (run_armdeck_helper("status", NULL, NULL, out, 65536, err, 4096,
                               &rc) && out[0])
            parse_armdeck_status(app, out);
        for (int i = 0; i < 4; i++) {
            if (app->armdeck_update_status_poll_stop ||
                !app->armdeck_update_installing)
                break;
            usleep(100000);
        }
    }
    free(out);
    free(err);
    app->armdeck_update_status_poll_running = false;
    return NULL;
}

static void *armdeck_install_worker(void *ud)
{
    App *app = ud;
    char *out = xmalloc(65536);
    char *err = xmalloc(4096);
    out[0] = '\0';
    err[0] = '\0';
    int rc = 0;
    bool ran = false;
    char req_mode[32] = "", req_version[80] = "";
    snprintf(req_mode, sizeof(req_mode), "%s", app->armdeck_update_install_mode);
    snprintf(req_version, sizeof(req_version), "%s", app->armdeck_update_install_version);
    if (app->armdeck_update_install_online) {
        if ((req_mode[0] && !version_safe(req_mode)) ||
            (req_version[0] && !version_safe(req_version))) {
            snprintf(err, 4096, "%s", "无效的更新模式或版本号");
            rc = 2;
        } else {
            ran = run_armdeck_helper("install-online", req_mode, req_version,
                                     out, 65536, err, 4096, &rc);
        }
    } else {
        ran = run_armdeck_helper("install", app->armdeck_update_install_path,
                                 NULL, out, 65536, err, 4096, &rc);
    }
    bool ok = false;
    char mode[32] = "", version[80] = "", slot[16] = "", emsg[256] = "";
    char ipath[PATH_MAX] = "", isha[65] = "";
    long long isize = 0;
    bool downloaded = false, download_only = false, apply_enabled = false;
    int code = rc;
    bool reboot_required = false, requires_recovery = false;
    if (ran) {
        bool jb = false;
        if (json_get_bool(out, "ok", &jb)) ok = jb;
        json_get_string(out, "mode", mode, sizeof(mode));
        json_get_string(out, "version", version, sizeof(version));
        json_get_string(out, "target_slot", slot, sizeof(slot));
        json_get_string(out, "error", emsg, sizeof(emsg));
        json_get_string(out, "path", ipath, sizeof(ipath));
        json_get_string(out, "sha256", isha, sizeof(isha));
        json_get_ll(out, "size", &isize);
        json_get_bool(out, "downloaded", &downloaded);
        json_get_bool(out, "download_only", &download_only);
        json_get_bool(out, "apply_enabled", &apply_enabled);
        int jc = 0;
        if (json_get_int(out, "code", &jc)) code = jc;
        json_get_bool(out, "reboot_required", &reboot_required);
        json_get_bool(out, "requires_recovery", &requires_recovery);
        if (ok) {
            code = 0;
        } else {
            if (!emsg[0])
                snprintf(emsg, sizeof(emsg), "%s",
                         err[0] ? err : "无法安装更新");
            if (rc == 0 && code == 0) code = 9;
        }
    } else {
        snprintf(emsg, sizeof(emsg), "%s",
                 err[0] ? err : "无法启动更新助手");
        code = rc ? rc : 1;
    }
    /* Keep the requested mode/version when a failure response omits them. */
    if (!mode[0]) snprintf(mode, sizeof(mode), "%s", req_mode);
    if (!version[0]) snprintf(version, sizeof(version), "%s", req_version);
    app->armdeck_update_install_ok = ok;
    app->armdeck_update_install_code = code;
    snprintf(app->armdeck_update_install_msg,
             sizeof(app->armdeck_update_install_msg), "%s", emsg);
    snprintf(app->armdeck_update_install_mode,
             sizeof(app->armdeck_update_install_mode), "%s", mode);
    snprintf(app->armdeck_update_install_version,
             sizeof(app->armdeck_update_install_version), "%s", version);
    snprintf(app->armdeck_update_install_slot,
             sizeof(app->armdeck_update_install_slot), "%s", slot);
    app->armdeck_update_install_reboot_required = reboot_required;
    app->armdeck_update_install_requires_recovery = requires_recovery;
    app->armdeck_update_install_download_only = download_only;
    app->armdeck_update_install_apply_enabled = apply_enabled;
    app->armdeck_update_install_downloaded = downloaded;
    app->armdeck_update_install_size = isize;
    snprintf(app->armdeck_update_install_image_path,
             sizeof(app->armdeck_update_install_image_path), "%s", ipath);
    snprintf(app->armdeck_update_install_sha256,
             sizeof(app->armdeck_update_install_sha256), "%s", isha);
    if (ok) {
        out[0] = '\0';
        err[0] = '\0';
        rc = 0;
        if (run_armdeck_helper("status", NULL, NULL, out, 65536, err, 4096,
                               &rc) && out[0])
            parse_armdeck_status(app, out);
    }
    free(out);
    free(err);
    __sync_synchronize();
    app->armdeck_update_install_done = true;
    return NULL;
}

bool app_armdeck_update_available(void)
{
    return access(ARMDECK_UPDATE_BIN, X_OK) == 0;
}

int app_update_available_count(App *app)
{
    if (!app) return 0;
    int n = 0;
    for (int i = 0; i < app->update_component_count; i++) {
        UpdateComponent *c = &app->update_components[i];
        if (c->checked && c->has_update) n++;
    }
    return n;
}

int app_armdeck_valid_update_count(App *app)
{
    if (!app) return 0;
    int n = 0;
    for (int i = 0; i < app->armdeck_update_count; i++) {
        ArmdeckUpdateCandidate *c = &app->armdeck_updates[i];
        if (c->valid && !c->disabled) n++;
    }
    return n;
}

static int update_first_valid_armdeck_local(App *app)
{
    if (!app) return -1;
    for (int i = 0; i < app->armdeck_update_count; i++) {
        ArmdeckUpdateCandidate *c = &app->armdeck_updates[i];
        if (c->valid && !c->disabled && !c->up_to_date) return i;
    }
    return -1;
}

static bool armdeck_scan_begin(App *app, const char *source)
{
    const char *src = (source && *source) ? source : "auto";
    if (strlen(src) >= sizeof(app->armdeck_update_scan_source)) return false;
    snprintf(app->armdeck_update_scan_source,
             sizeof(app->armdeck_update_scan_source), "%s", src);
    app->armdeck_update_count = 0;
    app->armdeck_update_scanning = true;
    app->armdeck_update_scan_done = false;
    app->armdeck_update_scan_ok = false;
    app->armdeck_update_scan_rc = 0;
    app->armdeck_update_error[0] = '\0';
    pthread_t th;
    if (pthread_create(&th, NULL, armdeck_scan_worker, app) != 0) {
        app->armdeck_update_scanning = false;
        return false;
    }
    pthread_detach(th);
    return true;
}

void app_armdeck_update_scan_start(App *app, const char *source)
{
    if (!app) return;
    if (!app_armdeck_update_available()) {
        ui_toast(app, "未安装 ArmDeck 更新组件");
        return;
    }
    if (app->armdeck_update_scanning || app->armdeck_update_installing) {
        ui_toast(app, app->armdeck_update_installing ? "正在安装更新..."
                                                      : "正在检查更新...");
        return;
    }
    if (app->update_checking || app->update_installing) {
        ui_toast(app, "正在检查更新...");
        return;
    }
    if (!armdeck_scan_begin(app, source)) {
        ui_toast(app, "无法启动更新检查");
        return;
    }
    ui_toast(app, "正在检查更新...");
    if (app->screen == SCREEN_SETTINGS && app->modal == MODAL_NONE)
        app_rebuild(app);
}

void app_armdeck_update_install_start(App *app, const char *path,
                                      const char *mode, const char *version,
                                      bool online)
{
    if (!app) return;
    if ((!path || !*path) && !online) return;
    if (!app_armdeck_update_available()) {
        ui_toast(app, "未安装 ArmDeck 更新组件");
        return;
    }
    if (app->armdeck_update_installing || app->armdeck_update_scanning ||
        app->update_installing || app->update_checking) {
        ui_toast(app, "正在安装更新...");
        return;
    }
    if (path && strlen(path) >= sizeof(app->armdeck_update_install_path)) {
        ui_toast(app, "路径过长");
        return;
    }
    snprintf(app->armdeck_update_install_path,
             sizeof(app->armdeck_update_install_path), "%s",
             path ? path : "");
    app->armdeck_update_install_online = online;
    app->armdeck_update_installing = true;
    app->armdeck_update_install_done = false;
    app->armdeck_update_install_ok = false;
    app->armdeck_update_install_code = 0;
    app->armdeck_update_install_msg[0] = '\0';
    snprintf(app->armdeck_update_install_mode,
             sizeof(app->armdeck_update_install_mode), "%s",
             mode ? mode : "");
    snprintf(app->armdeck_update_install_version,
             sizeof(app->armdeck_update_install_version), "%s",
             version ? version : "");
    app->armdeck_update_install_slot[0] = '\0';
    app->armdeck_update_install_reboot_required = false;
    app->armdeck_update_install_requires_recovery = false;
    app->armdeck_update_install_download_only = false;
    app->armdeck_update_install_apply_enabled = false;
    app->armdeck_update_install_downloaded = false;
    app->armdeck_update_install_image_path[0] = '\0';
    app->armdeck_update_install_sha256[0] = '\0';
    app->armdeck_update_install_size = 0;
    app->armdeck_update_status_state[0] = '\0';
    app->armdeck_update_status_mode[0] = '\0';
    app->armdeck_update_status_version[0] = '\0';
    app->armdeck_update_status_message[0] = '\0';
    app->armdeck_update_status_error[0] = '\0';
    app->armdeck_update_status_source[0] = '\0';
    app->armdeck_update_status_progress = 0;
    app->armdeck_update_status_poll_stop = false;
    app->armdeck_update_status_poll_running = false;
    app->armdeck_update_status_thread_created = false;
    if (pthread_create(&app->armdeck_update_status_thread, NULL,
                       armdeck_status_poll_worker, app) == 0) {
        app->armdeck_update_status_poll_running = true;
        app->armdeck_update_status_thread_created = true;
    }
    pthread_t th;
    if (pthread_create(&th, NULL, armdeck_install_worker, app) != 0) {
        app->armdeck_update_installing = false;
        app->armdeck_update_status_poll_stop = true;
        if (app->armdeck_update_status_thread_created) {
            pthread_join(app->armdeck_update_status_thread, NULL);
            app->armdeck_update_status_thread_created = false;
        }
        ui_toast(app, "无法启动更新安装");
        return;
    }
    pthread_detach(th);
    ui_toast(app, online
        ? (strcmp(app->armdeck_update_install_mode, "image") == 0
               ? "正在下载整卡镜像（仅下载）..."
               : "正在准备在线更新...")
        : "正在准备更新...");
    if (app->screen == SCREEN_SETTINGS && app->modal == MODAL_NONE)
        app_rebuild(app);
}

void app_armdeck_update_reboot_start(App *app)
{
    if (!app) return;
    if (!app_armdeck_update_available()) {
        ui_toast(app, "未安装 ArmDeck 更新组件");
        return;
    }
    const bool root = geteuid() == 0;
    if (!root && access("/usr/bin/pkexec", X_OK) != 0) {
        ui_toast(app, "无法重启设备，请手动重启");
        return;
    }
    if (access(TAIJI_UPDATE_HELPER, X_OK) != 0) {
        ui_toast(app, "更新助手未安装，请先升级到包含在线更新的版本");
        return;
    }
    pid_t pid = fork();
    if (pid < 0) {
        ui_toast(app, "无法重启设备，请手动重启");
        return;
    }
    if (pid == 0) {
        setsid();
        int nullfd = open("/dev/null", O_RDWR | O_CLOEXEC);
        if (nullfd >= 0) {
            dup2(nullfd, STDIN_FILENO);
            dup2(nullfd, STDOUT_FILENO);
            dup2(nullfd, STDERR_FILENO);
            if (nullfd > 2) close(nullfd);
        }
        if (root)
            execl(TAIJI_UPDATE_HELPER, TAIJI_UPDATE_HELPER, "armdeck",
                  "reboot", (char *)NULL);
        else
            execl("/usr/bin/pkexec", "pkexec", TAIJI_UPDATE_HELPER, "armdeck",
                  "reboot", (char *)NULL);
        _exit(127);
    }
    ui_toast(app, "正在重启进入 Recovery…");
}

static const char *armdeck_exit_meaning(int code)
{
    switch (code) {
    case 0: return "成功";
    case 2: return "参数错误";
    case 3: return "未找到匹配的更新";
    case 4: return "校验失败";
    case 5: return "需要重启";
    case 6: return "需要 Recovery";
    case 7: return "参数/空间/整卡限制";
    case 8: return "忙碌";
    case 9: return "下载/IO 错误";
    default: return "未知错误";
    }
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
    if (app->armdeck_update_scanning || app->armdeck_update_installing) {
        ui_toast(app, app->armdeck_update_installing ? "正在安装更新..."
                                                      : "正在检查更新...");
        return;
    }
    if (app->update_checking || app->update_installing) {
        ui_toast(app, app->update_installing ? "正在安装更新..."
                                              : "正在检查更新...");
        return;
    }
    app->update_unified_check = true;
    app->update_unified_result_pending = false;
    app->update_unified_checked = false;
    app->update_checking = true;
    app->update_check_done = false;
    app->update_check_ok = false;
    app->update_error[0] = '\0';
    for (int i = 0; i < UPDATE_MAX_COMPONENTS; i++)
        memset(&app->update_components[i], 0, sizeof(app->update_components[i]));
    pthread_t th;
    if (pthread_create(&th, NULL, update_check_worker, app) != 0) {
        app->update_checking = false;
        app->update_unified_check = false;
        ui_toast(app, "无法启动更新检查");
        return;
    }
    pthread_detach(th);
    if (app_armdeck_update_available()) {
        if (!armdeck_scan_begin(app, "auto")) {
            /* Component check still runs; system row will offer a retry. */
            app->armdeck_update_scan_ok = false;
            snprintf(app->armdeck_update_error,
                     sizeof(app->armdeck_update_error), "无法启动系统更新检查");
        }
    }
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

void app_update_install_prompt(App *app)
{
    if (!app) return;
    char summary[1400];
    int checked = 0, failed = 0;
    int updates = update_build_summary(app, summary, sizeof(summary),
                                       &checked, &failed);
    if (updates <= 0) {
        ui_toast(app, "没有可安装的更新");
        return;
    }
    char prompt[160];
    tr_copy("是否从 GitHub Release 下载并安装上述更新？", prompt,
            sizeof(prompt));
    char body[1800];
    snprintf(body, sizeof(body), "%s\n%s", summary, prompt);
    char title[96];
    tr_copy("发现更新", title, sizeof(title));
    app_open_confirm(app, CONFIRM_UPDATE_INSTALL, 0, title, body);
}

static void update_unified_result(App *app)
{
    int comp = app_update_available_count(app);
    int sys = app_armdeck_valid_update_count(app);
    bool arm = app_armdeck_update_available();
    if (app->screen == SCREEN_SETTINGS && app->settings_cat == 5 &&
        app->modal == MODAL_NONE) {
        if (app->settings_submenu == CHOICE_UPDATE_CENTER) {
            app_rebuild(app);
            if (comp == 0 && sys == 0 && !arm) {
                if (app->update_check_ok)
                    ui_toast(app, "所有组件均为最新版本");
                else
                    ui_toast(app, app->update_error[0]
                                      ? app->update_error
                                      : "检查更新失败，请检查网络连接");
            } else if (comp > 0 || sys > 0) {
                char msg[96];
                snprintf(msg, sizeof(msg), "发现 %d 项可用更新", comp + sys);
                ui_toast(app, msg);
            }
            return;
        }
        if (app->settings_submenu < 0) {
            if (comp == 0 && sys == 0 && !arm) {
                if (app->update_check_ok)
                    ui_toast(app, "所有组件均为最新版本");
                else
                    ui_toast(app, app->update_error[0]
                                      ? app->update_error
                                      : "检查更新失败，请检查网络连接");
                app_rebuild(app);
            } else {
                app_settings_open_submenu(app, CHOICE_UPDATE_CENTER, "更新中心", 0);
            }
            return;
        }
    }
    if (comp > 0 || sys > 0) {
        char msg[96];
        snprintf(msg, sizeof(msg), "发现 %d 项可用更新", comp + sys);
        ui_toast(app, msg);
    } else if (app->update_check_ok) {
        ui_toast(app, "检查完成，所有组件均为最新版本");
    } else {
        ui_toast(app, app->update_error[0] ? app->update_error
                                           : "检查更新失败，请检查网络连接");
    }
}

void app_update_poll(App *app)
{
    if (!app) return;
    if (app->update_unified_check) {
        bool changed = false;
        if (app->armdeck_update_scanning && app->armdeck_update_scan_done) {
            __sync_synchronize();
            app->armdeck_update_scanning = false;
            app->armdeck_update_scan_done = false;
            changed = true;
        }
        if (app->update_checking && app->update_check_done) {
            __sync_synchronize();
            app->update_checking = false;
            app->update_check_done = false;
            changed = true;
        }
        if (!app->armdeck_update_scanning && !app->update_checking) {
            app->update_unified_check = false;
            app->update_unified_checked = true;
            app->update_unified_result_pending = true;
            changed = true;
        }
        if (changed && app->screen == SCREEN_SETTINGS && app->modal == MODAL_NONE)
            app_rebuild(app);
    }
    if (app->update_unified_result_pending) {
        if (app->modal != MODAL_NONE) return;
        app->update_unified_result_pending = false;
        update_unified_result(app);
        return;
    }
    if (app->armdeck_update_installing &&
        !app->armdeck_update_install_done &&
        app->screen == SCREEN_SETTINGS && app->modal == MODAL_NONE) {
        uint32_t now = lv_tick_get();
        if ((int32_t)(now - app->armdeck_update_ui_ms) >= 250) {
            app->armdeck_update_ui_ms = now;
            ui_update_settings(app);
        }
    }
    if (app->armdeck_update_scanning && app->armdeck_update_scan_done) {
        if (app->modal != MODAL_NONE) return;
        __sync_synchronize();
        app->armdeck_update_scanning = false;
        app->armdeck_update_scan_done = false;
        bool online_only =
            strcmp(app->armdeck_update_scan_source, "online") == 0;
        bool custom_source = app->armdeck_update_scan_source[0] &&
                             strcmp(app->armdeck_update_scan_source, "auto") != 0 &&
                             !online_only;
        if (app->screen == SCREEN_SETTINGS) app_rebuild(app);
        if (app->armdeck_update_scan_ok) {
            int valid_updates = app_armdeck_valid_update_count(app);
            bool has_up_to_date = false;
            for (int i = 0; i < app->armdeck_update_count; i++) {
                if (app->armdeck_updates[i].up_to_date) {
                    has_up_to_date = true;
                    break;
                }
            }
            if (valid_updates > 0 && custom_source) {
                /* A user-picked offline package goes straight to the
                 * install confirmation instead of another candidate list. */
                int vi = update_first_valid_armdeck_local(app);
                if (vi >= 0 && app->screen == SCREEN_SETTINGS &&
                    app->settings_cat == 5 && app->modal == MODAL_NONE)
                    app_armdeck_update_prompt_candidate(app, vi);
            } else if ((valid_updates > 0 || has_up_to_date) &&
                       app->armdeck_update_count > 0 &&
                       app->screen == SCREEN_SETTINGS &&
                       app->settings_cat == 5 && app->modal == MODAL_NONE) {
                app_settings_open_submenu(
                    app, CHOICE_ARMDECK_UPDATES,
                    online_only ? "选择在线更新" : "选择更新包", 0);
            } else if (custom_source) {
                const char *detail = app->armdeck_update_error;
                if (app->armdeck_update_count > 0 &&
                    app->armdeck_updates[0].error[0])
                    detail = app->armdeck_updates[0].error;
                char msg[400];
                snprintf(msg, sizeof(msg), "离线更新包不可用：%s",
                         detail[0] ? detail : "无法识别该文件或目录");
                ui_toast(app, msg);
            } else if (valid_updates == 0) {
                ui_toast(app, (online_only || has_up_to_date)
                                  ? "ArmDeck 系统已是最新版本"
                                  : "未找到可用的 ArmDeck 系统更新");
            }
        } else {
            char msg[384];
            snprintf(msg, sizeof(msg), "检查更新失败：%s",
                     app->armdeck_update_error[0]
                         ? app->armdeck_update_error
                         : "无法启动 armdeck-update");
            ui_toast(app, msg);
        }
        return;
    }
    if (app->armdeck_update_installing && app->armdeck_update_install_done) {
        if (app->modal != MODAL_NONE) return;
        __sync_synchronize();
        app->armdeck_update_installing = false;
        app->armdeck_update_install_done = false;
        app->armdeck_update_status_poll_stop = true;
        if (app->armdeck_update_status_thread_created) {
            pthread_join(app->armdeck_update_status_thread, NULL);
            app->armdeck_update_status_thread_created = false;
            app->armdeck_update_status_poll_running = false;
        }
        if (app->screen == SCREEN_SETTINGS) app_rebuild(app);
        bool was_online = app->armdeck_update_install_online;
        char sizebuf[32];
        armdeck_format_size(app->armdeck_update_install_size, sizebuf,
                            sizeof(sizebuf));
        /* Prefer explicit backend flags; an image manifest that is actually
         * staged for Recovery (download_only=false, requires_recovery=true)
         * must keep the normal Recovery prompt. */
        bool image_download = app->armdeck_update_install_download_only;
        if (!app->armdeck_update_install_ok) {
            char body[1400], tbody[1500], title[96];
            snprintf(body, sizeof(body),
                     "错误：%s\n退出码 %d：%s\n模式：%s\n%s：%s",
                     app->armdeck_update_install_msg[0]
                         ? app->armdeck_update_install_msg
                         : "无法安装更新",
                     app->armdeck_update_install_code,
                     armdeck_exit_meaning(app->armdeck_update_install_code),
                     app->armdeck_update_install_mode[0]
                         ? app->armdeck_update_install_mode
                         : "-",
                     was_online ? "包" : "路径",
                     app->armdeck_update_install_path[0]
                         ? app->armdeck_update_install_path
                         : "-");
            tr_copy(was_online ? "在线更新失败" : "离线更新失败", title,
                    sizeof(title));
            tr_copy(body, tbody, sizeof(tbody));
            app_open_confirm(app, CONFIRM_ARMDECK_UPDATE_INFO, 0, title, tbody);
        } else if (image_download) {
            char body[1400], tbody[1500], title[128];
            snprintf(body, sizeof(body),
                     "整卡镜像已下载并校验（仅下载，不会自动写入/清空设备）。\n\n"
                     "版本：%s\n文件：%s\n大小：%s\nSHA-256：%s\n\n"
                     "请通过 USB/电脑写卡工具将镜像写入存储卡；"
                     "太极不会自动重启或生成写卡请求。",
                     app->armdeck_update_install_version[0]
                         ? app->armdeck_update_install_version : "-",
                     app->armdeck_update_install_image_path[0]
                         ? app->armdeck_update_install_image_path : "-",
                     sizebuf,
                     app->armdeck_update_install_sha256[0]
                         ? app->armdeck_update_install_sha256 : "-");
            tr_copy("整卡镜像已下载（仅下载）", title, sizeof(title));
            tr_copy(body, tbody, sizeof(tbody));
            app_open_confirm(app, CONFIRM_ARMDECK_UPDATE_INFO, 0, title, tbody);
        } else if (app->armdeck_update_install_requires_recovery) {
            char body[900], tbody[1000], title[128];
            char slotline[64] = "";
            if (app->armdeck_update_install_slot[0])
                snprintf(slotline, sizeof(slotline), "\n目标槽位：%s",
                         app->armdeck_update_install_slot);
            snprintf(body, sizeof(body),
                     "%s\n模式：%s\n版本：%s%s\n\n"
                     "需要重启进入 Recovery 自动完成 A/B 写入与切槽。\n现在重启？",
                     was_online ? "已暂存 ArmDeck 系统在线更新。"
                                : "已暂存 ArmDeck 系统离线更新。",
                     app->armdeck_update_install_mode[0]
                         ? app->armdeck_update_install_mode
                         : "armdecksys",
                     app->armdeck_update_install_version[0]
                         ? app->armdeck_update_install_version
                         : "-",
                     slotline);
            tr_copy("需要重启进入 Recovery 自动更新", title, sizeof(title));
            tr_copy(body, tbody, sizeof(tbody));
            app_open_confirm(app, CONFIRM_ARMDECK_UPDATE_REBOOT, 0, title,
                             tbody);
        } else if (app->armdeck_update_install_reboot_required) {
            char body[700], tbody[800], title[96];
            snprintf(body, sizeof(body),
                     "%s\n模式：%s\n版本：%s\n\n"
                     "需要重启设备后生效，请手动重启。",
                     was_online ? "在线更新已完成。" : "离线更新已完成。",
                     app->armdeck_update_install_mode[0]
                         ? app->armdeck_update_install_mode
                         : "-",
                     app->armdeck_update_install_version[0]
                         ? app->armdeck_update_install_version
                         : "-");
            tr_copy("更新完成", title, sizeof(title));
            tr_copy(body, tbody, sizeof(tbody));
            app_open_confirm(app, CONFIRM_ARMDECK_UPDATE_INFO, 0, title, tbody);
        } else {
            char msg[360];
            snprintf(msg, sizeof(msg), "%s：%s (%s)",
                     was_online ? "在线更新完成" : "离线更新完成",
                     app->armdeck_update_install_version[0]
                         ? app->armdeck_update_install_version
                         : "-",
                     app->armdeck_update_install_mode[0]
                         ? app->armdeck_update_install_mode
                         : "-");
            ui_toast(app, msg);
        }
        return;
    }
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

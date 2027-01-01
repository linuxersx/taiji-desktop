// SPDX-License-Identifier: GPL-3.0-or-later
#define _GNU_SOURCE
#include "app.h"
#include "joystick_light.h"
#include "i18n.h"
#include "util.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define JL_BIN_PRIMARY "/usr/local/bin/armdeck-joystick-light"
#define JL_BIN_FALLBACK "/usr/bin/armdeck-joystick-light"

/* ── Minimal JSON reader (the CLI output is small and well-formed) ─────── */

typedef enum { JV_NULL, JV_BOOL, JV_NUM, JV_STR, JV_ARR, JV_OBJ } JvType;
typedef struct Jv Jv;
struct Jv {
    JvType type;
    double num;
    bool b;
    char *str;
    char **keys;
    Jv **vals;
    int count;
    int cap;
};

static void jv_free(Jv *v)
{
    if (!v) return;
    free(v->str);
    if (v->type == JV_ARR || v->type == JV_OBJ) {
        for (int i = 0; i < v->count; i++) {
            if (v->keys) free(v->keys[i]);
            jv_free(v->vals[i]);
        }
        free(v->keys);
        free(v->vals);
    }
    free(v);
}

static void jv_skip(const char **p)
{
    while (**p && (**p == ' ' || **p == '\t' || **p == '\r' || **p == '\n')) (*p)++;
}

static bool jv_push(Jv *v, char *key, Jv *child)
{
    if (v->count == v->cap) {
        int cap = v->cap ? v->cap * 2 : 8;
        v->vals = xrealloc(v->vals, (size_t)cap * sizeof(Jv *));
        if (v->type == JV_OBJ)
            v->keys = xrealloc(v->keys, (size_t)cap * sizeof(char *));
        v->cap = cap;
    }
    v->vals[v->count] = child;
    if (v->type == JV_OBJ) v->keys[v->count] = key;
    v->count++;
    return true;
}

static void jv_utf8(char **buf, size_t *len, size_t *cap, unsigned cp)
{
    char out[4];
    int n = 0;
    if (cp < 0x80) { out[n++] = (char)cp; }
    else if (cp < 0x800) {
        out[n++] = (char)(0xC0 | (cp >> 6));
        out[n++] = (char)(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out[n++] = (char)(0xE0 | (cp >> 12));
        out[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[n++] = (char)(0x80 | (cp & 0x3F));
    } else {
        out[n++] = (char)(0xF0 | (cp >> 18));
        out[n++] = (char)(0x80 | ((cp >> 12) & 0x3F));
        out[n++] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[n++] = (char)(0x80 | (cp & 0x3F));
    }
    for (int i = 0; i < n; i++) {
        if (*len + 1 >= *cap) {
            *cap = *cap ? *cap * 2 : 64;
            *buf = xrealloc(*buf, *cap);
        }
        (*buf)[(*len)++] = out[i];
    }
}

static char *jv_parse_string(const char **pp)
{
    const char *p = *pp;
    if (*p != '"') return NULL;
    p++;
    char *buf = NULL;
    size_t len = 0, cap = 0;
    while (*p && *p != '"') {
        unsigned char c = (unsigned char)*p++;
        unsigned cp = 0;
        if (c == '\\') {
            char e = *p++;
            if (!e) break;
            switch (e) {
            case 'n': c = '\n'; break;
            case 'r': c = '\r'; break;
            case 't': c = '\t'; break;
            case 'b': c = '\b'; break;
            case 'f': c = '\f'; break;
            case 'u': {
                for (int i = 0; i < 4; i++) {
                    if (!isxdigit((unsigned char)*p)) break;
                    cp = cp * 16u + (unsigned)(isdigit((unsigned char)*p) ? *p - '0'
                                              : (tolower((unsigned char)*p) - 'a' + 10));
                    p++;
                }
                if (cp >= 0xD800u && cp <= 0xDBFFu &&
                    p[0] == '\\' && p[1] == 'u') {
                    const char *q = p + 2;
                    unsigned lo = 0;
                    bool ok = true;
                    for (int i = 0; i < 4; i++) {
                        if (!isxdigit((unsigned char)q[i])) { ok = false; break; }
                        lo = lo * 16u + (unsigned)(isdigit((unsigned char)q[i])
                                                   ? q[i] - '0'
                                                   : (tolower((unsigned char)q[i]) - 'a' + 10));
                    }
                    if (ok && lo >= 0xDC00u && lo <= 0xDFFFu) {
                        cp = 0x10000u + ((cp - 0xD800u) << 10) + (lo - 0xDC00u);
                        p = q + 4;
                    }
                }
                jv_utf8(&buf, &len, &cap, cp);
                continue;
            }
            default: c = (unsigned char)e; break;
            }
        }
        if (len + 2 >= cap) {
            cap = cap ? cap * 2 : 64;
            buf = xrealloc(buf, cap);
        }
        buf[len++] = (char)c;
    }
    if (*p == '"') p++;
    if (!buf) buf = xmalloc(1);
    buf[len] = '\0';
    *pp = p;
    return buf;
}

static Jv *jv_parse_value(const char **pp);

static Jv *jv_parse_value(const char **pp)
{
    jv_skip(pp);
    const char *p = *pp;
    if (!*p) return NULL;
    Jv *v = calloc(1, sizeof(*v));
    if (!v) return NULL;
    if (*p == '{' || *p == '[') {
        bool obj = *p == '{';
        v->type = obj ? JV_OBJ : JV_ARR;
        p++;
        jv_skip(&p);
        if (*p == (obj ? '}' : ']')) { p++; *pp = p; return v; }
        for (;;) {
            jv_skip(&p);
            char *key = NULL;
            if (obj) {
                key = jv_parse_string(&p);
                if (!key) { jv_free(v); return NULL; }
                jv_skip(&p);
                if (*p == ':') p++;
            }
            Jv *child = jv_parse_value(&p);
            if (!child) { free(key); jv_free(v); return NULL; }
            jv_push(v, key, child);
            jv_skip(&p);
            if (*p == ',') { p++; continue; }
            if (*p == (obj ? '}' : ']')) { p++; break; }
            jv_free(v);
            return NULL;
        }
        *pp = p;
        return v;
    }
    if (*p == '"') {
        v->type = JV_STR;
        v->str = jv_parse_string(&p);
        if (!v->str) { jv_free(v); return NULL; }
        *pp = p;
        return v;
    }
    if (strncmp(p, "true", 4) == 0) {
        v->type = JV_BOOL; v->b = true; *pp = p + 4; return v;
    }
    if (strncmp(p, "false", 5) == 0) {
        v->type = JV_BOOL; v->b = false; *pp = p + 5; return v;
    }
    if (strncmp(p, "null", 4) == 0) {
        v->type = JV_NULL; *pp = p + 4; return v;
    }
    if (*p == '-' || isdigit((unsigned char)*p)) {
        char *end = NULL;
        v->type = JV_NUM;
        v->num = strtod(p, &end);
        if (end == p) { jv_free(v); return NULL; }
        *pp = end;
        return v;
    }
    jv_free(v);
    return NULL;
}

static Jv *jv_parse(const char *text)
{
    if (!text) return NULL;
    const char *p = text;
    Jv *v = jv_parse_value(&p);
    return v;
}

static const Jv *jv_get(const Jv *v, const char *key)
{
    if (!v || v->type != JV_OBJ || !key) return NULL;
    for (int i = 0; i < v->count; i++)
        if (v->keys[i] && strcmp(v->keys[i], key) == 0) return v->vals[i];
    return NULL;
}

static const char *jv_str(const Jv *v, const char *def)
{
    return (v && v->type == JV_STR && v->str) ? v->str : def;
}

static bool jv_bool(const Jv *v, bool def)
{
    return (v && v->type == JV_BOOL) ? v->b : def;
}

static double jv_num(const Jv *v, double def)
{
    return (v && v->type == JV_NUM) ? v->num : def;
}

/* CLI labels are either a plain string or {"zh": "...", "en": "..."}. */
static void jv_label_copy(const Jv *v, char *out, size_t n, const char *fallback)
{
    if (!out || n == 0) return;
    const char *s = NULL;
    if (v && v->type == JV_STR) s = v->str;
    else if (v && v->type == JV_OBJ) {
        if (i18n_language() == 1) s = jv_str(jv_get(v, "en"), NULL);
        if (!s) s = jv_str(jv_get(v, "zh"), NULL);
        if (!s) s = jv_str(jv_get(v, "en"), NULL);
    }
    snprintf(out, n, "%s", s ? s : (fallback ? fallback : ""));
}

/* ── Effect / parameter catalogue ──────────────────────────────────────── */

static const JlEffectInfo k_effects[] = {
    {"rainbow", "彩虹流动", "基础", "彩虹环流动", JL_PBIT(JL_PARAM_SPEED) | JL_PBIT(JL_PARAM_FPS)},
    {"breath", "单色呼吸", "基础", "单色呼吸", JL_PBIT(JL_PARAM_COLOR) | JL_PBIT(JL_PARAM_SPEED) | JL_PBIT(JL_PARAM_FPS) | JL_PBIT(JL_PARAM_MIN_BRIGHTNESS)},
    {"chase", "跑马灯", "基础", "追逐灯效", JL_PBIT(JL_PARAM_COLOR) | JL_PBIT(JL_PARAM_COLOR2) | JL_PBIT(JL_PARAM_SPEED) | JL_PBIT(JL_PARAM_FPS) | JL_PBIT(JL_PARAM_DIRECTION) | JL_PBIT(JL_PARAM_TAIL)},
    {"rainbow-breath", "彩虹呼吸", "基础", "彩虹 + 呼吸", JL_PBIT(JL_PARAM_SPEED) | JL_PBIT(JL_PARAM_FPS) | JL_PBIT(JL_PARAM_MIN_BRIGHTNESS) | JL_PBIT(JL_PARAM_BREATH_SPEED)},
    {"comet", "彗星拖尾", "基础", "彗星拖尾", JL_PBIT(JL_PARAM_COLOR) | JL_PBIT(JL_PARAM_COLOR2) | JL_PBIT(JL_PARAM_SPEED) | JL_PBIT(JL_PARAM_FPS) | JL_PBIT(JL_PARAM_DIRECTION) | JL_PBIT(JL_PARAM_TAIL)},
    {"idle", "待机呼吸", "基础", "低亮度慢呼吸待机", JL_PBIT(JL_PARAM_COLOR) | JL_PBIT(JL_PARAM_SPEED) | JL_PBIT(JL_PARAM_FPS) | JL_PBIT(JL_PARAM_MIN_BRIGHTNESS)},
    {"indicator", "提示闪烁", "基础", "临时提示闪烁", JL_PBIT(JL_PARAM_COLOR) | JL_PBIT(JL_PARAM_SPEED) | JL_PBIT(JL_PARAM_FPS) | JL_PBIT(JL_PARAM_MIN_BRIGHTNESS)},
    {"battery", "电量指示", "状态", "电量分段 + 充电呼吸", JL_PBIT(JL_PARAM_SPEED) | JL_PBIT(JL_PARAM_FPS)},
    {"temp", "温度指示", "状态", "温度颜色（绿→黄→红）", JL_PBIT(JL_PARAM_SPEED) | JL_PBIT(JL_PARAM_FPS) | JL_PBIT(JL_PARAM_TEMP_MIN) | JL_PBIT(JL_PARAM_TEMP_MAX)},
    {"fan", "风扇转速", "状态", "风扇转速旋转", JL_PBIT(JL_PARAM_SPEED) | JL_PBIT(JL_PARAM_FPS) | JL_PBIT(JL_PARAM_MIN_VALUE) | JL_PBIT(JL_PARAM_MAX_VALUE)},
    {"reactive", "摇杆反应", "交互", "左右摇杆方向反应，松手熄灭", JL_PBIT(JL_PARAM_COLOR) | JL_PBIT(JL_PARAM_FPS) | JL_PBIT(JL_PARAM_SPREAD) | JL_PBIT(JL_PARAM_COLOR_MODE)},
    {"button-pulse", "按键脉冲", "交互", "按键/摇杆/扳机触发闪烁", JL_PBIT(JL_PARAM_COLOR) | JL_PBIT(JL_PARAM_FPS) | JL_PBIT(JL_PARAM_PULSE_MS)},
    {"wave", "双色波浪", "扩展", "双色波浪渐变", JL_PBIT(JL_PARAM_COLOR) | JL_PBIT(JL_PARAM_COLOR2) | JL_PBIT(JL_PARAM_SPEED) | JL_PBIT(JL_PARAM_FPS)},
    {"spinner", "旋转加载", "扩展", "旋转加载环（带暗底）", JL_PBIT(JL_PARAM_COLOR) | JL_PBIT(JL_PARAM_SPEED) | JL_PBIT(JL_PARAM_FPS) | JL_PBIT(JL_PARAM_DIRECTION) | JL_PBIT(JL_PARAM_TAIL)},
    {"progress", "进度条", "扩展", "按比例填充进度环", JL_PBIT(JL_PARAM_COLOR) | JL_PBIT(JL_PARAM_SPEED) | JL_PBIT(JL_PARAM_FPS) | JL_PBIT(JL_PARAM_PROGRESS)},
    {"twinkle", "星点闪烁", "扩展", "星点闪烁", JL_PBIT(JL_PARAM_COLOR) | JL_PBIT(JL_PARAM_SPEED) | JL_PBIT(JL_PARAM_FPS)},
    {"fire", "火焰渐变", "扩展", "火焰渐变", JL_PBIT(JL_PARAM_SPEED) | JL_PBIT(JL_PARAM_FPS)},
    {"audio-reactive", "音频反应", "扩展", "需要系统播放音频，否则灯可能不亮", JL_PBIT(JL_PARAM_COLOR) | JL_PBIT(JL_PARAM_SPEED) | JL_PBIT(JL_PARAM_FPS)},
};

const JlEffectInfo *jl_effect_list(int *count)
{
    if (count) *count = (int)(sizeof(k_effects) / sizeof(k_effects[0]));
    return k_effects;
}

const JlEffectInfo *jl_effect_info(const char *name)
{
    if (!name) return NULL;
    for (size_t i = 0; i < sizeof(k_effects) / sizeof(k_effects[0]); i++)
        if (strcmp(k_effects[i].name, name) == 0) return &k_effects[i];
    return NULL;
}

const char *jl_param_label(int param)
{
    switch (param) {
    case JL_PARAM_SIDE: return "输出侧";
    case JL_PARAM_COLOR: return "主色";
    case JL_PARAM_COLOR2: return "辅色";
    case JL_PARAM_SPEED: return "速度";
    case JL_PARAM_FPS: return "刷新率 (FPS)";
    case JL_PARAM_DIRECTION: return "方向";
    case JL_PARAM_TAIL: return "拖尾长度";
    case JL_PARAM_MIN_BRIGHTNESS: return "最低亮度";
    case JL_PARAM_BREATH_SPEED: return "呼吸速度";
    case JL_PARAM_TEMP_MIN: return "低温阈值";
    case JL_PARAM_TEMP_MAX: return "高温阈值";
    case JL_PARAM_MIN_VALUE: return "转速下限";
    case JL_PARAM_MAX_VALUE: return "转速上限";
    case JL_PARAM_PULSE_MS: return "脉冲时长";
    case JL_PARAM_PROGRESS: return "进度";
    case JL_PARAM_SPREAD: return "相邻渐变";
    case JL_PARAM_COLOR_MODE: return "颜色模式";
    default: return "参数";
    }
}

static const char *const k_palette[] = {
    "#2be0d8", "#ffffff", "#ff0000", "#00ff00", "#0000ff",
    "#ffff00", "#ff00ff", "#ff8000", "#8000ff", "#00ffff"
};

const char *const *jl_color_palette(int *count)
{
    if (count) *count = (int)(sizeof(k_palette) / sizeof(k_palette[0]));
    return k_palette;
}

/* ── CLI runner ────────────────────────────────────────────────────────── */

static const char *jl_bin_path(void)
{
    const char *env = getenv("TAIJI_JOYSTICK_LIGHT_BIN");
    if (env && *env) return env;
    if (access(JL_BIN_PRIMARY, X_OK) == 0) return JL_BIN_PRIMARY;
    return JL_BIN_FALLBACK;
}

static bool jl_capture(App *app, const char *const *args, int n,
                       char *out, size_t out_cap, int *rc_out)
{
    if (out && out_cap) out[0] = '\0';
    if (rc_out) *rc_out = -1;
    const char *bin = jl_bin_path();
    if (access(bin, X_OK) != 0) {
        if (app) snprintf(app->jl.error, sizeof(app->jl.error),
                          "未找到摇杆灯后端 %s", bin);
        return false;
    }
    int outp[2] = {-1, -1}, errp[2] = {-1, -1};
    if (pipe(outp) != 0 || pipe(errp) != 0) {
        if (outp[0] >= 0) { close(outp[0]); close(outp[1]); }
        if (errp[0] >= 0) { close(errp[0]); close(errp[1]); }
        if (app) snprintf(app->jl.error, sizeof(app->jl.error), "无法创建管道");
        return false;
    }
    pid_t pid = fork();
    if (pid < 0) {
        close(outp[0]); close(outp[1]); close(errp[0]); close(errp[1]);
        if (app) snprintf(app->jl.error, sizeof(app->jl.error), "无法启动摇杆灯后端");
        return false;
    }
    if (pid == 0) {
        setsid();
        dup2(outp[1], STDOUT_FILENO);
        dup2(errp[1], STDERR_FILENO);
        close(outp[0]); close(outp[1]);
        close(errp[0]); close(errp[1]);
        int devnull = open("/dev/null", O_RDONLY | O_CLOEXEC);
        if (devnull >= 0) { dup2(devnull, STDIN_FILENO); if (devnull > 2) close(devnull); }
        char *argv[64];
        int k = 0;
        argv[k++] = (char *)bin;
        for (int i = 0; i < n && k < 61; i++) argv[k++] = (char *)args[i];
        argv[k++] = (char *)"--json";
        argv[k] = NULL;
        execv(bin, argv);
        _exit(127);
    }
    close(outp[1]); close(errp[1]);
    fcntl(outp[0], F_SETFL, fcntl(outp[0], F_GETFL, 0) | O_NONBLOCK);
    fcntl(errp[0], F_SETFL, fcntl(errp[0], F_GETFL, 0) | O_NONBLOCK);
    char *obuf = xmalloc(out_cap ? out_cap : 1);
    size_t olen = 0;
    if (out_cap) obuf[0] = '\0';
    char ebuf[512] = "";
    size_t elen = 0;
    int ofd = outp[0], efd = errp[0];
    struct timespec start;
    clock_gettime(CLOCK_MONOTONIC, &start);
    int status = 0;
    bool reaped = false;
    while (ofd >= 0 || efd >= 0) {
        struct pollfd pfds[2];
        int pn = 0;
        if (ofd >= 0) { pfds[pn].fd = ofd; pfds[pn].events = POLLIN | POLLHUP; pfds[pn].revents = 0; pn++; }
        if (efd >= 0) { pfds[pn].fd = efd; pfds[pn].events = POLLIN | POLLHUP; pfds[pn].revents = 0; pn++; }
        int pr = poll(pfds, (nfds_t)pn, 120);
        if (pr < 0 && errno != EINTR) break;
        for (int i = 0; i < pn; i++) {
            if (!(pfds[i].revents & (POLLIN | POLLHUP | POLLERR))) continue;
            char buf[4096];
            ssize_t r;
            while ((r = read(pfds[i].fd, buf, sizeof(buf))) > 0) {
                if (pfds[i].fd == ofd && out_cap > 1) {
                    size_t room = out_cap - 1 - olen;
                    size_t cp = (size_t)r < room ? (size_t)r : room;
                    memcpy(obuf + olen, buf, cp);
                    olen += cp;
                    obuf[olen] = '\0';
                } else if (pfds[i].fd == efd && elen + 1 < sizeof(ebuf)) {
                    size_t room = sizeof(ebuf) - 1 - elen;
                    size_t cp = (size_t)r < room ? (size_t)r : room;
                    memcpy(ebuf + elen, buf, cp);
                    elen += cp;
                    ebuf[elen] = '\0';
                }
            }
            if (r == 0 || (r < 0 && errno != EAGAIN && errno != EWOULDBLOCK && errno != EINTR)) {
                if (pfds[i].fd == ofd) { close(ofd); ofd = -1; }
                else { close(efd); efd = -1; }
            }
        }
        struct timespec now;
        clock_gettime(CLOCK_MONOTONIC, &now);
        long long ms = (now.tv_sec - start.tv_sec) * 1000LL +
                       (now.tv_nsec - start.tv_nsec) / 1000000LL;
        if (ms > 15000) {
            kill(-pid, SIGKILL);
            kill(pid, SIGKILL);
            break;
        }
    }
    if (ofd >= 0) close(ofd);
    if (efd >= 0) close(efd);
    if (!reaped) {
        while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
        reaped = true;
    }
    int code = WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    if (rc_out) *rc_out = code;
    if (out && out_cap) snprintf(out, out_cap, "%s", obuf);
    free(obuf);
    /* Keep the last stderr line for user-facing errors. */
    char *last = strrchr(ebuf, '\n');
    if (last && last[1]) last++;
    else last = ebuf;
    while (*last == '\n' || *last == ' ') last++;
    size_t ll = strlen(last);
    while (ll > 0 && (last[ll - 1] == '\n' || last[ll - 1] == '\r')) last[--ll] = '\0';
    if (code != 0) {
        const char *msg = NULL;
        Jv *j = jv_parse(obuf);
        if (j) {
            const Jv *ok = jv_get(j, "ok");
            if (ok && ok->type == JV_BOOL && !ok->b) {
                const char *e = jv_str(jv_get(j, "error"), NULL);
                if (e && *e) msg = e;
            }
        }
        if (app) {
            if (msg) snprintf(app->jl.error, sizeof(app->jl.error), "%s", msg);
            else if (*last) snprintf(app->jl.error, sizeof(app->jl.error), "%s", last);
            else snprintf(app->jl.error, sizeof(app->jl.error),
                          "摇杆灯后端操作失败（退出码 %d）", code);
        }
        jv_free(j);
        return false;
    }
    if (app) app->jl.error[0] = '\0';
    /* Even exit 0 can carry ok:false for some callers; normalise it here. */
    if (obuf[0]) {
        Jv *j = jv_parse(obuf);
        if (j) {
            const Jv *ok = jv_get(j, "ok");
            if (ok && ok->type == JV_BOOL && !ok->b) {
                const char *e = jv_str(jv_get(j, "error"), "操作失败");
                if (app) snprintf(app->jl.error, sizeof(app->jl.error), "%s", e);
                jv_free(j);
                return false;
            }
            jv_free(j);
        }
    }
    return true;
}

static bool jl_capture_json(App *app, const char *const *args, int n, Jv **out)
{
    char buf[262144];
    int rc = 0;
    if (!jl_capture(app, args, n, buf, sizeof(buf), &rc)) return false;
    Jv *j = jv_parse(buf);
    if (!j) {
        if (app) snprintf(app->jl.error, sizeof(app->jl.error),
                          "摇杆灯后端返回了无效 JSON");
        return false;
    }
    if (out) *out = j; else jv_free(j);
    return true;
}

static void jl_spawn_detached(const char *const *args, int n)
{
    const char *bin = jl_bin_path();
    if (access(bin, X_OK) != 0) return;
    pid_t pid = fork();
    if (pid < 0) return;
    if (pid > 0) {
        /* Reap the intermediate child so short-lived previews/identify
         * never leave zombies in the desktop process. */
        int st;
        while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {}
        return;
    }
    if (setsid() < 0) _exit(1);
    pid_t pid2 = fork();
    if (pid2 < 0) _exit(1);
    if (pid2 > 0) _exit(0);
    int devnull = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (devnull >= 0) {
        dup2(devnull, STDIN_FILENO);
        dup2(devnull, STDOUT_FILENO);
        dup2(devnull, STDERR_FILENO);
        if (devnull > 2) close(devnull);
    }
    char *argv[64];
    int k = 0;
    argv[k++] = (char *)bin;
    for (int i = 0; i < n && k < 61; i++) argv[k++] = (char *)args[i];
    argv[k++] = (char *)"--json";
    argv[k] = NULL;
    execv(bin, argv);
    _exit(127);
}

/* ── State parsing / refresh ───────────────────────────────────────────── */

static void jl_clear_caps(JoystickLight *jl)
{
    jl->side_count = 0;
    memset(jl->sides, 0, sizeof(jl->sides));
    jl->device_id[0] = '\0';
    jl->device_name[0] = '\0';
    jl->profile[0] = '\0';
    jl->any_on = false;
}

static void jl_parse_capabilities(JoystickLight *jl, const Jv *root)
{
    const Jv *dev = jv_get(root, "device");
    snprintf(jl->device_id, sizeof(jl->device_id), "%s",
             jv_str(jv_get(dev, "id"), ""));
    jv_label_copy(jv_get(dev, "name"), jl->device_name, sizeof(jl->device_name),
                  jl->device_id[0] ? jl->device_id : "摇杆灯");
    snprintf(jl->profile, sizeof(jl->profile), "%s",
             jv_str(jv_get(dev, "profile"), ""));
    const Jv *defs = jv_get(root, "defaults");
    if (defs) {
        snprintf(jl->default_color, sizeof(jl->default_color), "%s",
                 jv_str(jv_get(defs, "color"), "#2be0d8"));
        jl->default_brightness = (int)lround(jv_num(jv_get(defs, "brightness"), 50));
    }
    const Jv *sides = jv_get(root, "sides");
    jl->side_count = 0;
    if (!sides || sides->type != JV_OBJ) return;
    for (int i = 0; i < sides->count && jl->side_count < JL_MAX_SIDES; i++) {
        const Jv *s = sides->vals[i];
        if (!s || s->type != JV_OBJ) continue;
        JlSide *dst = &jl->sides[jl->side_count];
        memset(dst, 0, sizeof(*dst));
        snprintf(dst->id, sizeof(dst->id), "%s", sides->keys[i] ? sides->keys[i] : "");
        jv_label_copy(jv_get(s, "label"), dst->label, sizeof(dst->label), dst->id);
        const Jv *zones = jv_get(s, "zones");
        if (zones && zones->type == JV_ARR) {
            for (int z = 0; z < zones->count && dst->zone_count < JL_MAX_ZONES; z++) {
                const Jv *zo = zones->vals[z];
                if (!zo || zo->type != JV_OBJ) continue;
                JlZone *zz = &dst->zones[dst->zone_count];
                memset(zz, 0, sizeof(*zz));
                snprintf(zz->id, sizeof(zz->id), "%s", jv_str(jv_get(zo, "id"), ""));
                snprintf(zz->position, sizeof(zz->position), "%s",
                         jv_str(jv_get(zo, "position"), ""));
                jv_label_copy(jv_get(zo, "label"), zz->label, sizeof(zz->label),
                              zz->id);
                snprintf(zz->color, sizeof(zz->color), "#000000");
                dst->zone_count++;
            }
        }
        jl->side_count++;
    }
}

static JlSide *jl_find_side(App *app, const char *id)
{
    if (!app || !id) return NULL;
    for (int i = 0; i < app->jl.side_count; i++)
        if (strcmp(app->jl.sides[i].id, id) == 0) return &app->jl.sides[i];
    return NULL;
}

static JlZone *jl_find_zone(JlSide *side, const char *id)
{
    if (!side || !id) return NULL;
    for (int i = 0; i < side->zone_count; i++)
        if (strcmp(side->zones[i].id, id) == 0) return &side->zones[i];
    return NULL;
}

static void jl_parse_status(App *app, const Jv *root)
{
    app->jl.any_on = jv_bool(jv_get(root, "any_on"), false);
    const Jv *sides = jv_get(root, "sides");
    if (!sides || sides->type != JV_OBJ) return;
    for (int i = 0; i < sides->count; i++) {
        JlSide *side = jl_find_side(app, sides->keys[i]);
        if (!side) continue;
        const Jv *s = sides->vals[i];
        const Jv *zones = jv_get(s, "zones");
        if (!zones || zones->type != JV_ARR) continue;
        for (int z = 0; z < zones->count; z++) {
            const Jv *zo = zones->vals[z];
            if (!zo || zo->type != JV_OBJ) continue;
            JlZone *zz = jl_find_zone(side, jv_str(jv_get(zo, "id"), ""));
            if (!zz) continue;
            zz->on = jv_bool(jv_get(zo, "on"), false);
            const Jv *ch = jv_get(zo, "channels");
            zz->r = (int)lround(jv_num(jv_get(ch, "r"), 0));
            zz->g = (int)lround(jv_num(jv_get(ch, "g"), 0));
            zz->b = (int)lround(jv_num(jv_get(ch, "b"), 0));
            snprintf(zz->color, sizeof(zz->color), "%s",
                     jv_str(jv_get(zo, "color"), "#000000"));
        }
    }
}

static void jl_parse_presets(App *app, const Jv *root)
{
    app->jl.preset_count = 0;
    const Jv *arr = jv_get(root, "presets");
    if (!arr || arr->type != JV_ARR) { app->jl.presets_loaded = true; return; }
    const char *state_dir = getenv("ARMDECK_LIGHT_STATE_DIR");
    char user_prefix[PATH_MAX];
    if (state_dir && *state_dir)
        snprintf(user_prefix, sizeof(user_prefix), "%s/presets/", state_dir);
    else
        snprintf(user_prefix, sizeof(user_prefix),
                 "/var/lib/armdeck/joystick-light/presets/");
    for (int i = 0; i < arr->count && app->jl.preset_count < JL_MAX_PRESETS; i++) {
        const Jv *p = arr->vals[i];
        if (!p || p->type != JV_OBJ) continue;
        JlPreset *dst = &app->jl.presets[app->jl.preset_count];
        memset(dst, 0, sizeof(*dst));
        snprintf(dst->id, sizeof(dst->id), "%s", jv_str(jv_get(p, "id"), ""));
        if (!dst->id[0]) continue;
        jv_label_copy(jv_get(p, "name"), dst->name, sizeof(dst->name), dst->id);
        snprintf(dst->mode, sizeof(dst->mode), "%s", jv_str(jv_get(p, "mode"), "effect"));
        dst->enabled = jv_bool(jv_get(p, "enabled"), true);
        snprintf(dst->path, sizeof(dst->path), "%s", jv_str(jv_get(p, "path"), ""));
        dst->user = strncmp(dst->path, user_prefix, strlen(user_prefix)) == 0;
        dst->effect_brightness = NAN;
        dst->effect_speed = NAN;
        dst->effect_fps = NAN;
        dst->effect_tail = NAN;
        dst->effect_min_brightness = NAN;
        dst->effect_breath_speed = NAN;
        dst->effect_temp_min = NAN;
        dst->effect_temp_max = NAN;
        dst->effect_min_value = NAN;
        dst->effect_max_value = NAN;
        dst->effect_pulse_ms = NAN;
        dst->effect_progress = NAN;
        dst->effect_spread = NAN;
        const Jv *eff = jv_get(p, "effect");
        if (eff && eff->type == JV_OBJ) {
#define PARSE_STR(key, field) do { \
    const char *sv_ = jv_str(jv_get(eff, key), NULL); \
    if (sv_) snprintf(dst->field, sizeof(dst->field), "%s", sv_); \
} while (0)
#define PARSE_DBL(key, field) do { \
    const Jv *nv_ = jv_get(eff, key); \
    if (nv_ && nv_->type == JV_NUM) dst->field = nv_->num; \
} while (0)
            PARSE_STR("name", effect_name);
            PARSE_STR("color", effect_color);
            PARSE_STR("color2", effect_color2);
            PARSE_STR("direction", effect_direction);
            PARSE_STR("color_mode", effect_color_mode);
            PARSE_STR("side", effect_side);
            PARSE_DBL("brightness", effect_brightness);
            PARSE_DBL("speed", effect_speed);
            PARSE_DBL("fps", effect_fps);
            PARSE_DBL("tail", effect_tail);
            PARSE_DBL("min_brightness", effect_min_brightness);
            PARSE_DBL("breath_speed", effect_breath_speed);
            PARSE_DBL("temp_min", effect_temp_min);
            PARSE_DBL("temp_max", effect_temp_max);
            PARSE_DBL("min_value", effect_min_value);
            PARSE_DBL("max_value", effect_max_value);
            PARSE_DBL("pulse_ms", effect_pulse_ms);
            PARSE_DBL("progress", effect_progress);
            PARSE_DBL("spread", effect_spread);
#undef PARSE_STR
#undef PARSE_DBL
        }
        const Jv *psides = jv_get(p, "sides");
        if (psides && psides->type == JV_OBJ) {
            for (int si = 0; si < psides->count && !dst->has_static; si++) {
                const Jv *so = psides->vals[si];
                if (!so || so->type != JV_OBJ) continue;
                for (int zi = 0; zi < so->count; zi++) {
                    const Jv *zo = so->vals[zi];
                    if (!zo || zo->type != JV_OBJ) continue;
                    const char *col = jv_str(jv_get(zo, "color"), NULL);
                    const Jv *br = jv_get(zo, "brightness");
                    if (col && *col) {
                        snprintf(dst->static_color, sizeof(dst->static_color), "%s", col);
                        if (br && br->type == JV_NUM)
                            dst->static_brightness = (int)lround(br->num);
                        else
                            dst->static_brightness = 100;
                        dst->has_static = true;
                        break;
                    }
                }
            }
        }
        app->jl.preset_count++;
    }
    app->jl.presets_loaded = true;
}

void app_jl_init(App *app)
{
    if (!app) return;
    memset(&app->jl, 0, sizeof(app->jl));
}

static bool jl_refresh_capabilities(App *app)
{
    const char *args[] = {"capabilities"};
    Jv *root = NULL;
    app->jl.checked = true;
    app->jl.available = access(jl_bin_path(), X_OK) == 0;
    if (!app->jl.available) {
        app->jl.supported = false;
        snprintf(app->jl.error, sizeof(app->jl.error),
                 "当前设备不支持摇杆灯（未安装后端）");
        return false;
    }
    if (!jl_capture_json(app, args, 1, &root)) {
        app->jl.supported = false;
        return false;
    }
    jl_clear_caps(&app->jl);
    jl_parse_capabilities(&app->jl, root);
    jv_free(root);
    app->jl.supported = app->jl.side_count > 0;
    if (!app->jl.supported && !app->jl.error[0])
        snprintf(app->jl.error, sizeof(app->jl.error), "当前设备不支持摇杆灯");
    return app->jl.supported;
}

void app_jl_refresh_status(App *app)
{
    if (!app || !app->jl.supported) return;
    const char *args[] = {"status"};
    Jv *root = NULL;
    if (!jl_capture_json(app, args, 1, &root)) return;
    jl_parse_status(app, root);
    jv_free(root);
}

static void jl_copy_effect_json(App *app, const Jv *eff)
{
    if (!app || !eff || eff->type != JV_OBJ) return;
    const char *name = jv_str(jv_get(eff, "name"), NULL);
    if (name && *name && jl_effect_info(name))
        snprintf(app->config.jl_effect, sizeof(app->config.jl_effect), "%s", name);
    const char *side = jv_str(jv_get(eff, "side"), NULL);
    if (side) {
        if (strstr(side, "both") ||
            (strstr(side, "left") && strstr(side, "right")))
            snprintf(app->config.jl_side, sizeof(app->config.jl_side), "both");
        else if (strstr(side, "left"))
            snprintf(app->config.jl_side, sizeof(app->config.jl_side), "left");
        else if (strstr(side, "right"))
            snprintf(app->config.jl_side, sizeof(app->config.jl_side), "right");
    }
    const char *col = jv_str(jv_get(eff, "color"), NULL);
    if (col && *col) snprintf(app->config.jl_color, sizeof(app->config.jl_color), "%s", col);
    const char *col2 = jv_str(jv_get(eff, "color2"), NULL);
    if (col2 && *col2) snprintf(app->config.jl_color2, sizeof(app->config.jl_color2), "%s", col2);
    const char *dir = jv_str(jv_get(eff, "direction"), NULL);
    if (dir && *dir) snprintf(app->config.jl_direction, sizeof(app->config.jl_direction), "%s", dir);
    const Jv *v;
    if ((v = jv_get(eff, "brightness")) && v->type == JV_NUM) {
        int b = (int)lround(v->num);
        if (b >= 0 && b <= 100) app->config.jl_brightness = b;
    }
    if ((v = jv_get(eff, "speed")) && v->type == JV_NUM) app->config.jl_speed = v->num;
    if ((v = jv_get(eff, "fps")) && v->type == JV_NUM) {
        int fps = (int)lround(v->num);
        if (fps >= 1 && fps <= 100) app->config.jl_fps = fps;
    }
    if ((v = jv_get(eff, "tail")) && v->type == JV_NUM) app->config.jl_tail = v->num;
    if ((v = jv_get(eff, "min_brightness")) && v->type == JV_NUM)
        app->config.jl_min_brightness = (int)lround(v->num);
    if ((v = jv_get(eff, "breath_speed")) && v->type == JV_NUM)
        app->config.jl_breath_speed = v->num;
    if ((v = jv_get(eff, "temp_min")) && v->type == JV_NUM)
        app->config.jl_temp_min = v->num;
    if ((v = jv_get(eff, "temp_max")) && v->type == JV_NUM)
        app->config.jl_temp_max = v->num;
    if ((v = jv_get(eff, "min_value")) && v->type == JV_NUM)
        app->config.jl_min_value = v->num;
    if ((v = jv_get(eff, "max_value")) && v->type == JV_NUM)
        app->config.jl_max_value = v->num;
    if ((v = jv_get(eff, "pulse_ms")) && v->type == JV_NUM)
        app->config.jl_pulse_ms = (int)lround(v->num);
    if ((v = jv_get(eff, "progress")) && v->type == JV_NUM)
        app->config.jl_progress = (int)lround(v->num);
    if ((v = jv_get(eff, "spread")) && v->type == JV_NUM)
        app->config.jl_spread = v->num;
    const char *cm = jv_str(jv_get(eff, "color_mode"), NULL);
    if (cm && *cm) snprintf(app->config.jl_color_mode, sizeof(app->config.jl_color_mode), "%s", cm);
}

/* Seed the GUI's logical selections from the backend's own state/defaults
 * without writing anything back.  Only used until the user makes a choice. */
static void jl_sync_backend_defaults(App *app)
{
    if (!app || app->config.jl_user_configured) return;
    if (app->jl.default_color[0])
        snprintf(app->config.jl_color, sizeof(app->config.jl_color), "%s",
                 app->jl.default_color);
    if (app->jl.default_brightness >= 0 && app->jl.default_brightness <= 100)
        app->config.jl_brightness = app->jl.default_brightness;
    const char *base = getenv("ARMDECK_LIGHT_STATE_DIR");
    if (!base || !*base) base = "/var/lib/armdeck/joystick-light";
    char state_path[PATH_MAX];
    const char *id = app->jl.device_id;
    if (!id || !*id) id = "default";
    snprintf(state_path, sizeof(state_path), "%s/%s.json", base, id);
    char *data = read_file(state_path, NULL);
    Jv *root = NULL;
    if (data) {
        root = jv_parse(data);
        free(data);
    }
    if (root && root->type == JV_OBJ) {
        const char *mode = jv_str(jv_get(root, "mode"), NULL);
        if (mode && (strcmp(mode, "static") == 0 || strcmp(mode, "effect") == 0))
            snprintf(app->config.jl_mode, sizeof(app->config.jl_mode), "%s", mode);
        const Jv *sides = jv_get(root, "sides");
        if (sides && sides->type == JV_OBJ) {
            const Jv *selected_side = NULL;
            const char *scope_side = app->config.jl_scope_side;
            const char *scope_zone = app->config.jl_scope_zone;
            bool want_side = scope_side[0] && strcmp(scope_side, "both") != 0 &&
                             strcmp(scope_side, "all") != 0;
            if (want_side) {
                for (int i = 0; i < sides->count; i++)
                    if (sides->keys[i] && strcmp(sides->keys[i], scope_side) == 0) {
                        selected_side = sides->vals[i];
                        break;
                    }
            }
            if (!selected_side) {
                for (int i = 0; i < sides->count; i++) {
                    if (sides->vals[i] && sides->vals[i]->type == JV_OBJ) {
                        selected_side = sides->vals[i];
                        break;
                    }
                }
            }
            if (selected_side && selected_side->type == JV_OBJ) {
                const Jv *selected_zone = NULL;
                bool want_zone = scope_zone[0] && strcmp(scope_zone, "all") != 0;
                if (want_zone) {
                    for (int z = 0; z < selected_side->count; z++)
                        if (selected_side->keys[z] &&
                            strcmp(selected_side->keys[z], scope_zone) == 0) {
                            selected_zone = selected_side->vals[z];
                            break;
                        }
                }
                if (!selected_zone) {
                    for (int z = 0; z < selected_side->count; z++) {
                        if (selected_side->vals[z] &&
                            selected_side->vals[z]->type == JV_OBJ) {
                            selected_zone = selected_side->vals[z];
                            break;
                        }
                    }
                }
                if (selected_zone && selected_zone->type == JV_OBJ) {
                    const char *col = jv_str(jv_get(selected_zone, "color"), NULL);
                    if (col && *col)
                        snprintf(app->config.jl_color, sizeof(app->config.jl_color),
                                 "%s", col);
                    const Jv *br = jv_get(selected_zone, "brightness");
                    if (br && br->type == JV_NUM) {
                        int b = (int)lround(br->num);
                        if (b >= 0 && b <= 100) app->config.jl_brightness = b;
                    }
                }
            }
        }
        const Jv *eff = jv_get(root, "effect");
        if (eff) jl_copy_effect_json(app, eff);
        jv_free(root);
        return;
    }
    jv_free(root);
    /* No state file yet: read profile's default_preset (read-only). */
    if (app->jl.profile[0]) {
        char *pdata = read_file(app->jl.profile, NULL);
        Jv *prof = pdata ? jv_parse(pdata) : NULL;
        free(pdata);
        const char *preset_id = prof ? jv_str(jv_get(prof, "default_preset"), NULL) : NULL;
        char preset_id_copy[64] = "";
        if (preset_id && *preset_id)
            snprintf(preset_id_copy, sizeof(preset_id_copy), "%s", preset_id);
        jv_free(prof);
        if (preset_id_copy[0]) {
            for (int i = 0; i < app->jl.preset_count; i++) {
                if (strcmp(app->jl.presets[i].id, preset_id_copy) != 0) continue;
                if (app->jl.presets[i].path[0]) {
                    char *pp = read_file(app->jl.presets[i].path, NULL);
                    Jv *pj = pp ? jv_parse(pp) : NULL;
                    free(pp);
                    if (pj) {
                        const char *pmode = jv_str(jv_get(pj, "mode"), NULL);
                        if (pmode && (strcmp(pmode, "effect") == 0 || strcmp(pmode, "static") == 0))
                            snprintf(app->config.jl_mode, sizeof(app->config.jl_mode), "%s", pmode);
                        const Jv *peff = jv_get(pj, "effect");
                        if (peff) jl_copy_effect_json(app, peff);
                        jv_free(pj);
                    }
                } else if (app->jl.presets[i].effect_name[0]) {
                    snprintf(app->config.jl_effect, sizeof(app->config.jl_effect), "%s",
                             app->jl.presets[i].effect_name);
                }
                break;
            }
        }
    }
}

static void jl_refresh_presets(App *app)
{
    if (!app || !app->jl.supported) return;
    const char *args[] = {"preset", "list"};
    Jv *root = NULL;
    if (!jl_capture_json(app, args, 2, &root)) return;
    jl_parse_presets(app, root);
    jv_free(root);
}

static void jl_schedule_status(App *app)
{
    if (app) app->jl_refresh_at = lv_tick_get() + 600;
}

void app_jl_refresh(App *app, bool force)
{
    if (!app) return;
    if (!force && app->jl.checked && app->jl.supported) {
        app_jl_refresh_status(app);
        if (!app->config.jl_user_configured) {
            if (!app->jl.presets_loaded) jl_refresh_presets(app);
            jl_sync_backend_defaults(app);
        }
        return;
    }
    if (!jl_refresh_capabilities(app)) return;
    app_jl_refresh_status(app);
    jl_refresh_presets(app);
    jl_sync_backend_defaults(app);
}

/* ── Actions ───────────────────────────────────────────────────────────── */

static bool jl_apply_static_now(App *app, bool set_mode_static)
{
    if (!app || !app->jl.supported) return false;
    char side[32], zone[32];
    snprintf(side, sizeof(side), "%s",
             app->config.jl_scope_side[0] ? app->config.jl_scope_side : "both");
    snprintf(zone, sizeof(zone), "%s",
             app->config.jl_scope_zone[0] ? app->config.jl_scope_zone : "all");
    char bbuf[16];
    int b = app->config.jl_brightness;
    if (b < 0) b = 0;
    if (b > 100) b = 100;
    snprintf(bbuf, sizeof(bbuf), "%d", b);
    const char *args[] = {"set", "--side", side, "--zone", zone,
                          "--color", app->config.jl_color,
                          "--brightness", bbuf};
    char buf[4096];
    int rc = 0;
    if (!jl_capture(app, args, 9, buf, sizeof(buf), &rc)) return false;
    if (set_mode_static)
        snprintf(app->config.jl_mode, sizeof(app->config.jl_mode), "static");
    app->config.jl_user_configured = true;
    config_save(&app->config);
    app->jl.any_on = true;
    app->jl_bright_at = 0;
    jl_schedule_status(app);
    return true;
}

static int jl_build_effect_args(App *app, const char *const *extra, int en,
                                const char **argv, int cap);
static bool jl_apply_effect_now(App *app);
static bool jl_apply_effect_now(App *app)
{
    if (!app || !app->jl.supported) return false;
    const char *argv[96];
    int n = jl_build_effect_args(app, NULL, 0, argv, 96);
    if (n < 95) argv[n++] = "--persist";
    char buf[8192];
    int rc = 0;
    if (!jl_capture(app, argv, n, buf, sizeof(buf), &rc)) return false;
    if (!app->config.jl_effect[0])
        snprintf(app->config.jl_effect, sizeof(app->config.jl_effect), "rainbow");
    snprintf(app->config.jl_mode, sizeof(app->config.jl_mode), "effect");
    app->config.jl_user_configured = true;
    config_save(&app->config);
    app->jl.any_on = true;
    app->jl_bright_at = 0;
    jl_schedule_status(app);
    return true;
}

bool app_jl_toggle_power(App *app, bool on)
{
    if (!app || !app->jl.supported) return false;
    app->jl_bright_at = 0;
    if (!on) {
        const char *args[] = {"off"};
        char buf[4096];
        int rc = 0;
        if (!jl_capture(app, args, 1, buf, sizeof(buf), &rc)) return false;
        app->jl.any_on = false;
        jl_schedule_status(app);
        return true;
    }
    /* Turning on applies the GUI's current logical selection, including
     * changes made while the lights were off. */
    bool ok = strcmp(app->config.jl_mode, "effect") == 0
                  ? jl_apply_effect_now(app)
                  : jl_apply_static_now(app, false);
    if (!ok) return false;
    app->jl.any_on = true;
    jl_schedule_status(app);
    return true;
}

bool app_jl_apply_static(App *app, bool set_mode_static)
{
    if (!app || !app->jl.supported) return false;
    if (!app->jl.any_on) {
        if (set_mode_static)
            snprintf(app->config.jl_mode, sizeof(app->config.jl_mode), "static");
        app->config.jl_user_configured = true;
        config_save(&app->config);
        return true;
    }
    return jl_apply_static_now(app, set_mode_static);
}

static int jl_build_effect_args(App *app, const char *const *extra, int en,
                                const char **argv, int cap)
{
    int n = 0;
    const char *name = app->config.jl_effect[0] ? app->config.jl_effect : "rainbow";
    const JlEffectInfo *info = jl_effect_info(name);
    if (!info) name = "rainbow";
    char bbuf[16], fbuf[16], sbuf[32], tbuf[32], mbbuf[16],
         brbuf[32], tmin[32], tmax[32], vmin[32], vmax[32], pmbuf[16],
         prbuf[16], spbuf[32];
    int b = app->config.jl_brightness;
    if (b < 0) b = 0;
    if (b > 100) b = 100;
    snprintf(bbuf, sizeof(bbuf), "%d", b);
    snprintf(fbuf, sizeof(fbuf), "%d", app->config.jl_fps > 0 ? app->config.jl_fps : 25);
    snprintf(sbuf, sizeof(sbuf), "%.4g", app->config.jl_speed);
    snprintf(tbuf, sizeof(tbuf), "%.4g", app->config.jl_tail);
    snprintf(mbbuf, sizeof(mbbuf), "%d", app->config.jl_min_brightness);
    snprintf(brbuf, sizeof(brbuf), "%.4g", app->config.jl_breath_speed);
    snprintf(tmin, sizeof(tmin), "%.4g", app->config.jl_temp_min);
    snprintf(tmax, sizeof(tmax), "%.4g", app->config.jl_temp_max);
    snprintf(vmin, sizeof(vmin), "%.4g", app->config.jl_min_value);
    snprintf(vmax, sizeof(vmax), "%.4g", app->config.jl_max_value);
    snprintf(pmbuf, sizeof(pmbuf), "%d", app->config.jl_pulse_ms);
    snprintf(prbuf, sizeof(prbuf), "%d", app->config.jl_progress);
    snprintf(spbuf, sizeof(spbuf), "%.4g", app->config.jl_spread);
#define ADD(x) do { if (n < cap - 1) argv[n++] = (x); } while (0)
    ADD("effect");
    ADD(name);
    ADD("--side");
    ADD(app->config.jl_side[0] ? app->config.jl_side : "both");
    ADD("--brightness");
    ADD(bbuf);
    ADD("--fps");
    ADD(fbuf);
    if (app->config.jl_speed >= 0) { ADD("--speed"); ADD(sbuf); }
    if (strcasecmp(name, "reactive") == 0) {
        const char *cm = app->config.jl_color_mode;
        if (cm && strcmp(cm, "direction") == 0) {
            ADD("--color-mode");
            ADD("direction");
        } else {
            /* "auto" and "fixed" both honour the chosen main color. */
            ADD("--color-mode");
            ADD("fixed");
            if (app->config.jl_color[0]) {
                ADD("--color");
                ADD(app->config.jl_color);
            }
        }
        ADD("--spread");
        ADD(spbuf);
    } else {
        if ((info && (info->params & JL_PBIT(JL_PARAM_COLOR))) &&
            app->config.jl_color[0]) {
            ADD("--color");
            ADD(app->config.jl_color);
        }
        if ((info && (info->params & JL_PBIT(JL_PARAM_COLOR2))) &&
            app->config.jl_color2[0]) {
            ADD("--color2");
            ADD(app->config.jl_color2);
        }
        ADD("--direction");
        ADD(app->config.jl_direction[0] ? app->config.jl_direction : "cw");
        ADD("--tail");
        ADD(tbuf);
        ADD("--min-brightness");
        ADD(mbbuf);
        ADD("--breath-speed");
        ADD(brbuf);
        ADD("--temp-min");
        ADD(tmin);
        ADD("--temp-max");
        ADD(tmax);
        ADD("--min-value");
        ADD(vmin);
        ADD("--max-value");
        ADD(vmax);
        ADD("--pulse-ms");
        ADD(pmbuf);
        ADD("--progress");
        ADD(prbuf);
    }
    for (int i = 0; i < en; i++) ADD(extra[i]);
#undef ADD
    return n;
}

bool app_jl_apply_effect(App *app)
{
    if (!app || !app->jl.supported) return false;
    if (!app->jl.any_on) {
        /* Stay dark when off: remember the effect selection; turning the
         * lights back on will apply it. */
        snprintf(app->config.jl_mode, sizeof(app->config.jl_mode), "effect");
        app->config.jl_user_configured = true;
        config_save(&app->config);
        return true;
    }
    return jl_apply_effect_now(app);
}

void app_jl_preview_effect(App *app)
{
    if (!app || !app->jl.supported) return;
    const char *extra[] = {"--duration", "3"};
    const char *argv[96];
    int n = jl_build_effect_args(app, extra, 2, argv, 96);
    jl_spawn_detached(argv, n);
}

bool app_jl_set_effect_selection(App *app, const char *name)
{
    if (!app || !name) return false;
    const JlEffectInfo *info = jl_effect_info(name);
    if (!info) return false;
    snprintf(app->config.jl_effect, sizeof(app->config.jl_effect), "%s", name);
    app->config.jl_speed = 0.25;
    app->config.jl_tail = 1.0;
    app->config.jl_min_brightness = 0;
    app->config.jl_breath_speed = 0.2;
    app->config.jl_temp_min = 45.0;
    app->config.jl_temp_max = 80.0;
    app->config.jl_min_value = 0.0;
    app->config.jl_max_value = 5000.0;
    app->config.jl_pulse_ms = 250;
    app->config.jl_progress = 50;
    app->config.jl_spread = 1.0;
    snprintf(app->config.jl_direction, sizeof(app->config.jl_direction), "cw");
    snprintf(app->config.jl_color_mode, sizeof(app->config.jl_color_mode), "auto");
    if (strcmp(name, "breath") == 0) app->config.jl_speed = 0.3;
    else if (strcmp(name, "chase") == 0) { app->config.jl_speed = 0.6; app->config.jl_tail = 1.0; }
    else if (strcmp(name, "rainbow-breath") == 0) { app->config.jl_speed = 0.25; }
    else if (strcmp(name, "comet") == 0) { app->config.jl_speed = 0.6; app->config.jl_tail = 3.0; }
    else if (strcmp(name, "idle") == 0) { app->config.jl_speed = 0.1; }
    else if (strcmp(name, "indicator") == 0) app->config.jl_speed = 2.0;
    else if (strcmp(name, "battery") == 0) app->config.jl_speed = 0.5;
    else if (strcmp(name, "temp") == 0) app->config.jl_speed = 0;
    else if (strcmp(name, "fan") == 0) app->config.jl_speed = 0.8;
    else if (strcmp(name, "reactive") == 0) app->config.jl_speed = 0;
    else if (strcmp(name, "button-pulse") == 0) app->config.jl_speed = 0;
    else if (strcmp(name, "wave") == 0) app->config.jl_speed = 0.35;
    else if (strcmp(name, "spinner") == 0) { app->config.jl_speed = 0.9; app->config.jl_tail = 1.5; }
    else if (strcmp(name, "progress") == 0) app->config.jl_speed = 0;
    else if (strcmp(name, "twinkle") == 0) app->config.jl_speed = 0.8;
    else if (strcmp(name, "fire") == 0) app->config.jl_speed = 0.8;
    else if (strcmp(name, "audio-reactive") == 0) app->config.jl_speed = 0;
    app->config.jl_user_configured = true;
    config_save(&app->config);
    return true;
}

static bool jl_profile_default_preset(App *app, char *out, size_t n)
{
    if (!out || n == 0) return false;
    out[0] = '\0';
    if (!app || !app->jl.profile[0]) return false;
    char *pdata = read_file(app->jl.profile, NULL);
    if (!pdata) return false;
    Jv *prof = jv_parse(pdata);
    free(pdata);
    const char *preset = prof ? jv_str(jv_get(prof, "default_preset"), NULL) : NULL;
    if (preset && *preset) snprintf(out, n, "%s", preset);
    jv_free(prof);
    return out[0] != '\0';
}

bool app_jl_reset(App *app)
{
    if (!app || !app->jl.supported) return false;
    snprintf(app->config.jl_scope_side, sizeof(app->config.jl_scope_side), "both");
    snprintf(app->config.jl_scope_zone, sizeof(app->config.jl_scope_zone), "all");
    char preset[64];
    char buf[4096];
    int rc = 0;
    bool has_preset = jl_profile_default_preset(app, preset, sizeof(preset));
    const char *rargs[] = {"reset"};
    if (!jl_capture(app, rargs, 1, buf, sizeof(buf), &rc)) return false;
    if (has_preset) {
        /* First restore profile default sides (reset), then apply the
         * profile default_preset (e.g. rainbow @ 30%) to match first boot. */
        const char *pargs[] = {"preset", "apply", preset};
        if (jl_capture(app, pargs, 3, buf, sizeof(buf), &rc)) {
            app->config.jl_user_configured = false;
            jl_sync_backend_defaults(app);
            config_save(&app->config);
            app->jl.any_on = true;
            app->jl_bright_at = 0;
            jl_schedule_status(app);
            jl_refresh_presets(app);
            return true;
        }
    }
    snprintf(app->config.jl_color, sizeof(app->config.jl_color), "%s",
             app->jl.default_color[0] ? app->jl.default_color : "#2be0d8");
    app->config.jl_brightness = app->jl.default_brightness > 0
                                    ? app->jl.default_brightness : 50;
    snprintf(app->config.jl_mode, sizeof(app->config.jl_mode), "static");
    snprintf(app->config.jl_side, sizeof(app->config.jl_side), "both");
    snprintf(app->config.jl_effect, sizeof(app->config.jl_effect), "rainbow");
    app->config.jl_user_configured = false;
    config_save(&app->config);
    app->jl.any_on = true;
    jl_schedule_status(app);
    return true;
}

void app_jl_identify(App *app)
{
    if (!app || !app->jl.supported) return;
    const char *args[] = {"identify", "--side", "both", "--duration", "0.7",
                          "--color", "#ffffff", "--brightness", "100"};
    jl_spawn_detached(args, 9);
}

bool app_jl_validate(App *app, char *out, size_t out_size)
{
    if (app && !app->jl.available)
        app->jl.available = access(jl_bin_path(), X_OK) == 0;
    const char *args[] = {"validate"};
    Jv *root = NULL;
    if (!jl_capture_json(app, args, 1, &root)) {
        if (out && out_size)
            snprintf(out, out_size, "%s",
                     app && app->jl.error[0] ? app->jl.error : "profile 校验失败");
        return false;
    }
    bool ok = jv_bool(jv_get(root, "ok"), false);
    int count = (int)lround(jv_num(jv_get(root, "count"), 0));
    if (out && out_size) {
        if (ok) {
            snprintf(out, out_size, "配置校验通过（%d 个 profile）", count);
        } else {
            const char *detail = NULL;
            const Jv *arr = jv_get(root, "profiles");
            if (arr && arr->type == JV_ARR) {
                for (int i = 0; i < arr->count; i++) {
                    const Jv *p = arr->vals[i];
                    if (jv_bool(jv_get(p, "ok"), true)) continue;
                    detail = jv_str(jv_get(p, "error"), NULL);
                    if (detail && *detail) break;
                }
            }
            snprintf(out, out_size, "配置校验失败：%s",
                     detail && *detail ? detail : "存在无效 profile");
        }
    }
    jv_free(root);
    return ok;
}

bool app_jl_preset_apply(App *app, const char *id)
{
    if (!app || !id || !*id || !app->jl.supported) return false;
    const char *args[] = {"preset", "apply", id};
    char buf[16384];
    int rc = 0;
    if (!jl_capture(app, args, 3, buf, sizeof(buf), &rc)) return false;
    Jv *root = jv_parse(buf);
    const char *mode = root ? jv_str(jv_get(root, "mode"), NULL) : NULL;
    bool enabled = root ? jv_bool(jv_get(root, "enabled"), true) : true;
    const JlPreset *preset = NULL;
    for (int i = 0; i < app->jl.preset_count; i++)
        if (strcmp(app->jl.presets[i].id, id) == 0) { preset = &app->jl.presets[i]; break; }
    if (!mode && preset) mode = preset->mode;
    if (mode && strcmp(mode, "off") == 0) {
        snprintf(app->config.jl_mode, sizeof(app->config.jl_mode), "static");
        enabled = false;
    } else if (mode && strcmp(mode, "static") == 0) {
        snprintf(app->config.jl_mode, sizeof(app->config.jl_mode), "static");
        if (preset && preset->has_static) {
            if (preset->static_color[0])
                snprintf(app->config.jl_color, sizeof(app->config.jl_color), "%s",
                         preset->static_color);
            if (preset->static_brightness >= 0 && preset->static_brightness <= 100)
                app->config.jl_brightness = preset->static_brightness;
        }
    } else {
        if (preset && preset->effect_name[0] &&
            jl_effect_info(preset->effect_name)) {
            app_jl_set_effect_selection(app, preset->effect_name);
        }
        snprintf(app->config.jl_mode, sizeof(app->config.jl_mode), "effect");
        if (preset) {
            if (preset->effect_color[0])
                snprintf(app->config.jl_color, sizeof(app->config.jl_color), "%s",
                         preset->effect_color);
            if (preset->effect_color2[0])
                snprintf(app->config.jl_color2, sizeof(app->config.jl_color2), "%s",
                         preset->effect_color2);
            if (preset->effect_direction[0])
                snprintf(app->config.jl_direction, sizeof(app->config.jl_direction),
                         "%s", preset->effect_direction);
            if (preset->effect_color_mode[0])
                snprintf(app->config.jl_color_mode, sizeof(app->config.jl_color_mode),
                         "%s", preset->effect_color_mode);
            if (preset->effect_side[0]) {
                if (strstr(preset->effect_side, "both") ||
                    (strstr(preset->effect_side, "left") &&
                     strstr(preset->effect_side, "right")))
                    snprintf(app->config.jl_side, sizeof(app->config.jl_side), "both");
                else if (strstr(preset->effect_side, "left"))
                    snprintf(app->config.jl_side, sizeof(app->config.jl_side), "left");
                else if (strstr(preset->effect_side, "right"))
                    snprintf(app->config.jl_side, sizeof(app->config.jl_side), "right");
            }
            if (!isnan(preset->effect_brightness)) {
                int b = (int)lround(preset->effect_brightness);
                if (b >= 0 && b <= 100) app->config.jl_brightness = b;
            }
            if (!isnan(preset->effect_speed)) app->config.jl_speed = preset->effect_speed;
            if (!isnan(preset->effect_fps)) {
                int fps = (int)lround(preset->effect_fps);
                if (fps >= 1 && fps <= 100) app->config.jl_fps = fps;
            }
            if (!isnan(preset->effect_tail)) app->config.jl_tail = preset->effect_tail;
            if (!isnan(preset->effect_min_brightness)) {
                int mb = (int)lround(preset->effect_min_brightness);
                if (mb >= 0 && mb <= 100) app->config.jl_min_brightness = mb;
            }
            if (!isnan(preset->effect_breath_speed))
                app->config.jl_breath_speed = preset->effect_breath_speed;
            if (!isnan(preset->effect_temp_min))
                app->config.jl_temp_min = preset->effect_temp_min;
            if (!isnan(preset->effect_temp_max))
                app->config.jl_temp_max = preset->effect_temp_max;
            if (!isnan(preset->effect_min_value))
                app->config.jl_min_value = preset->effect_min_value;
            if (!isnan(preset->effect_max_value))
                app->config.jl_max_value = preset->effect_max_value;
            if (!isnan(preset->effect_pulse_ms)) {
                int pm = (int)lround(preset->effect_pulse_ms);
                if (pm >= 1 && pm <= 5000) app->config.jl_pulse_ms = pm;
            }
            if (!isnan(preset->effect_progress)) {
                int pr = (int)lround(preset->effect_progress);
                if (pr >= 0 && pr <= 100) app->config.jl_progress = pr;
            }
            if (!isnan(preset->effect_spread))
                app->config.jl_spread = preset->effect_spread;
        }
    }
    jv_free(root);
    app->config.jl_user_configured = true;
    config_save(&app->config);
    app->jl.any_on = enabled;
    app->jl_bright_at = 0;
    jl_schedule_status(app);
    jl_refresh_presets(app);
    return true;
}

bool app_jl_preset_save(App *app, const char *name)
{
    if (!app || !name || !*name || !app->jl.supported) return false;
    for (const char *p = name; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (!isalnum(c) && c != '.' && c != '_' && c != '-') {
            snprintf(app->jl.error, sizeof(app->jl.error),
                     "预设名称只允许字母、数字、点、下划线和短横线");
            return false;
        }
    }
    /* Backend preset save snapshots its current state.  Apply the GUI's
     * pending selection first so unsaved parameter edits are included. */
    bool was_off = !app->jl.any_on;
    bool applied = strcmp(app->config.jl_mode, "effect") == 0
                       ? jl_apply_effect_now(app)
                       : jl_apply_static_now(app, true);
    if (!applied) return false;
    const char *args[] = {"preset", "save", name};
    char buf[8192];
    int rc = 0;
    bool ok = jl_capture(app, args, 3, buf, sizeof(buf), &rc);
    if (ok && was_off) {
        const char *off_args[] = {"off"};
        char obuf[4096];
        int orc = 0;
        if (jl_capture(app, off_args, 1, obuf, sizeof(obuf), &orc)) {
            app->jl.any_on = false;
            jl_schedule_status(app);
        }
    }
    if (!ok) return false;
    jl_refresh_presets(app);
    return true;
}

bool app_jl_preset_delete(App *app, const char *name)
{
    if (!app || !name || !*name || !app->jl.supported) return false;
    const char *args[] = {"preset", "delete", name};
    char buf[8192];
    int rc = 0;
    if (!jl_capture(app, args, 3, buf, sizeof(buf), &rc)) return false;
    jl_refresh_presets(app);
    return true;
}

bool app_jl_set_color(App *app, int target, const char *color)
{
    if (!app || !color) return false;
    char tmp[32];
    snprintf(tmp, sizeof(tmp), "%s", color);
    char *v = str_trim(tmp);
    if (!*v) {
        snprintf(app->jl.error, sizeof(app->jl.error), "颜色不能为空");
        return false;
    }
    for (const char *p = v; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (!(isalnum(c) || c == '#' || c == ',' || c == '.' || c == '+' || c == '-')) {
            snprintf(app->jl.error, sizeof(app->jl.error),
                     "颜色格式示例：#RRGGBB、RRGGBB、r,g,b 或颜色名");
            return false;
        }
    }
    if (target == 0) {
        char old[sizeof(app->config.jl_color)];
        snprintf(old, sizeof(old), "%s", app->config.jl_color);
        char old_mode[sizeof(app->config.jl_mode)];
        snprintf(old_mode, sizeof(old_mode), "%s", app->config.jl_mode);
        snprintf(app->config.jl_color, sizeof(app->config.jl_color), "%s", v);
        snprintf(app->config.jl_mode, sizeof(app->config.jl_mode), "static");
        if (app->jl.supported && app->jl.any_on &&
            !app_jl_apply_static(app, true)) {
            snprintf(app->config.jl_color, sizeof(app->config.jl_color), "%s", old);
            snprintf(app->config.jl_mode, sizeof(app->config.jl_mode), "%s", old_mode);
            return false;
        }
        app->config.jl_user_configured = true;
        config_save(&app->config);
        return true;
    }
    if (target == 1) {
        snprintf(app->config.jl_color, sizeof(app->config.jl_color), "%s", v);
        app->config.jl_user_configured = true;
        config_save(&app->config);
        return true;
    }
    snprintf(app->config.jl_color2, sizeof(app->config.jl_color2), "%s", v);
    app->config.jl_user_configured = true;
    config_save(&app->config);
    return true;
}

bool app_jl_set_numeric(App *app, int param, const char *text)
{
    if (!app || !text) return false;
    char tmp[64];
    snprintf(tmp, sizeof(tmp), "%s", text);
    char *raw = str_trim(tmp);
    if (!*raw) {
        snprintf(app->jl.error, sizeof(app->jl.error), "数值不能为空");
        return false;
    }
    char *end = NULL;
    double v = strtod(raw, &end);
    if (!end || end == raw || *end) {
        snprintf(app->jl.error, sizeof(app->jl.error), "请输入有效数字");
        return false;
    }
    switch (param) {
    case JL_PARAM_SPEED:
        if (v < 0 || v > 20) {
            snprintf(app->jl.error, sizeof(app->jl.error), "速度范围应为 0..20");
            return false;
        }
        app->config.jl_speed = v;
        break;
    case JL_PARAM_FPS:
        if (v < 1 || v > 100 || fabs(v - round(v)) > 0.0001) {
            snprintf(app->jl.error, sizeof(app->jl.error), "FPS 范围应为 1..100 的整数");
            return false;
        }
        app->config.jl_fps = (int)lround(v);
        break;
    case JL_PARAM_TAIL:
        if (v <= 0 || v > 20) {
            snprintf(app->jl.error, sizeof(app->jl.error), "拖尾长度范围应为 0..20");
            return false;
        }
        app->config.jl_tail = v;
        break;
    case JL_PARAM_MIN_BRIGHTNESS:
        if (v < 0 || v > 100) {
            snprintf(app->jl.error, sizeof(app->jl.error), "最低亮度范围应为 0..100");
            return false;
        }
        app->config.jl_min_brightness = (int)lround(v);
        break;
    case JL_PARAM_BREATH_SPEED:
        if (v < 0 || v > 20) {
            snprintf(app->jl.error, sizeof(app->jl.error), "呼吸速度范围应为 0..20");
            return false;
        }
        app->config.jl_breath_speed = v;
        break;
    case JL_PARAM_TEMP_MIN:
        if (v < -40 || v > 150) {
            snprintf(app->jl.error, sizeof(app->jl.error), "温度范围应为 -40..150℃");
            return false;
        }
        if (v >= app->config.jl_temp_max) {
            snprintf(app->jl.error, sizeof(app->jl.error), "低温阈值必须小于高温阈值");
            return false;
        }
        app->config.jl_temp_min = v;
        break;
    case JL_PARAM_TEMP_MAX:
        if (v < -40 || v > 150) {
            snprintf(app->jl.error, sizeof(app->jl.error), "温度范围应为 -40..150℃");
            return false;
        }
        if (v <= app->config.jl_temp_min) {
            snprintf(app->jl.error, sizeof(app->jl.error), "高温阈值必须大于低温阈值");
            return false;
        }
        app->config.jl_temp_max = v;
        break;
    case JL_PARAM_MIN_VALUE:
        if (v < 0 || v > 100000) {
            snprintf(app->jl.error, sizeof(app->jl.error), "转速范围无效");
            return false;
        }
        if (v >= app->config.jl_max_value) {
            snprintf(app->jl.error, sizeof(app->jl.error), "转速下限必须小于上限");
            return false;
        }
        app->config.jl_min_value = v;
        break;
    case JL_PARAM_MAX_VALUE:
        if (v < 0 || v > 100000) {
            snprintf(app->jl.error, sizeof(app->jl.error), "转速范围无效");
            return false;
        }
        if (v <= app->config.jl_min_value) {
            snprintf(app->jl.error, sizeof(app->jl.error), "转速上限必须大于下限");
            return false;
        }
        app->config.jl_max_value = v;
        break;
    case JL_PARAM_PULSE_MS:
        if (v < 1 || v > 5000 || fabs(v - round(v)) > 0.0001) {
            snprintf(app->jl.error, sizeof(app->jl.error), "脉冲时长范围应为 1..5000 ms");
            return false;
        }
        app->config.jl_pulse_ms = (int)lround(v);
        break;
    case JL_PARAM_PROGRESS:
        if (v < 0 || v > 100 || fabs(v - round(v)) > 0.0001) {
            snprintf(app->jl.error, sizeof(app->jl.error), "进度范围应为 0..100");
            return false;
        }
        app->config.jl_progress = (int)lround(v);
        break;
    case JL_PARAM_SPREAD:
        if (v < 0 || v > 10) {
            snprintf(app->jl.error, sizeof(app->jl.error), "相邻渐变范围应为 0..10");
            return false;
        }
        app->config.jl_spread = v;
        break;
    default:
        return false;
    }
    app->config.jl_user_configured = true;
    config_save(&app->config);
    return true;
}

bool app_jl_set_brightness(App *app, int value)
{
    if (!app) return false;
    if (value < 0) value = 0;
    if (value > 100) value = 100;
    if (value == app->config.jl_brightness) return true;
    app->config.jl_brightness = value;
    app->config.jl_user_configured = true;
    config_save(&app->config);
    if (!app->jl.supported || !app->jl.any_on) return true;
    /* Coalesce slider / rapid +/- changes into one backend call. */
    app->jl_bright_at = lv_tick_get() + 250;
    return true;
}

void app_jl_brightness_poll(App *app)
{
    if (!app || !app->jl_bright_at) return;
    if ((int32_t)(lv_tick_get() - app->jl_bright_at) < 0) return;
    app->jl_bright_at = 0;
    if (!app->jl.supported || !app->jl.any_on) return;
    if (strcmp(app->config.jl_mode, "effect") == 0)
        jl_apply_effect_now(app);
    else
        jl_apply_static_now(app, false);
}

bool app_jl_adjust_brightness(App *app, int delta)
{
    if (!app) return false;
    return app_jl_set_brightness(app, app->config.jl_brightness + delta);
}

const char *app_jl_side_label(App *app, const char *side_id, char *buf, size_t n)
{
    if (!buf || n == 0) return "";
    if (!side_id || !*side_id || strcmp(side_id, "both") == 0) {
        snprintf(buf, n, "左右摇杆");
        return buf;
    }
    if (app) {
        JlSide *s = jl_find_side(app, side_id);
        if (s && s->label[0]) {
            snprintf(buf, n, "%s", s->label);
            return buf;
        }
    }
    snprintf(buf, n, "%s", side_id);
    return buf;
}

const char *app_jl_scope_label(App *app, char *buf, size_t n)
{
    if (!buf || n == 0) return "";
    if (!app || !app->config.jl_scope_side[0] ||
        strcmp(app->config.jl_scope_side, "both") == 0 ||
        strcmp(app->config.jl_scope_side, "all") == 0) {
        snprintf(buf, n, "全部灯区");
        return buf;
    }
    char sidebuf[64];
    app_jl_side_label(app, app->config.jl_scope_side, sidebuf, sizeof(sidebuf));
    if (!app->config.jl_scope_zone[0] || strcmp(app->config.jl_scope_zone, "all") == 0) {
        snprintf(buf, n, "%s", sidebuf);
        return buf;
    }
    JlSide *side = jl_find_side(app, app->config.jl_scope_side);
    JlZone *zone = jl_find_zone(side, app->config.jl_scope_zone);
    const char *zl = zone && zone->label[0] ? zone->label : app->config.jl_scope_zone;
    snprintf(buf, n, "%s / %s", sidebuf, zl);
    return buf;
}

const char *app_jl_effect_label(const char *name)
{
    const JlEffectInfo *info = jl_effect_info(name);
    return info ? info->label : (name && *name ? name : "彩虹流动");
}

const char *app_jl_mode_label(App *app, char *buf, size_t n)
{
    if (!buf || n == 0) return "";
    if (!app || !app->jl.supported) {
        snprintf(buf, n, "当前设备不支持摇杆灯");
        return buf;
    }
    if (!app->jl.any_on) {
        snprintf(buf, n, "已关闭");
        return buf;
    }
    if (strcmp(app->config.jl_mode, "effect") == 0) {
        snprintf(buf, n, "%s / %d%%",
                 app_jl_effect_label(app->config.jl_effect),
                 app->config.jl_brightness);
    } else {
        snprintf(buf, n, "%s / %d%%",
                 app->config.jl_color, app->config.jl_brightness);
    }
    return buf;
}

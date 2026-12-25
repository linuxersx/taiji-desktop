// SPDX-License-Identifier: GPL-3.0-or-later
/* Gamepad preset switching through the unified armdeck-gamepad-profile CLI.
 * Never edits InputPlumber configuration or calls inputplumber directly. */
#define _GNU_SOURCE
#include "gamepad_profile.h"
#include "i18n.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define GPAD_CLI "/usr/local/bin/armdeck-gamepad-profile"

static const char *const CLI_NAMES[GPAD_PROFILE_COUNT] = {
    "auto", "deck-uhid", "switch-pro", "xbox360", "ps5"
};
static const char *const LABELS[GPAD_PROFILE_COUNT] = {
    "自动（按机型布局）", "Steam Deck 控制器", "Switch Pro 控制器",
    "Xbox 360 控制器", "DualSense Edge"
};
static const char *const DESCS[GPAD_PROFILE_COUNT] = {
    "按本机 DTB 布局自动选择",
    "Valve Steam Deck 控制器 · 陀螺仪",
    "Nintendo Switch Pro · 陀螺仪",
    "Xbox 360 控制器 · 无陀螺仪",
    "DualSense Edge · 陀螺仪"
};

static char g_status_line[192] = "unknown (没有运行中的手柄后端)";
static char g_current[32] = "unknown";
static char g_last_msg[192];
static int g_current_id = -1;
static unsigned long long g_status_ms;

static bool g_switching;
static pid_t g_child = -1;
static int g_fd = -1;
static int g_target = -1;
static char g_out[2048];
static size_t g_out_len;

/* Background status query (never blocks the UI thread). */
static pid_t g_status_child = -1;
static int g_status_fd = -1;
static char g_status_out[256];
static size_t g_status_out_len;
static unsigned long long g_status_started_ms;

const char *gamepad_profile_cli_name(int id)
{
    if (id < 0 || id >= GPAD_PROFILE_COUNT) return "auto";
    return CLI_NAMES[id];
}

const char *gamepad_profile_label(int id)
{
    if (id < 0 || id >= GPAD_PROFILE_COUNT) return tr("未知");
    return tr(LABELS[id]);
}

const char *gamepad_profile_desc(int id)
{
    if (id < 0 || id >= GPAD_PROFILE_COUNT) return "";
    return tr(DESCS[id]);
}

int gamepad_profile_id_from_status(const char *line)
{
    if (!line || !*line) return -1;
    while (*line == ' ' || *line == '\t') line++;
    if (strncmp(line, "switch-pro", 10) == 0) return GPAD_PROFILE_SWITCH;
    if (strncmp(line, "deck-uhid", 9) == 0) return GPAD_PROFILE_DECK;
    if (strncmp(line, "xbox360", 7) == 0) return GPAD_PROFILE_XBOX;
    if (strncmp(line, "ps5", 3) == 0) return GPAD_PROFILE_PS5;
    return -1;
}

static unsigned long long now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000ull +
           (unsigned long long)(ts.tv_nsec / 1000000L);
}

static void apply_status_output(const char *raw)
{
    char line[192] = "";
    if (raw && *raw) {
        snprintf(line, sizeof(line), "%s", raw);
        char *nl = strpbrk(line, "\r\n");
        if (nl) *nl = '\0';
    }
    if (!line[0])
        snprintf(line, sizeof(line), "%s", "unknown (没有运行中的手柄后端)");
    snprintf(g_status_line, sizeof(g_status_line), "%s", line);
    int id = gamepad_profile_id_from_status(g_status_line);
    g_current_id = id;
    if (id >= 0) snprintf(g_current, sizeof(g_current), "%s", CLI_NAMES[id]);
    else snprintf(g_current, sizeof(g_current), "unknown");
}

static void status_child_cancel(void)
{
    if (g_status_fd >= 0) {
        close(g_status_fd);
        g_status_fd = -1;
    }
    if (g_status_child > 0) {
        kill(-g_status_child, SIGKILL);
        kill(g_status_child, SIGKILL);
        waitpid(g_status_child, NULL, 0);
        g_status_child = -1;
    }
}

void gamepad_profile_refresh_status(void)
{
    g_status_ms = now_ms();
    if (g_status_child > 0) return;
    if (access(GPAD_CLI, X_OK) != 0) {
        snprintf(g_status_line, sizeof(g_status_line),
                 "unknown (未安装 armdeck-gamepad-profile)");
        snprintf(g_current, sizeof(g_current), "unknown");
        g_current_id = -1;
        return;
    }
    int pfd[2];
    if (pipe(pfd) != 0) {
        snprintf(g_status_line, sizeof(g_status_line),
                 "unknown (无法查询手柄预设)");
        snprintf(g_current, sizeof(g_current), "unknown");
        g_current_id = -1;
        return;
    }
    int flags = fcntl(pfd[0], F_GETFL, 0);
    if (flags >= 0) fcntl(pfd[0], F_SETFL, flags | O_NONBLOCK);
    fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    fcntl(pfd[1], F_SETFD, FD_CLOEXEC);
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        snprintf(g_status_line, sizeof(g_status_line),
                 "unknown (无法查询手柄预设)");
        snprintf(g_current, sizeof(g_current), "unknown");
        g_current_id = -1;
        return;
    }
    if (pid == 0) {
        setsid();
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        close(pfd[1]);
        int devnull = open("/dev/null", O_RDWR);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            dup2(devnull, STDERR_FILENO);
            if (devnull > 2) close(devnull);
        }
        execl(GPAD_CLI, GPAD_CLI, "status", (char *)NULL);
        _exit(127);
    }
    close(pfd[1]);
    g_status_child = pid;
    g_status_fd = pfd[0];
    g_status_out_len = 0;
    g_status_out[0] = '\0';
    g_status_started_ms = g_status_ms;
}

bool gamepad_profile_poll_status(void)
{
    if (g_status_child <= 0) return false;
    if (g_status_fd >= 0) {
        for (;;) {
            char buf[128];
            ssize_t n = read(g_status_fd, buf, sizeof(buf));
            if (n > 0) {
                size_t room = sizeof(g_status_out) - 1 - g_status_out_len;
                size_t take = (size_t)n < room ? (size_t)n : room;
                if (take) {
                    memcpy(g_status_out + g_status_out_len, buf, take);
                    g_status_out_len += take;
                    g_status_out[g_status_out_len] = '\0';
                }
                continue;
            }
            break;
        }
    }
    int status = 0;
    pid_t r = waitpid(g_status_child, &status, WNOHANG);
    if (r == 0) {
        if (now_ms() - g_status_started_ms > 4000) {
            status_child_cancel();
            snprintf(g_status_line, sizeof(g_status_line),
                     "unknown (查询手柄预设超时)");
            snprintf(g_current, sizeof(g_current), "unknown");
            g_current_id = -1;
            g_status_ms = now_ms();
            return true;
        }
        return false;
    }
    if (g_status_fd >= 0) {
        close(g_status_fd);
        g_status_fd = -1;
    }
    g_status_child = -1;
    if (r > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0) {
        apply_status_output(g_status_out);
    } else {
        snprintf(g_status_line, sizeof(g_status_line),
                 "unknown (无法查询手柄预设)");
        snprintf(g_current, sizeof(g_current), "unknown");
        g_current_id = -1;
    }
    g_status_ms = now_ms();
    return true;
}

void gamepad_profile_refresh_if_stale(unsigned max_age_ms)
{
    if (g_status_child > 0) return;
    if (!g_status_ms || now_ms() - g_status_ms > max_age_ms)
        gamepad_profile_refresh_status();
}

const char *gamepad_profile_current_name(void) { return g_current; }
int gamepad_profile_current_id(void) { return g_current_id; }
const char *gamepad_profile_status_line(void) { return g_status_line; }
const char *gamepad_profile_last_message(void) { return g_last_msg; }
bool gamepad_profile_switching(void) { return g_switching; }

bool gamepad_profile_begin_switch(int id)
{
    if (g_switching) return false;
    if (id < 0 || id >= GPAD_PROFILE_COUNT) return false;
    if (access(GPAD_CLI, X_OK) != 0) return false;
    status_child_cancel();
    int pfd[2];
    if (pipe(pfd) != 0) return false;
    int flags = fcntl(pfd[0], F_GETFL, 0);
    if (flags >= 0) fcntl(pfd[0], F_SETFL, flags | O_NONBLOCK);
    fcntl(pfd[0], F_SETFD, FD_CLOEXEC);
    fcntl(pfd[1], F_SETFD, FD_CLOEXEC);
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return false;
    }
    if (pid == 0) {
        setsid();
        close(pfd[0]);
        dup2(pfd[1], STDOUT_FILENO);
        dup2(pfd[1], STDERR_FILENO);
        close(pfd[1]);
        int devnull = open("/dev/null", O_RDONLY);
        if (devnull >= 0) {
            dup2(devnull, STDIN_FILENO);
            if (devnull > 2) close(devnull);
        }
        execl(GPAD_CLI, GPAD_CLI, CLI_NAMES[id], (char *)NULL);
        _exit(127);
    }
    close(pfd[1]);
    g_child = pid;
    g_fd = pfd[0];
    g_target = id;
    g_out_len = 0;
    g_out[0] = '\0';
    g_last_msg[0] = '\0';
    g_switching = true;
    return true;
}

static void trim_output(char *s)
{
    size_t n = strlen(s);
    while (n && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' ' ||
                 s[n - 1] == '\t'))
        s[--n] = '\0';
    char *p = s;
    while (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
}

static void last_line(char *out, size_t cap)
{
    out[0] = '\0';
    char *best = NULL;
    char *copy = strdup(g_out);
    if (!copy) return;
    char *save = NULL;
    for (char *ln = strtok_r(copy, "\n", &save); ln;
         ln = strtok_r(NULL, "\n", &save)) {
        trim_output(ln);
        if (*ln) best = ln;
    }
    if (best) snprintf(out, cap, "%s", best);
    free(copy);
}

int gamepad_profile_tick(char *msg, size_t msg_size)
{
    if (!g_switching) return 0;
    if (msg && msg_size) msg[0] = '\0';
    if (g_fd >= 0) {
        for (;;) {
            char buf[256];
            ssize_t n = read(g_fd, buf, sizeof(buf));
            if (n > 0) {
                size_t room = sizeof(g_out) - 1 - g_out_len;
                size_t take = (size_t)n < room ? (size_t)n : room;
                if (take) {
                    memcpy(g_out + g_out_len, buf, take);
                    g_out_len += take;
                    g_out[g_out_len] = '\0';
                }
                continue;
            }
            break;
        }
    }
    int status = 0;
    pid_t r = g_child > 0 ? waitpid(g_child, &status, WNOHANG) : -1;
    if (r == 0) return 0; /* still running */
    if (g_fd >= 0) {
        close(g_fd);
        g_fd = -1;
    }
    g_child = -1;
    g_switching = false;
    bool ok = (r > 0 && WIFEXITED(status) && WEXITSTATUS(status) == 0);
    if (ok) {
        gamepad_profile_refresh_status();
        const char *label = gamepad_profile_label(g_target);
        if (i18n_language() == 1) {
            snprintf(g_last_msg, sizeof(g_last_msg), "Switched to: %s", label);
            if (msg && msg_size)
                snprintf(msg, msg_size, "Controller preset switched: %s",
                         label);
        } else {
            snprintf(g_last_msg, sizeof(g_last_msg), "已切换到：%s", label);
            if (msg && msg_size)
                snprintf(msg, msg_size, "手柄预设已切换：%s", label);
        }
        return 1;
    }
    char err[160];
    last_line(err, sizeof(err));
    if (!err[0]) snprintf(err, sizeof(err), "切换手柄预设失败");
    snprintf(g_last_msg, sizeof(g_last_msg), "%s", err);
    if (msg && msg_size) snprintf(msg, msg_size, "%s", err);
    /* Refresh anyway: a timeout/failure may still have changed targets. */
    gamepad_profile_refresh_status();
    return -1;
}

void gamepad_profile_shutdown(void)
{
    status_child_cancel();
    if (g_fd >= 0) {
        close(g_fd);
        g_fd = -1;
    }
    if (g_child > 0) {
        kill(-g_child, SIGTERM);
        waitpid(g_child, NULL, WNOHANG);
        g_child = -1;
    }
    g_switching = false;
}

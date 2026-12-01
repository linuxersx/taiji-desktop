// SPDX-License-Identifier: GPL-3.0-or-later
#define _GNU_SOURCE
#include "fan.h"
#include "util.h"

#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static int read_int_file(const char *path)
{
    FILE *f = fopen(path, "r");
    if (!f) return -1;
    int v = -1;
    if (fscanf(f, "%d", &v) != 1) v = -1;
    fclose(f);
    return v;
}

static void read_text_file(const char *path, char *out, size_t n)
{
    out[0] = '\0';
    FILE *f = fopen(path, "r");
    if (!f) return;
    if (fgets(out, (int)n, f)) {
        out[strcspn(out, "\r\n")] = '\0';
    }
    fclose(f);
}

static bool write_text_file(const char *path, const char *value)
{
    FILE *f = fopen(path, "w");
    if (!f) return false;
    bool ok = fprintf(f, "%s\n", value) > 0;
    if (fclose(f) != 0) ok = false;
    return ok;
}

static bool command_exists(const char *name)
{
    const char *path = getenv("PATH");
    if (!path) path = "/usr/bin:/bin:/usr/sbin:/sbin";
    char *copy = strdup(path);
    if (!copy) return false;
    char *save = NULL;
    for (char *dir = strtok_r(copy, ":", &save); dir;
         dir = strtok_r(NULL, ":", &save)) {
        char full[1024];
        snprintf(full, sizeof(full), "%s/%s", dir, name);
        bool ok = access(full, X_OK) == 0;
        if (ok) { free(copy); return true; }
    }
    free(copy);
    return false;
}

static int run_cmd(const char *cmd)
{
    FILE *f = popen(cmd, "r");
    if (!f) return -1;
    char buf[256];
    while (fgets(buf, sizeof(buf), f)) { /* drain */ }
    int rc = pclose(f);
    if (rc < 0) return -1;
    if (WIFEXITED(rc)) return WEXITSTATUS(rc);
    return 1;
}

static bool privileged_write(const char *path, const char *value)
{
    if (write_text_file(path, value)) return true;
    if (hwctl_write(path, value)) return true;
    char shell[1024];
    snprintf(shell, sizeof(shell), "printf \"%%s\\n\" %s > %s", value, path);
    if (command_exists("sudo")) {
        char cmd[1200];
        snprintf(cmd, sizeof(cmd), "sudo -n sh -c '%s' 2>/dev/null", shell);
        if (run_cmd(cmd) == 0) return true;
    }
    if (command_exists("pkexec")) {
        char cmd[1200];
        snprintf(cmd, sizeof(cmd), "pkexec sh -c '%s' 2>/dev/null", shell);
        if (run_cmd(cmd) == 0) return true;
    }
    return false;
}

static bool find_pwmfan(char *dir, size_t n)
{
    DIR *d = opendir("/sys/class/hwmon");
    if (!d) return false;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "hwmon", 5) != 0) continue;
        char base[512], name_path[512], name[64], pwm_path[512];
        snprintf(base, sizeof(base), "/sys/class/hwmon/%s", e->d_name);
        snprintf(name_path, sizeof(name_path), "%s/name", base);
        read_text_file(name_path, name, sizeof(name));
        snprintf(pwm_path, sizeof(pwm_path), "%s/pwm1", base);
        if (access(pwm_path, F_OK) != 0) continue;
        if (str_contains_icase(name, "fan") || str_contains_icase(name, "pwm")) {
            snprintf(dir, n, "%s", base);
            closedir(d);
            return true;
        }
    }
    closedir(d);
    return false;
}

static int read_max_temp(void)
{
    DIR *d = opendir("/sys/class/hwmon");
    if (!d) return -1;
    int best = -1;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "hwmon", 5) != 0) continue;
        char base[512], name_path[512], name[64], temp_path[512];
        snprintf(base, sizeof(base), "/sys/class/hwmon/%s", e->d_name);
        snprintf(name_path, sizeof(name_path), "%s/name", base);
        read_text_file(name_path, name, sizeof(name));
        if (!(str_contains_icase(name, "cpu") || str_contains_icase(name, "cpuss") ||
              str_contains_icase(name, "gpu") || str_contains_icase(name, "soc") ||
              str_contains_icase(name, "aoss") || str_contains_icase(name, "ddr")))
            continue;
        for (int i = 0; i < 4; i++) {
            snprintf(temp_path, sizeof(temp_path), "%s/temp%d_input", base, i + 1);
            int v = read_int_file(temp_path);
            if (v > 0) {
                int c = v / 1000;
                if (c > best) best = c;
            }
        }
    }
    closedir(d);
    return best;
}

void fan_init(FanState *out)
{
    if (!out) return;
    memset(out, 0, sizeof(*out));
    out->original_pwm = -1;
    out->original_enable = -1;
    out->temp_c = -1;
}

void fan_poll(FanState *out)
{
    if (!out) return;
    char dir[512];
    if (!find_pwmfan(dir, sizeof(dir))) {
        out->available = false;
        out->temp_c = read_max_temp();
        return;
    }
    if (strcmp(out->path, dir) != 0) {
        snprintf(out->path, sizeof(out->path), "%s", dir);
        out->original_pwm = -1;
        out->original_enable = -1;
    }
    char path[512];
    snprintf(path, sizeof(path), "%s/pwm1", dir);
    out->pwm = read_int_file(path);
    if (out->pwm < 0) {
        out->available = false;
        return;
    }
    snprintf(path, sizeof(path), "%s/pwm1_enable", dir);
    out->enable = read_int_file(path);
    if (out->original_pwm < 0) out->original_pwm = out->pwm;
    if (out->original_enable < 0) out->original_enable = out->enable;
    out->available = true;
    out->percent = (out->pwm * 100 + 127) / 255;
    out->manual = out->enable == 1;
    out->temp_c = read_max_temp();
}

bool fan_set_percent(FanState *out, int percent, char *error, size_t error_size)
{
    if (error && error_size) error[0] = '\0';
    if (!out || !out->available) {
        if (error && error_size) snprintf(error, error_size, "没有检测到可控风扇");
        return false;
    }
    if (percent < 5) percent = 5;
    if (percent > 100) percent = 100;
    int pwm = (percent * 255 + 50) / 100;
    if (pwm < 13) pwm = 13; /* ~5% */
    char path[512], val[32];
    snprintf(path, sizeof(path), "%s/pwm1_enable", out->path);
    bool ok_enable = privileged_write(path, "1");
    snprintf(path, sizeof(path), "%s/pwm1", out->path);
    snprintf(val, sizeof(val), "%d", pwm);
    bool ok_pwm = privileged_write(path, val);
    if (!ok_enable || !ok_pwm) {
        if (error && error_size) snprintf(error, error_size, "写入风扇转速失败，需要权限");
        return false;
    }
    out->pwm = read_int_file(path);
    if (out->pwm < 0 || out->pwm != pwm) {
        if (error && error_size) snprintf(error, error_size, "风扇转速未生效");
        return false;
    }
    out->percent = percent;
    out->enable = 1;
    out->manual = true;
    return true;
}

bool fan_set_auto(FanState *out, char *error, size_t error_size)
{
    if (error && error_size) error[0] = '\0';
    if (!out || !out->available) {
        if (error && error_size) snprintf(error, error_size, "没有检测到可控风扇");
        return false;
    }
    char path[512];
    snprintf(path, sizeof(path), "%s/pwm1_enable", out->path);
    bool ok = privileged_write(path, "2");
    int got = read_int_file(path);
    if (!ok || got != 2) {
        /* Fall back to the firmware/kernel original setting. */
        char val[32];
        snprintf(val, sizeof(val), "%d", out->original_enable >= 0 ? out->original_enable : 1);
        privileged_write(path, val);
        snprintf(path, sizeof(path), "%s/pwm1", out->path);
        snprintf(val, sizeof(val), "%d", out->original_pwm >= 0 ? out->original_pwm : 70);
        privileged_write(path, val);
        if (error && error_size) snprintf(error, error_size, "内核不支持自动风扇控制，已恢复原始设置");
        fan_poll(out);
        return false;
    }
    out->enable = 2;
    out->manual = false;
    fan_poll(out);
    return true;
}

bool fan_restore(FanState *out, char *error, size_t error_size)
{
    if (error && error_size) error[0] = '\0';
    if (!out || !out->available) return false;
    char path[512], val[32];
    snprintf(path, sizeof(path), "%s/pwm1_enable", out->path);
    snprintf(val, sizeof(val), "%d", out->original_enable >= 0 ? out->original_enable : 1);
    bool ok_enable = privileged_write(path, val);
    snprintf(path, sizeof(path), "%s/pwm1", out->path);
    snprintf(val, sizeof(val), "%d", out->original_pwm >= 0 ? out->original_pwm : 70);
    bool ok_pwm = privileged_write(path, val);
    fan_poll(out);
    if (!ok_enable || !ok_pwm) {
        if (error && error_size) snprintf(error, error_size, "恢复风扇设置失败，需要权限");
        return false;
    }
    return true;
}

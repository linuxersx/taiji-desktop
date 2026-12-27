// SPDX-License-Identifier: GPL-3.0-or-later
/* Narrow hardware helper.  The GUI runs as a normal user; this program is
 * invoked through pkexec/polkit and only accepts fixed operations, never
 * arbitrary filesystem paths. */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/magic.h>
#include <linux/stat.h>
#include <pwd.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <sys/wait.h>
#include <unistd.h>

#ifndef SYSFS_MAGIC
#define SYSFS_MAGIC 0x62656572
#endif

static int safe_word(const char *s)
{
    if (!s || !*s || strlen(s) > 64) return 0;
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
              (c >= 'A' && c <= 'Z') || c == '_' || c == '-'))
            return 0;
    }
    return 1;
}

static int safe_component(const char *s)
{
    if (!s || !*s || strlen(s) > 96) return 0;
    if (strstr(s, "..")) return 0;
    for (const char *p = s; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'z') ||
              (c >= 'A' && c <= 'Z') || c == '_' || c == '-' ||
              c == '.' || c == ':' || c == ',' || c == '@'))
            return 0;
    }
    return 1;
}

static int safe_int(const char *s, long min, long max, long *out)
{
    if (!s || !*s) return 0;
    char *end = NULL;
    errno = 0;
    long v = strtol(s, &end, 10);
    if (errno || end == s || *end || v < min || v > max) return 0;
    if (out) *out = v;
    return 1;
}

static int opened_sysfs_ok(int fd)
{
    struct stat st;
    if (fstat(fd, &st) != 0) return 0;
    if (!S_ISREG(st.st_mode) || st.st_uid != 0) return 0;
    struct statx sx, root;
    if (statx(fd, "", AT_EMPTY_PATH | AT_STATX_SYNC_AS_STAT,
              STATX_MNT_ID, &sx) == 0 &&
        statx(AT_FDCWD, "/sys", AT_STATX_SYNC_AS_STAT,
              STATX_MNT_ID, &root) == 0)
        return sx.stx_mnt_id == root.stx_mnt_id;
    struct statfs sf;
    if (fstatfs(fd, &sf) == 0) return sf.f_type == SYSFS_MAGIC;
    return 0;
}

static int write_path(const char *path, const char *value)
{
    if (!path || !value || !safe_word(value)) return 1;
    int fd = open(path, O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) return 1;
    if (!opened_sysfs_ok(fd)) {
        close(fd);
        return 1;
    }
    char buf[80];
    int n = snprintf(buf, sizeof(buf), "%s\n", value);
    ssize_t w = write(fd, buf, (size_t)n);
    int rc = (w == n) ? 0 : 1;
    close(fd);
    return rc;
}

static int name_has(const char *name, const char *needle)
{
    return name && needle && strcasestr(name, needle) != NULL;
}

static int find_fan(char *dir, size_t n)
{
    DIR *d = opendir("/sys/class/hwmon");
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "hwmon", 5) != 0) continue;
        char base[512], name_path[512], name[128], pwm[512];
        snprintf(base, sizeof(base), "/sys/class/hwmon/%s", e->d_name);
        snprintf(name_path, sizeof(name_path), "%s/name", base);
        FILE *f = fopen(name_path, "r");
        name[0] = '\0';
        if (f) { if (fgets(name, sizeof(name), f)) name[strcspn(name, "\r\n")] = '\0'; fclose(f); }
        snprintf(pwm, sizeof(pwm), "%s/pwm1", base);
        if (access(pwm, F_OK) == 0 && (name_has(name, "fan") || name_has(name, "pwm"))) {
            snprintf(dir, n, "%s", base);
            closedir(d);
            return 1;
        }
    }
    closedir(d);
    return 0;
}

static int fan_write(const char *file, const char *value)
{
    char dir[512], path[600];
    if (!find_fan(dir, sizeof(dir))) return 1;
    snprintf(path, sizeof(path), "%s/%s", dir, file);
    return write_path(path, value);
}

static int cmd_fan(int argc, char **argv)
{
    long pct;
    if (argc != 3 || !safe_int(argv[2], 5, 100, &pct)) return 2;
    char val[16];
    if (fan_write("pwm1_enable", "1")) return 1;
    snprintf(val, sizeof(val), "%ld", (pct * 255 + 50) / 100);
    return fan_write("pwm1", val);
}

static int cmd_fan_auto(int argc, char **argv)
{
    (void)argv;
    if (argc != 2) return 2;
    return fan_write("pwm1_enable", "2");
}

static int cmd_fan_set(int argc, char **argv)
{
    long en, pwm;
    if (argc != 4 || !safe_int(argv[2], 0, 2, &en) ||
        !safe_int(argv[3], 0, 255, &pwm)) return 2;
    char e[8], p[8];
    snprintf(e, sizeof(e), "%ld", en);
    snprintf(p, sizeof(p), "%ld", pwm);
    if (fan_write("pwm1_enable", e)) return 1;
    return fan_write("pwm1", p);
}

static int cmd_cpu_max(int argc, char **argv)
{
    long hz;
    if (argc != 4 || !safe_word(argv[2]) ||
        !safe_int(argv[3], 1, 20000000, &hz)) return 2;
    char path[512], val[32];
    snprintf(path, sizeof(path),
             "/sys/devices/system/cpu/cpufreq/%s/scaling_max_freq", argv[2]);
    snprintf(val, sizeof(val), "%ld", hz);
    return write_path(path, val);
}

static int cmd_cpu_governor(int argc, char **argv)
{
    if (argc != 3 || !safe_word(argv[2])) return 2;
    char path[512];
    int any = 0, rc = 0;
    DIR *d = opendir("/sys/devices/system/cpu/cpufreq");
    if (d) {
        struct dirent *e;
        while ((e = readdir(d))) {
            if (strncmp(e->d_name, "policy", 6) != 0) continue;
            snprintf(path, sizeof(path),
                     "/sys/devices/system/cpu/cpufreq/%s/scaling_governor",
                     e->d_name);
            any = 1;
            if (write_path(path, argv[2])) rc = 1;
        }
        closedir(d);
    }
    if (!any) {
        d = opendir("/sys/devices/system/cpu");
        if (d) {
            struct dirent *e;
            while ((e = readdir(d))) {
                if (strncmp(e->d_name, "cpu", 3) != 0 ||
                    !(e->d_name[3] >= '0' && e->d_name[3] <= '9')) continue;
                snprintf(path, sizeof(path),
                         "/sys/devices/system/cpu/%s/cpufreq/scaling_governor",
                         e->d_name);
                if (access(path, F_OK) != 0) continue;
                any = 1;
                if (write_path(path, argv[2])) rc = 1;
            }
            closedir(d);
        }
    }
    if (!any) return 1;
    return rc;
}

static int cmd_kgsl(int argc, char **argv)
{
    long level;
    if (argc != 4 || (strcmp(argv[2], "min_pwrlevel") &&
                      strcmp(argv[2], "max_pwrlevel")) ||
        !safe_int(argv[3], 0, 128, &level)) return 2;
    char path[512], val[16];
    snprintf(path, sizeof(path), "/sys/class/kgsl/kgsl-3d0/%s", argv[2]);
    snprintf(val, sizeof(val), "%ld", level);
    return write_path(path, val);
}

static int cmd_devfreq(int argc, char **argv)
{
    if (argc != 5 || !safe_component(argv[2]) || !safe_word(argv[3])) return 2;
    if (strcmp(argv[3], "max_freq") && strcmp(argv[3], "min_freq") &&
        strcmp(argv[3], "governor")) return 2;
    if (!safe_word(argv[4])) return 2;
    char path[640];
    snprintf(path, sizeof(path), "/sys/class/devfreq/%s/%s",
             argv[2], argv[3]);
    return write_path(path, argv[4]);
}

static int cmd_ged(int argc, char **argv)
{
    if (argc != 4 || !safe_word(argv[2]) || !safe_word(argv[3])) return 2;
    const char *attrs[] = {
        "custom_boost_gpu_freq", "custom_upbound_gpu_freq",
        "gpu_boost_level", "dvfs_enable",
        "gpu_cust_boost_freq", "gpu_cust_upbound_freq", NULL
    };
    int ok = 0;
    for (int i = 0; attrs[i]; i++) if (!strcmp(argv[2], attrs[i])) ok = 1;
    if (!ok) return 2;
    char path[640];
    snprintf(path, sizeof(path), "/sys/kernel/ged/hal/%s", argv[2]);
    if (write_path(path, argv[3]) == 0) return 0;
    snprintf(path, sizeof(path), "/sys/module/ged/parameters/%s", argv[2]);
    return write_path(path, argv[3]);
}

static int cmd_platform_profile(int argc, char **argv)
{
    if (argc != 3 || !safe_word(argv[2])) return 2;
    return write_path("/sys/firmware/acpi/platform_profile", argv[2]);
}

static int cmd_amdgpu(int argc, char **argv)
{
    if (argc != 3 || !safe_word(argv[2])) return 2;
    DIR *d = opendir("/sys/class/drm");
    if (!d) return 1;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strncmp(e->d_name, "card", 4) != 0 ||
            !(e->d_name[4] >= '0' && e->d_name[4] <= '9')) continue;
        char path[640], vendor[32] = {0};
        snprintf(path, sizeof(path), "/sys/class/drm/%s/device/vendor", e->d_name);
        FILE *f = fopen(path, "r");
        if (f) { if (fgets(vendor, sizeof(vendor), f)) vendor[strcspn(vendor, "\r\n")] = '\0'; fclose(f); }
        if (strcmp(vendor, "0x1002") != 0) continue;
        snprintf(path, sizeof(path),
                 "/sys/class/drm/%s/device/power_dpm_force_performance_level",
                 e->d_name);
        if (write_path(path, argv[2]) == 0) { closedir(d); return 0; }
    }
    closedir(d);
    return 1;
}


/* ── SSH service management ─────────────────────────────────────────────── */
#define TAIJI_SSH_DROPIN "/etc/ssh/sshd_config.d/10-taiji-ssh.conf"

static int ssh_user_ok(const char *user)
{
    if (!user || !*user || strlen(user) > 32) return 0;
    if (user[0] == '-') return 0;
    for (const unsigned char *p = (const unsigned char *)user; *p; p++) {
        unsigned char c = *p;
        if (!((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
              (c >= '0' && c <= '9') || c == '_' || c == '-'))
            return 0;
    }
    return 1;
}

static int run_wait(char *const argv[])
{
    pid_t pid = fork();
    if (pid < 0) return 1;
    if (pid == 0) {
        int nullfd = open("/dev/null", O_WRONLY | O_CLOEXEC);
        if (nullfd >= 0) {
            dup2(nullfd, STDOUT_FILENO);
            if (nullfd > 2) close(nullfd);
        }
        execv(argv[0], argv);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return 1;
    }
    return (WIFEXITED(status) && WEXITSTATUS(status) == 0) ? 0 : 1;
}

static int read_ssh_password(char *out, size_t cap)
{
    size_t len = 0;
    for (;;) {
        char c;
        ssize_t n = read(STDIN_FILENO, &c, 1);
        if (n < 0) {
            if (errno == EINTR) continue;
            return 1;
        }
        if (n == 0 || c == '\n') break;
        if ((unsigned char)c < 0x20 || c == 0x7f || c == ':')
            return 1;
        if (len + 1 >= cap || len >= 128) return 1;
        out[len++] = c;
    }
    out[len] = '\0';
    return 0;
}

static int ssh_write_dropin_raw(const char *buf, size_t len)
{
    const char *tmp = "/etc/ssh/sshd_config.d/.10-taiji-ssh.conf.tmp";
    int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW,
                  0644);
    if (fd < 0) return 1;
    size_t off = 0;
    while (off < len) {
        ssize_t w = write(fd, buf + off, len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            close(fd);
            unlink(tmp);
            return 1;
        }
        off += (size_t)w;
    }
    if (fchmod(fd, 0644) != 0 || close(fd) != 0) {
        unlink(tmp);
        return 1;
    }
    if (rename(tmp, TAIJI_SSH_DROPIN) != 0) {
        unlink(tmp);
        return 1;
    }
    return 0;
}

static int ssh_write_dropin(const char *user, long port, int has_password)
{
    char buf[512];
    int n = snprintf(buf, sizeof(buf),
                     "# Managed by Taiji Settings (Network -> SSH service)\n"
                     "Port %ld\n"
                     "PubkeyAuthentication yes\n"
                     "PasswordAuthentication %s\n"
                     "PermitRootLogin %s\n"
                     "AllowUsers %s\n",
                     port,
                     has_password ? "yes" : "no",
                     strcmp(user, "root") == 0 ? "yes" : "no",
                     user);
    if (n <= 0 || (size_t)n >= sizeof(buf)) return 1;
    return ssh_write_dropin_raw(buf, (size_t)n);
}

static char *ssh_read_dropin(size_t *out_len)
{
    if (out_len) *out_len = 0;
    FILE *f = fopen(TAIJI_SSH_DROPIN, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return NULL; }
    long sz = ftell(f);
    if (sz < 0 || sz > 65536) { fclose(f); return NULL; }
    rewind(f);
    char *data = malloc((size_t)sz + 1);
    if (!data) { fclose(f); return NULL; }
    size_t got = fread(data, 1, (size_t)sz, f);
    fclose(f);
    if (got != (size_t)sz) { free(data); return NULL; }
    data[got] = '\0';
    if (out_len) *out_len = got;
    return data;
}

static int ssh_set_password(const char *user, const char *password)
{
    int pfd[2];
    if (pipe(pfd) != 0) return 1;
    pid_t pid = fork();
    if (pid < 0) {
        close(pfd[0]);
        close(pfd[1]);
        return 1;
    }
    if (pid == 0) {
        close(pfd[1]);
        dup2(pfd[0], STDIN_FILENO);
        if (pfd[0] > 2) close(pfd[0]);
        execl("/usr/bin/chpasswd", "chpasswd", (char *)NULL);
        _exit(127);
    }
    close(pfd[0]);
    char line[512];
    int len = snprintf(line, sizeof(line), "%s:%s\n", user, password);
    int ok = len > 0 && (size_t)len < sizeof(line);
    size_t off = 0;
    while (ok && off < (size_t)len) {
        ssize_t w = write(pfd[1], line + off, (size_t)len - off);
        if (w < 0) {
            if (errno == EINTR) continue;
            ok = 0;
            break;
        }
        off += (size_t)w;
    }
    memset(line, 0, sizeof(line));
    close(pfd[1]);
    int status = 0;
    pid_t wr;
    do {
        wr = waitpid(pid, &status, 0);
    } while (wr < 0 && errno == EINTR);
    return ok && wr == pid && WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : 1;
}

static int cmd_ssh_service(int argc, char **argv)
{
    long port;
    if (argc != 4) {
        fprintf(stderr, "参数错误\n");
        return 2;
    }
    const char *user = argv[2];
    struct passwd *pw = ssh_user_ok(user) ? getpwnam(user) : NULL;
    if (!pw) {
        fprintf(stderr, "SSH 用户不存在\n");
        return 2;
    }
    const char *pk_uid = getenv("PKEXEC_UID");
    if (pk_uid && *pk_uid) {
        char *end = NULL;
        long caller = strtol(pk_uid, &end, 10);
        if (!end || *end || caller < 0) {
            fprintf(stderr, "无法确认调用用户\n");
            return 2;
        }
        if (caller != 0 && pw->pw_uid != (uid_t)caller) {
            fprintf(stderr, "只能配置当前用户的 SSH 登录\n");
            return 2;
        }
    }
    if (!safe_int(argv[3], 1, 65535, &port)) {
        fprintf(stderr, "SSH 端口无效\n");
        return 2;
    }
    char password[160];
    if (read_ssh_password(password, sizeof(password)) != 0) {
        fprintf(stderr, "SSH 密码无效\n");
        return 2;
    }
    int rc = 1;
    bool wrote_dropin = false;
    size_t backup_len = 0;
    char *backup = ssh_read_dropin(&backup_len);
    if (ssh_write_dropin(user, port, password[0] != '\0') != 0) {
        fprintf(stderr, "写入 SSH 配置失败\n");
        goto done;
    }
    wrote_dropin = true;
    char *test_argv[] = {"/usr/bin/sshd", "-t", NULL};
    if (run_wait(test_argv) != 0) {
        fprintf(stderr, "SSH 配置校验失败\n");
        goto done;
    }
    if (password[0] && ssh_set_password(user, password) != 0) {
        fprintf(stderr, "设置 SSH 密码失败\n");
        goto done;
    }
    /* Start/restart on demand only; never enable at boot. */
    char *restart_argv[] = {"/usr/bin/systemctl", "restart", "sshd.service", NULL};
    if (run_wait(restart_argv) != 0) {
        fprintf(stderr, "启动 SSH 服务失败\n");
        goto done;
    }
    char *active_argv[] = {"/usr/bin/systemctl", "is-active", "--quiet",
                           "sshd.service", NULL};
    if (run_wait(active_argv) != 0) {
        fprintf(stderr, "SSH 服务未能保持运行\n");
        goto done;
    }
    rc = 0;
done:
    if (rc != 0 && wrote_dropin) {
        if (backup) ssh_write_dropin_raw(backup, backup_len);
        else unlink(TAIJI_SSH_DROPIN);
    }
    free(backup);
    memset(password, 0, sizeof(password));
    return rc;
}

static int cmd_ssh_stop(int argc, char **argv)
{
    (void)argv;
    if (argc != 2) {
        fprintf(stderr, "参数错误\n");
        return 2;
    }
    char *stop_argv[] = {"/usr/bin/systemctl", "stop", "sshd.service", NULL};
    if (run_wait(stop_argv) != 0) {
        fprintf(stderr, "停止 SSH 服务失败\n");
        return 1;
    }
    char *active_argv[] = {"/usr/bin/systemctl", "is-active", "--quiet",
                           "sshd.service", NULL};
    if (run_wait(active_argv) == 0) {
        fprintf(stderr, "SSH 服务仍在运行\n");
        return 1;
    }
    return 0;
}

static int cmd_reboot_target(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "参数错误\n");
        return 2;
    }
    const char *target = argv[2];
    if (strcmp(target, "plain") != 0 && strcmp(target, "android") != 0 &&
        strcmp(target, "lk") != 0 && strcmp(target, "abl") != 0) {
        fprintf(stderr, "无效的重启目标\n");
        return 2;
    }
    const char *helper = "/usr/local/bin/armdeck-reboot-target";
    if (access(helper, X_OK) != 0) helper = "/bin/armdeck-reboot-target";
    if (access(helper, X_OK) != 0) {
        fprintf(stderr, "未找到 armdeck-reboot-target\n");
        return 1;
    }
    char *args[] = {(char *)helper, (char *)target, NULL};
    if (run_wait(args) != 0) {
        fprintf(stderr, "执行 armdeck-reboot-target 失败\n");
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (argc < 2) {
        fprintf(stderr, "usage: taiji-hwctl <operation> ...\n");
        return 2;
    }
    if (!strcmp(argv[1], "fan")) return cmd_fan(argc, argv);
    if (!strcmp(argv[1], "fan-auto")) return cmd_fan_auto(argc, argv);
    if (!strcmp(argv[1], "fan-set")) return cmd_fan_set(argc, argv);
    if (!strcmp(argv[1], "cpu-max")) return cmd_cpu_max(argc, argv);
    if (!strcmp(argv[1], "cpu-governor")) return cmd_cpu_governor(argc, argv);
    if (!strcmp(argv[1], "kgsl")) return cmd_kgsl(argc, argv);
    if (!strcmp(argv[1], "devfreq")) return cmd_devfreq(argc, argv);
    if (!strcmp(argv[1], "ged")) return cmd_ged(argc, argv);
    if (!strcmp(argv[1], "platform-profile")) return cmd_platform_profile(argc, argv);
    if (!strcmp(argv[1], "amdgpu")) return cmd_amdgpu(argc, argv);
    if (!strcmp(argv[1], "ssh-service")) return cmd_ssh_service(argc, argv);
    if (!strcmp(argv[1], "ssh-stop")) return cmd_ssh_stop(argc, argv);
    if (!strcmp(argv[1], "reboot-target")) return cmd_reboot_target(argc, argv);
    fprintf(stderr, "taiji-hwctl: unknown operation\n");
    return 2;
}

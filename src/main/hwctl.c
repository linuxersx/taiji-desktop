// SPDX-License-Identifier: GPL-3.0-or-later
/* Small root helper for hardware tuning.  The GUI runs as a normal user, so
 * it cannot write cpufreq/devfreq/hwmon nodes directly.  This binary is
 * installed setuid-root and only accepts a strict whitelist of sysfs paths. */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <linux/magic.h>
#include <linux/stat.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/vfs.h>
#include <unistd.h>

static const char *base_name(const char *p)
{
    const char *s = strrchr(p, '/');
    return s ? s + 1 : p;
}

static int safe_value(const char *v)
{
    if (!v || !*v || strlen(v) > 32) return 0;
    for (const char *p = v; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (!((c >= '0' && c <= '9') || c == '-' || c == '_' ||
              (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z')))
            return 0;
    }
    return 1;
}

static int allowed(const char *path)
{
    if (strstr(path, "..")) return 0;
    const char *b = base_name(path);
    if (strncmp(path, "/sys/devices/system/cpu/", 24) == 0) {
        return strstr(path, "/cpufreq/") &&
               (!strcmp(b, "scaling_max_freq") ||
                !strcmp(b, "scaling_min_freq") ||
                !strcmp(b, "scaling_setspeed") ||
                !strcmp(b, "scaling_governor"));
    }
    if (strncmp(path, "/sys/class/hwmon/", 17) == 0) {
        return !strcmp(b, "pwm1") || !strcmp(b, "pwm1_enable");
    }
    if (strncmp(path, "/sys/class/kgsl/kgsl-3d0/", 25) == 0) {
        return !strcmp(b, "max_pwrlevel") || !strcmp(b, "min_pwrlevel");
    }
    if (strncmp(path, "/sys/class/devfreq/", 19) == 0) {
        return !strcmp(b, "max_freq") || !strcmp(b, "min_freq") ||
               !strcmp(b, "governor");
    }
    if (strncmp(path, "/sys/kernel/ged/hal/", 20) == 0 ||
        strncmp(path, "/sys/module/ged/parameters/", 27) == 0) {
        return !strcmp(b, "custom_boost_gpu_freq") ||
               !strcmp(b, "custom_upbound_gpu_freq") ||
               !strcmp(b, "gpu_boost_level") ||
               !strcmp(b, "dvfs_enable") ||
               !strcmp(b, "gpu_cust_boost_freq") ||
               !strcmp(b, "gpu_cust_upbound_freq");
    }
    if (!strcmp(path, "/sys/firmware/acpi/platform_profile")) return 1;
    return 0;
}

#ifndef SYSFS_MAGIC
#define SYSFS_MAGIC 0x62656572
#endif

/* A user can bind-mount a fake file over /sys inside their own mount
 * namespace.  The whitelist is path-based, so also verify that the opened
 * file really lives on the same sysfs mount as /sys (and is a root-owned
 * regular node).  O_NOFOLLOW below rejects a symlink as the final component. */
static int opened_sysfs_ok(int fd)
{
    struct stat st;
    if (fstat(fd, &st) != 0) return 0;
    if (!S_ISREG(st.st_mode)) return 0;
    if (st.st_uid != 0) return 0;

    struct statx sx, root;
    if (statx(fd, "", AT_EMPTY_PATH | AT_STATX_SYNC_AS_STAT,
              STATX_MNT_ID, &sx) == 0 &&
        statx(AT_FDCWD, "/sys", AT_STATX_SYNC_AS_STAT,
              STATX_MNT_ID, &root) == 0) {
        return sx.stx_mnt_id == root.stx_mnt_id;
    }
    struct statfs sf;
    if (fstatfs(fd, &sf) == 0) return sf.f_type == SYSFS_MAGIC;
    return 0;
}

int main(int argc, char **argv)
{
    if (argc != 4 || strcmp(argv[1], "write") != 0) {
        fprintf(stderr, "usage: taiji-hwctl write <path> <value>\n");
        return 2;
    }
    const char *path = argv[2];
    const char *value = argv[3];
    if (!allowed(path)) {
        fprintf(stderr, "taiji-hwctl: path not allowed: %s\n", path);
        return 3;
    }
    if (!safe_value(value)) {
        fprintf(stderr, "taiji-hwctl: invalid value\n");
        return 4;
    }
    int fd = open(path, O_WRONLY | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0) {
        fprintf(stderr, "taiji-hwctl: open %s: %s\n", path, strerror(errno));
        return 5;
    }
    if (!opened_sysfs_ok(fd)) {
        fprintf(stderr, "taiji-hwctl: refusing non-sysfs target: %s\n", path);
        close(fd);
        return 7;
    }
    char buf[64];
    int n = snprintf(buf, sizeof(buf), "%s\n", value);
    ssize_t w = write(fd, buf, (size_t)n);
    int rc = (w == n) ? 0 : 6;
    if (rc) fprintf(stderr, "taiji-hwctl: write %s: %s\n", path, strerror(errno));
    close(fd);
    return rc;
}

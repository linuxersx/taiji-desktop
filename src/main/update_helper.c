// SPDX-License-Identifier: GPL-3.0-or-later
/* Narrow privileged helper for Taiji online updates.  Only installs the
 * package asset of a GitHub Release for this repository, or restarts the
 * kiosk display manager session.  Invoked through pkexec/polkit. */
#define _GNU_SOURCE
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static bool safe_version(const char *v)
{
    if (!v || !*v || strlen(v) > 63) return false;
    for (const char *p = v; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (!(isalnum(c) || c == '.' || c == '-' || c == '_')) return false;
    }
    return true;
}

static void log_line(const char *text)
{
    int fd = open("/var/log/taiji-update.log",
                  O_WRONLY | O_CREAT | O_APPEND, 0644);
    if (fd >= 0) {
        dprintf(fd, "%s\n", text ? text : "");
        close(fd);
    }
}

static int run_wait(char *const argv[])
{
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        execvp(argv[0], argv);
        fprintf(stderr, "无法执行 %s: %s\n", argv[0], strerror(errno));
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (WIFEXITED(status)) return WEXITSTATUS(status);
    return -1;
}

static int install_release(const char *version)
{
    if (!safe_version(version)) {
        fprintf(stderr, "无效的版本号\n");
        return 2;
    }
    char tag[96], asset[160], url[512];
    snprintf(tag, sizeof(tag), "v%s", version);
    snprintf(asset, sizeof(asset), "taiji-bin-%s-aarch64.pkg.tar.zst", version);
    snprintf(url, sizeof(url),
             "https://github.com/linuxersx/taiji-desktop/releases/download/%s/%s",
             tag, asset);

    char dir[] = "/tmp/taiji-update-XXXXXX";
    if (!mkdtemp(dir)) {
        fprintf(stderr, "无法创建临时目录: %s\n", strerror(errno));
        return 1;
    }
    int dfd = open(dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    if (dfd >= 0) {
        fchmod(dfd, 0700);
        close(dfd);
    }
    char path[256];
    snprintf(path, sizeof(path), "%s/%s", dir, asset);
    char logbuf[512];
    snprintf(logbuf, sizeof(logbuf), "install version=%s url=%s", version, url);
    log_line(logbuf);

    char *curl[] = {"curl", "-fL", "--retry", "2", "--connect-timeout", "15",
                    "--max-time", "300", "-o", path, url, NULL};
    int rc = run_wait(curl);
    if (rc != 0) {
        fprintf(stderr, "下载更新失败（curl 退出码 %d）\n", rc);
        unlink(path);
        rmdir(dir);
        return 1;
    }
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_size < 1024) {
        fprintf(stderr, "下载的更新包无效\n");
        unlink(path);
        rmdir(dir);
        return 1;
    }
    char *pacman[] = {"pacman", "-U", "--noconfirm", path, NULL};
    rc = run_wait(pacman);
    unlink(path);
    rmdir(dir);
    if (rc != 0) {
        fprintf(stderr, "安装更新失败（pacman 退出码 %d）\n", rc);
        return 1;
    }
    log_line("install ok");
    printf("更新安装完成\n");
    return 0;
}

static int restart_session(void)
{
    char *args[] = {"systemctl", "restart", "sddm", NULL};
    int rc = run_wait(args);
    if (rc != 0) {
        fprintf(stderr, "重启会话失败（exit %d）\n", rc);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv)
{
    if (geteuid() != 0) {
        fprintf(stderr, "需要 root 权限\n");
        return 1;
    }
    if (argc >= 3 && strcmp(argv[1], "install") == 0)
        return install_release(argv[2]);
    if (argc >= 2 && strcmp(argv[1], "restart") == 0)
        return restart_session();
    fprintf(stderr, "用法: taiji-update-helper <install 版本|restart>\n");
    return 2;
}

// SPDX-License-Identifier: GPL-3.0-or-later
/* Narrow privileged helper for Taiji online updates.  Only installs the
 * package asset of a GitHub Release for the known Taiji / ArmDeck companion
 * repositories, or restarts the kiosk display manager session.  Invoked
 * through pkexec/polkit. */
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
                  O_WRONLY | O_CREAT | O_APPEND | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (fd >= 0) {
        dprintf(fd, "%s\n", text ? text : "");
        close(fd);
    }
}

static bool valid_sha256(const char *s)
{
    if (!s || strlen(s) != 64) return false;
    for (const char *p = s; *p; p++)
        if (!isxdigit((unsigned char)*p)) return false;
    return true;
}

static bool file_sha256_matches(const char *path, const char *expected)
{
    char cmd[512];
    snprintf(cmd, sizeof(cmd), "/usr/bin/sha256sum -- '%s' 2>/dev/null", path);
    FILE *f = popen(cmd, "r");
    if (!f) return false;
    char line[128] = "";
    bool got = fgets(line, sizeof(line), f) != NULL;
    pclose(f);
    if (!got) return false;
    for (int i = 0; i < 64; i++) {
        if (tolower((unsigned char)line[i]) !=
            tolower((unsigned char)expected[i]))
            return false;
    }
    return line[64] == ' ' || line[64] == '\t';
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

typedef struct {
    const char *id;
    const char *repo;
    const char *asset_prefix;
} UpdateProject;

static const UpdateProject k_projects[] = {
    {"taiji", "taiji-desktop", "taiji-bin"},
    {"armdeck-osk", "armdeck-osk", "armdeck-osk"},
    {"armdeck-install-gui", "armdeck-install-gui", "armdeck-install-gui"},
    {"armdeck-picker", "armdeck-picker", "armdeck-picker"},
};

static const UpdateProject *find_project(const char *id)
{
    if (!id) return NULL;
    for (size_t i = 0; i < sizeof(k_projects) / sizeof(k_projects[0]); i++)
        if (strcmp(id, k_projects[i].id) == 0) return &k_projects[i];
    return NULL;
}

static int install_release(const char *project, const char *version,
                           const char *sha256)
{
    const UpdateProject *def = find_project(project);
    if (!def) {
        fprintf(stderr, "未知的更新项目\n");
        return 2;
    }
    if (!safe_version(version)) {
        fprintf(stderr, "无效的版本号\n");
        return 2;
    }
    if (!valid_sha256(sha256)) {
        fprintf(stderr, "无效的 SHA-256 校验值\n");
        return 2;
    }
    char tag[96], asset[192], url[640];
    snprintf(tag, sizeof(tag), "v%s", version);
    snprintf(asset, sizeof(asset), "%s-%s-aarch64.pkg.tar.zst",
             def->asset_prefix, version);
    snprintf(url, sizeof(url),
             "https://github.com/linuxersx/%s/releases/download/%s/%s",
             def->repo, tag, asset);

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
    snprintf(logbuf, sizeof(logbuf), "install project=%.32s version=%.64s url=%.400s",
             project, version, url);
    log_line(logbuf);

    char *curl[] = {"/usr/bin/curl", "-q", "-fL", "--proto", "=https",
                    "--tlsv1.2", "--retry", "2", "--connect-timeout", "15",
                    "--max-time", "300", "--max-filesize", "268435456",
                    "-o", path, url, NULL};
    int rc = run_wait(curl);
    if (rc != 0) {
        fprintf(stderr, "下载更新失败（curl 退出码 %d）\n", rc);
        unlink(path);
        rmdir(dir);
        return 1;
    }
    struct stat st;
    if (stat(path, &st) != 0 || !S_ISREG(st.st_mode) || st.st_uid != 0 ||
        st.st_size < 1024) {
        fprintf(stderr, "下载的更新包无效\n");
        unlink(path);
        rmdir(dir);
        return 1;
    }
    if (!file_sha256_matches(path, sha256)) {
        fprintf(stderr, "更新包 SHA-256 校验失败\n");
        log_line("install checksum mismatch");
        unlink(path);
        rmdir(dir);
        return 1;
    }
    char *pacman[] = {"/usr/bin/pacman", "-U", "--noconfirm",
                      "--noprogressbar", "--assume-installed", "armdeck-system",
                      path, NULL};
    rc = run_wait(pacman);
    unlink(path);
    rmdir(dir);
    if (rc != 0) {
        fprintf(stderr, "安装更新失败（pacman 退出码 %d）\n", rc);
        return 1;
    }
    mkdir("/run/taiji", 0755);
    int mfd = open("/run/taiji/update-installed",
                   O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0644);
    if (mfd >= 0) {
        dprintf(mfd, "%s\n", version);
        close(mfd);
    }
    log_line("install ok");
    printf("更新安装完成\n");
    return 0;
}

static int restart_session(void)
{
    /* Only allow a session restart right after a successful update install,
     * so the polkit rule cannot be abused as an arbitrary sddm restart. */
    struct stat st;
    if (lstat("/run/taiji/update-installed", &st) != 0 ||
        !S_ISREG(st.st_mode) || st.st_uid != 0) {
        fprintf(stderr, "没有待应用的更新\n");
        return 1;
    }
    unlink("/run/taiji/update-installed");
    char *args[] = {"/usr/bin/systemctl", "restart", "sddm", NULL};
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
    if (argc >= 5 && strcmp(argv[1], "install") == 0)
        return install_release(argv[2], argv[3], argv[4]);
    if (argc == 4 && strcmp(argv[1], "install") == 0)
        return install_release("taiji", argv[2], argv[3]);
    if (argc >= 2 && strcmp(argv[1], "restart") == 0)
        return restart_session();
    fprintf(stderr, "用法: taiji-update-helper <install 项目 版本 sha256|restart>\n");
    return 2;
}

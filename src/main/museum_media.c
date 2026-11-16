// SPDX-License-Identifier: GPL-3.0-or-later
#include "museum_media.h"
#include "app.h"
#include "backend.h"
#include "config.h"
#include "util.h"

#include <dirent.h>
#include <errno.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define MEDIA_DIR_NAME "museum-media"
#define MEDIA_TMP_NAME "museum-media.tmp"
#define MEDIA_MAX_FILES 200000

typedef struct {
    App *app;
    char zip[PATH_MAX];
    char dest[PATH_MAX];
    char tmp[PATH_MAX];
    char image_root[PATH_MAX];
    int files;
    bool ok;
    char msg[192];
} MediaJob;

static bool ends_with_webp(const char *name)
{
    size_t n = strlen(name);
    return n > 5 && strcasecmp(name + n - 5, ".webp") == 0;
}

static int count_pack(const char *root, char *image_root, size_t image_root_size)
{
    DIR *d = opendir(root);
    if (!d) return 0;
    int total = 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char game[PATH_MAX];
        snprintf(game, sizeof(game), "%s/%s", root, e->d_name);
        struct stat st;
        if (stat(game, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        DIR *gd = opendir(game);
        if (!gd) continue;
        struct dirent *re;
        while ((re = readdir(gd))) {
            if (re->d_name[0] == '.') continue;
            char region[PATH_MAX];
            snprintf(region, sizeof(region), "%s/%s", game, re->d_name);
            struct stat rst;
            if (stat(region, &rst) != 0 || !S_ISDIR(rst.st_mode)) continue;
            DIR *rd = opendir(region);
            if (!rd) continue;
            struct dirent *fe;
            while ((fe = readdir(rd))) {
                if (ends_with_webp(fe->d_name)) {
                    total++;
                    if (total >= MEDIA_MAX_FILES) break;
                }
            }
            closedir(rd);
            if (total >= MEDIA_MAX_FILES) break;
        }
        closedir(gd);
        if (total >= MEDIA_MAX_FILES) break;
    }
    closedir(d);
    if (total > 0 && image_root && image_root_size)
        snprintf(image_root, image_root_size, "%s", root);
    return total;
}

static int scan_one(const char *root, char *image_root, size_t image_root_size)
{
    char sub[PATH_MAX];
    snprintf(sub, sizeof(sub), "%s/images", root);
    int n = count_pack(sub, image_root, image_root_size);
    if (n > 0) return n;
    return count_pack(root, image_root, image_root_size);
}

int museum_media_scan(const char *root, char *image_root, size_t image_root_size)
{
    if (!root || !*root) return 0;
    int n = scan_one(root, image_root, image_root_size);
    if (n > 0) return n;
    /* Tolerate packs zipped inside one top-level folder. */
    DIR *d = opendir(root);
    if (!d) return 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (e->d_name[0] == '.') continue;
        char child[PATH_MAX];
        snprintf(child, sizeof(child), "%s/%s", root, e->d_name);
        struct stat st;
        if (stat(child, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        n = scan_one(child, image_root, image_root_size);
        if (n > 0) break;
    }
    closedir(d);
    return n;
}

static bool remove_tree(const char *path)
{
    DIR *d = opendir(path);
    if (!d) return unlink(path) == 0;
    struct dirent *e;
    while ((e = readdir(d))) {
        if (strcmp(e->d_name, ".") == 0 || strcmp(e->d_name, "..") == 0) continue;
        char child[PATH_MAX];
        snprintf(child, sizeof(child), "%s/%s", path, e->d_name);
        struct stat st;
        if (lstat(child, &st) == 0 && S_ISDIR(st.st_mode)) remove_tree(child);
        else unlink(child);
    }
    closedir(d);
    return rmdir(path) == 0;
}

static const char *find_7z(void)
{
    static const char *paths[] = {
        "/usr/bin/7zz", "/usr/bin/7z", "/usr/bin/7za",
        "/usr/lib/7zip/7z", "/usr/local/bin/7zz", "/usr/local/bin/7z",
    };
    static char found[128];
    for (size_t i = 0; i < sizeof(paths) / sizeof(paths[0]); i++) {
        if (access(paths[i], X_OK) == 0) {
            snprintf(found, sizeof(found), "%s", paths[i]);
            return found;
        }
    }
    return NULL;
}

static void media_job_run(MediaJob *job)
{
    App *app = job->app;
    const char *seven = find_7z();
    if (!seven) {
        snprintf(job->msg, sizeof(job->msg), "未找到 7-Zip（7zz / 7z）");
        job->ok = false;
        goto done;
    }
    remove_tree(job->tmp);
    if (mkdir(job->tmp, 0755) != 0 && errno != EEXIST) {
        snprintf(job->msg, sizeof(job->msg), "无法创建媒体目录");
        job->ok = false;
        goto done;
    }
    pid_t pid = fork();
    if (pid == 0) {
        char opt[PATH_MAX + 4];
        snprintf(opt, sizeof(opt), "-o%s", job->tmp);
        execl(seven, seven, "x", "-y", opt, "--", job->zip, (char *)NULL);
        _exit(127);
    }
    if (pid < 0) {
        snprintf(job->msg, sizeof(job->msg), "无法启动 7-Zip");
        job->ok = false;
        goto done;
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {}
    if (!WIFEXITED(status) || WEXITSTATUS(status) != 0) {
        snprintf(job->msg, sizeof(job->msg), "解压失败（%d）",
                 WIFEXITED(status) ? WEXITSTATUS(status) : -1);
        job->ok = false;
        goto done;
    }
    job->files = museum_media_scan(job->tmp, job->image_root, sizeof(job->image_root));
    if (job->files <= 0) {
        snprintf(job->msg, sizeof(job->msg),
                 "不是有效的媒体包：需要 <游戏ID>/<地区>/*.webp");
        job->ok = false;
        goto done;
    }
    remove_tree(job->dest);
    if (rename(job->tmp, job->dest) != 0) {
        snprintf(job->msg, sizeof(job->msg), "无法切换到新媒体包");
        job->ok = false;
        goto done;
    }
    /* The image root lives inside the final directory. */
    char rel[PATH_MAX];
    snprintf(rel, sizeof(rel), "%s", job->image_root + strlen(job->tmp));
    snprintf(job->image_root, sizeof(job->image_root), "%s%s", job->dest, rel);
    job->ok = true;
    snprintf(job->msg, sizeof(job->msg), "媒体包已导入（%d 个文件）", job->files);

done:
    if (!job->ok) remove_tree(job->tmp);
    app->media_import_files = job->files;
    snprintf(app->media_import_msg, sizeof(app->media_import_msg), "%s", job->msg);
    snprintf(app->media_import_root, sizeof(app->media_import_root), "%s",
             job->ok ? job->image_root : "");
    app->media_import_ok = job->ok;
    app->media_import_done = true;
}

static void *media_thread(void *arg)
{
    MediaJob *job = arg;
    media_job_run(job);
    return NULL;
}

void museum_media_import_start(App *app, const char *zip_path)
{
    if (!app || !zip_path || !*zip_path) return;
    if (app->media_import_running) {
        ui_toast(app, "正在导入媒体包，请稍候");
        return;
    }
    MediaJob *job = xmalloc(sizeof(*job));
    memset(job, 0, sizeof(*job));
    job->app = app;
    snprintf(job->zip, sizeof(job->zip), "%s", zip_path);
    snprintf(job->dest, sizeof(job->dest), "%s/%s", taiji_config_dir(), MEDIA_DIR_NAME);
    snprintf(job->tmp, sizeof(job->tmp), "%s/%s", taiji_config_dir(), MEDIA_TMP_NAME);
    app->media_import_running = true;
    app->media_import_done = false;
    app->media_import_ok = false;
    app->media_import_files = 0;
    app->media_import_msg[0] = '\0';
    ui_toast(app, "正在导入媒体包...");
    pthread_t th;
    if (pthread_create(&th, NULL, media_thread, job) != 0) {
        app->media_import_running = false;
        free(job);
        ui_toast(app, "无法启动媒体包导入");
        return;
    }
    pthread_detach(th);
}

void museum_media_poll(App *app)
{
    if (!app || !app->media_import_running) return;
    if (!app->media_import_done) return;
    app->media_import_running = false;
    app->media_import_done = false;
    if (app->media_import_ok) {
        free(app->config.media_dir);
        app->config.media_dir = xstrdup(app->media_import_root);
        config_save(&app->config);
        museum_media_apply(app);
    }
    ui_toast(app, app->media_import_msg[0] ? app->media_import_msg : "媒体包导入结束");
    if (app->screen == SCREEN_SETTINGS) app_rebuild(app);
}

void museum_media_apply(App *app)
{
    if (!app) return;
    const char *dir = app->config.media_dir;
    app->media_files = 0;
    if (dir && *dir) {
        char root[PATH_MAX];
        app->media_files = museum_media_scan(dir, root, sizeof(root));
    }
    backend_museum_set_media(&app->backend, dir && *dir ? dir : NULL);
    char favorites_path[PATH_MAX];
    snprintf(favorites_path, sizeof(favorites_path), "%s/museum_favorites.txt",
             taiji_config_dir());
    backend_museum_set_favorites_file(&app->backend, favorites_path);
}

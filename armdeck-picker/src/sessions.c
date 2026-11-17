// SPDX-License-Identifier: GPL-3.0-or-later
/* Desktop-session discovery and SDDM autologin configuration.
 *
 * This module deliberately has no dependency on the taiji UI stack so the
 * pre-SDDM picker can be a small, self-contained program.
 */
#define _GNU_SOURCE
#include "sessions.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#define AUTOLOGIN_FILE "10-armdeck-autologin.conf"
#define AUTOLOGIN_PATH_MAX 8192

static char *dup_str(const char *s)
{
    if (!s) s = "";
    size_t n = strlen(s) + 1;
    char *p = malloc(n);
    if (p) memcpy(p, s, n);
    return p;
}

static void copy_str(char *dst, size_t size, const char *src)
{
    if (!size) return;
    if (!src) src = "";
    snprintf(dst, size, "%s", src);
}

static char *trim_in_place(char *s)
{
    while (*s && isspace((unsigned char)*s)) s++;
    char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) end--;
    *end = '\0';
    return s;
}

static bool bool_value(const char *v)
{
    return v && (strcasecmp(v, "true") == 0 || strcmp(v, "1") == 0 ||
                 strcasecmp(v, "yes") == 0);
}

static char *read_text_file(const char *path, size_t *out_len)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    if (fseek(f, 0, SEEK_END) != 0) {
        fclose(f);
        return NULL;
    }
    long len = ftell(f);
    if (len < 0 || len > (16L * 1024L * 1024L)) {
        fclose(f);
        return NULL;
    }
    if (fseek(f, 0, SEEK_SET) != 0) {
        fclose(f);
        return NULL;
    }
    char *data = malloc((size_t)len + 1);
    if (!data) {
        fclose(f);
        return NULL;
    }
    size_t got = fread(data, 1, (size_t)len, f);
    if (ferror(f)) {
        free(data);
        fclose(f);
        return NULL;
    }
    fclose(f);
    data[got] = '\0';
    if (out_len) *out_len = got;
    return data;
}

static char *home_dir(void)
{
    const char *home = getenv("HOME");
    if (home && *home) return dup_str(home);
    struct passwd *pw = getpwuid(getuid());
    if (pw && pw->pw_dir && *pw->pw_dir) return dup_str(pw->pw_dir);
    return NULL;
}

/* Look up TryExec the way desktop-file implementations do. */
static bool executable_available(const char *try_exec)
{
    if (!try_exec || !*try_exec) return true;
    if (strchr(try_exec, '/'))
        return access(try_exec, X_OK) == 0;

    const char *path = getenv("PATH");
    if (!path || !*path) path = "/usr/local/bin:/usr/bin:/bin";
    char *copy = dup_str(path);
    if (!copy) return true;
    bool ok = false;
    char *save = NULL;
    for (char *dir = strtok_r(copy, ":", &save); dir; dir = strtok_r(NULL, ":", &save)) {
        char candidate[PATH_MAX];
        snprintf(candidate, sizeof(candidate), "%s/%s", dir, try_exec);
        if (access(candidate, X_OK) == 0) {
            ok = true;
            break;
        }
    }
    free(copy);
    return ok;
}

static bool list_contains_id(const SessionList *list, const char *id)
{
    for (int i = 0; i < list->count; i++)
        if (strcmp(list->items[i].id, id) == 0) return true;
    return false;
}

static void list_push(SessionList *list, const Session *session)
{
    if (list->count == list->cap) {
        int cap = list->cap ? list->cap * 2 : 16;
        Session *items = realloc(list->items, (size_t)cap * sizeof(*items));
        if (!items) return;
        list->items = items;
        list->cap = cap;
    }
    list->items[list->count++] = *session;
}

/* Parse one desktop file. Returns false when the entry is not displayable. */
static bool parse_desktop_file(const char *path, SessionType type,
                               const char *id, Session *out)
{
    size_t len = 0;
    char *data = read_text_file(path, &len);
    if (!data) return false;

    char name[256] = "";
    char name_zh[256] = "";
    char name_zh_cn[256] = "";
    char comment[512] = "";
    char comment_zh[512] = "";
    char comment_zh_cn[512] = "";
    char exec[512] = "";
    char desktop_names[256] = "";
    char try_exec[512] = "";
    bool hidden = false;
    bool no_display = false;
    bool in_desktop_entry = false;

    char *save = NULL;
    for (char *line = strtok_r(data, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        size_t n = strlen(line);
        while (n && (line[n - 1] == '\r' || line[n - 1] == ' ' || line[n - 1] == '\t'))
            line[--n] = '\0';
        char *s = trim_in_place(line);
        if (!*s || *s == '#') continue;
        if (*s == '[') {
            in_desktop_entry = strcmp(s, "[Desktop Entry]") == 0;
            continue;
        }
        if (!in_desktop_entry) continue;

        char *eq = strchr(s, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = trim_in_place(s);
        char *value = trim_in_place(eq + 1);

        if (strcmp(key, "Name") == 0) copy_str(name, sizeof(name), value);
        else if (strcmp(key, "Name[zh_CN]") == 0) copy_str(name_zh_cn, sizeof(name_zh_cn), value);
        else if (strcmp(key, "Name[zh]") == 0) copy_str(name_zh, sizeof(name_zh), value);
        else if (strcmp(key, "Comment") == 0) copy_str(comment, sizeof(comment), value);
        else if (strcmp(key, "Comment[zh_CN]") == 0) copy_str(comment_zh_cn, sizeof(comment_zh_cn), value);
        else if (strcmp(key, "Comment[zh]") == 0) copy_str(comment_zh, sizeof(comment_zh), value);
        else if (strcmp(key, "Exec") == 0) copy_str(exec, sizeof(exec), value);
        else if (strcmp(key, "DesktopNames") == 0) copy_str(desktop_names, sizeof(desktop_names), value);
        else if (strcmp(key, "TryExec") == 0) copy_str(try_exec, sizeof(try_exec), value);
        else if (strcmp(key, "Hidden") == 0) hidden = bool_value(value);
        else if (strcmp(key, "NoDisplay") == 0) no_display = bool_value(value);
    }
    free(data);

    if (hidden || no_display) return false;
    if (!executable_available(try_exec)) return false;

    const char *display_name = name;
    if (*name_zh_cn) display_name = name_zh_cn;
    else if (*name_zh) display_name = name_zh;
    if (!*display_name) display_name = id;

    const char *display_comment = comment;
    if (*comment_zh_cn) display_comment = comment_zh_cn;
    else if (*comment_zh) display_comment = comment_zh;

    memset(out, 0, sizeof(*out));
    copy_str(out->id, sizeof(out->id), id);
    copy_str(out->name, sizeof(out->name), display_name);
    copy_str(out->comment, sizeof(out->comment), display_comment);
    copy_str(out->exec, sizeof(out->exec), exec);
    copy_str(out->desktop_names, sizeof(out->desktop_names), desktop_names);
    copy_str(out->path, sizeof(out->path), path);
    out->type = type;
    return true;
}

static void scan_directory(SessionList *list, const char *dir, SessionType type)
{
    DIR *d = opendir(dir);
    if (!d) return;

    struct dirent *entry;
    while ((entry = readdir(d))) {
        if (entry->d_name[0] == '.') continue;
        size_t n = strlen(entry->d_name);
        if (n <= strlen(".desktop") ||
            strcmp(entry->d_name + n - strlen(".desktop"), ".desktop") != 0)
            continue;

        char id[160];
        size_t id_len = n - strlen(".desktop");
        if (id_len >= sizeof(id)) continue;
        memcpy(id, entry->d_name, id_len);
        id[id_len] = '\0';
        if (list_contains_id(list, id)) continue;

        char path[PATH_MAX];
        snprintf(path, sizeof(path), "%s/%s", dir, entry->d_name);
        Session session;
        if (parse_desktop_file(path, type, id, &session))
            list_push(list, &session);
    }
    closedir(d);
}

static int session_cmp(const void *a, const void *b)
{
    const Session *sa = a, *sb = b;
    if (sa->type != sb->type) return (int)sa->type - (int)sb->type;
    int by_name = strcasecmp(sa->name, sb->name);
    if (by_name) return by_name;
    return strcmp(sa->id, sb->id);
}

void session_list_discover(SessionList *list)
{
    memset(list, 0, sizeof(*list));

    char *home = home_dir();
    char user_sessions[PATH_MAX];
    bool have_home = home && *home;

    /* User entries first so they override identically named system files. */
    if (have_home) {
        snprintf(user_sessions, sizeof(user_sessions),
                 "%s/.local/share/wayland-sessions", home);
        scan_directory(list, user_sessions, SESSION_TYPE_WAYLAND);
        snprintf(user_sessions, sizeof(user_sessions),
                 "%s/.local/share/xsessions", home);
        scan_directory(list, user_sessions, SESSION_TYPE_X11);
    }

    scan_directory(list, "/usr/share/wayland-sessions", SESSION_TYPE_WAYLAND);
    scan_directory(list, "/usr/share/xsessions", SESSION_TYPE_X11);

    /* Some distributions also use the local prefixes. */
    scan_directory(list, "/usr/local/share/wayland-sessions", SESSION_TYPE_WAYLAND);
    scan_directory(list, "/usr/local/share/xsessions", SESSION_TYPE_X11);
    free(home);

    if (list->count > 1)
        qsort(list->items, (size_t)list->count, sizeof(*list->items), session_cmp);
}

void session_list_free(SessionList *list)
{
    free(list->items);
    memset(list, 0, sizeof(*list));
}

int session_list_default_index(const SessionList *list)
{
    for (int i = 0; i < list->count; i++)
        if (list->items[i].type == SESSION_TYPE_WAYLAND) return i;
    return list->count > 0 ? 0 : -1;
}

const char *session_type_name(SessionType type)
{
    return type == SESSION_TYPE_WAYLAND ? "Wayland" : "X11";
}

char *picker_target_user(void)
{
    const char *env = getenv("TAIJI_PICKER_USER");
    if (env && *env) return dup_str(env);

    size_t len = 0;
    static const char *config_paths[] = {
        "/etc/armdeck-picker.conf",
        "/etc/taiji/session-picker.conf",
        NULL,
    };
    for (int i = 0; config_paths[i]; i++) {
        char *conf = read_text_file(config_paths[i], &len);
        if (!conf) continue;
        char *save = NULL;
        for (char *line = strtok_r(conf, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
            char *s = trim_in_place(line);
            if (*s == '#' || !*s) continue;
            if (strncmp(s, "User=", 5) == 0) {
                char *user = trim_in_place(s + 5);
                if (*user) {
                    char *out = dup_str(user);
                    free(conf);
                    return out;
                }
            }
        }
        free(conf);
    }

    struct passwd *pw;
    setpwent();
    while ((pw = getpwent())) {
        if (pw->pw_uid < 1000 || pw->pw_uid >= 65534) continue;
        if (!pw->pw_dir || !*pw->pw_dir) continue;
        struct stat st;
        if (stat(pw->pw_dir, &st) != 0 || !S_ISDIR(st.st_mode)) continue;
        if (!pw->pw_name || !*pw->pw_name) continue;
        char *out = dup_str(pw->pw_name);
        endpwent();
        return out;
    }
    endpwent();
    return dup_str("armdeck");
}

void picker_user_list_free(UserList *list)
{
    if (!list) return;
    for (int i = 0; i < list->count; i++) free(list->names[i]);
    free(list->names);
    memset(list, 0, sizeof(*list));
}

static int user_name_cmp(const void *a, const void *b)
{
    const char *const *sa = a;
    const char *const *sb = b;
    return strcasecmp(*sa, *sb);
}

void picker_list_users(UserList *list)
{
    memset(list, 0, sizeof(*list));
    struct passwd *pw;
    setpwent();
    while ((pw = getpwent())) {
        if (pw->pw_uid < 1000 || pw->pw_uid >= 65534) continue;
        if (!pw->pw_name || !*pw->pw_name) continue;
        if (!pw->pw_dir || !*pw->pw_dir) continue;
        struct stat st;
        if (stat(pw->pw_dir, &st) != 0 || !S_ISDIR(st.st_mode)) continue;

        bool duplicate = false;
        for (int i = 0; i < list->count; i++) {
            if (strcmp(list->names[i], pw->pw_name) == 0) {
                duplicate = true;
                break;
            }
        }
        if (duplicate) continue;

        if (list->count == list->cap) {
            int cap = list->cap ? list->cap * 2 : 8;
            char **names = realloc(list->names, (size_t)cap * sizeof(char *));
            if (!names) break;
            list->names = names;
            list->cap = cap;
        }
        list->names[list->count++] = dup_str(pw->pw_name);
    }
    endpwent();
    if (list->count > 1)
        qsort(list->names, (size_t)list->count, sizeof(char *), user_name_cmp);
}

char *picker_config_dir(void)
{
    const char *env = getenv("TAIJI_PICKER_CONF_DIR");
    if (env && *env) return dup_str(env);
    return dup_str("/etc");
}

static bool parse_timeout_value(const char *value, int *out)
{
    if (!value || !*value) return false;
    char *end = NULL;
    long v = strtol(value, &end, 10);
    if (end == value || !end || *end != '\0') return false;
    if (v < 0 || v > 3600) return false;
    *out = (int)v;
    return true;
}

static bool atomic_write_text(const char *path, const char *content,
                              char *err, size_t err_size);

char *picker_timeout_config_path(void)
{
    char *dir = picker_config_dir();
    if (!dir) return NULL;
    size_t size = strlen(dir) + 32;
    char *path = malloc(size);
    if (path)
        snprintf(path, size, "%s/armdeck-picker.conf", dir);
    free(dir);
    return path;
}

int picker_config_timeout(void)
{
    const char *env = getenv("TAIJI_PICKER_TIMEOUT");
    int value = 15;
    if (env && *env) {
        if (parse_timeout_value(env, &value)) return value;
    }

    const char *paths[3];
    char *primary = picker_timeout_config_path();
    paths[0] = primary;
    paths[1] = "/etc/taiji/session-picker.conf";
    paths[2] = NULL;
    for (int i = 0; paths[i]; i++) {
        size_t len = 0;
        char *conf = read_text_file(paths[i], &len);
        (void)len;
        if (!conf) continue;
        char *save = NULL;
        for (char *line = strtok_r(conf, "\n", &save); line;
             line = strtok_r(NULL, "\n", &save)) {
            char *s = trim_in_place(line);
            if (*s == '#' || !*s) continue;
            if (strncmp(s, "Timeout=", 8) != 0) continue;
            char *v = trim_in_place(s + 8);
            if (parse_timeout_value(v, &value)) {
                free(conf);
                free(primary);
                return value;
            }
        }
        free(conf);
    }
    free(primary);
    return 15;
}

bool picker_save_timeout(int seconds, char *err, size_t err_size)
{
    if (err && err_size) err[0] = '\0';
    if (seconds < 0 || seconds > 3600) {
        if (err && err_size) snprintf(err, err_size, "invalid timeout");
        return false;
    }
    char *path = picker_timeout_config_path();
    if (!path) return false;

    size_t old_len = 0;
    char *old = read_text_file(path, &old_len);
    char *out = malloc((old ? old_len : 0) + 64);
    if (!out) {
        free(old);
        free(path);
        return false;
    }
    size_t used = 0;

    if (old) {
        char *copy = dup_str(old);
        char *save = NULL;
        for (char *line = strtok_r(copy, "\n", &save); line;
             line = strtok_r(NULL, "\n", &save)) {
            while (*line == '\r') line++;
            char *trim = line;
            while (*trim == ' ' || *trim == '\t') trim++;
            if (strncmp(trim, "Timeout=", 8) == 0) continue;
            size_t n = strlen(line);
            memcpy(out + used, line, n);
            used += n;
            out[used++] = '\n';
        }
        free(copy);
        free(old);
    }
    int n = snprintf(out + used, 64, "Timeout=%d\n", seconds);
    if (n <= 0) {
        free(out);
        free(path);
        return false;
    }
    used += (size_t)n;
    bool ok = atomic_write_text(path, out, err, err_size);
    free(out);
    free(path);
    return ok;
}

static bool mkdir_p_local(const char *path)
{
    char tmp[PATH_MAX];
    if (!path || !*path || strlen(path) >= sizeof(tmp)) return false;
    snprintf(tmp, sizeof(tmp), "%s", path);
    for (char *p = tmp + 1; *p; p++) {
        if (*p != '/') continue;
        *p = '\0';
        if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return false;
        *p = '/';
    }
    if (mkdir(tmp, 0755) != 0 && errno != EEXIST) return false;
    return true;
}

static bool valid_config_value(const char *value);

static bool atomic_write_text(const char *path, const char *content,
                              char *err, size_t err_size)
{
    char dirbuf[AUTOLOGIN_PATH_MAX];
    snprintf(dirbuf, sizeof(dirbuf), "%s", path);
    char *slash = strrchr(dirbuf, '/');
    if (!slash) {
        if (err && err_size) snprintf(err, err_size, "invalid path %s", path);
        return false;
    }
    *slash = '\0';
    if (!mkdir_p_local(dirbuf)) {
        if (err && err_size)
            snprintf(err, err_size, "cannot create %s: %s", dirbuf, strerror(errno));
        return false;
    }

    char temp_path[AUTOLOGIN_PATH_MAX];
    int n = snprintf(temp_path, sizeof(temp_path), "%s/.tmp.XXXXXX", dirbuf);
    if (n < 0 || (size_t)n >= sizeof(temp_path)) {
        if (err && err_size) snprintf(err, err_size, "path too long");
        return false;
    }

    int fd = mkstemp(temp_path);
    if (fd < 0) {
        if (err && err_size)
            snprintf(err, err_size, "cannot create temp file in %s: %s",
                     dirbuf, strerror(errno));
        return false;
    }

    bool ok = true;
    size_t len = strlen(content);
    size_t written = 0;
    if (fchmod(fd, 0644) != 0) ok = false;
    while (ok && written < len) {
        ssize_t w = write(fd, content + written, len - written);
        if (w < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        written += (size_t)w;
    }
    if (ok && fsync(fd) != 0) ok = false;
    if (close(fd) != 0) ok = false;
    if (ok && rename(temp_path, path) != 0) ok = false;
    if (!ok) {
        if (err && err_size)
            snprintf(err, err_size, "cannot write %s: %s", path, strerror(errno));
        unlink(temp_path);
    }
    return ok;
}

char *picker_default_session_path(void)
{
    char *dir = picker_config_dir();
    if (!dir) return NULL;
    size_t size = strlen(dir) + 48;
    char *path = malloc(size);
    if (path)
        snprintf(path, size, "%s/armdeck-picker/default-session", dir);
    free(dir);
    return path;
}

char *picker_read_default_session(void)
{
    char *path = picker_default_session_path();
    if (!path) return NULL;
    size_t len = 0;
    char *data = read_text_file(path, &len);
    free(path);
    (void)len;
    if (!data) return NULL;
    char *s = data;
    while (*s && isspace((unsigned char)*s)) s++;
    char *end = s + strlen(s);
    while (end > s && isspace((unsigned char)end[-1])) end--;
    *end = '\0';
    char *out = *s ? dup_str(s) : NULL;
    free(data);
    return out;
}

bool picker_write_default_session(const char *session_id,
                                  char *err, size_t err_size)
{
    if (err && err_size) err[0] = '\0';
    if (!valid_config_value(session_id)) {
        if (err && err_size) snprintf(err, err_size, "invalid session id");
        return false;
    }
    char *path = picker_default_session_path();
    if (!path) return false;
    char content[256];
    int n = snprintf(content, sizeof(content), "%s\n", session_id);
    bool ok = n > 0 && (size_t)n < sizeof(content) &&
              atomic_write_text(path, content, err, err_size);
    free(path);
    return ok;
}

static bool valid_config_value(const char *value)
{
    if (!value || !*value) return false;
    for (const char *p = value; *p; p++) {
        if (*p == '\n' || *p == '\r') return false;
    }
    return true;
}

bool picker_write_autologin(const char *session_id, const char *user,
                            char *err, size_t err_size)
{
    if (err && err_size) err[0] = '\0';
    if (!valid_config_value(session_id)) {
        if (err && err_size) snprintf(err, err_size, "invalid session id");
        return false;
    }
    if (!valid_config_value(user)) {
        if (err && err_size) snprintf(err, err_size, "invalid user name");
        return false;
    }

    char *dir = picker_config_dir();
    if (!dir) return false;
    char conf_dir[AUTOLOGIN_PATH_MAX];
    char final_path[AUTOLOGIN_PATH_MAX];
    char temp_path[AUTOLOGIN_PATH_MAX];

    int n1 = snprintf(conf_dir, sizeof(conf_dir), "%s/sddm.conf.d", dir);
    int n2 = snprintf(final_path, sizeof(final_path), "%s/%s", conf_dir, AUTOLOGIN_FILE);
    int n3 = snprintf(temp_path, sizeof(temp_path), "%s/.%s.tmp.XXXXXX", conf_dir, AUTOLOGIN_FILE);
    if (n1 < 0 || (size_t)n1 >= sizeof(conf_dir) ||
        n2 < 0 || (size_t)n2 >= sizeof(final_path) ||
        n3 < 0 || (size_t)n3 >= sizeof(temp_path)) {
        if (err && err_size) snprintf(err, err_size, "config path too long");
        free(dir);
        return false;
    }

    if (!mkdir_p_local(conf_dir)) {
        if (err && err_size)
            snprintf(err, err_size, "cannot create %s: %s", conf_dir, strerror(errno));
        free(dir);
        return false;
    }

    char content[1024];
    int content_len = snprintf(content, sizeof(content),
                               "[Autologin]\n"
                               "User=%s\n"
                               "Session=%s\n"
                               "Relogin=false\n",
                               user, session_id);
    if (content_len <= 0 || (size_t)content_len >= sizeof(content)) {
        if (err && err_size) snprintf(err, err_size, "autologin config too long");
        free(dir);
        return false;
    }

    int fd = mkstemp(temp_path);
    if (fd < 0) {
        if (err && err_size)
            snprintf(err, err_size, "cannot create temp file in %s: %s",
                     conf_dir, strerror(errno));
        free(dir);
        return false;
    }

    bool ok = true;
    if (fchmod(fd, 0644) != 0) ok = false;
    size_t written = 0;
    while (ok && written < (size_t)content_len) {
        ssize_t n = write(fd, content + written, (size_t)content_len - written);
        if (n < 0) {
            if (errno == EINTR) continue;
            ok = false;
            break;
        }
        written += (size_t)n;
    }
    if (ok && fsync(fd) != 0) ok = false;
    if (close(fd) != 0) ok = false;
    if (ok && rename(temp_path, final_path) != 0) ok = false;

    if (ok) {
        /* Persist the rename itself; best effort, some filesystems refuse it. */
        int dfd = open(conf_dir, O_RDONLY | O_DIRECTORY | O_CLOEXEC);
        if (dfd >= 0) {
            fsync(dfd);
            close(dfd);
        }
    } else {
        if (err && err_size)
            snprintf(err, err_size, "cannot write %s: %s", final_path, strerror(errno));
        unlink(temp_path);
    }

    free(dir);
    return ok;
}

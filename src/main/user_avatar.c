// SPDX-License-Identifier: GPL-3.0-or-later
/*
 * Linux-compatible user avatar support.
 *
 * Storage follows the desktop ecosystem instead of a Taiji-private image:
 *   - AccountsService: org.freedesktop.Accounts User.Icon / SetIconFile()
 *     (used by KDE System Settings, GNOME, GDM and modern SDDM)
 *   - ~/.face and ~/.face.icon (classic / SDDM fallback, .face.icon is a
 *     symlink to .face)
 *   - /usr/share/sddm/faces/<user>.face.icon or [Theme] FacesDir
 *
 * Images are normalized to a 512x512 square PNG so SDDM and every reader get
 * a predictable format.  Built-in avatars live in <assets>/avatars.
 */
#define _GNU_SOURCE
#include "user_avatar.h"
#include "layout_home_util.h"
#include "util.h"

#include <gio/gio.h>
#include <limits.h>
#include <png.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define AVATAR_SIZE 512

static void set_err(char *err, size_t n, const char *msg)
{
    if (err && n) snprintf(err, n, "%s", msg ? msg : "");
}

static void avatar_cache_dir(char *out, size_t n)
{
    const char *xdg = getenv("XDG_CACHE_HOME");
    if (xdg && *xdg) {
        snprintf(out, n, "%s/taiji", xdg);
    } else {
        const char *home = getenv("HOME");
        snprintf(out, n, "%s/.cache/taiji", home && *home ? home : "/tmp");
    }
}

static const char *avatar_home(void)
{
    const char *home = getenv("HOME");
    return (home && *home) ? home : "/tmp";
}

static bool write_png_argb(const char *path, const uint32_t *argb, int w, int h)
{
    if (!path || !argb || w <= 0 || h <= 0) return false;
    size_t count = (size_t)w * (size_t)h;
    uint8_t *rgba = (uint8_t *)malloc(count * 4u);
    if (!rgba) return false;
    for (size_t i = 0; i < count; i++) {
        uint32_t p = argb[i];
        rgba[i * 4 + 0] = (uint8_t)((p >> 16) & 0xFFu);
        rgba[i * 4 + 1] = (uint8_t)((p >> 8) & 0xFFu);
        rgba[i * 4 + 2] = (uint8_t)(p & 0xFFu);
        rgba[i * 4 + 3] = (uint8_t)((p >> 24) & 0xFFu);
    }
    png_image image;
    memset(&image, 0, sizeof(image));
    image.version = PNG_IMAGE_VERSION;
    image.width = (png_uint_32)w;
    image.height = (png_uint_32)h;
    image.format = PNG_FORMAT_RGBA;
    bool ok = png_image_write_to_file(&image, path, 0, rgba, 0, NULL) != 0;
    free(rgba);
    return ok;
}

/* ── AccountsService D-Bus (system bus) ─────────────────────────────────── */

static bool accounts_user_path(char *out, size_t n)
{
    if (!out || n == 0) return false;
    out[0] = '\0';
    GError *err = NULL;
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &err);
    if (!bus) {
        if (err)
            fprintf(stderr, "[avatar] system bus unavailable: %s\n", err->message);
        g_clear_error(&err);
        return false;
    }
    GVariant *ret = g_dbus_connection_call_sync(
        bus,
        "org.freedesktop.Accounts",
        "/org/freedesktop/Accounts",
        "org.freedesktop.Accounts",
        "FindUserById",
        g_variant_new("(x)", (gint64)getuid()),
        G_VARIANT_TYPE("(o)"),
        G_DBUS_CALL_FLAGS_NONE, 2500, NULL, &err);
    bool ok = false;
    if (ret) {
        const char *path = NULL;
        g_variant_get(ret, "(&o)", &path);
        if (path && *path) {
            snprintf(out, n, "%s", path);
            ok = true;
        }
        g_variant_unref(ret);
    } else if (err) {
        fprintf(stderr, "[avatar] AccountsService FindUserById failed: %s\n",
                err->message);
    }
    g_clear_error(&err);
    g_object_unref(bus);
    return ok;
}

static bool accounts_get_icon_path(char *out, size_t n)
{
    if (!out || n == 0) return false;
    out[0] = '\0';
    char upath[256];
    if (!accounts_user_path(upath, sizeof(upath))) return false;
    GError *err = NULL;
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &err);
    if (!bus) {
        g_clear_error(&err);
        return false;
    }
    bool ok = false;
    /* Modern accounts-daemon exposes IconFile; older releases used Icon. */
    static const char *const props[] = { "IconFile", "Icon" };
    for (size_t pi = 0; pi < sizeof(props) / sizeof(props[0]) && !ok; pi++) {
        g_clear_error(&err);
        GVariant *ret = g_dbus_connection_call_sync(
            bus, "org.freedesktop.Accounts", upath,
            "org.freedesktop.DBus.Properties", "Get",
            g_variant_new("(ss)", "org.freedesktop.Accounts.User", props[pi]),
            G_VARIANT_TYPE("(v)"),
            G_DBUS_CALL_FLAGS_NONE, 1200, NULL, &err);
        if (!ret) continue;
        GVariant *v = NULL;
        g_variant_get(ret, "(v)", &v);
        if (v) {
            GVariant *inner = g_variant_is_of_type(v, G_VARIANT_TYPE_VARIANT)
                                  ? g_variant_get_variant(v)
                                  : g_variant_ref(v);
            if (inner && g_variant_is_of_type(inner, G_VARIANT_TYPE_STRING)) {
                const char *p = g_variant_get_string(inner, NULL);
                if (p && *p) {
                    snprintf(out, n, "%s", p);
                    ok = true;
                }
            }
            if (inner) g_variant_unref(inner);
            g_variant_unref(v);
        }
        g_variant_unref(ret);
    }
    g_clear_error(&err);
    g_object_unref(bus);
    return ok;
}

static bool accounts_set_icon_file(const char *path)
{
    char upath[256];
    if (!accounts_user_path(upath, sizeof(upath))) return false;
    GError *err = NULL;
    GDBusConnection *bus = g_bus_get_sync(G_BUS_TYPE_SYSTEM, NULL, &err);
    if (!bus) {
        g_clear_error(&err);
        return false;
    }
    GVariant *ret = g_dbus_connection_call_sync(
        bus, "org.freedesktop.Accounts", upath,
        "org.freedesktop.Accounts.User", "SetIconFile",
        g_variant_new("(s)", path ? path : ""),
        NULL, G_DBUS_CALL_FLAGS_NONE, 2500, NULL, &err);
    bool ok = ret != NULL;
    if (ret) g_variant_unref(ret);
    if (err) {
        fprintf(stderr, "[avatar] AccountsService SetIconFile failed: %s\n",
                err->message ? err->message : "unknown");
        g_clear_error(&err);
    }
    g_object_unref(bus);
    return ok;
}

/* ── Avatar source resolution ───────────────────────────────────────────── */

static const char *avatar_username(void)
{
    static char name[128];
    if (name[0]) return name;
    struct passwd *pw = getpwuid(getuid());
    if (pw && pw->pw_name && *pw->pw_name)
        snprintf(name, sizeof(name), "%s", pw->pw_name);
    else {
        const char *user = getenv("USER");
        snprintf(name, sizeof(name), "%s", user && *user ? user : "");
    }
    return name;
}

static bool avatar_prefer_face(void)
{
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/avatar-prefer-face", taiji_config_dir());
    return access(path, F_OK) == 0;
}

static bool avatar_file_ok(const char *path)
{
    if (!path || !*path) return false;
    struct stat st;
    return stat(path, &st) == 0 && S_ISREG(st.st_mode) && st.st_size > 0;
}

static void read_sddm_faces_dir(char *out, size_t n)
{
    const char *defaults[] = { "/etc/sddm.conf", "/etc/sddm.conf.d/kde_settings.conf" };
    for (size_t i = 0; i < sizeof(defaults) / sizeof(defaults[0]); i++) {
        size_t len = 0;
        char *data = read_file(defaults[i], &len);
        if (!data) continue;
        char *save = NULL;
        for (char *line = strtok_r(data, "\n", &save); line;
             line = strtok_r(NULL, "\n", &save)) {
            char *p = line;
            while (*p == ' ' || *p == '\t') p++;
            if (strncmp(p, "FacesDir=", 9) == 0) {
                p += 9;
                while (*p == ' ' || *p == '\t') p++;
                char *e = p + strlen(p);
                while (e > p && (e[-1] == '\r' || e[-1] == ' ' || e[-1] == '\t'))
                    *--e = '\0';
                if (*p) snprintf(out, n, "%s", p);
            }
        }
        free(data);
        if (out[0]) return;
    }
}

static bool avatar_resolve_source(char *out, size_t n)
{
    const char *home = avatar_home();
    const char *user = avatar_username();
    char face_icon[PATH_MAX], face[PATH_MAX];
    snprintf(face_icon, sizeof(face_icon), "%s/.face.icon", home);
    snprintf(face, sizeof(face), "%s/.face", home);

    /* AccountsService is the canonical desktop source (KDE, GNOME, GDM and
     * modern SDDM all read it).  ~/.face wins only when a Taiji write could
     * not update AccountsService. */
    if (!avatar_prefer_face()) {
        char accounts[PATH_MAX] = "";
        if (accounts_get_icon_path(accounts, sizeof(accounts)) &&
            avatar_file_ok(accounts)) {
            snprintf(out, n, "%s", accounts);
            return true;
        }
    }
    if (avatar_file_ok(face_icon)) {
        /* Resolve the symlink so the mtime cache key follows ~/.face. */
        char real[PATH_MAX];
        if (realpath(face_icon, real) && avatar_file_ok(real))
            snprintf(out, n, "%s", real);
        else
            snprintf(out, n, "%s", face_icon);
        return true;
    }
    if (avatar_file_ok(face)) {
        snprintf(out, n, "%s", face);
        return true;
    }
    if (user && *user) {
        char faces_dir[PATH_MAX] = "/usr/share/sddm/faces";
        char tmp[PATH_MAX] = "";
        read_sddm_faces_dir(tmp, sizeof(tmp));
        if (tmp[0]) snprintf(faces_dir, sizeof(faces_dir), "%s", tmp);
        char sddm_face[PATH_MAX];
        snprintf(sddm_face, sizeof(sddm_face), "%s/%s.face.icon",
                 faces_dir, user);
        if (avatar_file_ok(sddm_face)) {
            snprintf(out, n, "%s", sddm_face);
            return true;
        }
    }
    return false;
}

/* ── Cached square PNG for LVGL ─────────────────────────────────────────── */

static void prune_avatar_cache(const char *dir, const char *keep_name)
{
    int count = 0;
    char **items = list_dir(dir, &count);
    if (!items) return;
    for (int i = 0; i < count; i++) {
        if (strncmp(items[i], "avatar-", 7) != 0) continue;
        if (keep_name && strcmp(items[i], keep_name) == 0) continue;
        char path[PATH_MAX];
        snprintf(path, sizeof(path), "%s/%s", dir, items[i]);
        unlink(path);
    }
    free_strv(items, count);
}

const char *user_avatar_ui_path(void)
{
    static char ui[PATH_MAX];
    ui[0] = '\0';
    char src[PATH_MAX];
    if (!avatar_resolve_source(src, sizeof(src))) return NULL;
    struct stat st;
    if (stat(src, &st) != 0) return NULL;
    long long ns = 0;
#if defined(__linux__)
    ns = (long long)st.st_mtim.tv_nsec;
#elif defined(__APPLE__)
    ns = (long long)st.st_mtimespec.tv_nsec;
#endif
    char dir[PATH_MAX];
    avatar_cache_dir(dir, sizeof(dir));
    mkdir_p(dir);
    char name[192];
    /* v2: previous builds could write stale decoded pixels into this cache
     * (LVGL image cache hit on the unchanged AccountsService path), so use a
     * fresh filename suffix to invalidate those entries. */
    snprintf(name, sizeof(name), "avatar-%lld-%lld-%lld-v2.png",
             (long long)st.st_mtime, ns, (long long)st.st_size);
    char path[PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s", dir, name);
    if (!file_exists(path)) {
        uint32_t *px = lh_image_decode_cover_square(src, AVATAR_SIZE);
        if (!px) return NULL;
        char tmp[PATH_MAX];
        snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid());
        bool ok = write_png_argb(tmp, px, AVATAR_SIZE, AVATAR_SIZE);
        free(px);
        if (!ok) {
            unlink(tmp);
            return NULL;
        }
        chmod(tmp, 0644);
        if (rename(tmp, path) != 0) {
            unlink(tmp);
            return NULL;
        }
        prune_avatar_cache(dir, name);
    }
    snprintf(ui, sizeof(ui), "%s", path);
    return ui;
}

/* ── Set / reset avatar ─────────────────────────────────────────────────── */

static bool copy_file_mode(const char *src, const char *dst)
{
    size_t len = 0;
    char *data = read_file(src, &len);
    if (!data) return false;
    char tmp[PATH_MAX];
    snprintf(tmp, sizeof(tmp), "%s.tmp.%d", dst, (int)getpid());
    bool ok = write_file_atomic(tmp, data, len);
    free(data);
    if (!ok) {
        unlink(tmp);
        return false;
    }
    chmod(tmp, 0644);
    if (rename(tmp, dst) != 0) {
        unlink(tmp);
        return false;
    }
    return true;
}

bool user_avatar_set_file(const char *src_path, char *err, size_t err_size)
{
    set_err(err, err_size, "");
    if (!src_path || !*src_path || !file_exists(src_path) ||
        !util_is_image_path(src_path)) {
        set_err(err, err_size, "请选择 PNG/JPG/WebP/BMP 图片");
        return false;
    }
    uint32_t *px = lh_image_decode_cover_square(src_path, AVATAR_SIZE);
    if (!px) {
        set_err(err, err_size, "图片无法读取");
        return false;
    }
    const char *home = avatar_home();
    char face[PATH_MAX], tmp_face[PATH_MAX];
    snprintf(face, sizeof(face), "%s/.face", home);
    snprintf(tmp_face, sizeof(tmp_face), "%s/.face.tmp.%d", home, (int)getpid());
    bool ok = write_png_argb(tmp_face, px, AVATAR_SIZE, AVATAR_SIZE);
    char dir[PATH_MAX], upload[PATH_MAX];
    avatar_cache_dir(dir, sizeof(dir));
    mkdir_p(dir);
    snprintf(upload, sizeof(upload), "%s/avatar-upload-%d.png", dir, (int)getpid());
    if (ok) ok = write_png_argb(upload, px, AVATAR_SIZE, AVATAR_SIZE);
    free(px);
    if (!ok) {
        unlink(tmp_face);
        unlink(upload);
        set_err(err, err_size, "无法写入头像文件");
        return false;
    }
    chmod(tmp_face, 0644);
    chmod(upload, 0644);
    if (rename(tmp_face, face) != 0) {
        unlink(tmp_face);
        unlink(upload);
        set_err(err, err_size, "无法写入头像文件");
        return false;
    }
    chmod(face, 0644);

    char face_icon[PATH_MAX];
    snprintf(face_icon, sizeof(face_icon), "%s/.face.icon", home);
    unlink(face_icon);
    if (symlink(".face", face_icon) != 0)
        copy_file_mode(face, face_icon);

    /* Keep KDE/GNOME/GDM and modern SDDM in sync.  If the system bus or
     * polkit refuses this, remember to prefer ~/.face so Taiji/SDDM still
     * show the new image instead of a stale AccountsService icon. */
    bool accounts_ok = accounts_set_icon_file(upload);
    char marker[PATH_MAX];
    snprintf(marker, sizeof(marker), "%s/avatar-prefer-face",
             taiji_config_dir());
    if (accounts_ok) {
        unlink(marker);
    } else {
        mkdir_p(taiji_config_dir());
        FILE *mf = fopen(marker, "w");
        if (mf) {
            fputs("1\n", mf);
            fclose(mf);
        }
    }
    unlink(upload);
    return true;
}

bool user_avatar_reset(char *err, size_t err_size)
{
    set_err(err, err_size, "");
    const char *home = avatar_home();
    char face_icon[PATH_MAX], face[PATH_MAX];
    snprintf(face_icon, sizeof(face_icon), "%s/.face.icon", home);
    snprintf(face, sizeof(face), "%s/.face", home);
    unlink(face_icon);
    unlink(face);
    char marker[PATH_MAX];
    snprintf(marker, sizeof(marker), "%s/avatar-prefer-face",
             taiji_config_dir());
    unlink(marker);
    accounts_set_icon_file("");
    return true;
}

/* ── Built-in avatar directory (<assets>/avatars) ───────────────────────── */

typedef struct {
    char *path;
    char *label;
} BuiltinAvatar;

static BuiltinAvatar g_builtins[64];
static int g_builtin_count;

static void builtin_clear(void)
{
    for (int i = 0; i < g_builtin_count; i++) {
        free(g_builtins[i].path);
        free(g_builtins[i].label);
    }
    g_builtin_count = 0;
}

static int builtin_cmp(const void *a, const void *b)
{
    const BuiltinAvatar *aa = (const BuiltinAvatar *)a;
    const BuiltinAvatar *bb = (const BuiltinAvatar *)b;
    return strcasecmp(aa->label, bb->label);
}

void user_avatar_builtin_rescan(void)
{
    builtin_clear();
    const char *root = taiji_asset_root();
    if (!root || !*root) return;
    char dir[PATH_MAX];
    snprintf(dir, sizeof(dir), "%s/avatars", root);
    int count = 0;
    char **items = list_dir(dir, &count);
    if (!items) return;
    for (int i = 0; i < count && g_builtin_count < 64; i++) {
        if (!util_is_image_path(items[i])) continue;
        char path[PATH_MAX];
        snprintf(path, sizeof(path), "%s/%s", dir, items[i]);
        if (!file_exists(path)) continue;
        char label[128];
        snprintf(label, sizeof(label), "%s", items[i]);
        char *dot = strrchr(label, '.');
        if (dot && dot != label) *dot = '\0';
        for (char *p = label; *p; p++)
            if (*p == '_') *p = ' ';
        g_builtins[g_builtin_count].path = xstrdup(path);
        g_builtins[g_builtin_count].label = xstrdup(label);
        g_builtin_count++;
    }
    free_strv(items, count);
    if (g_builtin_count > 1)
        qsort(g_builtins, (size_t)g_builtin_count, sizeof(g_builtins[0]),
              builtin_cmp);
}

int user_avatar_builtin_count(void) { return g_builtin_count; }

const char *user_avatar_builtin_path(int index)
{
    if (index < 0 || index >= g_builtin_count) return NULL;
    return g_builtins[index].path;
}

const char *user_avatar_builtin_label(int index)
{
    if (index < 0 || index >= g_builtin_count) return NULL;
    return g_builtins[index].label;
}

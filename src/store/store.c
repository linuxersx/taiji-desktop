// SPDX-License-Identifier: GPL-3.0-or-later
#define _GNU_SOURCE
#include "store.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <ctype.h>

extern StoreBackend store_pacman_backend;
extern StoreBackend store_flatpak_backend;

static StoreBackend *g_backends[] = {
    &store_pacman_backend,
    &store_flatpak_backend,
};

bool store_list_push(StorePackageList *list, const StorePackage *pkg)
{
    if (!list || !pkg) return false;
    if (list->count == list->capacity) {
        int cap = list->capacity ? list->capacity * 2 : 256;
        StorePackage *items = realloc(list->items,
                                      (size_t)cap * sizeof(StorePackage));
        if (!items) return false;
        list->items = items;
        list->capacity = cap;
    }
    list->items[list->count++] = *pkg;
    return true;
}

void store_list_free(StorePackageList *list)
{
    if (!list) return;
    free(list->items);
    list->items = NULL;
    list->count = 0;
    list->capacity = 0;
}

StorePackage *store_list_find(StorePackageList *list, const char *source,
                              const char *id)
{
    if (!list || !source || !id) return NULL;
    for (int i = 0; i < list->count; i++) {
        if (strcmp(list->items[i].source, source) == 0 &&
            strcmp(list->items[i].id, id) == 0)
            return &list->items[i];
    }
    return NULL;
}

static bool cat_has_any(const char *hay, const char *const *words)
{
    if (!hay || !*hay) return false;
    for (int i = 0; words[i]; i++)
        if (strcasestr(hay, words[i])) return true;
    return false;
}

const char *store_category_from_text(const char *id, const char *name,
                                     const char *description,
                                     const char *groups)
{
    static const char *const g_game[] = {"game", NULL};
    static const char *const g_dev[] = {"development", "devel", NULL};
    static const char *const g_media[] = {"multimedia", "sound", "video",
                                           "audio", NULL};
    static const char *const g_net[] = {"network", "internet", NULL};
    static const char *const g_system[] = {"system", "base", NULL};
    static const char *const g_desktop[] = {"xorg", "gnome", "kde", NULL};
    static const char *const t_game[] = {
        "game", "gaming", "arcade", "libretro", "retroarch", "dosbox",
        "scummvm", "gamepad", "game boy", "nintendo", "playstation",
        "sega genesis", "snes", "famicom", "commodore", "atari", "amiga",
        "psp", "mame", "multi-system emulator", "emulator", "游戏", NULL
    };
    static const char *const t_game_not[] = {
        "terminal emulator", "terminal emulation", "curses emulation",
        "content delivery network", "input event", "pipe organ", NULL
    };
    static const char *const t_dev[] = {
        "development", "developer", "programming", "compiler", "debugger",
        " sdk", "toolchain", "build system", "version control",
        "code editor", "ide ", "开发", NULL
    };
    static const char *const t_media[] = {
        "audio player", "music player", "video player", "media player",
        "video editor", "audio editor", "image editor", "image viewer",
        "image manipulation", "photo", "camera", "recorder", "screenshot",
        "streaming", "paint", "drawing", "multimedia", "digital audio",
        "sound", "music", "video", "audio", "graphics", "codec", "ffmpeg",
        "gstreamer", "media converter", "影音", "音", NULL
    };
    static const char *const t_net[] = {
        "browser", "web server", "http server", "vpn", "ssh client",
        "ssh server", "ftp", "chat", "messenger", "email client",
        "mail client", "torrent", "download", "wifi", "wireless",
        "remote desktop", "proxy server", "network monitor",
        "network manager", "file sharing", "instant messaging",
        "网络", NULL
    };
    static const char *const t_system[] = {
        "firmware", "microcode", "initramfs", "linux-firmware", "system",
        "file system", "filesystem", "mount", "systemd", "系统", NULL
    };
    static const char *const t_desktop[] = {
        "desktop", "window manager", "wallpaper", "theme", "file manager",
        "桌面", NULL
    };
    if (groups && *groups) {
        if (cat_has_any(groups, g_game)) return "games";
        if (cat_has_any(groups, g_dev)) return "development";
        if (cat_has_any(groups, g_media)) return "media";
        if (cat_has_any(groups, g_net)) return "network";
        if (cat_has_any(groups, g_system)) return "system";
        if (cat_has_any(groups, g_desktop)) return "desktop";
    }
    char buf[1024];
    snprintf(buf, sizeof(buf), "%s %s %s", id ? id : "", name ? name : "",
             description ? description : "");
    for (char *p = buf; *p; p++)
        if (*p >= 'A' && *p <= 'Z') *p = (char)(*p - 'A' + 'a');
    if (cat_has_any(buf, t_system)) return "system";
    if (cat_has_any(buf, t_game) && !cat_has_any(buf, t_game_not))
        return "games";
    if (cat_has_any(buf, t_media)) return "media";
    if (cat_has_any(buf, t_net)) return "network";
    if (cat_has_any(buf, t_dev)) return "development";
    if (cat_has_any(buf, t_desktop)) return "desktop";
    return "utility";
}

int store_backend_count(void)
{
    return (int)(sizeof(g_backends) / sizeof(g_backends[0]));
}

StoreBackend *store_backend_at(int index)
{
    if (index < 0 || index >= store_backend_count()) return NULL;
    return g_backends[index];
}

StoreBackend *store_backend_find(const char *source)
{
    if (!source) return NULL;
    for (int i = 0; i < store_backend_count(); i++) {
        if (strcmp(g_backends[i]->source, source) == 0) return g_backends[i];
    }
    return NULL;
}

const char *store_helper_path(void)
{
    const char *env = getenv("TAIJI_STORE_HELPER");
    if (env && *env) return env;
    return "/usr/libexec/taiji/taiji-store-helper";
}

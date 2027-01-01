// SPDX-License-Identifier: GPL-3.0-or-later
#include "config.h"
#include "util.h"

#include <ctype.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static char *config_file_path(char *buf, size_t n)
{
    snprintf(buf, n, "%s/config.ini", taiji_config_dir());
    return buf;
}

void config_init(Config *c)
{
    memset(c, 0, sizeof(*c));
    c->swap_ab = false;
    c->swap_xy = false;
    c->swap_ps = false;
    c->custom_mapping = false;
    c->map_confirm = -1;
    c->map_cancel = -1;
    c->map_menu1 = -1;
    c->map_menu2 = -1;
    c->language = 0;
    c->theme = 0;
    c->theme_name[0] = '\0';
    c->layout_name[0] = '\0';
    c->app_favorites[0] = '\0';
    c->app_pinned[0] = '\0';
    c->theme_auto = false;
    c->auto_dark_min = -1;
    c->auto_light_min = -1;
    c->sound = true;
    c->volume = 60;
    c->ui_scale = 100;
    c->ui_scale_auto = true;
    c->app_scale = 0;
    c->refresh_hz = 0;
    c->render_scale = 100;
    c->auto_screen_off_sec = 300;
    snprintf(c->renderer, sizeof(c->renderer), "opengles2");
    c->glass_opacity = 70;
    c->bg_dim = 40;
    c->glass_tint = 0;
    c->glass_outline = true;
    c->focus_gradient = 4;
    c->icon_border = 0;
    c->grid_columns = 0;
    c->scan_on_start = true;
    c->show_cover_panel = true;
#if defined(__linux__) && (defined(__aarch64__) || defined(__arm__))
    c->low_power = true;
#else
    c->low_power = false;
#endif
    c->app_mode = 0;
    c->max_paused_apps = 1;
    c->store_pkg_type = 1;
    c->store_pkg_chosen = false;
    c->store_pacman_source = 1;
    c->store_flatpak_source = 1;
    c->freq_persist = false;
    c->freq_limits[0] = '\0';
    c->fan_persist = false;
    c->fan_auto = false;
    c->fan_percent = 30;
    {
        struct passwd *pw = getpwuid(getuid());
        snprintf(c->ssh_user, sizeof(c->ssh_user), "%s",
                 (pw && pw->pw_name && pw->pw_name[0]) ? pw->pw_name : "armdeck");
    }
    snprintf(c->ssh_password, sizeof(c->ssh_password), "armdeck");
    c->ssh_port = 22;
    snprintf(c->jl_color, sizeof(c->jl_color), "#2be0d8");
    c->jl_brightness = 50;
    snprintf(c->jl_side, sizeof(c->jl_side), "both");
    snprintf(c->jl_mode, sizeof(c->jl_mode), "static");
    snprintf(c->jl_effect, sizeof(c->jl_effect), "rainbow");
    snprintf(c->jl_color2, sizeof(c->jl_color2), "#7a00ff");
    snprintf(c->jl_direction, sizeof(c->jl_direction), "cw");
    c->jl_speed = 0.25;
    c->jl_fps = 25;
    c->jl_tail = 1.0;
    c->jl_min_brightness = 0;
    c->jl_breath_speed = 0.2;
    c->jl_temp_min = 45.0;
    c->jl_temp_max = 80.0;
    c->jl_min_value = 0.0;
    c->jl_max_value = 5000.0;
    c->jl_pulse_ms = 250;
    c->jl_progress = 50;
    c->jl_spread = 1.0;
    snprintf(c->jl_color_mode, sizeof(c->jl_color_mode), "auto");
    snprintf(c->jl_scope_side, sizeof(c->jl_scope_side), "both");
    snprintf(c->jl_scope_zone, sizeof(c->jl_scope_zone), "all");
    c->jl_user_configured = false;
    const char *low = getenv("TAIJI_LOW_POWER");
    if (low && *low) c->low_power = (low[0] == '1');
    c->last_platform = xstrdup("all");
    c->last_game = xstrdup("");
    c->media_dir = xstrdup("");
    c->wallpaper_path = xstrdup("");
    c->lock_wallpaper_path = xstrdup("");
    c->avatar_source = xstrdup("");
}

static void free_commands(Config *c)
{
    for (int i = 0; i < c->command_count; i++) {
        free(c->commands[i].platform_id);
        free(c->commands[i].command);
    }
    free(c->commands);
    c->commands = NULL;
    c->command_count = 0;
}

void config_free(Config *c)
{
    for (int i = 0; i < c->root_count; i++) free(c->roots[i]);
    free(c->roots);
    free_commands(c);
    free(c->last_platform);
    free(c->last_game);
    free(c->media_dir);
    c->media_dir = NULL;
    free(c->wallpaper_path);
    c->wallpaper_path = NULL;
    free(c->lock_wallpaper_path);
    c->lock_wallpaper_path = NULL;
    free(c->avatar_source);
    c->avatar_source = NULL;
    memset(c, 0, sizeof(*c));
}

void config_add_root(Config *c, const char *path)
{
    if (!path || !*path) return;
    char *abs = path_absolute(path);
    size_t len = strlen(abs);
    while (len > 1 && abs[len - 1] == '/') abs[--len] = '\0';
    for (int i = 0; i < c->root_count; i++) {
        if (strcmp(c->roots[i], abs) == 0) { free(abs); return; }
    }
    c->roots = xrealloc(c->roots, (size_t)(c->root_count + 1) * sizeof(char *));
    c->roots[c->root_count++] = abs;
}

void config_remove_root(Config *c, int index)
{
    if (index < 0 || index >= c->root_count) return;
    free(c->roots[index]);
    for (int i = index; i < c->root_count - 1; i++) c->roots[i] = c->roots[i + 1];
    c->root_count--;
    if (c->root_count == 0) { free(c->roots); c->roots = NULL; }
}

const char *config_command_for(const Config *c, const char *platform_id)
{
    if (!platform_id) return NULL;
    for (int i = 0; i < c->command_count; i++) {
        if (str_ieq(c->commands[i].platform_id, platform_id)) return c->commands[i].command;
    }
    return NULL;
}

void config_set_command(Config *c, const char *platform_id, const char *cmd)
{
    if (!platform_id) return;
    for (int i = 0; i < c->command_count; i++) {
        if (str_ieq(c->commands[i].platform_id, platform_id)) {
            free(c->commands[i].command);
            c->commands[i].command = xstrdup(cmd ? cmd : "");
            return;
        }
    }
    c->commands = xrealloc(c->commands, (size_t)(c->command_count + 1) * sizeof(PlatformCommand));
    c->commands[c->command_count].platform_id = xstrdup(platform_id);
    c->commands[c->command_count].command = xstrdup(cmd ? cmd : "");
    c->command_count++;
}

void config_remove_command(Config *c, const char *platform_id)
{
    if (!platform_id) return;
    for (int i = 0; i < c->command_count; i++) {
        if (!str_ieq(c->commands[i].platform_id, platform_id)) continue;
        free(c->commands[i].platform_id);
        free(c->commands[i].command);
        for (int j = i; j < c->command_count - 1; j++)
            c->commands[j] = c->commands[j + 1];
        c->command_count--;
        if (c->command_count == 0) {
            free(c->commands);
            c->commands = NULL;
        }
        return;
    }
}

static void add_default_roots(Config *c)
{
    const char *home = getenv("HOME");
    if (!home) return;
    const char *cands[] = {
        "ROMs", "Roms", "roms",
        "Emulation/roms", "Emulation/ROMs",
        "Downloads/ROMs", "Downloads/roms",
        "Games/ROMs",
    };
    for (size_t i = 0; i < sizeof(cands) / sizeof(cands[0]); i++) {
        char *p = path_join(home, cands[i]);
        if (dir_exists(p)) config_add_root(c, p);
        free(p);
    }
}

bool config_text_has_settings(const char *text)
{
    if (!text) return false;
    char *copy = xstrdup(text);
    bool found = false;
    char *save = NULL;
    for (char *line = strtok_r(copy, "\n", &save); line && !found;
         line = strtok_r(NULL, "\n", &save)) {
        line = str_trim(line);
        if (!*line || *line == '#') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        if (*str_trim(line)) found = true;
    }
    free(copy);
    return found;
}

void config_load(Config *c)
{
    char path[4096];
    config_file_path(path, sizeof(path));
    char *data = read_file(path, NULL);
    if (!data) {
        /* Leave the file absent: the first-run OOBE decides when to write it,
         * and an interrupted setup must be offered again on the next boot. */
        add_default_roots(c);
        return;
    }

    free_commands(c);
    for (int i = 0; i < c->root_count; i++) free(c->roots[i]);
    free(c->roots);
    c->roots = NULL;
    c->root_count = 0;

    bool auto_seen = false;
    bool focus_gradient_seen = false;
    bool focus_style_v2 = false;
    c->store_pkg_chosen = false;
    char *save = NULL;
    for (char *line = strtok_r(data, "\n", &save); line; line = strtok_r(NULL, "\n", &save)) {
        line = str_trim(line);
        if (!*line || *line == '#' || *line == '[') continue;
        char *eq = strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        char *key = str_trim(line);
        char *val = str_trim(eq + 1);
        if (strcmp(key, "root") == 0) config_add_root(c, val);
        else if (strcmp(key, "media_dir") == 0) {
            free(c->media_dir);
            c->media_dir = xstrdup(val);
        }
        else if (strcmp(key, "wallpaper") == 0) {
            free(c->wallpaper_path);
            c->wallpaper_path = xstrdup(val);
        }
        else if (strcmp(key, "lock_wallpaper") == 0) {
            free(c->lock_wallpaper_path);
            c->lock_wallpaper_path = xstrdup(val);
        }
        else if (strcmp(key, "avatar_source") == 0) {
            free(c->avatar_source);
            c->avatar_source = xstrdup(val);
        }
        else if (strcmp(key, "last_platform") == 0) { free(c->last_platform); c->last_platform = xstrdup(val); }
        else if (strcmp(key, "last_game") == 0) { free(c->last_game); c->last_game = xstrdup(val); }
        else if (strcmp(key, "swap_ab") == 0) c->swap_ab = atoi(val) != 0;
        else if (strcmp(key, "swap_xy") == 0) c->swap_xy = atoi(val) != 0;
        else if (strcmp(key, "swap_ps") == 0) c->swap_ps = atoi(val) != 0;
        else if (strcmp(key, "custom_mapping") == 0) c->custom_mapping = atoi(val) != 0;
        else if (strcmp(key, "map_confirm") == 0) c->map_confirm = atoi(val);
        else if (strcmp(key, "map_cancel") == 0) c->map_cancel = atoi(val);
        else if (strcmp(key, "map_menu1") == 0) c->map_menu1 = atoi(val);
        else if (strcmp(key, "map_menu2") == 0) c->map_menu2 = atoi(val);
        else if (strcmp(key, "language") == 0) c->language = atoi(val);
        else if (strcmp(key, "theme") == 0) {
            char *e = NULL;
            long n = strtol(val, &e, 10);
            if (e && *e == 0) {
                c->theme = (int)n;
                c->theme_name[0] = '\0';
            } else {
                snprintf(c->theme_name, sizeof(c->theme_name), "%s", val);
                c->theme = -1;
            }
        }
        else if (strcmp(key, "theme_auto") == 0) c->theme_auto = atoi(val) != 0;
        else if (strcmp(key, "layout") == 0)
            snprintf(c->layout_name, sizeof(c->layout_name), "%s", val);
        else if (strcmp(key, "app_favorites") == 0) snprintf(c->app_favorites, sizeof(c->app_favorites), "%s", val);
        else if (strcmp(key, "app_pinned") == 0) snprintf(c->app_pinned, sizeof(c->app_pinned), "%s", val);
        else if (strcmp(key, "home_layout") == 0) snprintf(c->home_layout, sizeof(c->home_layout), "%s", val);
        else if (strcmp(key, "home_layout_ready") == 0) c->home_layout_ready = atoi(val) != 0;
        else if (strcmp(key, "auto_dark_min") == 0) c->auto_dark_min = atoi(val);
        else if (strcmp(key, "auto_light_min") == 0) c->auto_light_min = atoi(val);
        else if (strcmp(key, "sound") == 0) c->sound = atoi(val) != 0;
        else if (strcmp(key, "volume") == 0) c->volume = atoi(val);
        else if (strcmp(key, "ui_scale") == 0) c->ui_scale = atoi(val);
        else if (strcmp(key, "ui_scale_auto") == 0) {
            c->ui_scale_auto = atoi(val) != 0;
            auto_seen = true;
        }
        else if (strcmp(key, "app_scale") == 0) {
            c->app_scale = atoi(val);
            if (c->app_scale != 0 &&
                (c->app_scale < 100 || c->app_scale > 200))
                c->app_scale = 0;
        }
        else if (strcmp(key, "refresh_hz") == 0) {
            c->refresh_hz = atoi(val);
            /* Panel modes vary by device; accepted values are validated at
             * runtime against the refresh rates the output actually supports. */
            if (c->refresh_hz < 1 || c->refresh_hz > 500)
                c->refresh_hz = 0;
        }
        else if (strcmp(key, "render_scale") == 0) {
            c->render_scale = atoi(val);
            if (c->render_scale < 50 || c->render_scale > 100)
                c->render_scale = 100;
        }
        else if (strcmp(key, "auto_screen_off_sec") == 0) {
            int sec = atoi(val);
            if (sec == 0 || sec == 30 || sec == 60 || sec == 180 ||
                sec == 300 || sec == 600 || sec == 1800)
                c->auto_screen_off_sec = sec;
        }
        else if (strcmp(key, "renderer") == 0) {
            if (strcmp(val, "opengles2") == 0 || strcmp(val, "gles") == 0 ||
                strcmp(val, "opengles") == 0)
                snprintf(c->renderer, sizeof(c->renderer), "opengles2");
            else if (strcmp(val, "vulkan") == 0)
                snprintf(c->renderer, sizeof(c->renderer), "vulkan");
            else if (strcmp(val, "software") == 0)
                snprintf(c->renderer, sizeof(c->renderer), "software");
            else
                snprintf(c->renderer, sizeof(c->renderer), "opengl");
        }
        else if (strcmp(key, "reduce_motion") == 0) c->reduce_motion = atoi(val) != 0;
        else if (strcmp(key, "glass_opacity") == 0) {
            c->glass_opacity = atoi(val);
            if (c->glass_opacity < 20) c->glass_opacity = 20;
            if (c->glass_opacity > 100) c->glass_opacity = 100;
        }
        else if (strcmp(key, "bg_dim") == 0) {
            c->bg_dim = atoi(val);
            if (c->bg_dim < 0) c->bg_dim = 0;
            if (c->bg_dim > 100) c->bg_dim = 100;
        }
        else if (strcmp(key, "glass_tint") == 0) {
            c->glass_tint = atoi(val);
            if (c->glass_tint < 0) c->glass_tint = 0;
            if (c->glass_tint > 5) c->glass_tint = 5;
        }
        else if (strcmp(key, "glass_outline") == 0) c->glass_outline = atoi(val) != 0;
        else if (strcmp(key, "focus_gradient") == 0) {
            focus_gradient_seen = true;
            c->focus_gradient = atoi(val);
            if (c->focus_gradient < 0) c->focus_gradient = 0;
            if (c->focus_gradient > 4) c->focus_gradient = 4;
        }
        else if (strcmp(key, "focus_style_ver") == 0) {
            focus_style_v2 = atoi(val) >= 2;
        }
        else if (strcmp(key, "icon_border") == 0) {
            c->icon_border = atoi(val);
            if (c->icon_border < 0) c->icon_border = 0;
            if (c->icon_border > 2) c->icon_border = 2;
        }
        else if (strcmp(key, "grid_columns") == 0) c->grid_columns = atoi(val);
        else if (strcmp(key, "scan_on_start") == 0) c->scan_on_start = atoi(val) != 0;
        else if (strcmp(key, "show_cover_panel") == 0) c->show_cover_panel = atoi(val) != 0;
        else if (strcmp(key, "low_power") == 0) c->low_power = atoi(val) != 0;
        else if (strcmp(key, "app_mode") == 0) c->app_mode = atoi(val);
        else if (strcmp(key, "max_paused_apps") == 0) {
            c->max_paused_apps = atoi(val);
            if (c->max_paused_apps < 1) c->max_paused_apps = 1;
            if (c->max_paused_apps > 6) c->max_paused_apps = 6;
        }
        else if (strcmp(key, "store_pkg_type") == 0) {
            int t = atoi(val);
            c->store_pkg_type = t == 1 ? 1 : 0;
        }
        else if (strcmp(key, "store_pkg_choice") == 0)
            c->store_pkg_chosen = atoi(val) != 0;
        else if (strcmp(key, "store_pacman_source") == 0) {
            int n = atoi(val);
            c->store_pacman_source = n >= 0 ? n : 0;
        }
        else if (strcmp(key, "store_flatpak_source") == 0) {
            int n = atoi(val);
            c->store_flatpak_source = n >= 0 ? n : 0;
        }
        else if (strcmp(key, "freq_persist") == 0) c->freq_persist = atoi(val) != 0;
        else if (strcmp(key, "freq_limits") == 0) snprintf(c->freq_limits, sizeof(c->freq_limits), "%s", val);
        else if (strcmp(key, "ssh_user") == 0)
            snprintf(c->ssh_user, sizeof(c->ssh_user), "%s", val);
        else if (strcmp(key, "ssh_password") == 0)
            snprintf(c->ssh_password, sizeof(c->ssh_password), "%s", val);
        else if (strcmp(key, "ssh_host") == 0) {
            /* Legacy client field; ignored. */
        }
        else if (strcmp(key, "ssh_port") == 0) {
            int p = atoi(val);
            c->ssh_port = (p >= 1 && p <= 65535) ? p : 22;
        }
        else if (strcmp(key, "adb_host") == 0 || strcmp(key, "adb_port") == 0) {
            /* Legacy network-ADB fields; ignored (ADB is USB only). */
        }
        else if (strcmp(key, "fan_persist") == 0) c->fan_persist = atoi(val) != 0;
        else if (strcmp(key, "fan_auto") == 0) c->fan_auto = atoi(val) != 0;
        else if (strcmp(key, "fan_percent") == 0) {
            c->fan_percent = atoi(val);
            if (c->fan_percent < 5) c->fan_percent = 5;
            if (c->fan_percent > 100) c->fan_percent = 100;
        }
        else if (strcmp(key, "jl_color") == 0)
            snprintf(c->jl_color, sizeof(c->jl_color), "%s", val);
        else if (strcmp(key, "jl_brightness") == 0) {
            c->jl_brightness = atoi(val);
            if (c->jl_brightness < 0) c->jl_brightness = 0;
            if (c->jl_brightness > 100) c->jl_brightness = 100;
        }
        else if (strcmp(key, "jl_side") == 0)
            snprintf(c->jl_side, sizeof(c->jl_side), "%s", val);
        else if (strcmp(key, "jl_mode") == 0)
            snprintf(c->jl_mode, sizeof(c->jl_mode), "%s", val);
        else if (strcmp(key, "jl_effect") == 0)
            snprintf(c->jl_effect, sizeof(c->jl_effect), "%s", val);
        else if (strcmp(key, "jl_color2") == 0)
            snprintf(c->jl_color2, sizeof(c->jl_color2), "%s", val);
        else if (strcmp(key, "jl_direction") == 0)
            snprintf(c->jl_direction, sizeof(c->jl_direction), "%s", val);
        else if (strcmp(key, "jl_speed") == 0) c->jl_speed = atof(val);
        else if (strcmp(key, "jl_fps") == 0) {
            c->jl_fps = atoi(val);
            if (c->jl_fps < 1) c->jl_fps = 1;
            if (c->jl_fps > 100) c->jl_fps = 100;
        }
        else if (strcmp(key, "jl_tail") == 0) c->jl_tail = atof(val);
        else if (strcmp(key, "jl_min_brightness") == 0) {
            c->jl_min_brightness = atoi(val);
            if (c->jl_min_brightness < 0) c->jl_min_brightness = 0;
            if (c->jl_min_brightness > 100) c->jl_min_brightness = 100;
        }
        else if (strcmp(key, "jl_breath_speed") == 0) c->jl_breath_speed = atof(val);
        else if (strcmp(key, "jl_temp_min") == 0) c->jl_temp_min = atof(val);
        else if (strcmp(key, "jl_temp_max") == 0) c->jl_temp_max = atof(val);
        else if (strcmp(key, "jl_min_value") == 0) c->jl_min_value = atof(val);
        else if (strcmp(key, "jl_max_value") == 0) c->jl_max_value = atof(val);
        else if (strcmp(key, "jl_pulse_ms") == 0) {
            c->jl_pulse_ms = atoi(val);
            if (c->jl_pulse_ms < 1) c->jl_pulse_ms = 1;
        }
        else if (strcmp(key, "jl_progress") == 0) {
            c->jl_progress = atoi(val);
            if (c->jl_progress < 0) c->jl_progress = 0;
            if (c->jl_progress > 100) c->jl_progress = 100;
        }
        else if (strcmp(key, "jl_spread") == 0) c->jl_spread = atof(val);
        else if (strcmp(key, "jl_color_mode") == 0)
            snprintf(c->jl_color_mode, sizeof(c->jl_color_mode), "%s", val);
        else if (strcmp(key, "jl_scope_side") == 0)
            snprintf(c->jl_scope_side, sizeof(c->jl_scope_side), "%s", val);
        else if (strcmp(key, "jl_scope_zone") == 0)
            snprintf(c->jl_scope_zone, sizeof(c->jl_scope_zone), "%s", val);
        else if (strcmp(key, "jl_configured") == 0)
            c->jl_user_configured = atoi(val) != 0;
        else if (strncmp(key, "command.", 8) == 0) {
            char *cmd = unescape_field(val);
            config_set_command(c, key + 8, cmd);
            free(cmd);
        }
    }
    free(data);
    if (c->ui_scale < 100) c->ui_scale = 100;
    if (c->ui_scale > 300) c->ui_scale = 300;
    /* Older configs only have ui_scale.  A value of 100 was the old default,
     * so treat it as "not customised" and enable auto scaling. */
    if (!auto_seen) c->ui_scale_auto = (c->ui_scale == 100);
    /* 1.0.0-173 briefly wrote aurora (0) as the default focus ring.  Keep
     * the home page ring matching the dialog's flowing rainbow by default;
     * an explicit choice made after this marker is preserved. */
    if (focus_gradient_seen && !focus_style_v2 && c->focus_gradient == 0)
        c->focus_gradient = 4;
    /* Older builds defaulted the store to pacman.  ArmDeck's root filesystem
     * is read-only now, so migrate old unmarked configs to Flatpak unless the
     * user explicitly picked a package type after this marker existed. */
    if (!c->store_pkg_chosen)
        c->store_pkg_type = 1;
    if (c->root_count == 0) add_default_roots(c);
}

void config_save(const Config *c)
{
    char path[4096];
    config_file_path(path, sizeof(path));
    size_t cap = 4096, len = 0;
    char *buf = xmalloc(cap);
    buf[0] = '\0';
#define APPEND(...) do { \
        int need = snprintf(NULL, 0, __VA_ARGS__); \
        while (len + (size_t)need + 1 > cap) { cap *= 2; buf = xrealloc(buf, cap); } \
        len += (size_t)snprintf(buf + len, cap - len, __VA_ARGS__); \
    } while (0)
    APPEND("# Taiji desktop settings\n");
    APPEND("last_platform=%s\n", c->last_platform ? c->last_platform : "all");
    APPEND("last_game=%s\n", c->last_game ? c->last_game : "");
    APPEND("swap_ab=%d\n", c->swap_ab ? 1 : 0);
    APPEND("swap_xy=%d\n", c->swap_xy ? 1 : 0);
    APPEND("swap_ps=%d\n", c->swap_ps ? 1 : 0);
    APPEND("custom_mapping=%d\n", c->custom_mapping ? 1 : 0);
    APPEND("map_confirm=%d\n", c->map_confirm);
    APPEND("map_cancel=%d\n", c->map_cancel);
    APPEND("map_menu1=%d\n", c->map_menu1);
    APPEND("map_menu2=%d\n", c->map_menu2);
    APPEND("language=%d\n", c->language);
    if (c->theme_name[0]) APPEND("theme=%s\n", c->theme_name);
    else APPEND("theme=%d\n", c->theme >= 0 ? c->theme : 0);
    APPEND("theme_auto=%d\n", c->theme_auto ? 1 : 0);
    if (c->layout_name[0]) APPEND("layout=%s\n", c->layout_name);
    APPEND("app_favorites=%s\n", c->app_favorites);
    APPEND("app_pinned=%s\n", c->app_pinned);
    APPEND("home_layout=%s\n", c->home_layout);
    APPEND("home_layout_ready=%d\n", c->home_layout_ready ? 1 : 0);
    APPEND("auto_dark_min=%d\n", c->auto_dark_min);
    APPEND("auto_light_min=%d\n", c->auto_light_min);
    APPEND("sound=%d\n", c->sound ? 1 : 0);
    APPEND("volume=%d\n", c->volume);
    APPEND("ui_scale=%d\n", c->ui_scale);
    APPEND("ui_scale_auto=%d\n", c->ui_scale_auto ? 1 : 0);
    APPEND("app_scale=%d\n", c->app_scale);
    APPEND("refresh_hz=%d\n", c->refresh_hz);
    APPEND("render_scale=%d\n", c->render_scale);
    {
        int aoff = c->auto_screen_off_sec;
        if (aoff != 0 && aoff != 30 && aoff != 60 && aoff != 180 &&
            aoff != 300 && aoff != 600 && aoff != 1800)
            aoff = 300;
        APPEND("auto_screen_off_sec=%d\n", aoff);
    }
    APPEND("renderer=%s\n", c->renderer[0] ? c->renderer : "opengles2");
    APPEND("reduce_motion=%d\n", c->reduce_motion ? 1 : 0);
    APPEND("glass_opacity=%d\n", c->glass_opacity);
    APPEND("bg_dim=%d\n", c->bg_dim);
    APPEND("glass_tint=%d\n", c->glass_tint);
    APPEND("glass_outline=%d\n", c->glass_outline ? 1 : 0);
    APPEND("focus_style_ver=2\n");
    APPEND("focus_gradient=%d\n", c->focus_gradient);
    APPEND("icon_border=%d\n", c->icon_border);
    APPEND("grid_columns=%d\n", c->grid_columns);
    APPEND("scan_on_start=%d\n", c->scan_on_start ? 1 : 0);
    APPEND("show_cover_panel=%d\n", c->show_cover_panel ? 1 : 0);
    APPEND("low_power=%d\n", c->low_power ? 1 : 0);
    APPEND("app_mode=%d\n", c->app_mode);
    APPEND("max_paused_apps=%d\n", c->max_paused_apps);
    APPEND("store_pkg_type=%d\n", c->store_pkg_type);
    APPEND("store_pkg_choice=%d\n", c->store_pkg_chosen ? 1 : 0);
    APPEND("store_pacman_source=%d\n", c->store_pacman_source);
    APPEND("store_flatpak_source=%d\n", c->store_flatpak_source);
    APPEND("freq_persist=%d\n", c->freq_persist ? 1 : 0);
    if (c->freq_limits[0]) APPEND("freq_limits=%s\n", c->freq_limits);
    APPEND("fan_persist=%d\n", c->fan_persist ? 1 : 0);
    APPEND("fan_auto=%d\n", c->fan_auto ? 1 : 0);
    APPEND("fan_percent=%d\n", c->fan_percent);
    APPEND("jl_color=%s\n", c->jl_color[0] ? c->jl_color : "#2be0d8");
    APPEND("jl_brightness=%d\n", c->jl_brightness);
    APPEND("jl_side=%s\n", c->jl_side[0] ? c->jl_side : "both");
    APPEND("jl_mode=%s\n", c->jl_mode[0] ? c->jl_mode : "static");
    APPEND("jl_effect=%s\n", c->jl_effect[0] ? c->jl_effect : "rainbow");
    APPEND("jl_color2=%s\n", c->jl_color2[0] ? c->jl_color2 : "#7a00ff");
    APPEND("jl_direction=%s\n", c->jl_direction[0] ? c->jl_direction : "cw");
    APPEND("jl_speed=%.4f\n", c->jl_speed);
    APPEND("jl_fps=%d\n", c->jl_fps > 0 ? c->jl_fps : 25);
    APPEND("jl_tail=%.3f\n", c->jl_tail);
    APPEND("jl_min_brightness=%d\n", c->jl_min_brightness);
    APPEND("jl_breath_speed=%.4f\n", c->jl_breath_speed);
    APPEND("jl_temp_min=%.2f\n", c->jl_temp_min);
    APPEND("jl_temp_max=%.2f\n", c->jl_temp_max);
    APPEND("jl_min_value=%.2f\n", c->jl_min_value);
    APPEND("jl_max_value=%.2f\n", c->jl_max_value);
    APPEND("jl_pulse_ms=%d\n", c->jl_pulse_ms);
    APPEND("jl_progress=%d\n", c->jl_progress);
    APPEND("jl_spread=%.3f\n", c->jl_spread);
    APPEND("jl_color_mode=%s\n", c->jl_color_mode[0] ? c->jl_color_mode : "auto");
    APPEND("jl_scope_side=%s\n", c->jl_scope_side[0] ? c->jl_scope_side : "both");
    APPEND("jl_scope_zone=%s\n", c->jl_scope_zone[0] ? c->jl_scope_zone : "all");
    APPEND("jl_configured=%d\n", c->jl_user_configured ? 1 : 0);
    if (c->ssh_user[0]) APPEND("ssh_user=%s\n", c->ssh_user);
    APPEND("ssh_password=%s\n", c->ssh_password);
    APPEND("ssh_port=%d\n", c->ssh_port > 0 && c->ssh_port <= 65535 ? c->ssh_port : 22);
    if (c->media_dir && *c->media_dir) APPEND("media_dir=%s\n", c->media_dir);
    if (c->wallpaper_path && *c->wallpaper_path) APPEND("wallpaper=%s\n", c->wallpaper_path);
    if (c->lock_wallpaper_path && *c->lock_wallpaper_path) APPEND("lock_wallpaper=%s\n", c->lock_wallpaper_path);
    if (c->avatar_source && *c->avatar_source) APPEND("avatar_source=%s\n", c->avatar_source);
    for (int i = 0; i < c->root_count; i++) APPEND("root=%s\n", c->roots[i]);
    for (int i = 0; i < c->command_count; i++) {
        char *esc = escape_field(c->commands[i].command);
        APPEND("command.%s=%s\n", c->commands[i].platform_id, esc);
        free(esc);
    }
#undef APPEND
    write_file_atomic(path, buf, len);
    free(buf);
}

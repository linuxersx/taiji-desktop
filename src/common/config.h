// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_CONFIG_H
#define TAIJI_CONFIG_H

#include <stdbool.h>

typedef struct {
    char *platform_id;
    char *command;
} PlatformCommand;

typedef struct {
    char **roots;
    int root_count;

    PlatformCommand *commands;
    int command_count;

    char *last_platform;
    char *last_game;

    /* Unpacked Pocket Museum media pack root (empty = none). */
    char *media_dir;

    /* Custom wallpaper images (empty = layout/theme default). */
    char *wallpaper_path;      /* home / app background */
    char *lock_wallpaper_path; /* lock screen */
    char *avatar_source;       /* selected avatar file (built-in or custom) */

    bool swap_ab;
    bool swap_xy;
    bool swap_ps;
    bool custom_mapping;
    int map_confirm;
    int map_cancel;
    int map_menu1;
    int map_menu2;

    int language;       /* 0 中文, 1 English */
    int theme;          /* 0..3 legacy built-in index, -1 = theme_name */
    char theme_name[64]; /* data-driven theme name or .ini path */
    char layout_name[128]; /* optional layout preset (.ini) name */
    char app_favorites[1024]; /* comma-separated app ids */
    char app_pinned[1024];    /* comma-separated app ids pinned to Home */
    char home_layout[2048];   /* serialized fixed Home grid layout */
    bool home_layout_ready;   /* true after first fill or any saved edit */
    bool theme_auto;    /* auto dark/light */
    int auto_dark_min;  /* minutes from midnight; -1 = sunset */
    int auto_light_min; /* minutes from midnight; -1 = sunrise */
    bool sound;
    int volume;         /* 0..100 */
    int ui_scale;       /* 100..300 percent */
    bool ui_scale_auto; /* derive scale from the display resolution */
    int app_scale;      /* 0 = follow ui_scale, else 100..200 percent */
    int refresh_hz;     /* 0 = auto, otherwise a panel-supported rate limit */
    int render_scale;   /* 50..100, internal render resolution percent */
    int auto_screen_off_sec; /* idle timeout before auto lock/screen-off */
    char renderer[16];  /* opengl, opengles2, vulkan */
    bool reduce_motion;
    int glass_opacity;  /* 20..100 percent, iiSU/flat glass panels */
    int bg_dim;         /* 0..100 percent, home art backdrop dimming */
    int glass_tint;     /* 0 default, 1 ice blue, 2 violet, 3 sakura, 4 emerald, 5 warm gold */
    bool glass_outline; /* draw glass panel outlines */
    int focus_gradient; /* 0 aurora, 1 neon, 2 sunset, 3 emerald, 4 rainbow */
    int icon_border;    /* 0 simple, 1 glass gradient, 2 borderless */
    int grid_columns;   /* 0 = automatic */
    bool scan_on_start;
    bool show_cover_panel;
    bool low_power;
    int app_mode;        /* 0 auto, 1 resident, 2 handoff */
    int max_paused_apps; /* 1..4 */
    int store_pkg_type;  /* 0 pacman, 1 flatpak (default flatpak) */
    bool store_pkg_chosen; /* user explicitly selected store_pkg_type */
    int store_pacman_source;
    int store_flatpak_source;
    bool freq_persist;
    char freq_limits[1024]; /* policy0=1800000;gpu=587000000 */
    bool fan_persist;
    bool fan_auto;
    int fan_percent;        /* 5..100 */
    char ssh_user[64];
    char ssh_password[128];
    int ssh_port;           /* 1..65535 */
    /* Joystick light logical user selections (the daemon owns persistence of
     * the hardware state; these preserve the GUI's chosen color/effect/params). */
    char jl_color[16];
    int jl_brightness;
    char jl_side[16];
    char jl_mode[16];       /* applied mode: static / effect */
    char jl_effect[32];
    char jl_color2[16];
    char jl_direction[8];   /* cw / ccw */
    double jl_speed;
    int jl_fps;
    double jl_tail;
    int jl_min_brightness;
    double jl_breath_speed;
    double jl_temp_min;
    double jl_temp_max;
    double jl_min_value;
    double jl_max_value;
    int jl_pulse_ms;
    int jl_progress;
    double jl_spread;
    char jl_color_mode[16]; /* auto / fixed / direction */
    char jl_scope_side[16]; /* both / side id */
    char jl_scope_zone[32]; /* all / zone id */
    bool jl_user_configured; /* false = follow backend defaults/state */
} Config;

void config_init(Config *c);
void config_free(Config *c);
void config_load(Config *c);

/* True when the config text contains at least one key=value line. */
bool config_text_has_settings(const char *text);
void config_save(const Config *c);

void config_add_root(Config *c, const char *path);
void config_remove_root(Config *c, int index);
const char *config_command_for(const Config *c, const char *platform_id);
void config_set_command(Config *c, const char *platform_id, const char *cmd);
void config_remove_command(Config *c, const char *platform_id);

#endif

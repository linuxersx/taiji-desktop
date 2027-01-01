// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_JOYSTICK_LIGHT_H
#define TAIJI_JOYSTICK_LIGHT_H

#include <stdbool.h>
#include <stddef.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

struct App;

#define JL_MAX_SIDES 4
#define JL_MAX_ZONES 12
#define JL_MAX_PRESETS 32

typedef enum {
    JL_PARAM_SIDE = 0,
    JL_PARAM_COLOR,
    JL_PARAM_COLOR2,
    JL_PARAM_SPEED,
    JL_PARAM_FPS,
    JL_PARAM_DIRECTION,
    JL_PARAM_TAIL,
    JL_PARAM_MIN_BRIGHTNESS,
    JL_PARAM_BREATH_SPEED,
    JL_PARAM_TEMP_MIN,
    JL_PARAM_TEMP_MAX,
    JL_PARAM_MIN_VALUE,
    JL_PARAM_MAX_VALUE,
    JL_PARAM_PULSE_MS,
    JL_PARAM_PROGRESS,
    JL_PARAM_SPREAD,
    JL_PARAM_COLOR_MODE,
    JL_PARAM_COUNT
} JlParamId;

#define JL_PBIT(x) (1u << (x))

typedef struct {
    char id[32];
    char position[32];
    char label[64];
    bool on;
    int r, g, b;
    char color[16];
} JlZone;

typedef struct {
    char id[32];
    char label[64];
    int zone_count;
    JlZone zones[JL_MAX_ZONES];
} JlSide;

typedef struct {
    char id[64];
    char name[128];
    char mode[16];
    bool enabled;
    bool user;
    char path[PATH_MAX];
    char effect_name[32];
    char effect_color[16];
    char effect_color2[16];
    char effect_direction[16];
    char effect_color_mode[16];
    char effect_side[32];
    double effect_brightness;
    double effect_speed;
    double effect_fps;
    double effect_tail;
    double effect_min_brightness;
    double effect_breath_speed;
    double effect_temp_min;
    double effect_temp_max;
    double effect_min_value;
    double effect_max_value;
    double effect_pulse_ms;
    double effect_progress;
    double effect_spread;
    bool has_static;
    char static_color[16];
    int static_brightness;
} JlPreset;

typedef struct {
    bool checked;
    bool available;
    bool supported;
    bool any_on;
    char error[256];
    char device_id[64];
    char device_name[128];
    char profile[PATH_MAX];
    char default_color[16];
    int default_brightness;
    JlSide sides[JL_MAX_SIDES];
    int side_count;
    JlPreset presets[JL_MAX_PRESETS];
    int preset_count;
    bool presets_loaded;
} JoystickLight;

typedef struct {
    const char *name;
    const char *label;
    const char *group;
    const char *desc;
    unsigned params;
} JlEffectInfo;

const JlEffectInfo *jl_effect_list(int *count);
const JlEffectInfo *jl_effect_info(const char *name);
const char *jl_param_label(int param);
const char *const *jl_color_palette(int *count);

void app_jl_init(struct App *app);
void app_jl_refresh(struct App *app, bool force);
void app_jl_refresh_status(struct App *app);
bool app_jl_toggle_power(struct App *app, bool on);
bool app_jl_apply_static(struct App *app, bool set_mode_static);
bool app_jl_apply_effect(struct App *app);
void app_jl_preview_effect(struct App *app);
bool app_jl_set_effect_selection(struct App *app, const char *name);
bool app_jl_reset(struct App *app);
void app_jl_identify(struct App *app);
bool app_jl_validate(struct App *app, char *out, size_t out_size);
bool app_jl_preset_apply(struct App *app, const char *id);
bool app_jl_preset_save(struct App *app, const char *name);
bool app_jl_preset_delete(struct App *app, const char *name);
bool app_jl_set_color(struct App *app, int target, const char *color);
bool app_jl_set_numeric(struct App *app, int param, const char *text);
bool app_jl_adjust_brightness(struct App *app, int delta);
bool app_jl_set_brightness(struct App *app, int value);
void app_jl_brightness_poll(struct App *app);
const char *app_jl_scope_label(struct App *app, char *buf, size_t n);
const char *app_jl_side_label(struct App *app, const char *side_id, char *buf, size_t n);
const char *app_jl_effect_label(const char *name);
const char *app_jl_mode_label(struct App *app, char *buf, size_t n);

#endif

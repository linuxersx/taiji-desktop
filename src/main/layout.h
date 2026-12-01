// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_LAYOUT_H
#define TAIJI_LAYOUT_H

#include <lvgl.h>

struct App;

/* The home screen is a plugin selected by ThemeStyle.layout. The default
 * implementation is the liquid-glass game desktop. */
typedef struct LayoutPlugin {
    const char *id;
    void (*build)(struct App *app, lv_obj_t *root);
    void (*update)(struct App *app);
    void (*nav)(struct App *app, int dx, int dy);
    void (*activate)(struct App *app);
    void (*destroy)(struct App *app);
} LayoutPlugin;

const LayoutPlugin *layout_find(const char *id);
const LayoutPlugin *layout_default(void);

#endif

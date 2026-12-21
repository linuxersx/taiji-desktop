// SPDX-License-Identifier: GPL-3.0-or-later
#include "layout.h"
#include "app.h"
#include "ui.h"

#include <string.h>

extern const LayoutPlugin layout_game_desktop;
extern const LayoutPlugin layout_home_engine;

const LayoutPlugin *layout_find(const char *id)
{
    if (!id || !*id) return layout_default();
    if (strcmp(id, "switch_home") == 0 ||
        strcmp(id, "iisu_home") == 0 ||
        strcmp(id, "desktop_home") == 0)
        return &layout_home_engine;
    return layout_default();
}

const LayoutPlugin *layout_default(void)
{
    /* Built-in Game Desktop is the zero-config fallback layout. */
    return &layout_game_desktop;
}

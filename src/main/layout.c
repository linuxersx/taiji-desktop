// SPDX-License-Identifier: GPL-3.0-or-later
#include "layout.h"
#include "app.h"
#include "ui.h"

#include <string.h>

/* Registered home layouts. Stage 1 ships the game desktop; future layouts
 * (media centre, handheld shell) register here without touching app.c. */
const LayoutPlugin *layout_default(void);

extern const LayoutPlugin layout_game_desktop;

static const LayoutPlugin *const LAYOUTS[] = {
    &layout_game_desktop,
};

const LayoutPlugin *layout_find(const char *id)
{
    if (!id || !*id) return layout_default();
    for (size_t i = 0; i < sizeof(LAYOUTS) / sizeof(LAYOUTS[0]); i++)
        if (strcmp(LAYOUTS[i]->id, id) == 0) return LAYOUTS[i];
    return layout_default();
}

const LayoutPlugin *layout_default(void)
{
    return &layout_game_desktop;
}

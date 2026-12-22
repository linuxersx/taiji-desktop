// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_LAYOUT_H
#define TAIJI_LAYOUT_H

#include <lvgl.h>

#include "backend.h"
#include "model.h"

struct App;

/* The home screen is a plugin selected by ThemeStyle.layout.  Layouts own
 * their build, input, focus clamping and resume state; app.c only delegates
 * to these callbacks and never assumes the desktop home structure. */
typedef struct LayoutPlugin {
    const char *id;
    void (*build)(struct App *app, lv_obj_t *root);
    void (*update)(struct App *app);
    /* Return true when the action was handled by this layout. */
    bool (*input)(struct App *app, InputAction action);
    /* Clamp focus/selection indices after a scan or entering Home. */
    void (*clamp)(struct App *app);
    /* Game under the current home focus, or NULL. */
    Game *(*focused_game)(struct App *app);
    /* True when UP at the current focus should enter the top nav strip. */
    bool (*at_top_edge)(struct App *app);
    /* Restore layout-local pointers when a cached Home page is shown again. */
    void (*resume)(struct App *app);
    void (*destroy)(struct App *app);
    /* Optional full-screen Settings builder; NULL keeps the legacy glass
     * Settings page.  The layout owns the whole screen styling here. */
    void (*settings_build)(struct App *app, lv_obj_t *root);
} LayoutPlugin;

const LayoutPlugin *layout_find(const char *id);
const LayoutPlugin *layout_default(void);

/* Pin/unpin a game or app on the iiSU random Home (persists across restarts
 * for pinned items; also updates the current session's Home selection). */
bool layout_home_ii_pin_item(struct App *app, bool is_app, const char *id,
                             bool pin);
/* Enter home icon move mode for the currently focused home tile. */
void layout_home_ii_move_start(struct App *app);

#endif

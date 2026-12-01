// SPDX-License-Identifier: GPL-3.0-or-later
/* "game_desktop": sidebar + header + cover grid + platform chips + action
 * bar. The implementation lives in ui_glass_home.c; this file is the plugin
 * registration and the stable vtable boundary. */
#include "layout.h"
#include "app.h"
#include "ui.h"

static void gd_build(App *app, lv_obj_t *root)
{
    (void)root; /* the builder uses app->ui.root */
    ui_build_glass_home(app);
}

static void gd_update(App *app) { (void)app; }
static void gd_nav(App *app, int dx, int dy) { (void)app; (void)dx; (void)dy; }
static void gd_activate(App *app) { (void)app; }
static void gd_destroy(App *app) { (void)app; }

const LayoutPlugin layout_game_desktop = {
    "game_desktop", gd_build, gd_update, gd_nav, gd_activate, gd_destroy,
};

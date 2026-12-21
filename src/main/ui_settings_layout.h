// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_UI_SETTINGS_LAYOUT_H
#define TAIJI_UI_SETTINGS_LAYOUT_H

#include <stdbool.h>
#include <lvgl.h>

struct App;

/* Layout-aware Settings screen for the Switch (0), iiSU (1) and Desktop (2)
 * home layouts.  The legacy glass page is used when no themed builder is
 * registered by the active layout plugin. */
void ui_settings_layout_build(struct App *app, int style);
void ui_settings_layout_update(struct App *app);
bool ui_settings_layout_active(struct App *app);

#endif

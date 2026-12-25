// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_SCREEN_POWER_H
#define TAIJI_SCREEN_POWER_H

#include <stdbool.h>

/* Turn the Taiji session panel off for auto screen-off.  Uses the compositor
 * DPMS interface first and falls back to sysfs backlight blanking.  Returns
 * true when at least one method succeeded. */
bool screen_power_off(void);
/* Restore the panel after screen_power_off() / a powerd wake.  No-op when
 * this module did not blank the panel or the panel is already on. */
void screen_power_wake(void);
/* True while the panel is currently blanked by screen_power_off(). */
bool screen_power_is_blanked(void);

#endif

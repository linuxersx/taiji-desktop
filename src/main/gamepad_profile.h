// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <stdbool.h>
#include <stddef.h>

enum {
    GPAD_PROFILE_AUTO = 0,
    GPAD_PROFILE_DECK,
    GPAD_PROFILE_SWITCH,
    GPAD_PROFILE_XBOX,
    GPAD_PROFILE_PS5,
    GPAD_PROFILE_COUNT
};

/* Unified ArmDeck CLI.  Taiji only calls this script; it must never talk to
 * InputPlumber directly. */
const char *gamepad_profile_cli_name(int id);
const char *gamepad_profile_label(int id);
const char *gamepad_profile_desc(int id);
int gamepad_profile_id_from_status(const char *line);

/* Non-blocking status refresh.  The CLI "status" path takes ~90 ms, so it is
 * started in the background and collected by gamepad_profile_poll_status(). */
void gamepad_profile_refresh_status(void);
void gamepad_profile_refresh_if_stale(unsigned max_age_ms);
bool gamepad_profile_poll_status(void);

const char *gamepad_profile_current_name(void); /* switch-pro / unknown */
int gamepad_profile_current_id(void);           /* 0..4 or -1 */
const char *gamepad_profile_status_line(void);
const char *gamepad_profile_last_message(void);

bool gamepad_profile_switching(void);

/* Non-blocking spawn of "armdeck-gamepad-profile <profile>". */
bool gamepad_profile_begin_switch(int id);

/* Poll the background switch process.  Returns 0 = nothing, 1 = success,
 * -1 = failure; msg receives a user-facing message. */
int gamepad_profile_tick(char *msg, size_t msg_size);

void gamepad_profile_shutdown(void);

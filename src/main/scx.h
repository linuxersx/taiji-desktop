// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_SCX_H
#define TAIJI_SCX_H

#include <stdbool.h>
#include <stdint.h>
#include <stddef.h>

struct App;

/* sched_ext scheduler slots.  Index 0 is always the safe kernel default
 * (EEVDF, no sched_ext scheduler loaded). */
#define SCX_SCHED_DEFAULT 0
#define SCX_SCHED_LAVD    1
#define SCX_SCHED_BPFLAND 2
#define SCX_SCHED_RUSTY   3
#define SCX_SCHED_COUNT   4

#define SCX_MAX_MODES 6

typedef struct {
    bool available;          /* /sys/kernel/sched_ext/state exists */
    bool kernel_enabled;     /* state == enabled */
    char phase[24];          /* disabled / enabling / enabled / disabling / unavailable */
    char ops[96];            /* /sys/kernel/sched_ext/root/ops (when enabled) */
    int actual_sched;        /* SCX_SCHED_* actually running, -1 unknown */
    int actual_mode;         /* mode index when known, -1 unknown */

    int saved_sched;         /* persisted user choice (0 = EEVDF default) */
    int saved_mode;          /* persisted mode index for saved_sched */

    /* Control-centre sub-page state (owned by the main app). */
    int pane;                /* 0 closed, 1 scheduler list, 2 mode list */
    int sched_focus;
    int mode_focus;
    int pane_sched;          /* scheduler whose modes are listed on pane 2 */

    /* Async switch worker hand-off.  Worker writes fields then releases done. */
    bool running;
    bool done;
    int result;              /* 0 ok, -1 failed */
    char error[192];
    char applied_sched_id[32];
    char applied_mode_id[24];
    bool last_startup;

    uint32_t last_poll_ms;
    bool initialised;
} ScxState;

/* Poll results returned by scx_poll(). */
#define SCX_POLL_CHANGED 1
#define SCX_POLL_OK      2
#define SCX_POLL_FAIL    4

int scx_sched_count(void);
const char *scx_sched_id(int idx);
const char *scx_sched_label(int idx);
const char *scx_sched_note(int idx);
int scx_sched_index_by_id(const char *id);

int scx_sched_mode_count(int sched_idx);
const char *scx_mode_id(int sched_idx, int mode_idx);
const char *scx_mode_label(int sched_idx, int mode_idx);
int scx_mode_index_by_id(int sched_idx, const char *id);

/* Load persisted selection, read kernel/sysfs state, and restore the saved
 * choice asynchronously (only if the user explicitly saved a non-default
 * scheduler).  Call once after app_init(). */
void scx_startup(struct App *app);

/* Call from the main loop.  Returns SCX_POLL_* flags. */
int scx_poll(struct App *app);

/* Refresh state from sysfs immediately (before pushing the overlay state). */
void scx_refresh_status(struct App *app);

/* Human-readable current status and fallback/warning text for the overlay. */
void scx_status_text(struct App *app, char *status, size_t status_size,
                     char *warn, size_t warn_size);

/* Control-centre sub-page operations (no UI refresh unless noted). */
void scx_control_open(struct App *app);
void scx_control_back(struct App *app);
void scx_control_choose_sched(struct App *app, int idx);
void scx_control_choose_mode(struct App *app, int idx);
bool scx_control_input(struct App *app, int action);
bool scx_apply_choice(struct App *app, int sched, int mode);

#endif /* TAIJI_SCX_H */

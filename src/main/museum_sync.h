// SPDX-License-Identifier: GPL-3.0-or-later
/* Simplified LAN sync for the museum: finds another Taiji on the same
 * network, confirms a pairing code, compares saves / favourites / settings
 * and copies whichever side is newer.  Inspired by the original app's sync
 * flow, but intentionally smaller: no conflict picker, newest wins. */
#ifndef TAIJI_MUSEUM_SYNC_H
#define TAIJI_MUSEUM_SYNC_H

#include <stdbool.h>

struct App;

typedef enum {
    MUSEUM_SYNC_IDLE = 0,
    MUSEUM_SYNC_SEARCHING,
    MUSEUM_SYNC_PAIRING,
    MUSEUM_SYNC_REVIEW,
    MUSEUM_SYNC_TRANSFER,
    MUSEUM_SYNC_DONE,
    MUSEUM_SYNC_ERROR
} MuseumSyncPhase;

typedef struct {
    MuseumSyncPhase phase;
    char status[192];
    char code[8];
    int peer_count;
    char peer_names[6][64];
    char peer_addrs[6][80];
    int peer_sel;
    int recv_saves, send_saves;
    int recv_fav, send_fav;
    int recv_settings, send_settings;
    int done, total;
    bool local_ready;
} MuseumSyncSnapshot;

/* Starts discovery and captures the local payload snapshot. */
void museum_sync_start(struct App *app);
void museum_sync_stop(void);
bool museum_sync_running(void);

void museum_sync_snapshot(MuseumSyncSnapshot *out);
void museum_sync_select(int delta);
void museum_sync_pick(int index);
void museum_sync_connect(void);
void museum_sync_confirm(void);
void museum_sync_begin(void);

/* Called from the main loop: applies received settings / favourites on the
 * UI thread once the worker finished and asks the sync page to refresh. */
void museum_sync_poll(struct App *app);

#endif

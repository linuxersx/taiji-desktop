// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_POWER_LOCK_CLIENT_H
#define TAIJI_POWER_LOCK_CLIENT_H

#include <stdbool.h>
#include <stdint.h>

struct App;

/* Connect to system D-Bus org.armdeck.Power1.Lock1, sync GetState, subscribe
 * to signals/name-owner changes and handle TAIJI_START_LOCKED.  Falls back to
 * the local lock screen + lock_request file hook when unavailable. */
void power_lock_startup(struct App *app);
/* Pump async D-Bus callbacks and poll the lock_request file hook.  Main loop
 * only; non-blocking. */
void power_lock_tick(struct App *app);
void power_lock_shutdown(struct App *app);

/* Called by the lock screen after the third valid same-button press.
 * Returns true when an async UnlockByGesture(epoch, 3) was dispatched;
 * false means no powerd/D-Bus service is available, so the caller should
 * finish the local unlock immediately. */
bool power_lock_request_unlock(struct App *app, uint32_t epoch);
/* Request a lock through powerd when available, otherwise lock locally.
 * Returns true when the request was sent to powerd, false for local fallback.
 * reason "idle" is the auto screen-off path: it plays the CRT collapse and
 * defers AckLock until the animation completes. */
bool power_lock_request_lock(struct App *app, const char *reason);

#endif

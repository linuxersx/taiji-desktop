#ifndef TAIJI_COMPOSITOR_INPUT_H
#define TAIJI_COMPOSITOR_INPUT_H

#include <wayland-server-core.h>
#include <wlr/types/wlr_keyboard.h>

#include "taiji-compositor/server.h"

struct taiji_keyboard {
	struct wl_list link; /* taiji_server.keyboards */
	struct taiji_server *server;
	struct wlr_keyboard *wlr_keyboard;

	struct wl_listener modifiers;
	struct wl_listener key;
	struct wl_listener destroy;
};

void taiji_input_init(struct taiji_server *server);
void taiji_input_fini(struct taiji_server *server);
void taiji_seat_update_capabilities(struct taiji_server *server);
void taiji_seat_sync_keyboard_focus(struct taiji_server *server);

#endif

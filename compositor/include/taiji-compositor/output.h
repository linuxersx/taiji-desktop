#ifndef TAIJI_COMPOSITOR_OUTPUT_H
#define TAIJI_COMPOSITOR_OUTPUT_H

#include <wayland-server-core.h>
#include <wlr/types/wlr_output.h>

#include "taiji-compositor/server.h"

struct taiji_output {
	struct wl_list link; /* taiji_server.outputs */
	struct taiji_server *server;
	struct wlr_output *wlr_output;

	struct wl_listener frame;
	struct wl_listener request_state;
	struct wl_listener commit;
	struct wl_listener destroy;

	/* taiji-osd backdrop glass needs a refresh on this output. */
	bool blur_dirty;
	bool blur_force;
};

void taiji_output_init(struct taiji_server *server);

#endif

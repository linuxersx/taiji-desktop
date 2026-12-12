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

	/* Mode to restore after an IPC DPMS-off, and whether this output was
	 * turned off by set-output-power (so "on" only restores our own). */
	struct wlr_output_mode *power_mode;
	bool power_off;
};

void taiji_output_init(struct taiji_server *server);

/* Power the current output's CRTC on/off without touching the layout, the
 * scene output, workspaces or focus.  Idempotent; returns false and fills
 * err on a failed commit. */
bool taiji_output_set_power(struct taiji_server *server, bool on,
		char *err, size_t err_size);

/* Screen darkening/restore around the (slow) DPMS commit. */
void taiji_output_backlight_off(void);
void taiji_output_backlight_on(void);

#endif

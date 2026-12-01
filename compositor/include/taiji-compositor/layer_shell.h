#ifndef TAIJI_COMPOSITOR_LAYER_SHELL_H
#define TAIJI_COMPOSITOR_LAYER_SHELL_H

#include <wayland-server-core.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_scene.h>

#include "taiji-compositor/server.h"

struct taiji_layer_surface {
	struct wl_list link; /* taiji_server.layer_surfaces */
	struct taiji_server *server;
	struct wlr_layer_surface_v1 *layer_surface;
	struct wlr_scene_layer_surface_v1 *scene_layer;
	struct taiji_scene_tag tag;
	enum zwlr_layer_shell_v1_layer layer;

	struct wl_listener commit;
	struct wl_listener map;
	struct wl_listener unmap;
	struct wl_listener destroy;
	struct wl_listener new_popup;
};

void taiji_layer_shell_init(struct taiji_server *server);
void taiji_layer_shell_arrange_output(struct taiji_server *server,
	struct wlr_output *output);
void taiji_layer_shell_notify_scale(struct taiji_server *server, double scale);
struct wlr_surface *taiji_layer_surface_at(struct wlr_layer_surface_v1 *layer,
	double lx, double ly, double *sx, double *sy);
struct taiji_layer_surface *taiji_layer_from_surface(
	struct wlr_surface *surface);

#endif

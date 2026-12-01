#ifndef TAIJI_COMPOSITOR_XWAYLAND_H
#define TAIJI_COMPOSITOR_XWAYLAND_H

#include <wayland-server-core.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/xwayland.h>

#include "taiji-compositor/server.h"

struct taiji_x11_view {
	struct wl_list link; /* taiji_server.x11_views, mapped only */
	struct taiji_server *server;
	struct wlr_xwayland_surface *xsurface;
	struct wlr_scene_tree *scene_tree;
	struct taiji_scene_tag tag;
	enum taiji_workspace workspace;
	bool workspace_assigned;
	bool mapped;
	bool fullscreen;
	int32_t saved_x, saved_y;
	uint32_t saved_width, saved_height;
	pid_t pid;

	struct wl_listener associate;
	struct wl_listener dissociate;
	struct wl_listener destroy;
	struct wl_listener map;
	struct wl_listener unmap;
	struct wl_listener commit;
	struct wl_listener request_configure;
	struct wl_listener request_fullscreen;
	struct wl_listener request_activate;
	struct wl_listener request_close;
	struct wl_listener set_class;
	struct wl_listener set_title;
};

void taiji_xwayland_init(struct taiji_server *server);
void taiji_xwayland_fini(struct taiji_server *server);
void taiji_xwayland_setup_seat(struct taiji_server *server);

struct taiji_x11_view *taiji_x11_view_from_surface(
	struct wlr_surface *surface);
bool taiji_x11_workspace_focus(struct taiji_server *server);
void taiji_x11_focus(struct taiji_x11_view *view);
void taiji_x11_views_apply_geometry(struct taiji_server *server);
struct taiji_x11_view *taiji_x11_find_view(struct taiji_server *server,
	const char *target);
void taiji_x11_view_close(struct taiji_x11_view *view);

#endif

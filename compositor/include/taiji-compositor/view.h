#ifndef TAIJI_COMPOSITOR_VIEW_H
#define TAIJI_COMPOSITOR_VIEW_H

#include <wayland-server-core.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_xdg_shell.h>

#include "taiji-compositor/server.h"

/*
 * A mapped or mapping xdg-shell toplevel. Workspace/fullscreen state lives here
 * so phase 2b can add DRM output policy without touching protocol glue.
 */
struct taiji_view {
	struct wl_list link; /* taiji_server.views, mapped views only */
	struct taiji_server *server;
	struct wlr_xdg_toplevel *xdg_toplevel;
	struct wlr_scene_tree *scene_tree;
	struct taiji_scene_tag tag;
	enum taiji_workspace workspace;
	bool workspace_assigned;
	bool mapped;
	bool fullscreen;
	/* Fill the whole output without telling the client it is fullscreen.
	 * Desktop browsers (Chromium) drop their own toolbar/menu when the
	 * compositor sets the xdg fullscreen state, so size them instead. */
	bool fill_output;
	int32_t saved_x, saved_y;
	uint32_t saved_width, saved_height;
	pid_t pid;

	struct wl_listener map;
	struct wl_listener unmap;
	struct wl_listener commit;
	struct wl_listener destroy;
	struct wl_listener request_move;
	struct wl_listener request_resize;
	struct wl_listener request_maximize;
	struct wl_listener request_fullscreen;
};

struct taiji_view *taiji_view_at(struct taiji_server *server,
	double lx, double ly, struct wlr_surface **surface,
	double *sx, double *sy);
struct taiji_view *taiji_view_from_surface(struct wlr_surface *surface);
struct wlr_surface *taiji_surface_at(struct taiji_server *server,
	double lx, double ly, double *sx, double *sy,
	struct taiji_scene_tag **tag);

void taiji_focus_view(struct taiji_view *view);
void taiji_focus_next(struct taiji_server *server);
void taiji_view_close(struct taiji_view *view);
void taiji_view_begin_interactive(struct taiji_view *view,
	enum taiji_cursor_mode mode, uint32_t edges);
void taiji_view_apply_geometry(struct taiji_view *view);
void taiji_view_set_fullscreen(struct taiji_view *view, bool fullscreen);
void taiji_view_set_fill_output(struct taiji_view *view, bool fill);
void taiji_view_assign_workspace(struct taiji_view *view);

#endif

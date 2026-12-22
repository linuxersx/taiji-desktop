#include <stdlib.h>

#include <wayland-server-core.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/log.h>

#include "taiji-compositor/server.h"
#include "taiji-compositor/view.h"
#include "taiji-compositor/xdg_shell.h"
#include "taiji-compositor/blur.h"
#include "taiji-compositor/ipc.h"

struct taiji_popup {
	struct taiji_server *server;
	struct wlr_xdg_popup *xdg_popup;
	struct wl_listener commit;
	struct wl_listener destroy;
};

static bool keeps_client_chrome(const char *app_id) {
	if (app_id == NULL) {
		return false;
	}
	return strcmp(app_id, "chromium") == 0 ||
		strcmp(app_id, "chromium-browser") == 0 ||
		strcmp(app_id, "google-chrome") == 0 ||
		strcmp(app_id, "chrome") == 0;
}

static void xdg_toplevel_map(struct wl_listener *listener, void *data) {
	struct taiji_view *view = wl_container_of(listener, view, map);
	struct taiji_server *server = view->server;

	view->mapped = true;
	wl_list_insert(&server->views, &view->link);
	taiji_view_assign_workspace(view);

	/* Small floating placement for non-fullscreen app windows. */
	int index = wl_list_length(&server->views) - 1;
	view->saved_x = 64 + index * 32;
	view->saved_y = 48 + index * 32;
	wlr_scene_node_set_position(&view->scene_tree->node,
		view->saved_x, view->saved_y);

	wlr_log(WLR_INFO, "mapped toplevel app_id=%s title=%s workspace=%s",
		view->xdg_toplevel->app_id != NULL ? view->xdg_toplevel->app_id : "?",
		view->xdg_toplevel->title != NULL ? view->xdg_toplevel->title : "?",
		taiji_workspace_name(view->workspace));

	const char *app_id = view->xdg_toplevel->app_id;
	bool shell = app_id != NULL && strcmp(app_id, "taiji") == 0;
	if (view->xdg_toplevel->requested.fullscreen) {
		if (!view->fullscreen) {
			taiji_view_set_fullscreen(view, true);
		} else {
			taiji_view_apply_geometry(view);
		}
	} else if (view->fullscreen) {
		taiji_view_apply_geometry(view);
	} else if (!shell) {
		/* The kernel is a kiosk: an app launched from the library owns the
		 * whole panel.  Clients that never ask for fullscreen used to open as
		 * a small floating window, which left the desktop visible around
		 * them.  Chromium drops its tab strip / address bar / menu button
		 * when it receives the xdg fullscreen state, so fill the output
		 * without marking the client fullscreen. */
		if (keeps_client_chrome(app_id)) {
			taiji_view_set_fill_output(view, true);
		} else {
			taiji_view_set_fullscreen(view, true);
		}
	}
	if (view->workspace == server->active_workspace) {
		taiji_focus_view(view);
	}
}

static void xdg_toplevel_unmap(struct wl_listener *listener, void *data) {
	struct taiji_view *view = wl_container_of(listener, view, unmap);
	struct taiji_server *server = view->server;
	struct wlr_surface *surface = view->xdg_toplevel != NULL &&
		view->xdg_toplevel->base != NULL ?
		view->xdg_toplevel->base->surface : NULL;
	bool was_focused = server->seat != NULL && surface != NULL &&
		server->seat->keyboard_state.focused_surface == surface;

	if (server->grabbed_view == view) {
		server->cursor_mode = TAIJI_CURSOR_PASSTHROUGH;
		server->grabbed_view = NULL;
	}

	if (view->mapped) {
		view->mapped = false;
		taiji_list_remove_safe(&view->link);
	}
	wl_list_init(&view->link);
	if (was_focused && server->seat != NULL) {
		wlr_seat_keyboard_clear_focus(server->seat);
		taiji_workspace_focus(server);
	}
}

static void xdg_toplevel_commit(struct wl_listener *listener, void *data) {
	struct taiji_view *view =
		wl_container_of(listener, view, commit);

	if (view->xdg_toplevel->base->initial_commit) {
		/* Ask for a small floating window on the first configure. */
		wlr_xdg_toplevel_set_size(view->xdg_toplevel,
			TAIJI_DEFAULT_WINDOW_WIDTH, TAIJI_DEFAULT_WINDOW_HEIGHT);
	}
	/* Any client frame under the OSD changes the glass backdrop. */
	struct wlr_surface *surface = view->xdg_toplevel->base->surface;
	if (view->server != NULL && surface != NULL) {
		if (surface->mapped)
			taiji_blur_mark_dirty(view->server, NULL);
		/* Complete a workspace-when-committed request only after the new
		 * surface state has been applied to the scene buffer, so switching
		 * workspaces can never briefly show the previous Taiji frame. */
		taiji_ipc_workspace_commit(view->server, view->workspace,
			(uint64_t)surface->current.seq);
	}
}

static void xdg_toplevel_destroy(struct wl_listener *listener, void *data) {
	struct taiji_view *view =
		wl_container_of(listener, view, destroy);
	struct taiji_server *server = view->server;
	struct wlr_surface *surface = view->xdg_toplevel != NULL &&
		view->xdg_toplevel->base != NULL ?
		view->xdg_toplevel->base->surface : NULL;
	bool was_focused = server != NULL && server->seat != NULL &&
		surface != NULL &&
		server->seat->keyboard_state.focused_surface == surface;

	if (server != NULL && server->grabbed_view == view) {
		server->cursor_mode = TAIJI_CURSOR_PASSTHROUGH;
		server->grabbed_view = NULL;
	}
	if (view->mapped) {
		view->mapped = false;
	}
	taiji_list_remove_safe(&view->link);

	taiji_list_remove_safe(&view->map.link);
	taiji_list_remove_safe(&view->unmap.link);
	taiji_list_remove_safe(&view->commit.link);
	taiji_list_remove_safe(&view->destroy.link);
	taiji_list_remove_safe(&view->request_move.link);
	taiji_list_remove_safe(&view->request_resize.link);
	taiji_list_remove_safe(&view->request_maximize.link);
	taiji_list_remove_safe(&view->request_fullscreen.link);
	if (was_focused && server != NULL && server->seat != NULL) {
		wlr_seat_keyboard_clear_focus(server->seat);
		taiji_workspace_focus(server);
	}
	free(view);
}

static void xdg_toplevel_request_move(struct wl_listener *listener,
		void *data) {
	struct taiji_view *view =
		wl_container_of(listener, view, request_move);
	taiji_view_begin_interactive(view, TAIJI_CURSOR_MOVE, 0);
}

static void xdg_toplevel_request_resize(struct wl_listener *listener,
		void *data) {
	struct wlr_xdg_toplevel_resize_event *event = data;
	struct taiji_view *view =
		wl_container_of(listener, view, request_resize);
	taiji_view_begin_interactive(view, TAIJI_CURSOR_RESIZE, event->edges);
}

static void xdg_toplevel_request_maximize(struct wl_listener *listener,
		void *data) {
	struct taiji_view *view =
		wl_container_of(listener, view, request_maximize);
	if (view->xdg_toplevel->base->initialized) {
		wlr_xdg_surface_schedule_configure(view->xdg_toplevel->base);
	}
}

static void xdg_toplevel_request_fullscreen(struct wl_listener *listener,
		void *data) {
	struct taiji_view *view =
		wl_container_of(listener, view, request_fullscreen);
	/* Before the initial commit the surface has no configured state yet; the
	 * map handler applies requested.fullscreen. */
	if (view->xdg_toplevel->base->initialized) {
		taiji_view_set_fullscreen(view,
			view->xdg_toplevel->requested.fullscreen);
	}
}

static void server_new_xdg_toplevel(struct wl_listener *listener, void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, new_xdg_toplevel);
	struct wlr_xdg_toplevel *xdg_toplevel = data;

	struct taiji_view *view = calloc(1, sizeof(*view));
	if (view == NULL) {
		wlr_log(WLR_ERROR, "out of memory allocating view");
		return;
	}
	view->server = server;
	view->xdg_toplevel = xdg_toplevel;
	wl_list_init(&view->link);

	pid_t pid = 0;
	uid_t uid;
	gid_t gid;
	wl_client_get_credentials(wl_resource_get_client(xdg_toplevel->base->resource),
		&pid, &uid, &gid);
	view->pid = pid;
	view->workspace = TAIJI_WORKSPACE_APP;
	view->tag.type = TAIJI_NODE_VIEW;
	view->tag.data = view;

	view->scene_tree = wlr_scene_xdg_surface_create(
		server->toplevel_tree, xdg_toplevel->base);
	if (view->scene_tree == NULL) {
		wlr_log(WLR_ERROR, "failed to create scene node for toplevel");
		free(view);
		return;
	}
	view->scene_tree->node.data = &view->tag;
	xdg_toplevel->base->data = view->scene_tree;

	view->map.notify = xdg_toplevel_map;
	wl_signal_add(&xdg_toplevel->base->surface->events.map, &view->map);
	view->unmap.notify = xdg_toplevel_unmap;
	wl_signal_add(&xdg_toplevel->base->surface->events.unmap, &view->unmap);
	view->commit.notify = xdg_toplevel_commit;
	wl_signal_add(&xdg_toplevel->base->surface->events.commit, &view->commit);
	view->destroy.notify = xdg_toplevel_destroy;
	wl_signal_add(&xdg_toplevel->events.destroy, &view->destroy);

	view->request_move.notify = xdg_toplevel_request_move;
	wl_signal_add(&xdg_toplevel->events.request_move, &view->request_move);
	view->request_resize.notify = xdg_toplevel_request_resize;
	wl_signal_add(&xdg_toplevel->events.request_resize, &view->request_resize);
	view->request_maximize.notify = xdg_toplevel_request_maximize;
	wl_signal_add(&xdg_toplevel->events.request_maximize,
		&view->request_maximize);
	view->request_fullscreen.notify = xdg_toplevel_request_fullscreen;
	wl_signal_add(&xdg_toplevel->events.request_fullscreen,
		&view->request_fullscreen);
}

static void xdg_popup_commit(struct wl_listener *listener, void *data) {
	struct taiji_popup *popup = wl_container_of(listener, popup, commit);

	if (popup->xdg_popup->base->initial_commit) {
		wlr_xdg_surface_schedule_configure(popup->xdg_popup->base);
	}
}

static void xdg_popup_destroy(struct wl_listener *listener, void *data) {
	struct taiji_popup *popup = wl_container_of(listener, popup, destroy);

	wl_list_remove(&popup->commit.link);
	wl_list_remove(&popup->destroy.link);
	free(popup);
}

static void server_new_xdg_popup(struct wl_listener *listener, void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, new_xdg_popup);
	struct wlr_xdg_popup *xdg_popup = data;

	struct wlr_xdg_surface *parent =
		wlr_xdg_surface_try_from_wlr_surface(xdg_popup->parent);
	if (parent == NULL || parent->data == NULL) {
		wlr_log(WLR_ERROR, "xdg popup with no scene-tree parent");
		return;
	}
	struct wlr_scene_tree *parent_tree = parent->data;

	struct taiji_popup *popup = calloc(1, sizeof(*popup));
	if (popup == NULL) {
		return;
	}
	popup->server = server;
	popup->xdg_popup = xdg_popup;

	xdg_popup->base->data =
		wlr_scene_xdg_surface_create(parent_tree, xdg_popup->base);
	if (xdg_popup->base->data == NULL) {
		free(popup);
		return;
	}

	popup->commit.notify = xdg_popup_commit;
	wl_signal_add(&xdg_popup->base->surface->events.commit, &popup->commit);
	popup->destroy.notify = xdg_popup_destroy;
	wl_signal_add(&xdg_popup->events.destroy, &popup->destroy);
}

void taiji_xdg_shell_init(struct taiji_server *server) {
	server->xdg_shell = wlr_xdg_shell_create(server->wl_display, 3);
	if (server->xdg_shell == NULL) {
		wlr_log(WLR_ERROR, "failed to create xdg-shell");
		return;
	}

	server->new_xdg_toplevel.notify = server_new_xdg_toplevel;
	wl_signal_add(&server->xdg_shell->events.new_toplevel,
		&server->new_xdg_toplevel);
	server->new_xdg_popup.notify = server_new_xdg_popup;
	wl_signal_add(&server->xdg_shell->events.new_popup,
		&server->new_xdg_popup);
}

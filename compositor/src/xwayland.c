#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <unistd.h>
#include <string.h>

#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/util/log.h>

#include "taiji-compositor/input.h"
#include "taiji-compositor/output.h"
#include "taiji-compositor/server.h"
#include "taiji-compositor/view.h"
#include "taiji-compositor/xwayland.h"
#include "taiji-compositor/blur.h"

static bool equals_ci(const char *a, const char *b) {
	if (a == NULL || b == NULL) {
		return false;
	}
	while (*a != '\0' && *b != '\0') {
		if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) {
			return false;
		}
		a++; b++;
	}
	return *a == '\0' && *b == '\0';
}

static bool contains_ci(const char *haystack, const char *needle) {
	if (haystack == NULL || needle == NULL) {
		return false;
	}
	size_t needle_len = strlen(needle);
	for (const char *p = haystack; *p != '\0'; p++) {
		size_t i = 0;
		while (i < needle_len && p[i] != '\0' &&
				tolower((unsigned char)p[i]) ==
				tolower((unsigned char)needle[i])) {
			i++;
		}
		if (i == needle_len) {
			return true;
		}
	}
	return false;
}

static const char *x11_app_id(struct taiji_x11_view *view) {
	if (view->xsurface->class != NULL) {
		return view->xsurface->class;
	}
	return view->xsurface->instance;
}

static const char *x11_title(struct taiji_x11_view *view) {
	return view->xsurface->title;
}

struct taiji_x11_view *taiji_x11_view_from_surface(
		struct wlr_surface *surface) {
	if (surface == NULL) {
		return NULL;
	}
	struct wlr_xwayland_surface *xsurface =
		wlr_xwayland_surface_try_from_wlr_surface(surface);
	if (xsurface == NULL || xsurface->data == NULL) {
		return NULL;
	}
	return xsurface->data;
}

static struct wlr_output *first_output(struct taiji_server *server) {
	if (wl_list_empty(&server->outputs)) {
		return NULL;
	}
	struct taiji_output *output = wl_container_of(
		server->outputs.next, output, link);
	return output->wlr_output;
}

static struct wlr_box output_box(struct taiji_server *server) {
	struct wlr_box box = {0};
	struct wlr_output *output = first_output(server);
	if (output != NULL) {
		wlr_output_layout_get_box(server->output_layout, output, &box);
	}
	return box;
}

static void x11_assign_workspace(struct taiji_x11_view *view) {
	if (view->workspace_assigned) {
		return;
	}
	const char *app_id = x11_app_id(view);
	const char *title = x11_title(view);
	enum taiji_workspace workspace = TAIJI_WORKSPACE_APP;
	if (contains_ci(app_id, "transition") || contains_ci(title, "transition")) {
		workspace = TAIJI_WORKSPACE_TRANSITION;
	} else if (equals_ci(app_id, "taiji") ||
			(title != NULL && (strcmp(title, "太极 / Taiji") == 0 ||
			 strcmp(title, "Taiji") == 0))) {
		workspace = TAIJI_WORKSPACE_TAIJI;
	}
	view->workspace = workspace;
	view->workspace_assigned = true;
	if (view->scene_tree != NULL) {
		wlr_scene_node_reparent(&view->scene_tree->node,
			view->server->workspace_trees[workspace]);
	}
	wlr_log(WLR_INFO, "x11 view class=%s assigned workspace=%s",
		app_id != NULL ? app_id : "?", taiji_workspace_name(workspace));
}

static void x11_apply_geometry(struct taiji_x11_view *view) {
	if (view->xsurface == NULL || view->scene_tree == NULL) {
		return;
	}
	if (view->fullscreen) {
		struct wlr_box box = output_box(view->server);
		if (box.width <= 0 || box.height <= 0) {
			return;
		}
		wlr_scene_node_set_position(&view->scene_tree->node, box.x, box.y);
		wlr_xwayland_surface_configure(view->xsurface, box.x, box.y,
			box.width, box.height);
	} else {
		wlr_scene_node_set_position(&view->scene_tree->node,
			view->saved_x, view->saved_y);
	}
}

void taiji_x11_views_apply_geometry(struct taiji_server *server) {
	struct taiji_x11_view *view;
	wl_list_for_each(view, &server->x11_views, link) {
		if (view->fullscreen) {
			x11_apply_geometry(view);
		}
	}
}

void taiji_x11_focus(struct taiji_x11_view *view) {
	wlr_log(WLR_INFO, "x11_focus enter %p", (void *)view);
	if (view == NULL || !view->mapped ||
			view->workspace != view->server->active_workspace) {
		return;
	}
	struct taiji_server *server = view->server;
	struct wlr_seat *seat = server->seat;
	struct wlr_surface *surface = view->xsurface->surface;
	if (surface == NULL || view->scene_tree == NULL) {
		return;
	}
	struct wlr_surface *prev_surface = seat->keyboard_state.focused_surface;

	if (prev_surface != NULL && prev_surface != surface) {
		struct wlr_xwayland_surface *prev =
			wlr_xwayland_surface_try_from_wlr_surface(prev_surface);
		if (prev != NULL) {
			wlr_xwayland_surface_activate(prev, false);
		}
	}

	wlr_scene_node_raise_to_top(&view->scene_tree->node);
	wl_list_remove(&view->link);
	wl_list_insert(&server->x11_views, &view->link);
	wlr_xwayland_surface_activate(view->xsurface, true);

	struct wlr_keyboard *keyboard = wlr_seat_get_keyboard(seat);
	if (keyboard != NULL) {
		wlr_seat_keyboard_notify_enter(seat, surface, keyboard->keycodes,
			keyboard->num_keycodes, &keyboard->modifiers);
	} else {
		wlr_seat_keyboard_notify_enter(seat, surface, NULL, 0, NULL);
	}
	wlr_log(WLR_INFO, "x11_focus exit");
}

bool taiji_x11_workspace_focus(struct taiji_server *server) {
	struct taiji_x11_view *view;
	wl_list_for_each(view, &server->x11_views, link) {
		if (!view->mapped || view->workspace != server->active_workspace) {
			continue;
		}
		taiji_x11_focus(view);
		return true;
	}
	return false;
}

struct taiji_x11_view *taiji_x11_find_view(struct taiji_server *server,
		const char *target) {
	if (target == NULL || target[0] == '\0') {
		return NULL;
	}
	char *end = NULL;
	long pid = strtol(target, &end, 10);
	bool numeric = end != NULL && *end == '\0' && pid > 0;

	struct taiji_x11_view *view;
	wl_list_for_each(view, &server->x11_views, link) {
		if (!view->mapped) {
			continue;
		}
		if (numeric && view->pid == (pid_t)pid) {
			return view;
		}
		if (!numeric) {
			const char *app_id = x11_app_id(view);
			const char *title = x11_title(view);
			if ((app_id != NULL && strstr(app_id, target) != NULL) ||
					(title != NULL && strstr(title, target) != NULL)) {
				return view;
			}
		}
	}
	return NULL;
}

void taiji_x11_view_close(struct taiji_x11_view *view) {
	if (view != NULL && view->xsurface != NULL) {
		wlr_xwayland_surface_close(view->xsurface);
	}
}

static void x11_map(struct wl_listener *listener, void *data) {
	struct taiji_x11_view *view = wl_container_of(listener, view, map);
	(void)data;
	wlr_log(WLR_INFO, "x11_map enter %p scene=%p", (void *)view,
		(void *)view->scene_tree);
	if (view->scene_tree == NULL) {
		wlr_log(WLR_ERROR, "x11_map without scene tree");
		return;
	}
	if (view->mapped) {
		return;
	}
	view->mapped = true;
	wl_list_insert(&view->server->x11_views, &view->link);
	x11_assign_workspace(view);

	view->saved_x = view->xsurface->x;
	view->saved_y = view->xsurface->y;
	view->saved_width = view->xsurface->width;
	view->saved_height = view->xsurface->height;
	if (view->saved_x == 0 && view->saved_y == 0) {
		view->saved_x = 64;
		view->saved_y = 48;
	}
	view->fullscreen = view->xsurface->fullscreen;
	wlr_scene_node_set_position(&view->scene_tree->node,
		view->saved_x, view->saved_y);

	wlr_log(WLR_INFO, "x11_map scenes=%p ws=%d", (void *)view->scene_tree, view->workspace);
	wlr_log(WLR_INFO, "x11 mapped class=%s title=%s workspace=%s",
		x11_app_id(view) != NULL ? x11_app_id(view) : "?",
		x11_title(view) != NULL ? x11_title(view) : "?",
		taiji_workspace_name(view->workspace));

	if (!view->fullscreen && view->workspace == TAIJI_WORKSPACE_APP) {
		/* Launched apps open fullscreen by default; a client that never asks
		 * for it used to stay a small window on the desktop. */
		view->fullscreen = true;
		wlr_xwayland_surface_set_fullscreen(view->xsurface, true);
		x11_apply_geometry(view);
	} else if (view->fullscreen) {
		x11_apply_geometry(view);
	}
	if (view->workspace == view->server->active_workspace) {
		wlr_log(WLR_INFO, "x11_map focus");
		taiji_x11_focus(view);
	}
	wlr_log(WLR_INFO, "x11_map exit");
}

static void x11_unmap(struct wl_listener *listener, void *data) {
	struct taiji_x11_view *view = wl_container_of(listener, view, unmap);
	struct taiji_server *server = view->server;
	struct wlr_surface *surface = view->xsurface != NULL ?
		view->xsurface->surface : NULL;
	(void)data;
	bool was_focused = server != NULL && server->seat != NULL &&
		surface != NULL &&
		server->seat->keyboard_state.focused_surface == surface;
	if (view->mapped) {
		view->mapped = false;
		taiji_list_remove_safe(&view->link);
	}
	wl_list_init(&view->link);
	if (was_focused && server != NULL && server->seat != NULL) {
		wlr_seat_keyboard_clear_focus(server->seat);
		taiji_workspace_focus(server);
	}
}

static void x11_request_configure(struct wl_listener *listener, void *data) {
	struct taiji_x11_view *view =
		wl_container_of(listener, view, request_configure);
	struct wlr_xwayland_surface_configure_event *event = data;
	if (view->fullscreen || view->scene_tree == NULL) {
		return;
	}
	wlr_xwayland_surface_configure(view->xsurface, event->x, event->y,
		event->width, event->height);
	wlr_scene_node_set_position(&view->scene_tree->node, event->x, event->y);
}

static void x11_request_fullscreen(struct wl_listener *listener, void *data) {
	struct taiji_x11_view *view =
		wl_container_of(listener, view, request_fullscreen);
	(void)data;
	view->fullscreen = view->xsurface->fullscreen;
	wlr_xwayland_surface_set_fullscreen(view->xsurface, view->fullscreen);
	x11_apply_geometry(view);
	wlr_log(WLR_INFO, "x11 fullscreen=%d class=%s", view->fullscreen,
		x11_app_id(view) != NULL ? x11_app_id(view) : "?");
}

static void x11_request_activate(struct wl_listener *listener, void *data) {
	struct taiji_x11_view *view =
		wl_container_of(listener, view, request_activate);
	(void)data;
	taiji_x11_focus(view);
}

static void x11_request_close(struct wl_listener *listener, void *data) {
	struct taiji_x11_view *view =
		wl_container_of(listener, view, request_close);
	(void)data;
	taiji_x11_view_close(view);
}

static void x11_set_class(struct wl_listener *listener, void *data) {
	struct taiji_x11_view *view = wl_container_of(listener, view, set_class);
	(void)data;
	if (!view->workspace_assigned && view->mapped) {
		x11_assign_workspace(view);
	}
}

static void x11_set_title(struct wl_listener *listener, void *data) {
	struct taiji_x11_view *view = wl_container_of(listener, view, set_title);
	(void)data;
	if (!view->workspace_assigned && view->mapped) {
		x11_assign_workspace(view);
	}
}

static void x11_commit(struct wl_listener *listener, void *data) {
	struct taiji_x11_view *view = wl_container_of(listener, view, commit);
	(void)data;
	if (view->server == NULL || view->xsurface == NULL ||
			view->xsurface->surface == NULL) {
		return;
	}
	struct wlr_surface *surface = view->xsurface->surface;
	if (surface->mapped) {
		taiji_blur_mark_dirty(view->server, NULL);
	}
}

static void x11_associate(struct wl_listener *listener, void *data) {
	struct taiji_x11_view *view = wl_container_of(listener, view, associate);
	(void)data;
	if (view->xsurface == NULL || view->xsurface->surface == NULL) {
		return;
	}
	/* Re-association can happen more than once for one X11 surface.  Drop
	 * any previous surface listeners first so they are never registered
	 * twice. */
	taiji_list_remove_safe(&view->map.link);
	taiji_list_remove_safe(&view->unmap.link);
	taiji_list_remove_safe(&view->commit.link);
	if (view->scene_tree != NULL) {
		wlr_scene_node_destroy(&view->scene_tree->node);
		view->scene_tree = NULL;
	}
	view->scene_tree = wlr_scene_tree_create(
		view->server->workspace_trees[view->workspace]);
	wlr_log(WLR_INFO, "x11_associate scenes=%p surface=%p", (void *)view->scene_tree, (void *)view->xsurface->surface);
	if (view->scene_tree == NULL) {
		return;
	}
	view->tag.type = TAIJI_NODE_X11_VIEW;
	view->tag.data = view;
	view->scene_tree->node.data = &view->tag;
	if (wlr_scene_surface_create(view->scene_tree,
			view->xsurface->surface) == NULL) {
		wlr_log(WLR_ERROR, "failed to create X11 scene surface");
		wlr_scene_node_destroy(&view->scene_tree->node);
		view->scene_tree = NULL;
		return;
	}
	view->map.notify = x11_map;
	wl_signal_add(&view->xsurface->surface->events.map, &view->map);
	view->unmap.notify = x11_unmap;
	wl_signal_add(&view->xsurface->surface->events.unmap, &view->unmap);
	view->commit.notify = x11_commit;
	wl_signal_add(&view->xsurface->surface->events.commit, &view->commit);
}

static void x11_dissociate(struct wl_listener *listener, void *data) {
	struct taiji_x11_view *view = wl_container_of(listener, view, dissociate);
	struct taiji_server *server = view->server;
	struct wlr_surface *surface = view->xsurface != NULL ?
		view->xsurface->surface : NULL;
	(void)data;
	bool was_focused = server != NULL && server->seat != NULL &&
		surface != NULL &&
		server->seat->keyboard_state.focused_surface == surface;
	taiji_list_remove_safe(&view->map.link);
	taiji_list_remove_safe(&view->unmap.link);
	taiji_list_remove_safe(&view->commit.link);
	if (view->mapped) {
		view->mapped = false;
		taiji_list_remove_safe(&view->link);
	}
	wl_list_init(&view->link);
	if (view->scene_tree != NULL) {
		wlr_scene_node_destroy(&view->scene_tree->node);
		view->scene_tree = NULL;
	}
	if (was_focused && server != NULL && server->seat != NULL) {
		wlr_seat_keyboard_clear_focus(server->seat);
		taiji_workspace_focus(server);
	}
}

static void x11_destroy(struct wl_listener *listener, void *data) {
	struct taiji_x11_view *view = wl_container_of(listener, view, destroy);
	struct taiji_server *server = view->server;
	struct wlr_surface *surface = view->xsurface != NULL ?
		view->xsurface->surface : NULL;
	(void)data;
	bool was_focused = server != NULL && server->seat != NULL &&
		surface != NULL &&
		server->seat->keyboard_state.focused_surface == surface;
	if (view->mapped) {
		view->mapped = false;
	}
	taiji_list_remove_safe(&view->link);
	taiji_list_remove_safe(&view->map.link);
	taiji_list_remove_safe(&view->unmap.link);
	taiji_list_remove_safe(&view->commit.link);
	taiji_list_remove_safe(&view->associate.link);
	taiji_list_remove_safe(&view->dissociate.link);
	taiji_list_remove_safe(&view->destroy.link);
	taiji_list_remove_safe(&view->request_configure.link);
	taiji_list_remove_safe(&view->request_fullscreen.link);
	taiji_list_remove_safe(&view->request_activate.link);
	taiji_list_remove_safe(&view->request_close.link);
	taiji_list_remove_safe(&view->set_class.link);
	taiji_list_remove_safe(&view->set_title.link);
	if (was_focused && server != NULL && server->seat != NULL) {
		wlr_seat_keyboard_clear_focus(server->seat);
		taiji_workspace_focus(server);
	}
	free(view);
}

static void server_new_x11_surface(struct wl_listener *listener, void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, new_x11_surface);
	struct wlr_xwayland_surface *xsurface = data;

	struct taiji_x11_view *view = calloc(1, sizeof(*view));
	if (view == NULL) {
		return;
	}
	view->server = server;
	view->xsurface = xsurface;
	view->pid = xsurface->pid;
	view->workspace = TAIJI_WORKSPACE_APP;
	wl_list_init(&view->link);
	wl_list_init(&view->map.link);
	wl_list_init(&view->unmap.link);
	wl_list_init(&view->commit.link);
	xsurface->data = view;

	view->associate.notify = x11_associate;
	wl_signal_add(&xsurface->events.associate, &view->associate);
	view->dissociate.notify = x11_dissociate;
	wl_signal_add(&xsurface->events.dissociate, &view->dissociate);
	view->destroy.notify = x11_destroy;
	wl_signal_add(&xsurface->events.destroy, &view->destroy);
	view->request_configure.notify = x11_request_configure;
	wl_signal_add(&xsurface->events.request_configure, &view->request_configure);
	view->request_fullscreen.notify = x11_request_fullscreen;
	wl_signal_add(&xsurface->events.request_fullscreen,
		&view->request_fullscreen);
	view->request_activate.notify = x11_request_activate;
	wl_signal_add(&xsurface->events.request_activate, &view->request_activate);
	view->request_close.notify = x11_request_close;
	wl_signal_add(&xsurface->events.request_close, &view->request_close);
	view->set_class.notify = x11_set_class;
	wl_signal_add(&xsurface->events.set_class, &view->set_class);
	view->set_title.notify = x11_set_title;
	wl_signal_add(&xsurface->events.set_title, &view->set_title);

	if (xsurface->surface != NULL) {
		x11_associate(&view->associate, NULL);
	}
	if (view->scene_tree != NULL && xsurface->surface != NULL &&
			xsurface->surface->mapped) {
		x11_map(&view->map, NULL);
	}
	wlr_log(WLR_INFO, "new X11 surface class=%s title=%s",
		x11_app_id(view) != NULL ? x11_app_id(view) : "?",
		x11_title(view) != NULL ? x11_title(view) : "?");
}

static void server_xwayland_ready(struct wl_listener *listener, void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, xwayland_ready);
	(void)data;
	wlr_log(WLR_INFO, "XWayland ready DISPLAY=%s",
		server->xwayland->display_name);
	if (server->xwayland->display_name != NULL) {
		setenv("DISPLAY", server->xwayland->display_name, true);
	}
}

static void server_xwayland_destroy(struct wl_listener *listener, void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, xwayland_destroy);
	(void)data;
	wlr_log(WLR_INFO, "XWayland destroyed");
	server->xwayland = NULL;
}

void taiji_xwayland_setup_seat(struct taiji_server *server) {
	if (server->xwayland != NULL && server->seat != NULL) {
		wlr_xwayland_set_seat(server->xwayland, server->seat);
	}
}

void taiji_xwayland_init(struct taiji_server *server) {
	server->xwayland = wlr_xwayland_create(server->wl_display,
		server->compositor, true);
	if (server->xwayland == NULL) {
		wlr_log(WLR_ERROR, "failed to create XWayland (is xorg-xwayland installed?)");
		return;
	}
	server->new_x11_surface.notify = server_new_x11_surface;
	wl_signal_add(&server->xwayland->events.new_surface,
		&server->new_x11_surface);
	server->xwayland_ready.notify = server_xwayland_ready;
	wl_signal_add(&server->xwayland->events.ready, &server->xwayland_ready);
	server->xwayland_destroy.notify = server_xwayland_destroy;
	wl_signal_add(&server->xwayland->events.destroy,
		&server->xwayland_destroy);
	wl_list_init(&server->x11_views);
	if (server->xwayland->display_name != NULL) {
		setenv("DISPLAY", server->xwayland->display_name, true);
		const char *rt = getenv("XDG_RUNTIME_DIR");
		if (rt != NULL) {
			snprintf(server->xwayland_display_file,
				sizeof(server->xwayland_display_file),
				"%s/taiji-xwayland.display", rt);
			char tmp[sizeof(server->xwayland_display_file) + 32];
			snprintf(tmp, sizeof(tmp), "%s.tmp.XXXXXX",
				server->xwayland_display_file);
			int fd = mkstemp(tmp);
			if (fd >= 0) {
				char line[128];
				int len = snprintf(line, sizeof(line), "%s\n",
					server->xwayland->display_name);
				bool ok = len > 0 && len < (int)sizeof(line) &&
					write(fd, line, (size_t)len) == len;
				if (close(fd) != 0) {
					ok = false;
				}
				if (ok) {
					chmod(tmp, 0644);
					if (rename(tmp,
							server->xwayland_display_file) != 0) {
						unlink(tmp);
					}
				} else {
					unlink(tmp);
				}
			}
		}
		wlr_log(WLR_INFO, "XWayland DISPLAY=%s (lazy)",
			server->xwayland->display_name);
	}
}

void taiji_xwayland_fini(struct taiji_server *server) {
	if (server->xwayland_display_file[0] != '\0') {
		unlink(server->xwayland_display_file);
	}
	if (server->xwayland != NULL) {
		wl_list_remove(&server->new_x11_surface.link);
		wl_list_remove(&server->xwayland_ready.link);
		wl_list_remove(&server->xwayland_destroy.link);
		wlr_xwayland_destroy(server->xwayland);
		server->xwayland = NULL;
	}
}

#include <ctype.h>
#include <stddef.h>
#include <string.h>

#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/util/log.h>

#include "taiji-compositor/input.h"
#include "taiji-compositor/output.h"
#include "taiji-compositor/server.h"
#include "taiji-compositor/view.h"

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

struct taiji_view *taiji_view_from_surface(struct wlr_surface *surface) {
	if (surface == NULL) {
		return NULL;
	}
	struct wlr_xdg_toplevel *xdg_toplevel =
		wlr_xdg_toplevel_try_from_wlr_surface(surface);
	if (xdg_toplevel == NULL || xdg_toplevel->base->data == NULL) {
		return NULL;
	}
	struct wlr_scene_tree *tree = xdg_toplevel->base->data;
	struct taiji_scene_tag *tag = tree->node.data;
	if (tag == NULL || tag->type != TAIJI_NODE_VIEW) {
		return NULL;
	}
	return tag->data;
}

struct wlr_surface *taiji_surface_at(struct taiji_server *server,
		double lx, double ly, double *sx, double *sy,
		struct taiji_scene_tag **tag_out) {
	struct wlr_scene_node *node = wlr_scene_node_at(
		&server->scene->tree.node, lx, ly, sx, sy);
	if (node == NULL || node->type != WLR_SCENE_NODE_BUFFER) {
		return NULL;
	}
	struct wlr_scene_buffer *scene_buffer = wlr_scene_buffer_from_node(node);
	struct wlr_scene_surface *scene_surface =
		wlr_scene_surface_try_from_buffer(scene_buffer);
	if (scene_surface == NULL) {
		return NULL;
	}

	struct wlr_scene_tree *tree = node->parent;
	while (tree != NULL && tree->node.data == NULL) {
		tree = tree->node.parent;
	}
	if (tree != NULL && tag_out != NULL) {
		*tag_out = tree->node.data;
	}
	return scene_surface->surface;
}

struct taiji_view *taiji_view_at(struct taiji_server *server,
		double lx, double ly, struct wlr_surface **surface,
		double *sx, double *sy) {
	struct taiji_scene_tag *tag = NULL;
	struct wlr_surface *found = taiji_surface_at(server, lx, ly, sx, sy, &tag);
	if (found == NULL) {
		return NULL;
	}
	*surface = found;
	if (tag == NULL || tag->type != TAIJI_NODE_VIEW) {
		return NULL;
	}
	return tag->data;
}

void taiji_view_assign_workspace(struct taiji_view *view) {
	if (view->workspace_assigned) {
		return;
	}
	const char *app_id = view->xdg_toplevel->app_id;
	const char *title = view->xdg_toplevel->title;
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
	wlr_log(WLR_INFO, "view app_id=%s assigned workspace=%s",
		app_id != NULL ? app_id : "?", taiji_workspace_name(workspace));
}

static struct wlr_output *view_output(struct taiji_view *view) {
	if (wl_list_empty(&view->server->outputs)) {
		return NULL;
	}
	struct taiji_output *output = wl_container_of(
		view->server->outputs.next, output, link);
	return output->wlr_output;
}

void taiji_view_apply_geometry(struct taiji_view *view) {
	if (view == NULL || view->scene_tree == NULL ||
			!view->xdg_toplevel->base->initialized) {
		return;
	}

	if (!view->fullscreen && !view->fill_output) {
		if (view->saved_width > 0 && view->saved_height > 0 &&
				!view->xdg_toplevel->base->initial_commit) {
			/* Keep the normal floating geometry; a scale change should not
			 * resize ordinary windows behind the client's back. */
		}
		wlr_scene_node_set_position(&view->scene_tree->node,
			view->saved_x, view->saved_y);
		return;
	}

	struct wlr_output *output = view_output(view);
	struct wlr_box box = {0};
	if (output != NULL) {
		wlr_output_layout_get_box(view->server->output_layout, output, &box);
	} else {
		wlr_output_layout_get_box(view->server->output_layout, NULL, &box);
	}
	if (box.width <= 0 || box.height <= 0) {
		return;
	}

	wlr_scene_node_set_position(&view->scene_tree->node, box.x, box.y);
	wlr_xdg_toplevel_set_size(view->xdg_toplevel, box.width, box.height);
}

void taiji_view_set_fullscreen(struct taiji_view *view, bool fullscreen) {
	if (view == NULL || view->fullscreen == fullscreen) {
		return;
	}
	if (fullscreen) {
		view->saved_x = view->scene_tree->node.x;
		view->saved_y = view->scene_tree->node.y;
		struct wlr_box *geo = &view->xdg_toplevel->base->geometry;
		view->saved_width = geo->width > 0 ? geo->width :
			TAIJI_DEFAULT_WINDOW_WIDTH;
		view->saved_height = geo->height > 0 ? geo->height :
			TAIJI_DEFAULT_WINDOW_HEIGHT;
	}
	view->fullscreen = fullscreen;
	wlr_xdg_toplevel_set_fullscreen(view->xdg_toplevel, fullscreen);
	taiji_view_apply_geometry(view);
	if (fullscreen) {
		wlr_scene_node_raise_to_top(&view->scene_tree->node);
	}
	wlr_log(WLR_INFO, "view app_id=%s fullscreen=%d",
		view->xdg_toplevel->app_id != NULL ?
		view->xdg_toplevel->app_id : "?", fullscreen);
}

void taiji_view_set_fill_output(struct taiji_view *view, bool fill) {
	if (view == NULL || view->fill_output == fill) {
		return;
	}
	if (fill) {
		view->saved_x = view->scene_tree->node.x;
		view->saved_y = view->scene_tree->node.y;
		struct wlr_box *geo = &view->xdg_toplevel->base->geometry;
		view->saved_width = geo->width > 0 ? geo->width :
			TAIJI_DEFAULT_WINDOW_WIDTH;
		view->saved_height = geo->height > 0 ? geo->height :
			TAIJI_DEFAULT_WINDOW_HEIGHT;
	}
	view->fill_output = fill;
	taiji_view_apply_geometry(view);
	if (fill) {
		wlr_scene_node_raise_to_top(&view->scene_tree->node);
	}
	wlr_log(WLR_INFO, "view app_id=%s fill_output=%d",
		view->xdg_toplevel->app_id != NULL ?
		view->xdg_toplevel->app_id : "?", fill);
}

void taiji_focus_view(struct taiji_view *view) {
	if (view == NULL || !view->mapped ||
			view->workspace != view->server->active_workspace) {
		return;
	}
	struct taiji_server *server = view->server;
	struct wlr_seat *seat = server->seat;
	struct wlr_surface *prev_surface = seat->keyboard_state.focused_surface;
	struct wlr_surface *surface = view->xdg_toplevel->base->surface;
	wlr_log(WLR_DEBUG, "focus view app_id=%s workspace=%s prev=%p new=%p",
		view->xdg_toplevel->app_id != NULL ? view->xdg_toplevel->app_id : "?",
		taiji_workspace_name(view->workspace),
		(void *)prev_surface, (void *)surface);
	if (prev_surface == surface) {
		return;
	}

	if (prev_surface != NULL) {
		struct wlr_xdg_toplevel *prev_toplevel =
			wlr_xdg_toplevel_try_from_wlr_surface(prev_surface);
		if (prev_toplevel != NULL) {
			wlr_xdg_toplevel_set_activated(prev_toplevel, false);
		}
	}

	wlr_scene_node_raise_to_top(&view->scene_tree->node);
	wl_list_remove(&view->link);
	wl_list_insert(&server->views, &view->link);

	wlr_xdg_toplevel_set_activated(view->xdg_toplevel, true);

	struct wlr_keyboard *keyboard = wlr_seat_get_keyboard(seat);
	if (keyboard != NULL) {
		wlr_seat_keyboard_notify_enter(seat, surface,
			keyboard->keycodes, keyboard->num_keycodes,
			&keyboard->modifiers);
	} else {
		wlr_seat_keyboard_notify_enter(seat, surface, NULL, 0, NULL);
	}
}

void taiji_focus_next(struct taiji_server *server) {
	struct wlr_surface *focused = server->seat->keyboard_state.focused_surface;
	bool seen_focused = focused == NULL;
	struct taiji_view *view;
	wl_list_for_each(view, &server->views, link) {
		if (!view->mapped || view->workspace != server->active_workspace) {
			continue;
		}
		if (!seen_focused) {
			if (view->xdg_toplevel->base->surface == focused) {
				seen_focused = true;
			}
			continue;
		}
		taiji_focus_view(view);
		return;
	}
	/* Wrap to the most recently used view. */
	wl_list_for_each(view, &server->views, link) {
		if (!view->mapped || view->workspace != server->active_workspace) {
			continue;
		}
		if (view->xdg_toplevel->base->surface != focused) {
			taiji_focus_view(view);
			return;
		}
	}
}

void taiji_view_close(struct taiji_view *view) {
	if (view == NULL) {
		return;
	}
	wlr_log(WLR_INFO, "closing toplevel app_id=%s title=%s",
		view->xdg_toplevel->app_id != NULL ? view->xdg_toplevel->app_id : "?",
		view->xdg_toplevel->title != NULL ? view->xdg_toplevel->title : "?");
	wlr_xdg_toplevel_send_close(view->xdg_toplevel);
}

void taiji_view_begin_interactive(struct taiji_view *view,
		enum taiji_cursor_mode mode, uint32_t edges) {
	struct taiji_server *server = view->server;
	server->grabbed_view = view;
	server->cursor_mode = mode;

	if (mode == TAIJI_CURSOR_MOVE) {
		server->grab_x = server->cursor->x - view->scene_tree->node.x;
		server->grab_y = server->cursor->y - view->scene_tree->node.y;
	} else {
		struct wlr_box *geo_box = &view->xdg_toplevel->base->geometry;

		double border_x = (view->scene_tree->node.x + geo_box->x) +
			((edges & WLR_EDGE_RIGHT) ? geo_box->width : 0);
		double border_y = (view->scene_tree->node.y + geo_box->y) +
			((edges & WLR_EDGE_BOTTOM) ? geo_box->height : 0);
		server->grab_x = server->cursor->x - border_x;
		server->grab_y = server->cursor->y - border_y;

		server->grab_geobox = *geo_box;
		server->grab_geobox.x += view->scene_tree->node.x;
		server->grab_geobox.y += view->scene_tree->node.y;
		server->resize_edges = edges;
	}
}

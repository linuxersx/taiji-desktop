#include <stdlib.h>

#include <wlr/types/wlr_fractional_scale_v1.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/util/log.h>

#include "taiji-compositor/blur.h"
#include "taiji-compositor/input.h"
#include "taiji-compositor/layer_shell.h"
#include "taiji-compositor/output.h"
#include "taiji-compositor/server.h"

/* Namespaces that get the compositor's live liquid-glass backdrop.  The
 * dialog layer uses exactly the same pipeline as the control centre: the
 * scene behind the surface is captured at composite time (like macOS
 * NSVisualEffectView / Android RenderEffect), never by the client. */
static bool layer_is_glass(struct wlr_layer_surface_v1 *surface) {
	return surface != NULL && surface->namespace != NULL &&
		(strcmp(surface->namespace, "taiji-osd") == 0 ||
		 strcmp(surface->namespace, "taiji-control") == 0 ||
		 strcmp(surface->namespace, "taiji-dialog") == 0);
}

static struct wlr_scene_tree *layer_tree(struct taiji_server *server,
		enum zwlr_layer_shell_v1_layer layer) {
	switch (layer) {
	case ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND:
		return server->layer_background_tree;
	case ZWLR_LAYER_SHELL_V1_LAYER_BOTTOM:
		return server->layer_bottom_tree;
	case ZWLR_LAYER_SHELL_V1_LAYER_TOP:
		return server->layer_top_tree;
	case ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY:
	default:
		return server->layer_overlay_tree;
	}
}

struct taiji_layer_surface *taiji_layer_from_surface(
		struct wlr_surface *surface) {
	if (surface == NULL) {
		return NULL;
	}
	struct wlr_layer_surface_v1 *layer =
		wlr_layer_surface_v1_try_from_wlr_surface(surface);
	if (layer == NULL || layer->data == NULL) {
		return NULL;
	}
	return layer->data;
}

static void layer_arrange_one(struct taiji_layer_surface *layer,
		struct wlr_box *full, struct wlr_box *usable) {
	if (layer->scene_layer == NULL || layer->layer_surface->output == NULL) {
		return;
	}
	wlr_scene_layer_surface_v1_configure(layer->scene_layer, full, usable);
}

void taiji_layer_shell_arrange_output(struct taiji_server *server,
		struct wlr_output *output) {
	if (output == NULL) {
		return;
	}
	struct wlr_box full = {0};
	wlr_output_layout_get_box(server->output_layout, output, &full);
	if (full.width <= 0 || full.height <= 0) {
		return;
	}
	struct wlr_box usable = full;

	for (int l = ZWLR_LAYER_SHELL_V1_LAYER_BACKGROUND;
			l <= ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY; l++) {
		struct taiji_layer_surface *layer;
		wl_list_for_each(layer, &server->layer_surfaces, link) {
			if (layer->layer_surface->output != output ||
					layer->layer_surface->current.layer != (uint32_t)l) {
				continue;
			}
			layer_arrange_one(layer, &full, &usable);
		}
	}
}

static void layer_surface_arrange_self(struct taiji_layer_surface *layer) {
	struct wlr_box full = {0};
	wlr_output_layout_get_box(layer->server->output_layout,
		layer->layer_surface->output, &full);
	if (full.width <= 0 || full.height <= 0) {
		return;
	}
	struct wlr_box usable = full;
	layer_arrange_one(layer, &full, &usable);
}

static void layer_surface_commit(struct wl_listener *listener, void *data) {
	struct taiji_layer_surface *layer =
		wl_container_of(listener, layer, commit);
	struct wlr_layer_surface_v1 *surface = layer->layer_surface;
	(void)data;

	if (layer->scene_layer == NULL) {
		enum zwlr_layer_shell_v1_layer new_layer =
			(enum zwlr_layer_shell_v1_layer)surface->current.layer;
		layer->scene_layer = wlr_scene_layer_surface_v1_create(
			layer_tree(layer->server, new_layer), surface);
		if (layer->scene_layer == NULL) {
			wlr_log(WLR_ERROR, "failed to create layer scene surface");
			return;
		}
		layer->layer = new_layer;
		layer->tag.type = TAIJI_NODE_LAYER;
		layer->tag.data = layer;
		layer->scene_layer->tree->node.data = &layer->tag;
		layer_surface_arrange_self(layer);
	} else if (layer->layer != surface->current.layer) {
		layer->layer = surface->current.layer;
		wlr_scene_node_reparent(&layer->scene_layer->tree->node,
			layer_tree(layer->server, layer->layer));
		layer_surface_arrange_self(layer);
	} else if (surface->initial_commit ||
			(surface->current.committed &
			 (WLR_LAYER_SURFACE_V1_STATE_DESIRED_SIZE |
			  WLR_LAYER_SURFACE_V1_STATE_ANCHOR |
			  WLR_LAYER_SURFACE_V1_STATE_EXCLUSIVE_ZONE |
			  WLR_LAYER_SURFACE_V1_STATE_MARGIN |
			  WLR_LAYER_SURFACE_V1_STATE_LAYER))) {
		layer_surface_arrange_self(layer);
	}

	if (layer_is_glass(surface)) {
		/* A glass layer's own frame only changes the glass texture, never the
		 * backdrop that the blur is built from.  Recapturing the whole scene
		 * for every focus-animation frame burns a core and makes the backdrop
		 * shimmer, so leave the cached glass intact; backdrop changes arrive
		 * as commits from the windows below (xdg/xwayland/layer). */
	}
}

static void layer_surface_map(struct wl_listener *listener, void *data) {
	struct taiji_layer_surface *layer =
		wl_container_of(listener, layer, map);
	struct wlr_layer_surface_v1 *surface = layer->layer_surface;
	(void)data;

	/* A remapped layer becomes visible again (the hide path disables it). */
	if (layer->scene_layer != NULL) {
		wlr_scene_node_set_enabled(&layer->scene_layer->tree->node, true);
	}

	if (layer_is_glass(surface)) {
		taiji_blur_mark_force(layer->server, surface->output);
	}

	wlr_log(WLR_INFO, "layer mapped ns=%s layer=%d keyboard=%d size=%dx%d",
		surface->namespace != NULL ? surface->namespace : "?",
		surface->current.layer, surface->current.keyboard_interactive,
		surface->current.actual_width, surface->current.actual_height);

	if (surface->current.keyboard_interactive !=
			ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE) {
		struct taiji_server *server = layer->server;
		struct wlr_keyboard *keyboard = wlr_seat_get_keyboard(server->seat);
		if (keyboard != NULL) {
			wlr_seat_keyboard_notify_enter(server->seat, surface->surface,
				keyboard->keycodes, keyboard->num_keycodes,
				&keyboard->modifiers);
		} else {
			wlr_seat_keyboard_notify_enter(server->seat, surface->surface,
				NULL, 0, NULL);
		}
	}
}

static void layer_surface_unmap(struct wl_listener *listener, void *data) {
	struct taiji_layer_surface *layer =
		wl_container_of(listener, layer, unmap);
	struct taiji_server *server = layer->server;
	(void)data;

	wlr_log(WLR_INFO, "layer unmapped ns=%s",
		layer->layer_surface->namespace != NULL ?
		layer->layer_surface->namespace : "?");
	/* Hide the scene node as soon as the surface unmaps.  Some clients hide a
	 * dialog by destroying its layer surface; until the next commit the scene
	 * still held the last sheet frame, so the closed dialog stayed on screen
	 * (and its compositor glass covered the page).  Disabling the node damages
	 * its rect and schedules a frame, which repaints the live page. */
	if (layer->scene_layer != NULL) {
		wlr_scene_node_set_enabled(&layer->scene_layer->tree->node, false);
	}
	if (server->seat->keyboard_state.focused_surface ==
			layer->layer_surface->surface) {
		wlr_seat_keyboard_clear_focus(server->seat);
	}
	if (layer_is_glass(layer->layer_surface)) {
		taiji_blur_mark_force(server, layer->layer_surface->output);
	}
}

static void layer_surface_destroy(struct wl_listener *listener, void *data) {
	struct taiji_layer_surface *layer =
		wl_container_of(listener, layer, destroy);
	(void)data;
	wlr_log(WLR_INFO, "layer destroyed ns=%s",
		layer->layer_surface->namespace != NULL ?
		layer->layer_surface->namespace : "?");

	if (layer_is_glass(layer->layer_surface)) {
		taiji_blur_mark_dirty(layer->server, layer->layer_surface->output);
	}

	wl_list_remove(&layer->commit.link);
	wl_list_remove(&layer->map.link);
	wl_list_remove(&layer->unmap.link);
	wl_list_remove(&layer->destroy.link);
	wl_list_remove(&layer->new_popup.link);
	wl_list_remove(&layer->link);
	free(layer);
}

static void layer_surface_new_popup(struct wl_listener *listener, void *data) {
	struct taiji_layer_surface *layer =
		wl_container_of(listener, layer, new_popup);
	struct wlr_xdg_popup *popup = data;
	if (layer->scene_layer == NULL) {
		return;
	}
	struct wlr_scene_tree *parent_tree = layer->scene_layer->tree;
	struct wlr_scene_tree *tree = wlr_scene_xdg_surface_create(parent_tree,
		popup->base);
	if (tree != NULL) {
		popup->base->data = tree;
	}
}

static void server_new_layer_surface(struct wl_listener *listener, void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, new_layer_surface);
	struct wlr_layer_surface_v1 *surface = data;

	if (surface->output == NULL) {
		if (wl_list_empty(&server->outputs)) {
			wlr_log(WLR_ERROR, "layer surface without an output");
			return;
		}
		struct taiji_output *output = wl_container_of(
			server->outputs.next, output, link);
		surface->output = output->wlr_output;
	}

	struct taiji_layer_surface *layer = calloc(1, sizeof(*layer));
	if (layer == NULL) {
		return;
	}
	layer->server = server;
	layer->layer_surface = surface;
	layer->layer = surface->current.layer;
	surface->data = layer;

	layer->commit.notify = layer_surface_commit;
	wl_signal_add(&surface->surface->events.commit, &layer->commit);
	layer->map.notify = layer_surface_map;
	wl_signal_add(&surface->surface->events.map, &layer->map);
	layer->unmap.notify = layer_surface_unmap;
	wl_signal_add(&surface->surface->events.unmap, &layer->unmap);
	layer->destroy.notify = layer_surface_destroy;
	wl_signal_add(&surface->events.destroy, &layer->destroy);
	layer->new_popup.notify = layer_surface_new_popup;
	wl_signal_add(&surface->events.new_popup, &layer->new_popup);

	wl_list_insert(&server->layer_surfaces, &layer->link);
	wlr_log(WLR_INFO, "new layer surface ns=%s output=%s",
		surface->namespace != NULL ? surface->namespace : "?",
		surface->output->name);
}

void taiji_layer_shell_init(struct taiji_server *server) {
	server->new_layer_surface.notify = server_new_layer_surface;
	wl_signal_add(&server->layer_shell->events.new_surface,
		&server->new_layer_surface);
}

void taiji_layer_shell_notify_scale(struct taiji_server *server, double scale) {
	(void)scale;
	struct taiji_layer_surface *layer;
	wl_list_for_each(layer, &server->layer_surfaces, link) {
		if (layer->layer_surface->surface != NULL) {
			/* wlroots' scene surface integration sends fractional-scale
			 * preferred values when the surface enters an output. */
			wlr_fractional_scale_v1_notify_scale(
				layer->layer_surface->surface, scale);
		}
	}
}

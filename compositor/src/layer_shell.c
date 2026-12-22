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
	if (layer == NULL || layer->scene_layer == NULL ||
			layer->layer_surface == NULL ||
			layer->layer_surface->output == NULL) {
		return;
	}
	/* wlroots positions the surface within full/usable according to its
	 * anchors, margins and exclusive zone, and shrinks usable for the next
	 * surface when exclusive_zone is positive. */
	wlr_scene_layer_surface_v1_configure(layer->scene_layer, full, usable);
}

void taiji_layer_shell_arrange_output(struct taiji_server *server,
		struct wlr_output *output) {
	if (server == NULL || output == NULL) {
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
			struct wlr_layer_surface_v1 *ls = layer->layer_surface;
			if (ls == NULL || ls->output != output ||
					ls->current.layer != (uint32_t)l) {
				continue;
			}
			/* A surface that has been mapped and later unmapped must
			 * not keep reserving exclusive area.  Surfaces which have
			 * not mapped yet still need their initial configure. */
			if (layer->was_mapped && !layer->mapped) {
				continue;
			}
			layer_arrange_one(layer, &full, &usable);
		}
	}
}

static void layer_surface_focus(struct taiji_server *server,
		struct wlr_surface *surface) {
	if (server == NULL || server->seat == NULL || surface == NULL) {
		return;
	}
	struct wlr_keyboard *keyboard = wlr_seat_get_keyboard(server->seat);
	if (keyboard != NULL) {
		wlr_seat_keyboard_notify_enter(server->seat, surface,
			keyboard->keycodes, keyboard->num_keycodes,
			&keyboard->modifiers);
	} else {
		wlr_seat_keyboard_notify_enter(server->seat, surface, NULL, 0, NULL);
	}
}

static struct taiji_layer_surface *top_exclusive_keyboard(
		struct taiji_server *server, struct wlr_output *output) {
	if (server == NULL) {
		return NULL;
	}
	struct taiji_layer_surface *best = NULL;
	int best_layer = -1;
	struct taiji_layer_surface *layer;
	wl_list_for_each(layer, &server->layer_surfaces, link) {
		struct wlr_layer_surface_v1 *ls = layer->layer_surface;
		if (ls == NULL || ls->surface == NULL || !ls->surface->mapped) {
			continue;
		}
		if (output != NULL && ls->output != output) {
			continue;
		}
		if (ls->current.keyboard_interactive !=
				ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE) {
			continue;
		}
		if (ls->current.layer != ZWLR_LAYER_SHELL_V1_LAYER_TOP &&
				ls->current.layer != ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY) {
			continue;
		}
		if ((int)ls->current.layer >= best_layer) {
			best = layer;
			best_layer = (int)ls->current.layer;
		}
	}
	return best;
}

bool taiji_layer_exclusive_keyboard_active(struct taiji_server *server,
		struct wlr_output *output) {
	return top_exclusive_keyboard(server, output) != NULL;
}

bool taiji_layer_focus_exclusive_keyboard(struct taiji_server *server,
		struct wlr_output *output) {
	struct taiji_layer_surface *best = top_exclusive_keyboard(server, output);
	if (best == NULL || best->layer_surface == NULL ||
			best->layer_surface->surface == NULL) {
		return false;
	}
	layer_surface_focus(server, best->layer_surface->surface);
	return true;
}

static void layer_surface_commit(struct wl_listener *listener, void *data) {
	struct taiji_layer_surface *layer =
		wl_container_of(listener, layer, commit);
	struct wlr_layer_surface_v1 *surface = layer->layer_surface;
	struct taiji_server *server = layer->server;
	(void)data;
	bool rearrange = false;

	if (layer->scene_layer == NULL) {
		enum zwlr_layer_shell_v1_layer new_layer =
			(enum zwlr_layer_shell_v1_layer)surface->current.layer;
		layer->scene_layer = wlr_scene_layer_surface_v1_create(
			layer_tree(server, new_layer), surface);
		if (layer->scene_layer == NULL) {
			wlr_log(WLR_ERROR, "failed to create layer scene surface");
			return;
		}
		layer->layer = new_layer;
		layer->tag.type = TAIJI_NODE_LAYER;
		layer->tag.data = layer;
		layer->scene_layer->tree->node.data = &layer->tag;
		rearrange = true;
	} else if (layer->layer != surface->current.layer) {
		layer->layer = surface->current.layer;
		wlr_scene_node_reparent(&layer->scene_layer->tree->node,
			layer_tree(server, layer->layer));
		rearrange = true;
	} else if (surface->initial_commit ||
			(surface->current.committed &
			 (WLR_LAYER_SURFACE_V1_STATE_DESIRED_SIZE |
			  WLR_LAYER_SURFACE_V1_STATE_ANCHOR |
			  WLR_LAYER_SURFACE_V1_STATE_EXCLUSIVE_ZONE |
			  WLR_LAYER_SURFACE_V1_STATE_MARGIN |
			  WLR_LAYER_SURFACE_V1_STATE_LAYER |
			  WLR_LAYER_SURFACE_V1_STATE_KEYBOARD_INTERACTIVITY))) {
		rearrange = true;
	}

	if (rearrange) {
		/* Re-arrange the whole output in layer order so exclusive zones
		 * and margins from every layer produce the right usable box. */
		taiji_layer_shell_arrange_output(server, surface->output);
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
	struct taiji_server *server = layer->server;
	(void)data;

	/* A remapped layer becomes visible again (the hide path disables it). */
	if (layer->scene_layer != NULL) {
		wlr_scene_node_set_enabled(&layer->scene_layer->tree->node, true);
	}
	layer->mapped = true;
	layer->was_mapped = true;

	if (layer_is_glass(surface)) {
		taiji_blur_mark_force(server, surface->output);
	}

	wlr_log(WLR_INFO, "layer mapped ns=%s layer=%d keyboard=%d size=%dx%d",
		surface->namespace != NULL ? surface->namespace : "?",
		surface->current.layer, surface->current.keyboard_interactive,
		surface->current.actual_width, surface->current.actual_height);

	taiji_layer_shell_arrange_output(server, surface->output);

	if (surface->current.keyboard_interactive ==
			ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE) {
		return;
	}
	uint32_t ki = surface->current.keyboard_interactive;
	bool top_layer = surface->current.layer == ZWLR_LAYER_SHELL_V1_LAYER_TOP ||
		surface->current.layer == ZWLR_LAYER_SHELL_V1_LAYER_OVERLAY;
	if (ki == ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_EXCLUSIVE &&
			top_layer) {
		taiji_layer_focus_exclusive_keyboard(server, surface->output);
		return;
	}
	if (taiji_layer_exclusive_keyboard_active(server, surface->output)) {
		/* An exclusive-keyboard top/overlay layer keeps focus. */
		return;
	}
	layer_surface_focus(server, surface->surface);
}

static void layer_surface_unmap(struct wl_listener *listener, void *data) {
	struct taiji_layer_surface *layer =
		wl_container_of(listener, layer, unmap);
	struct taiji_server *server = layer->server;
	struct wlr_layer_surface_v1 *ls = layer->layer_surface;
	struct wlr_surface *surface = ls != NULL ? ls->surface : NULL;
	(void)data;

	wlr_log(WLR_INFO, "layer unmapped ns=%s",
		ls != NULL && ls->namespace != NULL ? ls->namespace : "?");
	/* Hide the scene node as soon as the surface unmaps.  Some clients hide a
	 * dialog by destroying its layer surface; until the next commit the scene
	 * still held the last sheet frame, so the closed dialog stayed on screen
	 * (and its compositor glass covered the page).  Disabling the node damages
	 * its rect and schedules a frame, which repaints the live page. */
	if (layer->scene_layer != NULL) {
		wlr_scene_node_set_enabled(&layer->scene_layer->tree->node, false);
	}
	layer->mapped = false;
	bool was_focused = server->seat != NULL && surface != NULL &&
		server->seat->keyboard_state.focused_surface == surface;
	if (was_focused) {
		wlr_seat_keyboard_clear_focus(server->seat);
		if (!taiji_layer_focus_exclusive_keyboard(server,
				ls != NULL ? ls->output : NULL)) {
			taiji_workspace_focus(server);
		}
	}
	if (ls != NULL && ls->output != NULL) {
		taiji_layer_shell_arrange_output(server, ls->output);
	}
	if (layer_is_glass(ls)) {
		taiji_blur_mark_force(server, ls->output);
	}
}

static void layer_surface_destroy(struct wl_listener *listener, void *data) {
	struct taiji_layer_surface *layer =
		wl_container_of(listener, layer, destroy);
	(void)data;
	struct wlr_layer_surface_v1 *ls = layer->layer_surface;
	struct taiji_server *server = layer->server;
	wlr_log(WLR_INFO, "layer destroyed ns=%s",
		ls != NULL && ls->namespace != NULL ? ls->namespace : "?");

	if (layer_is_glass(ls)) {
		taiji_blur_mark_dirty(server, ls->output);
	}
	if (server != NULL && server->seat != NULL && ls != NULL &&
			ls->surface != NULL &&
			server->seat->keyboard_state.focused_surface == ls->surface) {
		wlr_seat_keyboard_clear_focus(server->seat);
		if (!taiji_layer_focus_exclusive_keyboard(server, ls->output)) {
			taiji_workspace_focus(server);
		}
	}

	taiji_list_remove_safe(&layer->commit.link);
	taiji_list_remove_safe(&layer->map.link);
	taiji_list_remove_safe(&layer->unmap.link);
	taiji_list_remove_safe(&layer->destroy.link);
	taiji_list_remove_safe(&layer->new_popup.link);
	taiji_list_remove_safe(&layer->link);
	layer->scene_layer = NULL;
	free(layer);
}

static void layer_surface_new_popup(struct wl_listener *listener, void *data) {
	struct taiji_layer_surface *layer =
		wl_container_of(listener, layer, new_popup);
	struct wlr_xdg_popup *popup = data;
	if (layer == NULL || layer->layer_surface == NULL || popup == NULL ||
			popup->base == NULL) {
		return;
	}
	/* Popups can arrive before the layer surface's initial commit created its
	 * scene layer; never dereference a missing/destroyed scene layer. */
	if (layer->scene_layer == NULL || layer->scene_layer->tree == NULL) {
		wlr_log(WLR_DEBUG,
			"layer popup before scene layer exists; ignoring");
		return;
	}
	struct wlr_scene_tree *parent_tree = layer->scene_layer->tree;
	if (parent_tree == NULL) {
		return;
	}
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

	taiji_list_remove_safe(&layer->commit.link);
	taiji_list_remove_safe(&layer->map.link);
	taiji_list_remove_safe(&layer->unmap.link);
	taiji_list_remove_safe(&layer->destroy.link);
	taiji_list_remove_safe(&layer->new_popup.link);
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
	if (server == NULL) {
		return;
	}
	struct taiji_output *out;
	wl_list_for_each(out, &server->outputs, link) {
		if (out->wlr_output == NULL) {
			continue;
		}
		double out_scale = out->wlr_output->scale > 0.0 ?
			out->wlr_output->scale : scale;
		struct taiji_layer_surface *layer;
		wl_list_for_each(layer, &server->layer_surfaces, link) {
			struct wlr_layer_surface_v1 *ls = layer->layer_surface;
			if (ls == NULL || ls->output != out->wlr_output ||
					ls->surface == NULL ||
					ls->surface->resource == NULL) {
				continue;
			}
			/* wlroots' scene surface integration sends fractional-scale
			 * preferred values when the surface enters an output. */
			wlr_fractional_scale_v1_notify_scale(ls->surface, out_scale);
		}
	}
}

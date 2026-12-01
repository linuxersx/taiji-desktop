#include <stdlib.h>
#include <time.h>

#include <wlr/backend/drm.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/log.h>

#include "taiji-compositor/blur.h"
#include "taiji-compositor/layer_shell.h"
#include "taiji-compositor/output.h"
#include "taiji-compositor/server.h"
#include "taiji-compositor/view.h"
#include "taiji-compositor/xwayland.h"

static int resolve_transform(struct taiji_server *server,
	struct wlr_output *output, int override);

static void output_frame(struct wl_listener *listener, void *data) {
	struct taiji_output *output = wl_container_of(listener, output, frame);
	struct taiji_server *server = output->server;

	struct wlr_scene_output *scene_output =
		wlr_scene_get_scene_output(server->scene, output->wlr_output);
	if (scene_output == NULL) {
		return;
	}

	/* Refresh the taiji-osd backdrop glass before compositing this frame. */
	taiji_blur_before_commit(server, output->wlr_output);

	wlr_scene_output_commit(scene_output, NULL);

	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	wlr_scene_output_send_frame_done(scene_output, &now);
}

static int resolve_transform(struct taiji_server *server,
		struct wlr_output *output, int override);

static void output_request_state(struct wl_listener *listener, void *data) {
	struct taiji_output *output =
		wl_container_of(listener, output, request_state);
	const struct wlr_output_event_request_state *event = data;
	struct wlr_output_state *state = (struct wlr_output_state *)event->state;
	/* The parent may resize the nested output; keep our own scale/transform. */
	wlr_output_state_set_scale(state, output->server->output_scale);
	wlr_output_state_set_transform(state,
		resolve_transform(output->server, output->wlr_output,
			output->server->orientation_override));
	wlr_output_commit_state(output->wlr_output, state);
}

static void output_destroy(struct wl_listener *listener, void *data) {
	struct taiji_output *output = wl_container_of(listener, output, destroy);

	wl_list_remove(&output->frame.link);
	wl_list_remove(&output->request_state.link);
	wl_list_remove(&output->destroy.link);
	wl_list_remove(&output->link);
	free(output);
}

static void server_new_output(struct wl_listener *listener, void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, new_output);
	struct wlr_output *wlr_output = data;

	wlr_output_init_render(wlr_output, server->allocator, server->renderer);

	struct wlr_output_state state;
	wlr_output_state_init(&state);
	wlr_output_state_set_enabled(&state, true);
	if (wlr_output->adaptive_sync_supported) {
		wlr_output_state_set_adaptive_sync_enabled(&state, true);
	}
	wlr_output_state_set_scale(&state, server->output_scale);
	int transform = server->orientation_override;
	const char *transform_source = "override";
	if (transform < 0) {
		if (wlr_output_is_drm(wlr_output)) {
			transform = wlr_drm_connector_get_panel_orientation(wlr_output);
			transform_source = "drm-panel-orientation";
		} else {
			transform = WL_OUTPUT_TRANSFORM_NORMAL;
			transform_source = "nested-default";
		}
	}
	wlr_output_state_set_transform(&state, transform);
	wlr_log(WLR_INFO, "output %s orientation source=%s transform=%d",
		wlr_output->name, transform_source, transform);

	struct wlr_output_mode *mode = wlr_output_preferred_mode(wlr_output);
	if (mode != NULL) {
		wlr_output_state_set_mode(&state, mode);
	}

	if (!wlr_output_commit_state(wlr_output, &state)) {
		wlr_log(WLR_ERROR, "failed to commit initial output state for %s",
			wlr_output->name);
	}
	wlr_output_state_finish(&state);

	struct taiji_output *output = calloc(1, sizeof(*output));
	if (output == NULL) {
		wlr_log(WLR_ERROR, "out of memory allocating output");
		return;
	}
	output->server = server;
	output->wlr_output = wlr_output;

	output->frame.notify = output_frame;
	wl_signal_add(&wlr_output->events.frame, &output->frame);
	output->request_state.notify = output_request_state;
	wl_signal_add(&wlr_output->events.request_state, &output->request_state);
	output->destroy.notify = output_destroy;
	wl_signal_add(&wlr_output->events.destroy, &output->destroy);

	wl_list_insert(&server->outputs, &output->link);

	struct wlr_output_layout_output *layout_output =
		wlr_output_layout_add_auto(server->output_layout, wlr_output);
	struct wlr_scene_output *scene_output =
		wlr_scene_output_create(server->scene, wlr_output);
	wlr_scene_output_layout_add_output(server->scene_layout, layout_output,
		scene_output);

	wlr_log(WLR_INFO, "output %s: %dx%d @ %.3fHz scale=%.2f", wlr_output->name,
		wlr_output->width, wlr_output->height,
		wlr_output->refresh / 1000.0, wlr_output->scale);

	/* Some DRM drivers only recalculate the logical output size (and thereby
	 * the output-layout box) on a commit after the initial modeset. Re-apply
	 * scale+transform once more so panel orientation takes effect immediately. */
	struct wlr_output_state settle;
	wlr_output_state_init(&settle);
	wlr_output_state_set_enabled(&settle, true);
	wlr_output_state_set_scale(&settle, server->output_scale);
	wlr_output_state_set_transform(&settle,
		resolve_transform(server, wlr_output, server->orientation_override));
	wlr_output_commit_state(wlr_output, &settle);
	wlr_output_state_finish(&settle);
	wlr_log(WLR_INFO, "output %s settled: %dx%d transform=%d",
		wlr_output->name, wlr_output->width, wlr_output->height,
		wlr_output->transform);

	taiji_layer_shell_arrange_output(server, wlr_output);
}

static int resolve_transform(struct taiji_server *server,
		struct wlr_output *output, int override) {
	if (override >= 0) {
		return override;
	}
	if (wlr_output_is_drm(output)) {
		return wlr_drm_connector_get_panel_orientation(output);
	}
	return WL_OUTPUT_TRANSFORM_NORMAL;
}

void taiji_server_set_output_transform(struct taiji_server *server,
		int transform_override) {
	server->orientation_override = transform_override;
	struct taiji_output *output;
	wl_list_for_each(output, &server->outputs, link) {
		int transform = resolve_transform(server, output->wlr_output,
			transform_override);
		struct wlr_output_state state;
		wlr_output_state_init(&state);
		wlr_output_state_set_enabled(&state, true);
		wlr_output_state_set_scale(&state, server->output_scale);
		wlr_output_state_set_transform(&state, transform);
		if (!wlr_output_commit_state(output->wlr_output, &state)) {
			wlr_log(WLR_ERROR, "failed to set transform on %s",
				output->wlr_output->name);
		}
		wlr_output_state_finish(&state);
		taiji_layer_shell_arrange_output(server, output->wlr_output);
	}
	struct taiji_view *view;
	wl_list_for_each(view, &server->views, link) {
		taiji_view_apply_geometry(view);
	}
	taiji_x11_views_apply_geometry(server);
	wlr_log(WLR_INFO, "output transform -> %d",
		transform_override < 0 ? -1 : transform_override);
}

void taiji_server_set_output_scale(struct taiji_server *server, double scale) {
	if (scale < 0.5 || scale > 4.0) {
		wlr_log(WLR_ERROR, "refusing output scale %.2f", scale);
		return;
	}
	server->output_scale = scale;

	struct taiji_output *output;
	wl_list_for_each(output, &server->outputs, link) {
		struct wlr_output_state state;
		wlr_output_state_init(&state);
		wlr_output_state_set_enabled(&state, true);
		wlr_output_state_set_scale(&state, scale);
		wlr_output_state_set_transform(&state,
			resolve_transform(server, output->wlr_output,
				server->orientation_override));
		if (!wlr_output_commit_state(output->wlr_output, &state)) {
			wlr_log(WLR_ERROR, "failed to set scale on %s",
				output->wlr_output->name);
		}
		wlr_output_state_finish(&state);

		taiji_layer_shell_arrange_output(server, output->wlr_output);
	}

	struct taiji_view *view;
	wl_list_for_each(view, &server->views, link) {
		taiji_view_apply_geometry(view);
	}
	taiji_x11_views_apply_geometry(server);
	taiji_layer_shell_notify_scale(server, scale);
	wlr_log(WLR_INFO, "output scale -> %.2f", scale);
}

void taiji_output_init(struct taiji_server *server) {
	server->new_output.notify = server_new_output;
	wl_signal_add(&server->backend->events.new_output, &server->new_output);
}

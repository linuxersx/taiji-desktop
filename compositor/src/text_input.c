#include <stdlib.h>
#include <string.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_input_method_v2.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_text_input_v3.h>
#include <wlr/util/log.h>

#include "taiji-compositor/server.h"
#include "taiji-compositor/text_input.h"

struct taiji_text_input_bridge {
	struct taiji_server *server;
	struct wlr_text_input_manager_v3 *ti_manager;
	struct wlr_input_method_manager_v2 *im_manager;
	struct wlr_input_method_v2 *input_method;
	struct wlr_text_input_v3 *active;
	struct wl_list text_inputs; /* taiji_text_input.link */

	struct wl_listener new_text_input;
	struct wl_listener new_input_method;
	struct wl_listener keyboard_focus_change;
	struct wl_listener im_commit;
	struct wl_listener im_destroy;
};

struct taiji_text_input {
	struct wl_list link; /* bridge.text_inputs */
	struct taiji_text_input_bridge *bridge;
	struct wlr_text_input_v3 *input;
	struct wl_listener enable;
	struct wl_listener commit;
	struct wl_listener disable;
	struct wl_listener destroy;
};

static struct wlr_text_input_v3 *text_input_active(
		struct taiji_text_input_bridge *bridge) {
	struct taiji_server *server = bridge->server;
	if (server->seat == NULL || bridge->ti_manager == NULL) {
		return NULL;
	}
	struct wlr_surface *focused = server->seat->keyboard_state.focused_surface;
	if (focused == NULL) {
		return NULL;
	}
	struct wlr_text_input_v3 *input;
	wl_list_for_each(input, &bridge->ti_manager->text_inputs, link) {
		if (input->seat != server->seat) {
			continue;
		}
		if (input->focused_surface != focused) {
			continue;
		}
		if (!input->current_enabled) {
			continue;
		}
		return input;
	}
	return NULL;
}

static void send_input_state(struct taiji_text_input_bridge *bridge,
		struct wlr_text_input_v3 *input) {
	struct wlr_input_method_v2 *im = bridge->input_method;
	if (im == NULL || input == NULL) {
		return;
	}
	const char *text = input->current.surrounding.text != NULL ?
		input->current.surrounding.text : "";
	wlr_input_method_v2_send_surrounding_text(im, text,
		input->current.surrounding.cursor,
		input->current.surrounding.anchor);
	wlr_input_method_v2_send_text_change_cause(im,
		input->current.text_change_cause);
	wlr_input_method_v2_send_content_type(im,
		input->current.content_type.hint,
		input->current.content_type.purpose);
}

static void sync_active(struct taiji_text_input_bridge *bridge) {
	struct wlr_text_input_v3 *next = text_input_active(bridge);
	if (next == bridge->active) {
		if (next != NULL && bridge->input_method != NULL) {
			send_input_state(bridge, next);
			wlr_input_method_v2_send_done(bridge->input_method);
		}
		return;
	}
	if (bridge->active != NULL && bridge->input_method != NULL) {
		wlr_input_method_v2_send_deactivate(bridge->input_method);
		wlr_input_method_v2_send_done(bridge->input_method);
	}
	bridge->active = next;
	if (next != NULL && bridge->input_method != NULL) {
		wlr_log(WLR_INFO, "text-input: activate purpose=%u",
			next->current.content_type.purpose);
		wlr_input_method_v2_send_activate(bridge->input_method);
		send_input_state(bridge, next);
		wlr_input_method_v2_send_done(bridge->input_method);
	}
}

static void handle_ti_enable(struct wl_listener *listener, void *data) {
	(void)data;
	struct taiji_text_input *ti =
		wl_container_of(listener, ti, enable);
	sync_active(ti->bridge);
}

static void handle_ti_commit(struct wl_listener *listener, void *data) {
	(void)data;
	struct taiji_text_input *ti =
		wl_container_of(listener, ti, commit);
	struct taiji_text_input_bridge *bridge = ti->bridge;
	if (bridge == NULL || bridge->active != ti->input) {
		return;
	}
	if (bridge->input_method != NULL) {
		send_input_state(bridge, ti->input);
		wlr_input_method_v2_send_done(bridge->input_method);
	}
}

static void handle_ti_disable(struct wl_listener *listener, void *data) {
	(void)data;
	struct taiji_text_input *ti =
		wl_container_of(listener, ti, disable);
	if (ti->bridge != NULL) {
		sync_active(ti->bridge);
	}
}

static void handle_ti_destroy(struct wl_listener *listener, void *data) {
	(void)data;
	struct taiji_text_input *ti =
		wl_container_of(listener, ti, destroy);
	struct taiji_text_input_bridge *bridge = ti->bridge;
	if (bridge != NULL && bridge->active == ti->input) {
		if (bridge->input_method != NULL) {
			wlr_input_method_v2_send_deactivate(bridge->input_method);
			wlr_input_method_v2_send_done(bridge->input_method);
		}
		bridge->active = NULL;
		sync_active(bridge);
	}
	if (bridge != NULL && taiji_link_linked(&ti->link)) {
		wl_list_remove(&ti->link);
		wl_list_init(&ti->link);
	}
	taiji_list_remove_safe(&ti->enable.link);
	taiji_list_remove_safe(&ti->commit.link);
	taiji_list_remove_safe(&ti->disable.link);
	taiji_list_remove_safe(&ti->destroy.link);
	free(ti);
}

static void handle_new_text_input(struct wl_listener *listener, void *data) {
	struct taiji_text_input_bridge *bridge =
		wl_container_of(listener, bridge, new_text_input);
	struct wlr_text_input_v3 *input = data;
	if (input == NULL || bridge == NULL) {
		return;
	}
	struct taiji_text_input *ti = calloc(1, sizeof(*ti));
	if (ti == NULL) {
		return;
	}
	ti->bridge = bridge;
	ti->input = input;
	wl_list_init(&ti->link);
	wl_list_init(&ti->enable.link);
	wl_list_init(&ti->commit.link);
	wl_list_init(&ti->disable.link);
	wl_list_init(&ti->destroy.link);
	ti->enable.notify = handle_ti_enable;
	wl_signal_add(&input->events.enable, &ti->enable);
	ti->commit.notify = handle_ti_commit;
	wl_signal_add(&input->events.commit, &ti->commit);
	ti->disable.notify = handle_ti_disable;
	wl_signal_add(&input->events.disable, &ti->disable);
	ti->destroy.notify = handle_ti_destroy;
	wl_signal_add(&input->events.destroy, &ti->destroy);
	wl_list_insert(&bridge->text_inputs, &ti->link);

	struct taiji_server *server = bridge->server;
	struct wlr_surface *focused = server->seat != NULL ?
		server->seat->keyboard_state.focused_surface : NULL;
	if (focused != NULL && input->focused_surface == NULL &&
			input->resource != NULL && focused->resource != NULL &&
			wl_resource_get_client(input->resource) ==
			wl_resource_get_client(focused->resource)) {
		wlr_text_input_v3_send_enter(input, focused);
	}
	sync_active(bridge);
}

static void handle_im_commit(struct wl_listener *listener, void *data) {
	(void)data;
	struct taiji_text_input_bridge *bridge =
		wl_container_of(listener, bridge, im_commit);
	struct wlr_input_method_v2 *im = bridge->input_method;
	struct wlr_text_input_v3 *ti = bridge->active;
	if (im == NULL || ti == NULL || ti->focused_surface == NULL ||
			!ti->current_enabled) {
		return;
	}
	struct wlr_input_method_v2_state *state = &im->current;
	wlr_text_input_v3_send_preedit_string(ti,
		state->preedit.text != NULL ? state->preedit.text : "",
		state->preedit.cursor_begin, state->preedit.cursor_end);
	if (state->delete.before_length > 0 || state->delete.after_length > 0) {
		wlr_text_input_v3_send_delete_surrounding_text(ti,
			state->delete.before_length, state->delete.after_length);
	}
	if (state->commit_text != NULL) {
		wlr_text_input_v3_send_commit_string(ti, state->commit_text);
	}
	wlr_text_input_v3_send_done(ti);
	wlr_input_method_v2_send_done(im);
}

static void handle_im_destroy(struct wl_listener *listener, void *data) {
	(void)data;
	struct taiji_text_input_bridge *bridge =
		wl_container_of(listener, bridge, im_destroy);
	taiji_list_remove_safe(&bridge->im_commit.link);
	taiji_list_remove_safe(&bridge->im_destroy.link);
	bridge->input_method = NULL;
	/* The active text input must be re-activated with the next input method. */
	bridge->active = NULL;
}

static void handle_new_input_method(struct wl_listener *listener, void *data) {
	struct taiji_text_input_bridge *bridge =
		wl_container_of(listener, bridge, new_input_method);
	struct wlr_input_method_v2 *im = data;
	if (im == NULL || bridge == NULL) {
		return;
	}
	if (bridge->input_method != NULL) {
		if (bridge->input_method == im) {
			return;
		}
		wlr_log(WLR_INFO,
			"text-input: ignoring duplicate input-method-v2 client");
		wlr_input_method_v2_send_unavailable(im);
		return;
	}
	bridge->input_method = im;
	bridge->active = NULL;
	taiji_list_remove_safe(&bridge->im_commit.link);
	taiji_list_remove_safe(&bridge->im_destroy.link);
	bridge->im_commit.notify = handle_im_commit;
	wl_signal_add(&im->events.commit, &bridge->im_commit);
	bridge->im_destroy.notify = handle_im_destroy;
	wl_signal_add(&im->events.destroy, &bridge->im_destroy);
	sync_active(bridge);
}

static void handle_keyboard_focus_change(struct wl_listener *listener,
		void *data) {
	struct taiji_text_input_bridge *bridge =
		wl_container_of(listener, bridge, keyboard_focus_change);
	struct wlr_seat_keyboard_focus_change_event *event = data;
	struct wlr_surface *new_surface = event->new_surface;
	if (bridge->ti_manager == NULL) {
		return;
	}

	struct wlr_text_input_v3 *input;
	wl_list_for_each(input, &bridge->ti_manager->text_inputs, link) {
		if (input->focused_surface != NULL &&
				input->focused_surface != new_surface) {
			wlr_text_input_v3_send_leave(input);
		}
	}
	if (new_surface != NULL && new_surface->resource != NULL) {
		wl_list_for_each(input, &bridge->ti_manager->text_inputs, link) {
			if (input->focused_surface != NULL || input->resource == NULL) {
				continue;
			}
			if (wl_resource_get_client(input->resource) ==
					wl_resource_get_client(new_surface->resource)) {
				wlr_text_input_v3_send_enter(input, new_surface);
			}
		}
	}
	sync_active(bridge);
}

void taiji_text_input_init(struct taiji_server *server) {
	if (server == NULL || server->wl_display == NULL) {
		return;
	}
	struct taiji_text_input_bridge *bridge = calloc(1, sizeof(*bridge));
	if (bridge == NULL) {
		return;
	}
	bridge->server = server;
	wl_list_init(&bridge->text_inputs);
	taiji_list_remove_safe(&bridge->new_text_input.link);
	taiji_list_remove_safe(&bridge->new_input_method.link);
	taiji_list_remove_safe(&bridge->keyboard_focus_change.link);
	taiji_list_remove_safe(&bridge->im_commit.link);
	taiji_list_remove_safe(&bridge->im_destroy.link);
	bridge->ti_manager =
		wlr_text_input_manager_v3_create(server->wl_display);
	bridge->im_manager =
		wlr_input_method_manager_v2_create(server->wl_display);
	if (bridge->ti_manager == NULL || bridge->im_manager == NULL) {
		wlr_log(WLR_ERROR, "failed to create text-input/input-method managers");
		free(bridge);
		return;
	}
	bridge->new_text_input.notify = handle_new_text_input;
	wl_signal_add(&bridge->ti_manager->events.new_text_input,
		&bridge->new_text_input);
	bridge->new_input_method.notify = handle_new_input_method;
	wl_signal_add(&bridge->im_manager->events.new_input_method,
		&bridge->new_input_method);
	if (server->seat != NULL) {
		bridge->keyboard_focus_change.notify = handle_keyboard_focus_change;
		wl_signal_add(&server->seat->keyboard_state.events.focus_change,
			&bridge->keyboard_focus_change);
	}
	server->text_input_bridge = bridge;
	wlr_log(WLR_INFO, "text-input-v3 + input-method-v2 bridge ready");
}

void taiji_text_input_fini(struct taiji_server *server) {
	if (server == NULL || server->text_input_bridge == NULL) {
		return;
	}
	struct taiji_text_input_bridge *bridge = server->text_input_bridge;
	server->text_input_bridge = NULL;
	struct taiji_text_input *ti, *tmp;
	wl_list_for_each_safe(ti, tmp, &bridge->text_inputs, link) {
		wl_list_remove(&ti->link);
		wl_list_init(&ti->link);
		taiji_list_remove_safe(&ti->enable.link);
		taiji_list_remove_safe(&ti->commit.link);
		taiji_list_remove_safe(&ti->disable.link);
		taiji_list_remove_safe(&ti->destroy.link);
		free(ti);
	}
	taiji_list_remove_safe(&bridge->im_commit.link);
	taiji_list_remove_safe(&bridge->im_destroy.link);
	taiji_list_remove_safe(&bridge->keyboard_focus_change.link);
	taiji_list_remove_safe(&bridge->new_text_input.link);
	taiji_list_remove_safe(&bridge->new_input_method.link);
	free(bridge);
}

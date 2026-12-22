#include <stdlib.h>

#include <fcntl.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <linux/input.h>

#include <linux/input-event-codes.h>
#include <wayland-server-core.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_input_device.h>
#include <wlr/types/wlr_keyboard.h>
#include <wlr/types/wlr_pointer.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_touch.h>
#include <wlr/types/wlr_virtual_keyboard_v1.h>
#include <wlr/types/wlr_virtual_pointer_v1.h>
#include <wlr/util/log.h>
#include <xkbcommon/xkbcommon.h>

#include "taiji-compositor/input.h"
#include "taiji-compositor/layer_shell.h"
#include "taiji-compositor/output.h"
#include "taiji-compositor/server.h"
#include "taiji-compositor/view.h"
#include "taiji-compositor/xwayland.h"

struct taiji_input_tracker {
	struct wl_list link; /* server.input_trackers */
	struct taiji_server *server;
	struct wlr_input_device *device;
	bool touch;
	struct wl_listener destroy;
};

static void input_device_tracker_destroy(struct wl_listener *listener,
		void *data);

static void track_input_device(struct taiji_server *server,
		struct wlr_input_device *device, bool touch) {
	if (server == NULL || device == NULL) {
		return;
	}
	struct taiji_input_tracker *tracker = calloc(1, sizeof(*tracker));
	if (tracker == NULL) {
		return;
	}
	tracker->server = server;
	tracker->device = device;
	tracker->touch = touch;
	wl_list_init(&tracker->link);
	wl_list_init(&tracker->destroy.link);
	tracker->destroy.notify = input_device_tracker_destroy;
	wl_signal_add(&device->events.destroy, &tracker->destroy);
	wl_list_insert(&server->input_trackers, &tracker->link);
}

static void input_device_tracker_destroy(struct wl_listener *listener,
		void *data) {
	struct taiji_input_tracker *tracker =
		wl_container_of(listener, tracker, destroy);
	struct taiji_server *server = tracker->server;
	(void)data;
	if (server != NULL) {
		if (tracker->touch) {
			if (server->touch_count > 0) {
				server->touch_count--;
			}
			server->has_touch = server->touch_count > 0;
		} else {
			if (server->pointer_count > 0) {
				server->pointer_count--;
			}
			server->has_pointer = server->pointer_count > 0;
		}
		taiji_seat_update_capabilities(server);
	}
	taiji_list_remove_safe(&tracker->link);
	taiji_list_remove_safe(&tracker->destroy.link);
	free(tracker);
}

void taiji_seat_update_capabilities(struct taiji_server *server) {
	if (server == NULL || server->seat == NULL) {
		return;
	}
	uint32_t caps = 0;
	if (server->pointer_count > 0 || server->has_pointer) {
		caps |= WL_SEAT_CAPABILITY_POINTER;
	}
	if (!wl_list_empty(&server->keyboards)) {
		caps |= WL_SEAT_CAPABILITY_KEYBOARD;
	}
	if (server->touch_count > 0 || server->has_touch) {
		caps |= WL_SEAT_CAPABILITY_TOUCH;
	}
	wlr_seat_set_capabilities(server->seat, caps);
}

void taiji_seat_sync_keyboard_focus(struct taiji_server *server) {
	struct wlr_keyboard *keyboard = wlr_seat_get_keyboard(server->seat);
	struct wlr_surface *surface =
		server->seat->keyboard_state.focused_surface;
	if (keyboard == NULL || surface == NULL) {
		return;
	}
	wlr_seat_keyboard_notify_enter(server->seat, surface,
		keyboard->keycodes, keyboard->num_keycodes, &keyboard->modifiers);
}

static void keyboard_handle_modifiers(struct wl_listener *listener,
		void *data) {
	struct taiji_keyboard *keyboard =
		wl_container_of(listener, keyboard, modifiers);
	(void)data;
	wlr_seat_set_keyboard(keyboard->server->seat, keyboard->wlr_keyboard);
	wlr_seat_keyboard_notify_modifiers(keyboard->server->seat,
		&keyboard->wlr_keyboard->modifiers);
}

static bool handle_keybinding(struct taiji_server *server, xkb_keysym_t sym) {
	switch (sym) {
	case XKB_KEY_Escape:
		wlr_log(WLR_INFO, "Super+Escape: terminating compositor");
		taiji_server_terminate(server);
		return true;
	case XKB_KEY_q:
	case XKB_KEY_Q: {
		struct taiji_view *view = taiji_view_from_surface(
			server->seat->keyboard_state.focused_surface);
		if (view != NULL) {
			taiji_view_close(view);
		}
		return true;
	}
	case XKB_KEY_Tab:
	case XKB_KEY_F1:
		taiji_focus_next(server);
		return true;
	default:
		return false;
	}
}

static void keyboard_handle_key(struct wl_listener *listener, void *data) {
	struct taiji_keyboard *keyboard =
		wl_container_of(listener, keyboard, key);
	struct taiji_server *server = keyboard->server;
	struct wlr_keyboard_key_event *event = data;
	struct wlr_seat *seat = server->seat;

	uint32_t keycode = event->keycode + 8;
	const xkb_keysym_t *syms;
	int nsyms = xkb_state_key_get_syms(keyboard->wlr_keyboard->xkb_state,
		keycode, &syms);

	bool handled = false;
	uint32_t modifiers =
		wlr_keyboard_get_modifiers(keyboard->wlr_keyboard);
	if ((modifiers & WLR_MODIFIER_LOGO) &&
			event->state == WL_KEYBOARD_KEY_STATE_PRESSED) {
		for (int i = 0; i < nsyms; i++) {
			handled = handle_keybinding(server, syms[i]) || handled;
		}
	}

	if (!handled) {
		/*
		 * A keyboard can appear after the surface got keyboard focus (USB
		 * hotplug, virtual keyboard, nested input). The client only learns
		 * about focus through wl_keyboard.enter, which may have been sent
		 * before it bound wl_keyboard. Re-enter on the first key so the
		 * client cannot miss focus.
		 */
		if (server->keyboard_focus_dirty) {
			struct wlr_surface *surface =
				seat->keyboard_state.focused_surface;
			if (surface != NULL) {
				wlr_seat_keyboard_clear_focus(seat);
				wlr_seat_keyboard_notify_enter(seat, surface,
					keyboard->wlr_keyboard->keycodes,
					keyboard->wlr_keyboard->num_keycodes,
					&keyboard->wlr_keyboard->modifiers);
			}
			server->keyboard_focus_dirty = false;
		}
		wlr_log(WLR_DEBUG, "key evdev=%u state=%u focused=%p", event->keycode,
			event->state, (void *)seat->keyboard_state.focused_surface);
		wlr_seat_set_keyboard(seat, keyboard->wlr_keyboard);
		wlr_seat_keyboard_notify_key(seat, event->time_msec,
			event->keycode, event->state);
	}
}

static void keyboard_handle_destroy(struct wl_listener *listener,
		void *data) {
	struct taiji_keyboard *keyboard =
		wl_container_of(listener, keyboard, destroy);
	(void)data;

	wl_list_remove(&keyboard->modifiers.link);
	wl_list_remove(&keyboard->key.link);
	wl_list_remove(&keyboard->destroy.link);
	wl_list_remove(&keyboard->link);

	if (!wl_list_empty(&keyboard->server->keyboards)) {
		struct taiji_keyboard *first = wl_container_of(
			keyboard->server->keyboards.next, first, link);
		wlr_seat_set_keyboard(keyboard->server->seat,
			first->wlr_keyboard);
	} else {
		wlr_seat_set_keyboard(keyboard->server->seat, NULL);
	}
	taiji_seat_update_capabilities(keyboard->server);
	free(keyboard);
}

static void server_new_keyboard(struct taiji_server *server,
		struct wlr_input_device *device) {
	struct wlr_keyboard *wlr_keyboard =
		wlr_keyboard_from_input_device(device);

	struct taiji_keyboard *keyboard = calloc(1, sizeof(*keyboard));
	if (keyboard == NULL) {
		return;
	}
	keyboard->server = server;
	keyboard->wlr_keyboard = wlr_keyboard;

	struct xkb_context *context =
		xkb_context_new(XKB_CONTEXT_NO_FLAGS);
	struct xkb_keymap *keymap = xkb_keymap_new_from_names(context, NULL,
		XKB_KEYMAP_COMPILE_NO_FLAGS);
	if (keymap == NULL) {
		wlr_log(WLR_ERROR, "failed to compile default xkb keymap");
		xkb_context_unref(context);
		free(keyboard);
		return;
	}
	wlr_keyboard_set_keymap(wlr_keyboard, keymap);
	xkb_keymap_unref(keymap);
	xkb_context_unref(context);
	wlr_keyboard_set_repeat_info(wlr_keyboard, 25, 600);

	keyboard->modifiers.notify = keyboard_handle_modifiers;
	wl_signal_add(&wlr_keyboard->events.modifiers, &keyboard->modifiers);
	keyboard->key.notify = keyboard_handle_key;
	wl_signal_add(&wlr_keyboard->events.key, &keyboard->key);
	keyboard->destroy.notify = keyboard_handle_destroy;
	wl_signal_add(&device->events.destroy, &keyboard->destroy);

	wl_list_insert(&server->keyboards, &keyboard->link);
	wlr_seat_set_keyboard(server->seat, wlr_keyboard);

	taiji_seat_update_capabilities(server);
	server->keyboard_focus_dirty = true;
	taiji_seat_sync_keyboard_focus(server);
}

static void server_new_pointer(struct taiji_server *server,
		struct wlr_input_device *device) {
	server->has_pointer = true;
	server->pointer_count++;
	wlr_cursor_attach_input_device(server->cursor, device);
	track_input_device(server, device, false);
	taiji_seat_update_capabilities(server);
}

static void server_new_virtual_keyboard(struct wl_listener *listener,
		void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, new_virtual_keyboard);
	struct wlr_virtual_keyboard_v1 *virtual_keyboard = data;
	wlr_log(WLR_INFO, "new virtual keyboard");
	server_new_keyboard(server, &virtual_keyboard->keyboard.base);
}

static void server_new_virtual_pointer(struct wl_listener *listener,
		void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, new_virtual_pointer);
	struct wlr_virtual_pointer_v1_new_pointer_event *event = data;
	wlr_log(WLR_INFO, "new virtual pointer");
	server->has_pointer = true;
	server->pointer_count++;
	wlr_cursor_attach_input_device(server->cursor,
		&event->new_pointer->pointer.base);
	track_input_device(server, &event->new_pointer->pointer.base, false);
	taiji_seat_update_capabilities(server);
}

static void server_new_input(struct wl_listener *listener, void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, new_input);
	struct wlr_input_device *device = data;

	switch (device->type) {
	case WLR_INPUT_DEVICE_KEYBOARD:
		server_new_keyboard(server, device);
		break;
	case WLR_INPUT_DEVICE_POINTER:
		server_new_pointer(server, device);
		break;
	case WLR_INPUT_DEVICE_TOUCH:
		server->has_touch = true;
		server->touch_count++;
		/* wlr_cursor aggregates touch events only for attached devices. */
		wlr_cursor_attach_input_device(server->cursor, device);
		track_input_device(server, device, true);
		taiji_seat_update_capabilities(server);
		wlr_log(WLR_INFO, "touch device attached");
		break;
	default:
		wlr_log(WLR_DEBUG, "ignoring input device type %d", device->type);
		break;
	}
}

static void seat_request_cursor(struct wl_listener *listener, void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, seat_request_cursor);
	struct wlr_seat_pointer_request_set_cursor_event *event = data;
	struct wlr_seat_client *focused_client =
		server->seat->pointer_state.focused_client;
	if (focused_client == event->seat_client) {
		wlr_cursor_set_surface(server->cursor, event->surface,
			event->hotspot_x, event->hotspot_y);
	}
}

static void seat_pointer_focus_change(struct wl_listener *listener,
		void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, seat_pointer_focus_change);
	struct wlr_seat_pointer_focus_change_event *event = data;
	if (event->new_surface == NULL) {
		wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr,
			"default");
	}
}

static void seat_request_set_selection(struct wl_listener *listener,
		void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, seat_request_set_selection);
	struct wlr_seat_request_set_selection_event *event = data;
	wlr_seat_set_selection(server->seat, event->source, event->serial);
}

static void reset_cursor_mode(struct taiji_server *server) {
	server->cursor_mode = TAIJI_CURSOR_PASSTHROUGH;
	server->grabbed_view = NULL;
}

static void process_cursor_move(struct taiji_server *server) {
	struct taiji_view *view = server->grabbed_view;
	wlr_scene_node_set_position(&view->scene_tree->node,
		server->cursor->x - server->grab_x,
		server->cursor->y - server->grab_y);
}

static void process_cursor_resize(struct taiji_server *server) {
	struct taiji_view *view = server->grabbed_view;
	double border_x = server->cursor->x - server->grab_x;
	double border_y = server->cursor->y - server->grab_y;
	int new_left = server->grab_geobox.x;
	int new_right = server->grab_geobox.x + server->grab_geobox.width;
	int new_top = server->grab_geobox.y;
	int new_bottom = server->grab_geobox.y + server->grab_geobox.height;

	if (server->resize_edges & WLR_EDGE_TOP) {
		new_top = border_y;
		if (new_top >= new_bottom) {
			new_top = new_bottom - 1;
		}
	} else if (server->resize_edges & WLR_EDGE_BOTTOM) {
		new_bottom = border_y;
		if (new_bottom <= new_top) {
			new_bottom = new_top + 1;
		}
	}
	if (server->resize_edges & WLR_EDGE_LEFT) {
		new_left = border_x;
		if (new_left >= new_right) {
			new_left = new_right - 1;
		}
	} else if (server->resize_edges & WLR_EDGE_RIGHT) {
		new_right = border_x;
		if (new_right <= new_left) {
			new_right = new_left + 1;
		}
	}

	struct wlr_box *geo_box = &view->xdg_toplevel->base->geometry;
	wlr_scene_node_set_position(&view->scene_tree->node,
		new_left - geo_box->x, new_top - geo_box->y);

	wlr_xdg_toplevel_set_size(view->xdg_toplevel,
		new_right - new_left, new_bottom - new_top);
}

static void focus_surface_at(struct taiji_server *server, double lx, double ly) {
	struct wlr_output *output = server->output_layout != NULL ?
		wlr_output_layout_output_at(server->output_layout, lx, ly) : NULL;
	if (taiji_layer_exclusive_keyboard_active(server, output)) {
		/* A TOP/OVERLAY exclusive-keyboard layer keeps keyboard focus
		 * regardless of what is underneath it. */
		taiji_layer_focus_exclusive_keyboard(server, output);
		return;
	}
	struct taiji_scene_tag *tag = NULL;
	double sx, sy;
	struct wlr_surface *surface =
		taiji_surface_at(server, lx, ly, &sx, &sy, &tag);
	if (surface == NULL || tag == NULL) {
		return;
	}
	if (tag->type == TAIJI_NODE_VIEW) {
		taiji_focus_view(tag->data);
		return;
	}
	if (tag->type == TAIJI_NODE_X11_VIEW) {
		taiji_x11_focus(tag->data);
		return;
	}
	if (tag->type == TAIJI_NODE_LAYER) {
		struct taiji_layer_surface *layer = tag->data;
		if (layer == NULL || layer->layer_surface == NULL) {
			return;
		}
		if (layer->layer_surface->current.keyboard_interactive ==
				ZWLR_LAYER_SURFACE_V1_KEYBOARD_INTERACTIVITY_NONE) {
			return;
		}
		struct wlr_keyboard *keyboard = wlr_seat_get_keyboard(server->seat);
		if (keyboard != NULL) {
			wlr_seat_keyboard_notify_enter(server->seat, surface,
				keyboard->keycodes, keyboard->num_keycodes,
				&keyboard->modifiers);
		} else {
			wlr_seat_keyboard_notify_enter(server->seat, surface,
				NULL, 0, NULL);
		}
	}
}

static void process_cursor_motion(struct taiji_server *server, uint32_t time) {
	if (server->cursor_mode == TAIJI_CURSOR_MOVE) {
		process_cursor_move(server);
		return;
	} else if (server->cursor_mode == TAIJI_CURSOR_RESIZE) {
		process_cursor_resize(server);
		return;
	}

	double sx, sy;
	struct taiji_scene_tag *tag = NULL;
	struct wlr_surface *surface = taiji_surface_at(server,
		server->cursor->x, server->cursor->y, &sx, &sy, &tag);
	if (surface == NULL) {
		wlr_cursor_set_xcursor(server->cursor, server->cursor_mgr,
			"default");
	}
	if (surface != NULL) {
		wlr_seat_pointer_notify_enter(server->seat, surface, sx, sy);
		wlr_seat_pointer_notify_motion(server->seat, time, sx, sy);
	} else {
		wlr_seat_pointer_clear_focus(server->seat);
	}
}

static void server_cursor_motion(struct wl_listener *listener, void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, cursor_motion);
	struct wlr_pointer_motion_event *event = data;
	wlr_cursor_move(server->cursor, &event->pointer->base,
		event->delta_x, event->delta_y);
	process_cursor_motion(server, event->time_msec);
}

static void server_cursor_motion_absolute(struct wl_listener *listener,
		void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, cursor_motion_absolute);
	struct wlr_pointer_motion_absolute_event *event = data;
	wlr_cursor_warp_absolute(server->cursor, &event->pointer->base,
		event->x, event->y);
	process_cursor_motion(server, event->time_msec);
}

static void server_cursor_button(struct wl_listener *listener, void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, cursor_button);
	struct wlr_pointer_button_event *event = data;
	struct wlr_seat *seat = server->seat;

	if (event->state == WL_POINTER_BUTTON_STATE_PRESSED) {
		focus_surface_at(server, server->cursor->x, server->cursor->y);

		wlr_seat_pointer_notify_button(seat, event->time_msec,
			event->button, event->state);
	} else {
		wlr_seat_pointer_notify_button(seat, event->time_msec,
			event->button, event->state);
		reset_cursor_mode(server);
	}
}

static void server_cursor_axis(struct wl_listener *listener, void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, cursor_axis);
	struct wlr_pointer_axis_event *event = data;
	wlr_seat_pointer_notify_axis(server->seat, event->time_msec,
		event->orientation, event->delta, event->delta_discrete,
		event->source, event->relative_direction);
}

static void server_cursor_frame(struct wl_listener *listener, void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, cursor_frame);
	(void)data;
	wlr_seat_pointer_notify_frame(server->seat);
}

/* The handheld's touchscreen is a portrait 640x960 digitizer whose raw
 * x runs along the panel's short side and raw y along the long side.  The
 * logical layout is the panel rotated by the output transform, so the mapping
 * must follow the current transform; a fixed 270-degree mapping made every
 * tap miss after a rotation. */
/* Read the digitizer's raw X/Y range from its evdev node.  The device name is
 * matched because wlroots does not expose the absinfo through wlr_touch; the
 * result is cached per device name so multiple touchscreens do not evict each
 * other. */
#define TOUCH_RANGE_CACHE_MAX 8
struct touch_range_cache_entry {
	char name[128];
	int rx;
	int ry;
	bool valid;
};
static struct touch_range_cache_entry g_touch_ranges[TOUCH_RANGE_CACHE_MAX];
static int g_touch_range_next = 0;

static bool touch_abs_range(const char *name, int *rx, int *ry) {
	if (name == NULL || *name == '\0') {
		return false;
	}
	for (int i = 0; i < TOUCH_RANGE_CACHE_MAX; i++) {
		if (g_touch_ranges[i].valid &&
				strcmp(g_touch_ranges[i].name, name) == 0 &&
				g_touch_ranges[i].rx > 0 && g_touch_ranges[i].ry > 0) {
			*rx = g_touch_ranges[i].rx;
			*ry = g_touch_ranges[i].ry;
			return true;
		}
	}
	for (int i = 0; i < 64; i++) {
		char path[64];
		snprintf(path, sizeof(path), "/dev/input/event%d", i);
		int fd = open(path, O_RDONLY | O_CLOEXEC | O_NONBLOCK);
		if (fd < 0) {
			continue;
		}
		char nm[256] = {0};
		int n = ioctl(fd, EVIOCGNAME(sizeof(nm) - 1), nm);
		if (n <= 0 || strcmp(nm, name) != 0) {
			close(fd);
			continue;
		}
		struct input_absinfo ax, ay;
		bool ok = ioctl(fd, EVIOCGABS(ABS_X), &ax) == 0 &&
			ioctl(fd, EVIOCGABS(ABS_Y), &ay) == 0 &&
			ax.maximum > 0 && ay.maximum > 0;
		close(fd);
		if (!ok) {
			return false;
		}
		int slot = -1;
		for (int j = 0; j < TOUCH_RANGE_CACHE_MAX; j++) {
			if (!g_touch_ranges[j].valid) {
				slot = j;
				break;
			}
		}
		if (slot < 0) {
			slot = g_touch_range_next++ % TOUCH_RANGE_CACHE_MAX;
		}
		snprintf(g_touch_ranges[slot].name,
			sizeof(g_touch_ranges[slot].name), "%s", name);
		g_touch_ranges[slot].rx = ax.maximum;
		g_touch_ranges[slot].ry = ay.maximum;
		g_touch_ranges[slot].valid = true;
		*rx = ax.maximum;
		*ry = ay.maximum;
		return true;
	}
	return false;
}

/* Map a normalized touch coordinate to layout coordinates.  The output under
 * the point is used so each output's own transform and layout offset are
 * respected, instead of always assuming the first output. */
static void touch_map_coords(struct taiji_server *server,
		struct wlr_touch *touch, double nx, double ny,
		double *lx, double *ly) {
	*lx = nx;
	*ly = ny;
	if (server == NULL || server->cursor == NULL ||
			server->output_layout == NULL) {
		return;
	}
	double alx = nx, aly = ny;
	wlr_cursor_absolute_to_layout_coords(server->cursor,
		touch != NULL ? &touch->base : NULL, nx, ny, &alx, &aly);
	*lx = alx;
	*ly = aly;

	struct wlr_output *output =
		wlr_output_layout_output_at(server->output_layout, alx, aly);
	if (output == NULL) {
		return;
	}
	struct wlr_box box = {0};
	wlr_output_layout_get_box(server->output_layout, output, &box);
	if (box.width <= 0 || box.height <= 0) {
		return;
	}
	const char *name = touch != NULL ? touch->base.name : NULL;
	int rx = 0, ry = 0;
	if (!touch_abs_range(name, &rx, &ry) || rx == ry) {
		return;
	}
	bool raw_portrait = ry > rx;
	bool panel_portrait = output->current_mode != NULL ?
		output->current_mode->height > output->current_mode->width :
		output->height > output->width;
	if (raw_portrait != panel_portrait) {
		return;
	}
	double u = (alx - box.x) / (double)box.width;
	double v = (aly - box.y) / (double)box.height;
	if (u < 0.0) u = 0.0;
	if (u > 1.0) u = 1.0;
	if (v < 0.0) v = 0.0;
	if (v > 1.0) v = 1.0;
	/* One 90-degree CCW step per transform quarter: no per-rotation table. */
	int steps = 0;
	switch (output->transform) {
	case WL_OUTPUT_TRANSFORM_90: steps = 1; break;
	case WL_OUTPUT_TRANSFORM_180: steps = 2; break;
	case WL_OUTPUT_TRANSFORM_270: steps = 3; break;
	default: steps = 0; break;
	}
	for (int i = 0; i < steps; i++) {
		double nu = 1.0 - v;
		double nv = u;
		u = nu;
		v = nv;
	}
	*lx = box.x + u * (double)box.width;
	*ly = box.y + v * (double)box.height;
}

static void touch_warp(struct taiji_server *server, struct wlr_touch *touch,
		double nx, double ny) {
	if (server == NULL || server->cursor == NULL) {
		return;
	}
	double lx, ly;
	touch_map_coords(server, touch, nx, ny, &lx, &ly);
	if (!wlr_cursor_warp(server->cursor,
			touch != NULL ? &touch->base : NULL, lx, ly)) {
		wlr_cursor_warp_absolute(server->cursor,
			touch != NULL ? &touch->base : NULL, nx, ny);
	}
}

static void server_touch_down(struct wl_listener *listener, void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, cursor_touch_down);
	struct wlr_touch_down_event *event = data;

	touch_warp(server, event->touch, event->x, event->y);

	double sx, sy;
	struct taiji_scene_tag *tag = NULL;
	struct wlr_surface *surface = taiji_surface_at(server,
		server->cursor->x, server->cursor->y, &sx, &sy, &tag);
	struct wlr_output *output = server->output_layout != NULL ?
		wlr_output_layout_output_at(server->output_layout,
			server->cursor->x, server->cursor->y) : NULL;
	if (taiji_layer_exclusive_keyboard_active(server, output)) {
		taiji_layer_focus_exclusive_keyboard(server, output);
	} else if (tag != NULL && tag->type == TAIJI_NODE_VIEW) {
		taiji_focus_view(tag->data);
	} else if (tag != NULL && tag->type == TAIJI_NODE_X11_VIEW) {
		taiji_x11_focus(tag->data);
	}
	if (surface != NULL) {
		wlr_seat_touch_notify_down(server->seat, surface,
			event->time_msec, event->touch_id, sx, sy);
	}
}

static void server_touch_up(struct wl_listener *listener, void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, cursor_touch_up);
	struct wlr_touch_up_event *event = data;
	wlr_seat_touch_notify_up(server->seat, event->time_msec,
		event->touch_id);
}

static void server_touch_motion(struct wl_listener *listener, void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, cursor_touch_motion);
	struct wlr_touch_motion_event *event = data;

	touch_warp(server, event->touch, event->x, event->y);

	double sx, sy;
	struct taiji_scene_tag *tag = NULL;
	struct wlr_surface *surface = taiji_surface_at(server,
		server->cursor->x, server->cursor->y, &sx, &sy, &tag);
	(void)tag;
	if (surface != NULL) {
		wlr_seat_touch_notify_motion(server->seat, event->time_msec,
			event->touch_id, sx, sy);
	}
}

static void server_touch_cancel(struct wl_listener *listener, void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, cursor_touch_cancel);
	struct wlr_touch_cancel_event *event = data;
	if (server->seat == NULL) {
		return;
	}
	/* wlroots' cancel API targets one seat client, so notify every client
	 * that currently owns a touch point. */
	struct wlr_seat_client *client;
	wl_list_for_each(client, &server->seat->clients, link) {
		bool has_point = false;
		struct wlr_touch_point *point;
		wl_list_for_each(point, &server->seat->touch_state.touch_points,
				link) {
			if (point->client == client) {
				has_point = true;
				break;
			}
		}
		if (has_point) {
			wlr_seat_touch_notify_cancel(server->seat, client);
		}
	}
	/* Defensively clear focus on any points that remain after cancellation. */
	struct wlr_touch_point *point, *tmp;
	uint32_t time_msec = event != NULL ? event->time_msec : 0;
	wl_list_for_each_safe(point, tmp,
			&server->seat->touch_state.touch_points, link) {
		wlr_seat_touch_notify_clear_focus(server->seat, time_msec,
			point->touch_id);
	}
	wlr_seat_touch_notify_frame(server->seat);
}

static void server_touch_frame(struct wl_listener *listener, void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, cursor_touch_frame);
	(void)data;
	wlr_seat_touch_notify_frame(server->seat);
}

void taiji_input_init(struct taiji_server *server) {
	server->cursor = wlr_cursor_create();
	wlr_cursor_attach_output_layout(server->cursor, server->output_layout);

	server->cursor_mgr = wlr_xcursor_manager_create(NULL, 24);
	wlr_xcursor_manager_load(server->cursor_mgr, 1);

	server->cursor_motion.notify = server_cursor_motion;
	wl_signal_add(&server->cursor->events.motion, &server->cursor_motion);
	server->cursor_motion_absolute.notify = server_cursor_motion_absolute;
	wl_signal_add(&server->cursor->events.motion_absolute,
		&server->cursor_motion_absolute);
	server->cursor_button.notify = server_cursor_button;
	wl_signal_add(&server->cursor->events.button, &server->cursor_button);
	server->cursor_axis.notify = server_cursor_axis;
	wl_signal_add(&server->cursor->events.axis, &server->cursor_axis);
	server->cursor_frame.notify = server_cursor_frame;
	wl_signal_add(&server->cursor->events.frame, &server->cursor_frame);

	server->cursor_touch_down.notify = server_touch_down;
	wl_signal_add(&server->cursor->events.touch_down,
		&server->cursor_touch_down);
	server->cursor_touch_up.notify = server_touch_up;
	wl_signal_add(&server->cursor->events.touch_up,
		&server->cursor_touch_up);
	server->cursor_touch_motion.notify = server_touch_motion;
	wl_signal_add(&server->cursor->events.touch_motion,
		&server->cursor_touch_motion);
	server->cursor_touch_cancel.notify = server_touch_cancel;
	wl_signal_add(&server->cursor->events.touch_cancel,
		&server->cursor_touch_cancel);
	server->cursor_touch_frame.notify = server_touch_frame;
	wl_signal_add(&server->cursor->events.touch_frame,
		&server->cursor_touch_frame);

	server->seat = wlr_seat_create(server->wl_display, "seat0");
	server->seat_request_cursor.notify = seat_request_cursor;
	wl_signal_add(&server->seat->events.request_set_cursor,
		&server->seat_request_cursor);
	server->seat_pointer_focus_change.notify = seat_pointer_focus_change;
	wl_signal_add(&server->seat->pointer_state.events.focus_change,
		&server->seat_pointer_focus_change);
	server->seat_request_set_selection.notify = seat_request_set_selection;
	wl_signal_add(&server->seat->events.request_set_selection,
		&server->seat_request_set_selection);

	server->new_input.notify = server_new_input;
	wl_signal_add(&server->backend->events.new_input, &server->new_input);

	/* Virtual input makes scripted testing possible and is also the basis for
	 * remote input later. It uses standard unstable input protocols only.
	 * Note: wlroots exposes these through manager events, not the backend's
	 * new_input signal. */
	server->virtual_keyboard_mgr =
		wlr_virtual_keyboard_manager_v1_create(server->wl_display);
	if (server->virtual_keyboard_mgr != NULL) {
		server->new_virtual_keyboard.notify = server_new_virtual_keyboard;
		wl_signal_add(
			&server->virtual_keyboard_mgr->events.new_virtual_keyboard,
			&server->new_virtual_keyboard);
	}
	server->virtual_pointer_mgr =
		wlr_virtual_pointer_manager_v1_create(server->wl_display);
	if (server->virtual_pointer_mgr != NULL) {
		server->new_virtual_pointer.notify = server_new_virtual_pointer;
		wl_signal_add(
			&server->virtual_pointer_mgr->events.new_virtual_pointer,
			&server->new_virtual_pointer);
	}

	taiji_seat_update_capabilities(server);
}

void taiji_input_fini(struct taiji_server *server) {
	if (server == NULL) {
		return;
	}
	struct taiji_input_tracker *tracker, *tmp;
	wl_list_for_each_safe(tracker, tmp, &server->input_trackers, link) {
		taiji_list_remove_safe(&tracker->link);
		taiji_list_remove_safe(&tracker->destroy.link);
		free(tracker);
	}
	struct taiji_keyboard *keyboard, *ktmp;
	wl_list_for_each_safe(keyboard, ktmp, &server->keyboards, link) {
		taiji_list_remove_safe(&keyboard->link);
		taiji_list_remove_safe(&keyboard->modifiers.link);
		taiji_list_remove_safe(&keyboard->key.link);
		taiji_list_remove_safe(&keyboard->destroy.link);
		free(keyboard);
	}
	if (server->seat != NULL) {
		wlr_seat_set_keyboard(server->seat, NULL);
	}
	server->pointer_count = 0;
	server->touch_count = 0;
	server->has_pointer = false;
	server->has_touch = false;
}

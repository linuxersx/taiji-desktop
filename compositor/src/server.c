#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#ifdef __linux__
#include <malloc.h>
#endif
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include <wayland-server-core.h>
#include <wlr/backend/headless.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_data_device.h>
#include <wlr/types/wlr_fractional_scale_v1.h>
#include <wlr/types/wlr_layer_shell_v1.h>
#include <wlr/types/wlr_primary_selection_v1.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_screencopy_v1.h>
#include <wlr/types/wlr_subcompositor.h>
#include <wlr/types/wlr_viewporter.h>
#include <wlr/types/wlr_xdg_decoration_v1.h>
#include <wlr/util/log.h>

#include "taiji-compositor/input.h"
#include "taiji-compositor/ipc.h"
#include "taiji-compositor/blur.h"
#include "taiji-compositor/layer_shell.h"
#include "taiji-compositor/osd.h"
#include "taiji-compositor/output.h"
#include "taiji-compositor/server.h"
#include "taiji-compositor/view.h"
#include "taiji-compositor/xdg_shell.h"
#include "taiji-compositor/xwayland.h"
#include "taiji-compositor/text_input.h"

const char *taiji_workspace_name(enum taiji_workspace workspace) {
	switch (workspace) {
	case TAIJI_WORKSPACE_TAIJI:
		return "taiji";
	case TAIJI_WORKSPACE_APP:
		return "app";
	case TAIJI_WORKSPACE_TRANSITION:
		return "taiji-transition";
	default:
		return "unknown";
	}
}

int taiji_workspace_from_name(const char *name) {
	if (name == NULL) {
		return -1;
	}
	for (int i = 0; i < TAIJI_WORKSPACE_COUNT; i++) {
		if (strcmp(name, taiji_workspace_name((enum taiji_workspace)i)) == 0) {
			return i;
		}
	}
	return -1;
}

void taiji_workspace_switch(struct taiji_server *server,
		enum taiji_workspace workspace) {
	if (workspace < 0 || workspace >= TAIJI_WORKSPACE_COUNT) {
		return;
	}
	taiji_ipc_cancel_deferred_workspace(server, "error cancelled\n");
	server->active_workspace = workspace;
	server->overlay_active = false;
	for (int i = 0; i < TAIJI_WORKSPACE_COUNT; i++) {
		wlr_scene_node_set_enabled(
			&server->workspace_trees[i]->node, i == workspace);
	}
	wlr_log(WLR_INFO, "workspace -> %s", taiji_workspace_name(workspace));
	taiji_workspace_focus(server);
}

void taiji_workspace_set_overlay(struct taiji_server *server, bool on) {
	if (server == NULL) return;
	taiji_ipc_cancel_deferred_workspace(server, "error cancelled\n");
	server->overlay_active = on;
	if (on) {
		struct wlr_scene_tree *tree =
			server->workspace_trees[TAIJI_WORKSPACE_TAIJI];
		if (tree != NULL) {
			wlr_scene_node_set_enabled(&tree->node, true);
			wlr_scene_node_raise_to_top(&tree->node);
		}
		/* Give the overlay Taiji view keyboard/pointer focus without changing
		 * active_workspace, so the app underneath keeps its workspace while
		 * the preview receives input. */
		struct wlr_surface *prev =
			server->seat != NULL ? server->seat->keyboard_state.focused_surface : NULL;
		struct taiji_view *view;
		wl_list_for_each(view, &server->views, link) {
			if (!view->mapped || view->workspace != TAIJI_WORKSPACE_TAIJI)
				continue;
			struct wlr_surface *surface = view->xdg_toplevel->base->surface;
			if (surface == NULL) continue;
			if (prev != NULL && prev != surface) {
				struct wlr_xdg_toplevel *prev_tl =
					wlr_xdg_toplevel_try_from_wlr_surface(prev);
				if (prev_tl != NULL)
					wlr_xdg_toplevel_set_activated(prev_tl, false);
			}
			wlr_scene_node_raise_to_top(&view->scene_tree->node);
			wl_list_remove(&view->link);
			wl_list_insert(&server->views, &view->link);
			wlr_xdg_toplevel_set_activated(view->xdg_toplevel, true);
			struct wlr_keyboard *keyboard =
				wlr_seat_get_keyboard(server->seat);
			if (keyboard != NULL) {
				wlr_seat_keyboard_notify_enter(server->seat, surface,
					keyboard->keycodes, keyboard->num_keycodes,
					&keyboard->modifiers);
			} else {
				wlr_seat_keyboard_notify_enter(server->seat, surface,
					NULL, 0, NULL);
			}
			break;
		}
		wlr_log(WLR_INFO, "overlay workspace -> taiji");
	} else {
		for (int i = 0; i < TAIJI_WORKSPACE_COUNT; i++) {
			wlr_scene_node_set_enabled(&server->workspace_trees[i]->node,
				i == (int)server->active_workspace);
		}
		taiji_workspace_focus(server);
		wlr_log(WLR_INFO, "overlay workspace -> off");
	}
}

struct taiji_view *taiji_focused_view(struct taiji_server *server) {
	struct taiji_view *view = taiji_view_from_surface(
		server->seat->keyboard_state.focused_surface);
	return view;
}

void taiji_workspace_focus(struct taiji_server *server) {
	if (taiji_layer_focus_exclusive_keyboard(server, NULL)) {
		return;
	}
	struct taiji_view *view;
	wl_list_for_each(view, &server->views, link) {
		if (!view->mapped || view->workspace != server->active_workspace) {
			continue;
		}
		taiji_focus_view(view);
		return;
	}
	if (taiji_x11_workspace_focus(server)) {
		return;
	}
	wlr_seat_keyboard_clear_focus(server->seat);
}

struct taiji_decoration {
	struct wlr_xdg_toplevel_decoration_v1 *decoration;
	struct wl_listener commit;
	struct wl_listener destroy;
};

static void decoration_apply(struct taiji_decoration *decoration) {
	struct wlr_xdg_toplevel_decoration_v1 *deco = decoration->decoration;
	if (!deco->toplevel->base->initialized) {
		return;
	}
	wlr_xdg_toplevel_decoration_v1_set_mode(deco,
		WLR_XDG_TOPLEVEL_DECORATION_V1_MODE_CLIENT_SIDE);
	wl_list_remove(&decoration->commit.link);
	wl_list_init(&decoration->commit.link);
	wlr_log(WLR_DEBUG, "xdg-decoration: client-side for app_id=%s",
		deco->toplevel->app_id != NULL ? deco->toplevel->app_id : "?");
}

static void decoration_commit(struct wl_listener *listener, void *data) {
	struct taiji_decoration *decoration =
		wl_container_of(listener, decoration, commit);
	(void)data;
	decoration_apply(decoration);
}

static void decoration_destroy(struct wl_listener *listener, void *data) {
	struct taiji_decoration *decoration =
		wl_container_of(listener, decoration, destroy);
	(void)data;
	wl_list_remove(&decoration->commit.link);
	wl_list_remove(&decoration->destroy.link);
	free(decoration);
}

static void server_new_decoration(struct wl_listener *listener, void *data) {
	struct wlr_xdg_toplevel_decoration_v1 *decoration = data;
	struct taiji_decoration *state = calloc(1, sizeof(*state));
	if (state == NULL) {
		return;
	}
	state->decoration = decoration;
	decoration->data = state;
	state->destroy.notify = decoration_destroy;
	wl_signal_add(&decoration->events.destroy, &state->destroy);
	state->commit.notify = decoration_commit;
	wl_list_init(&state->commit.link);
	if (decoration->toplevel->base->initialized) {
		decoration_apply(state);
	} else {
		wl_signal_add(
			&decoration->toplevel->base->surface->events.commit,
			&state->commit);
	}
	(void)listener;
}

static const struct wl_interface taiji_glass_interface = {
	.name = "taiji_glass_v1",
	.version = 1,
	.method_count = 0,
	.methods = NULL,
	.event_count = 0,
	.events = NULL,
};

static void glass_bind(struct wl_client *client, void *data,
		uint32_t version, uint32_t id) {
	(void)data;
	/* Presence of this global tells taiji-osd that the compositor blurs the
	 * scene behind its layer-shell surface, so the card can be more
	 * translucent.  No requests; the resource only carries the capability. */
	wl_resource_create(client, &taiji_glass_interface, (int)version, id);
}

static int handle_signal(int signo, void *data) {
	struct taiji_server *server = data;
	wlr_log(WLR_INFO, "received signal %d, shutting down", signo);
	wl_display_terminate(server->wl_display);
	return 0;
}

static int handle_sigchld(int signo, void *data) {
	struct taiji_server *server = data;
	int status;
	(void)signo;
	/* Only reap our own tracked startup child.  waitpid(-1, ...) would steal
	 * exit status from wlroots children such as Xwayland. */
	if (server->child_pid > 0) {
		pid_t pid = waitpid(server->child_pid, &status, WNOHANG);
		if (pid == server->child_pid) {
			wlr_log(WLR_INFO, "startup client pid=%d exited (status=%d)",
				(int)pid, status);
			server->child_pid = 0;
		}
	}
	return 0;
}

void taiji_server_terminate(struct taiji_server *server) {
	if (server->wl_display != NULL) {
		wl_display_terminate(server->wl_display);
	}
}

void taiji_server_spawn_client(struct taiji_server *server) {
	if (!server->config.spawn_client || server->config.startup_cmd == NULL ||
			server->config.startup_cmd[0] == '\0') {
		return;
	}
	if (server->child_pid > 0) {
		wlr_log(WLR_DEBUG, "startup client already running (pid=%d)",
			(int)server->child_pid);
		return;
	}

	pid_t pid = fork();
	if (pid < 0) {
		wlr_log_errno(WLR_ERROR, "fork failed; no startup client");
		return;
	}
	if (pid == 0) {
		/* A new session keeps cleanup scoped to the nested compositor. */
		if (setsid() < 0) {
			_exit(127);
		}
		setenv("WAYLAND_DISPLAY", server->socket, true);
		execl("/bin/sh", "/bin/sh", "-c", server->config.startup_cmd,
			(char *)NULL);
		wlr_log_errno(WLR_ERROR, "failed to exec startup client");
		_exit(127);
	}

	server->child_pid = pid;
	wlr_log(WLR_INFO, "spawned startup client pid=%d: %s", (int)pid,
		server->config.startup_cmd);
}

static void server_finish_child(struct taiji_server *server) {
	if (server->child_pid <= 0) {
		return;
	}

	pid_t pid = server->child_pid;
	server->child_pid = 0;
	/* The child is a session leader because of setsid(); take its group. */
	kill(-pid, SIGTERM);
	kill(pid, SIGTERM);

	for (int i = 0; i < 100; i++) {
		int status;
		pid_t ret = waitpid(pid, &status, WNOHANG);
		if (ret == pid || (ret < 0 && errno == ECHILD)) {
			return;
		}
		struct timespec ts = { .tv_sec = 0, .tv_nsec = 10000000 };
		nanosleep(&ts, NULL);
	}

	kill(-pid, SIGKILL);
	kill(pid, SIGKILL);
	waitpid(pid, NULL, 0);
}

static void background_layout_change(struct wl_listener *listener,
		void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, background_layout_change);
	(void)data;
	if (server->background_rect == NULL || server->output_layout == NULL) {
		return;
	}
	struct wlr_box box = {0};
	wlr_output_layout_get_box(server->output_layout, NULL, &box);
	if (box.width <= 0 || box.height <= 0) {
		return;
	}
	wlr_scene_node_set_position(&server->background_rect->node, box.x, box.y);
	wlr_scene_rect_set_size(server->background_rect, box.width, box.height);
}

static int trim_timer(void *data);

bool taiji_server_init(struct taiji_server *server,
		const struct taiji_config *config) {
	memset(server, 0, sizeof(*server));
	server->config = *config;
	server->cursor_mode = TAIJI_CURSOR_PASSTHROUGH;

	wl_list_init(&server->outputs);
	wl_list_init(&server->views);
	wl_list_init(&server->keyboards);
	wl_list_init(&server->layer_surfaces);
	wl_list_init(&server->x11_views);
	wl_list_init(&server->input_trackers);
	server->ipc_fd = -1;
	server->deferred_ws_client = -1;
	server->output_power_client = -1;
	taiji_list_remove_safe(&server->wallpaper_layout_change.link);
	taiji_list_remove_safe(&server->background_layout_change.link);
	taiji_list_remove_safe(&server->osd_layout_change.link);

	/* Initialize listener links up front so partial init failures can still be
	 * cleaned up safely. */
	wl_list_init(&server->new_output.link);
	wl_list_init(&server->new_xdg_toplevel.link);
	wl_list_init(&server->new_xdg_popup.link);
	wl_list_init(&server->new_input.link);
	wl_list_init(&server->new_virtual_keyboard.link);
	wl_list_init(&server->new_virtual_pointer.link);
	wl_list_init(&server->new_layer_surface.link);
	wl_list_init(&server->new_decoration.link);
	wl_list_init(&server->new_x11_surface.link);
	wl_list_init(&server->xwayland_ready.link);
	wl_list_init(&server->xwayland_destroy.link);
	wl_list_init(&server->cursor_motion.link);
	wl_list_init(&server->cursor_motion_absolute.link);
	wl_list_init(&server->cursor_button.link);
	wl_list_init(&server->cursor_axis.link);
	wl_list_init(&server->cursor_frame.link);
	wl_list_init(&server->cursor_touch_down.link);
	wl_list_init(&server->cursor_touch_up.link);
	wl_list_init(&server->cursor_touch_motion.link);
	wl_list_init(&server->cursor_touch_cancel.link);
	wl_list_init(&server->cursor_touch_frame.link);
	wl_list_init(&server->seat_request_cursor.link);
	wl_list_init(&server->seat_pointer_focus_change.link);
	wl_list_init(&server->seat_request_set_selection.link);

	const char *socket_name = config->socket_name != NULL ?
		config->socket_name : TAIJI_DEFAULT_SOCKET;
	snprintf(server->socket, sizeof(server->socket), "%s", socket_name);
	server->output_scale = config->output_scale > 0.0 ?
		config->output_scale : 1.0;
	int initial_workspace = taiji_workspace_from_name(
		config->initial_workspace != NULL ? config->initial_workspace : "taiji");
	if (initial_workspace < 0) {
		initial_workspace = TAIJI_WORKSPACE_TAIJI;
	}
	server->active_workspace = (enum taiji_workspace)initial_workspace;
	switch (server->config.orientation_override) {
	case 90: server->orientation_override = WL_OUTPUT_TRANSFORM_90; break;
	case 180: server->orientation_override = WL_OUTPUT_TRANSFORM_180; break;
	case 270: server->orientation_override = WL_OUTPUT_TRANSFORM_270; break;
	case 0: server->orientation_override = WL_OUTPUT_TRANSFORM_NORMAL; break;
	default: server->orientation_override = -1; break;
	}

	const char *runtime_dir = getenv("XDG_RUNTIME_DIR");
	const char *ipc_name = config->ipc_path != NULL ? config->ipc_path :
		TAIJI_DEFAULT_IPC_SOCKET;
	if (ipc_name[0] == '/') {
		snprintf(server->ipc_path, sizeof(server->ipc_path), "%s", ipc_name);
	} else if (runtime_dir != NULL) {
		snprintf(server->ipc_path, sizeof(server->ipc_path), "%s/%s",
			runtime_dir, ipc_name);
	} else {
		snprintf(server->ipc_path, sizeof(server->ipc_path), "/tmp/%s",
			ipc_name);
	}

	server->wl_display = wl_display_create();
	if (server->wl_display == NULL) {
		wlr_log(WLR_ERROR, "failed to create wl_display");
		return false;
	}
	/* Capability global consumed by taiji-osd: backdrop blur is available.
	 * TAIJI_COMPOSITOR_NO_BLUR is a nested/diagnostic fallback switch. */
	if (getenv("TAIJI_COMPOSITOR_NO_BLUR") == NULL) {
		wl_global_create(server->wl_display, &taiji_glass_interface, 1, NULL,
			glass_bind);
	}

	/*
	 * Backend selection is environment driven: WLR_BACKENDS=wayland for the
	 * nested path (works under sway, KWin, Weston, or another wlroots
	 * compositor), WLR_BACKENDS=headless for smoke tests, and the default
	 * DRM/libinput path when run from a seat in phase 2.
	 */
	const char *backend_env = getenv("WLR_BACKENDS");
	bool headless_test = backend_env != NULL &&
		strstr(backend_env, "headless") != NULL;
	if (headless_test) {
		/* Create the headless backend directly so the test harness can pick
		 * an arbitrary output resolution; autocreate would hide it inside a
		 * multi-backend and always use 1280x720. */
		server->backend = wlr_headless_backend_create(
			wl_display_get_event_loop(server->wl_display));
	} else {
		server->backend = wlr_backend_autocreate(
			wl_display_get_event_loop(server->wl_display), NULL);
	}
	if (server->backend == NULL) {
		wlr_log(WLR_ERROR,
			"failed to create backend (set WLR_BACKENDS=wayland to run nested)");
		return false;
	}

	server->renderer = wlr_renderer_autocreate(server->backend);
	if (server->renderer == NULL) {
		wlr_log(WLR_ERROR, "failed to create renderer");
		return false;
	}
	/* Compile the liquid-glass material while the GLES context is current. */
	taiji_blur_gpu_init(server);
	if (!wlr_renderer_init_wl_display(server->renderer, server->wl_display)) {
		wlr_log(WLR_ERROR, "failed to initialize renderer wl_display");
		return false;
	}

	server->allocator = wlr_allocator_autocreate(server->backend,
		server->renderer);
	if (server->allocator == NULL) {
		wlr_log(WLR_ERROR, "failed to create allocator");
		return false;
	}

	server->compositor = wlr_compositor_create(server->wl_display, 5,
		server->renderer);
	wlr_subcompositor_create(server->wl_display);
	wlr_data_device_manager_create(server->wl_display);
	wlr_primary_selection_v1_device_manager_create(server->wl_display);
	/* Used by grim for the evidence captures. Harmless in production. */
	wlr_screencopy_manager_v1_create(server->wl_display);
	server->viewporter = wlr_viewporter_create(server->wl_display);
	server->fractional_scale_mgr =
		wlr_fractional_scale_manager_v1_create(server->wl_display, 1);

	server->output_layout =
		wlr_output_layout_create(server->wl_display);
	if (server->output_layout == NULL) {
		wlr_log(WLR_ERROR, "failed to create output layout");
		return false;
	}
	wlr_xdg_output_manager_v1_create(server->wl_display,
		server->output_layout);
	server->scene = wlr_scene_create();
	if (server->scene == NULL) {
		wlr_log(WLR_ERROR, "failed to create scene");
		return false;
	}
	server->scene_layout =
		wlr_scene_attach_output_layout(server->scene, server->output_layout);
	if (server->scene_layout == NULL) {
		wlr_log(WLR_ERROR, "failed to attach scene output layout");
		return false;
	}

	server->background_tree = wlr_scene_tree_create(&server->scene->tree);
	if (server->background_tree == NULL) {
		wlr_log(WLR_ERROR, "failed to create background scene tree");
		return false;
	}
	server->layer_background_tree =
		wlr_scene_tree_create(&server->scene->tree);
	server->layer_bottom_tree =
		wlr_scene_tree_create(&server->scene->tree);
	server->toplevel_tree = wlr_scene_tree_create(&server->scene->tree);
	for (int i = 0; i < TAIJI_WORKSPACE_COUNT; i++) {
		server->workspace_trees[i] =
			wlr_scene_tree_create(server->toplevel_tree);
		wlr_scene_node_set_enabled(&server->workspace_trees[i]->node,
			i == server->active_workspace);
	}
	server->layer_top_tree = wlr_scene_tree_create(&server->scene->tree);
	/* Blur lives between TOP and OVERLAY: the taiji-osd layer-shell surface
	 * is an OVERLAY surface, so its translucent card composites over it. */
	server->blur_tree = wlr_scene_tree_create(&server->scene->tree);
	server->layer_overlay_tree =
		wlr_scene_tree_create(&server->scene->tree);
	taiji_osd_init(server);
	if (getenv("TAIJI_COMPOSITOR_NO_BLUR") == NULL) {
		taiji_blur_init(server);
	}

	/* Desktop backdrop. Kept behind every toplevel so screenshots make it
	 * obvious that our compositor (not sway) drew the frame. */
	float bg[4] = { 0.035f, 0.055f, 0.09f, 1.0f };
	server->background_rect = wlr_scene_rect_create(
		server->background_tree, 1, 1, bg);
	if (server->background_rect != NULL) {
		wlr_scene_node_set_position(&server->background_rect->node, 0, 0);
		server->background_layout_change.notify = background_layout_change;
		wl_signal_add(&server->output_layout->events.change,
			&server->background_layout_change);
		background_layout_change(&server->background_layout_change, NULL);
	}
	taiji_wallpaper_init(server);

	taiji_xdg_shell_init(server);
	server->layer_shell = wlr_layer_shell_v1_create(server->wl_display, 4);
	if (server->layer_shell == NULL) {
		wlr_log(WLR_ERROR, "failed to create layer-shell");
		return false;
	}
	taiji_layer_shell_init(server);

	server->decoration_mgr =
		wlr_xdg_decoration_manager_v1_create(server->wl_display);
	if (server->decoration_mgr != NULL) {
		server->new_decoration.notify = server_new_decoration;
		wl_signal_add(&server->decoration_mgr->events.new_toplevel_decoration,
			&server->new_decoration);
	}

	taiji_input_init(server);
	taiji_text_input_init(server);
	taiji_output_init(server);
	/* Headless tests need arbitrary output sizes; wlr-randr cannot set a
	 * custom mode because this compositor does not expose output-management.
	 * The harness sets WLR_HEADLESS_OUTPUTS=0 and TAIJI_OUTPUT_MODE=WxH. */
	if (headless_test) {
		const char *mode_env = getenv("TAIJI_OUTPUT_MODE");
		int mw = 1280, mh = 720;
		if (mode_env != NULL)
			sscanf(mode_env, "%dx%d", &mw, &mh);
		if (mw < 320) mw = 320;
		if (mh < 240) mh = 240;
		wlr_log(WLR_INFO, "headless output %dx%d", mw, mh);
		wlr_headless_add_output(server->backend, mw, mh);
	}
	taiji_xwayland_init(server);
	taiji_xwayland_setup_seat(server);

	/* Use an explicit socket name so the test client and input probe always
	 * target this compositor, never the parent session's WAYLAND_DISPLAY. */
	if (wl_display_add_socket(server->wl_display, server->socket) != 0) {
		wlr_log_errno(WLR_ERROR, "failed to add Wayland socket '%s'",
			server->socket);
		return false;
	}

	if (!taiji_ipc_init(server)) {
		wlr_log(WLR_ERROR, "control socket unavailable: %s", server->ipc_path);
	}

	struct wl_event_loop *loop =
		wl_display_get_event_loop(server->wl_display);
	server->sigint_source = wl_event_loop_add_signal(loop, SIGINT,
		handle_signal, server);
	server->sigterm_source = wl_event_loop_add_signal(loop, SIGTERM,
		handle_signal, server);
	server->sigchld_source = wl_event_loop_add_signal(loop, SIGCHLD,
		handle_sigchld, server);
	/* Periodically release freed heap pages from transient blur/capture
	 * buffers and scene updates. */
	server->trim_source = wl_event_loop_add_timer(loop, trim_timer, server);
	if (server->trim_source != NULL) {
		wl_event_source_timer_update(server->trim_source, 5000);
	}

	wlr_log(WLR_INFO, "Wayland socket ready: %s/%s",
		getenv("XDG_RUNTIME_DIR") != NULL ? getenv("XDG_RUNTIME_DIR") : "?",
		server->socket);
	return true;
}

static int trim_timer(void *data) {
	struct taiji_server *server = data;
#ifdef __linux__
	malloc_trim(0);
#endif
	if (server != NULL && server->trim_source != NULL) {
		wl_event_source_timer_update(server->trim_source, 5000);
	}
	return 0;
}

static int repaint_timer(void *data) {
	struct taiji_server *server = data;
	struct taiji_output *output;
	struct timespec now;
	clock_gettime(CLOCK_MONOTONIC, &now);
	wl_list_for_each(output, &server->outputs, link) {
		struct wlr_scene_output *scene_output =
			wlr_scene_get_scene_output(server->scene, output->wlr_output);
		if (scene_output == NULL) {
			continue;
		}
		if (server->output_power_pause) {
			/* Match output_frame(): stop issuing commits so the last
			 * page flip can retire before the deferred DPMS commit. */
			struct timespec pause_now;
			clock_gettime(CLOCK_MONOTONIC, &pause_now);
			wlr_scene_output_send_frame_done(scene_output, &pause_now);
			continue;
		}
		taiji_blur_before_commit(server, output->wlr_output);
		wlr_scene_output_commit(scene_output, NULL);
		wlr_scene_output_send_frame_done(scene_output, &now);
	}
	if (server->repaint_hz > 0) {
		wl_event_source_timer_update(server->repaint_source,
			1000 / server->repaint_hz);
	}
	return 0;
}

static void repaint_timer_start(struct taiji_server *server) {
	server->repaint_hz = server->config.repaint_hz;
	if (server->repaint_hz <= 0 || server->repaint_hz > 240) {
		return;
	}
	server->repaint_source = wl_event_loop_add_timer(
		wl_display_get_event_loop(server->wl_display),
		repaint_timer, server);
	if (server->repaint_source != NULL) {
		wl_event_source_timer_update(server->repaint_source,
			1000 / server->repaint_hz);
		wlr_log(WLR_INFO, "repaint timer: %d Hz (nested robustness)",
			server->repaint_hz);
	}
}

bool taiji_server_start(struct taiji_server *server) {
	if (!wlr_backend_start(server->backend)) {
		wlr_log(WLR_ERROR, "failed to start backend");
		return false;
	}

	const char *parent_display = getenv("WAYLAND_DISPLAY");
	wlr_log(WLR_INFO, "backend display (parent): %s",
		parent_display != NULL ? parent_display : "(unset)");

	/*
	 * Only now point children at our socket. The compositor itself keeps the
	 * parent's WAYLAND_DISPLAY so the nested backend stays connected.
	 */
	setenv("WAYLAND_DISPLAY", server->socket, true);
	if (server->xwayland != NULL && server->xwayland->display_name != NULL) {
		setenv("DISPLAY", server->xwayland->display_name, true);
	}
	setenv("TAIJI_COMPOSITOR_SOCKET", server->ipc_path, true);
	setenv("TAIJI_COMPOSITOR", "taiji-compositor", true);
	repaint_timer_start(server);
	taiji_server_spawn_client(server);
	return true;
}

void taiji_server_run(struct taiji_server *server) {
	wlr_log(WLR_INFO, "event loop running; own socket=%s", server->socket);
	wl_display_run(server->wl_display);
}

uint64_t taiji_workspace_latest_seq(struct taiji_server *server,
		enum taiji_workspace workspace) {
	uint64_t latest = 0;
	if (server == NULL) {
		return 0;
	}
	struct taiji_view *view;
	wl_list_for_each(view, &server->views, link) {
		if (view->workspace != workspace || view->xdg_toplevel == NULL ||
				view->xdg_toplevel->base == NULL ||
				view->xdg_toplevel->base->surface == NULL) {
			continue;
		}
		uint64_t seq = (uint64_t)view->xdg_toplevel->base->surface->current.seq;
		if (seq > latest) latest = seq;
	}
	struct taiji_x11_view *xv;
	wl_list_for_each(xv, &server->x11_views, link) {
		if (xv->workspace != workspace || xv->xsurface == NULL ||
				xv->xsurface->surface == NULL) {
			continue;
		}
		uint64_t seq = (uint64_t)xv->xsurface->surface->current.seq;
		if (seq > latest) latest = seq;
	}
	return latest;
}

void taiji_server_fini(struct taiji_server *server) {
	if (server == NULL) {
		return;
	}
	taiji_ipc_fini(server);
	server_finish_child(server);

	if (server->wl_display != NULL) {
		wl_display_destroy_clients(server->wl_display);
	}
	taiji_text_input_fini(server);
	taiji_xwayland_fini(server);
	taiji_wallpaper_fini(server);

	if (server->sigint_source != NULL) {
		wl_event_source_remove(server->sigint_source);
		server->sigint_source = NULL;
	}
	if (server->sigterm_source != NULL) {
		wl_event_source_remove(server->sigterm_source);
		server->sigterm_source = NULL;
	}
	if (server->sigchld_source != NULL) {
		wl_event_source_remove(server->sigchld_source);
		server->sigchld_source = NULL;
	}
	if (server->repaint_source != NULL) {
		wl_event_source_remove(server->repaint_source);
		server->repaint_source = NULL;
	}
	taiji_osd_fini(server);
	taiji_blur_fini(server);
	taiji_input_fini(server);

	/* Detach every listener before destroying the objects they watch. wlroots
	 * asserts that signal listener lists are empty at destroy time. */
	taiji_list_remove_safe(&server->new_output.link);
	taiji_list_remove_safe(&server->new_xdg_toplevel.link);
	taiji_list_remove_safe(&server->new_xdg_popup.link);
	taiji_list_remove_safe(&server->new_input.link);
	taiji_list_remove_safe(&server->new_virtual_keyboard.link);
	taiji_list_remove_safe(&server->new_virtual_pointer.link);
	taiji_list_remove_safe(&server->new_layer_surface.link);
	taiji_list_remove_safe(&server->new_decoration.link);
	taiji_list_remove_safe(&server->new_x11_surface.link);
	taiji_list_remove_safe(&server->xwayland_ready.link);
	taiji_list_remove_safe(&server->xwayland_destroy.link);
	taiji_list_remove_safe(&server->cursor_motion.link);
	taiji_list_remove_safe(&server->cursor_motion_absolute.link);
	taiji_list_remove_safe(&server->cursor_button.link);
	taiji_list_remove_safe(&server->cursor_axis.link);
	taiji_list_remove_safe(&server->cursor_frame.link);
	taiji_list_remove_safe(&server->cursor_touch_down.link);
	taiji_list_remove_safe(&server->cursor_touch_up.link);
	taiji_list_remove_safe(&server->cursor_touch_motion.link);
	taiji_list_remove_safe(&server->cursor_touch_cancel.link);
	taiji_list_remove_safe(&server->cursor_touch_frame.link);
	taiji_list_remove_safe(&server->seat_request_cursor.link);
	taiji_list_remove_safe(&server->seat_pointer_focus_change.link);
	taiji_list_remove_safe(&server->seat_request_set_selection.link);
	taiji_list_remove_safe(&server->wallpaper_layout_change.link);
	taiji_list_remove_safe(&server->background_layout_change.link);
	taiji_list_remove_safe(&server->osd_layout_change.link);

	if (server->scene != NULL) {
		wlr_scene_node_destroy(&server->scene->tree.node);
		server->scene = NULL;
		server->background_rect = NULL;
	}
	if (server->cursor_mgr != NULL) {
		wlr_xcursor_manager_destroy(server->cursor_mgr);
		server->cursor_mgr = NULL;
	}
	if (server->cursor != NULL) {
		wlr_cursor_destroy(server->cursor);
		server->cursor = NULL;
	}
	if (server->allocator != NULL) {
		wlr_allocator_destroy(server->allocator);
		server->allocator = NULL;
	}
	if (server->renderer != NULL) {
		wlr_renderer_destroy(server->renderer);
		server->renderer = NULL;
	}
	if (server->backend != NULL) {
		wlr_backend_destroy(server->backend);
		server->backend = NULL;
	}
	if (server->wl_display != NULL) {
		wl_display_destroy(server->wl_display);
		server->wl_display = NULL;
	}
}

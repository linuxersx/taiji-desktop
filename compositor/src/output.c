#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <wlr/backend.h>
#include <wlr/backend/drm.h>
#include <xf86drmMode.h>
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

/* Publish the panel refresh (mHz) for the layer clients: their "auto" frame
 * pacing follows the real output instead of assuming 120 Hz. */
static int g_refresh_published_mhz = -1;

static void publish_output_refresh(struct wlr_output *output) {
	if (output == NULL) {
		return;
	}
	if (output->refresh == g_refresh_published_mhz) {
		return;
	}
	const char *rt = getenv("XDG_RUNTIME_DIR");
	if (rt == NULL || *rt == '\0') {
		return;
	}
	char dir[512], path[600], tmp[620];
	snprintf(dir, sizeof(dir), "%s/taiji", rt);
	mkdir(dir, 0700);
	snprintf(path, sizeof(path), "%s/refresh_live", dir);
	snprintf(tmp, sizeof(tmp), "%s/.refresh_live.XXXXXX", dir);
	int fd = mkstemp(tmp);
	if (fd < 0) {
		return;
	}
	char buf[64];
	int n = snprintf(buf, sizeof(buf), "%d\n", (int)output->refresh);
	int eff_w = output->width, eff_h = output->height;
	wlr_output_effective_resolution(output, &eff_w, &eff_h);
	char buf2[96];
	int n2 = snprintf(buf2, sizeof(buf2), "%d %d %d\n",
		eff_w, eff_h, (int)output->refresh);
	if (n > 0 && n2 > 0 && write(fd, buf2, (size_t)n2) == n2) {
		close(fd);
		char path2[620];
		snprintf(path2, sizeof(path2), "%s/output_live", dir);
		rename(tmp, path2);
		/* Keep the legacy refresh-only marker for older readers. */
		char tmp2[640];
		snprintf(tmp2, sizeof(tmp2), "%s/.refresh_live.XXXXXX", dir);
		int fd2 = mkstemp(tmp2);
		if (fd2 >= 0) {
			if (write(fd2, buf, (size_t)n) == n) {
				close(fd2);
				rename(tmp2, path);
			} else {
				close(fd2);
				unlink(tmp2);
			}
		}
		g_refresh_published_mhz = output->refresh;
	} else {
		close(fd);
		unlink(tmp);
	}
}

static void output_commit(struct wl_listener *listener, void *data) {
	(void)data;
	struct taiji_output *output =
		wl_container_of(listener, output, commit);
	publish_output_refresh(output->wlr_output);
}

static void output_frame(struct wl_listener *listener, void *data) {
	struct taiji_output *output = wl_container_of(listener, output, frame);
	struct taiji_server *server = output->server;

	struct wlr_scene_output *scene_output =
		wlr_scene_get_scene_output(server->scene, output->wlr_output);
	if (scene_output == NULL) {
		return;
	}

	if (server->output_power_pause) {
		/* A power change was requested: stop queueing page flips so the last
		 * one can retire, then the deferred timer performs the commit. */
		struct timespec now_pause;
		clock_gettime(CLOCK_MONOTONIC, &now_pause);
		wlr_scene_output_send_frame_done(scene_output, &now_pause);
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
	output->commit.notify = output_commit;
	wl_signal_add(&wlr_output->events.commit, &output->commit);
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
	publish_output_refresh(wlr_output);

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

static char g_backlight_dir[512];
static int g_backlight_saved = -1;

static bool backlight_probe(void) {
	if (g_backlight_dir[0] != '\0') {
		return true;
	}
	const char *base = getenv("TAIJI_BACKLIGHT_DIR");
	if (base == NULL || *base == '\0') {
		base = "/sys/class/backlight";
	}
	DIR *dir = opendir(base);
	if (dir == NULL) {
		return false;
	}
	struct dirent *ent;
	while ((ent = readdir(dir)) != NULL) {
		if (ent->d_name[0] == '.') {
			continue;
		}
		char path[640];
		snprintf(path, sizeof(path), "%s/%s/brightness", base, ent->d_name);
		if (access(path, F_OK) == 0) {
			snprintf(g_backlight_dir, sizeof(g_backlight_dir), "%s/%s",
				base, ent->d_name);
			break;
		}
	}
	closedir(dir);
	return g_backlight_dir[0] != '\0';
}

static bool write_text(const char *path, const char *text) {
	int fd = open(path, O_WRONLY | O_CLOEXEC);
	if (fd < 0) {
		return false;
	}
	ssize_t n = write(fd, text, strlen(text));
	close(fd);
	return n == (ssize_t)strlen(text);
}

/* Turn the panel backlight off before the (slow) DPMS commit: the screen goes
 * dark immediately even though the CRTC disable takes ~0.5 s.  Prefer
 * bl_power, fall back to brightness=0 where the HAL only exposes brightness. */
void taiji_output_backlight_off(void) {
	if (!backlight_probe()) {
		return;
	}
	char path[640];
	snprintf(path, sizeof(path), "%s/bl_power", g_backlight_dir);
	if (write_text(path, "4\n")) {
		return;
	}
	snprintf(path, sizeof(path), "%s/brightness", g_backlight_dir);
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	if (fd < 0) {
		return;
	}
	char buf[32] = {0};
	ssize_t n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	if (n <= 0) {
		return;
	}
	int value = atoi(buf);
	if (value <= 0) {
		return;
	}
	g_backlight_saved = value;
	write_text(path, "0\n");
}

void taiji_output_backlight_on(void) {
	if (!backlight_probe()) {
		return;
	}
	char path[640];
	snprintf(path, sizeof(path), "%s/bl_power", g_backlight_dir);
	if (write_text(path, "0\n")) {
		return;
	}
	if (g_backlight_saved < 0) {
		return;
	}
	snprintf(path, sizeof(path), "%s/brightness", g_backlight_dir);
	char buf[32];
	snprintf(buf, sizeof(buf), "%d\n", g_backlight_saved);
	write_text(path, buf);
	g_backlight_saved = -1;
}

bool taiji_output_set_power(struct taiji_server *server, bool on,
		char *err, size_t err_size) {
	if (server == NULL || wl_list_empty(&server->outputs)) {
		if (err != NULL && err_size > 0) {
			snprintf(err, err_size, "no-output");
		}
		return false;
	}
	struct taiji_output *out =
		wl_container_of(server->outputs.next, out, link);
	struct wlr_output *output = out->wlr_output;
	if (output == NULL) {
		if (err != NULL && err_size > 0) {
			snprintf(err, err_size, "no-output");
		}
		return false;
	}

	/* Idempotent: off/off and on/on are success. */
	if (output->enabled == on) {
		return true;
	}

	struct wlr_output_state state;
	wlr_output_state_init(&state);
	if (on) {
		wlr_output_state_set_enabled(&state, true);
		struct wlr_output_mode *mode =
			out->power_mode != NULL ? out->power_mode : output->current_mode;
		if (mode == NULL) {
			mode = wlr_output_preferred_mode(output);
		}
		if (mode != NULL) {
			wlr_output_state_set_mode(&state, mode);
		}
	} else {
		out->power_mode = output->current_mode;
		wlr_output_state_set_enabled(&state, false);
	}
	if (!wlr_output_commit_state(output, &state)) {
		wlr_output_state_finish(&state);
		if (!on) {
			taiji_output_backlight_on();
		}
		if (err != NULL && err_size > 0) {
			snprintf(err, err_size, "commit-failed");
		}
		wlr_log(WLR_ERROR, "taiji: output power %s failed (%s)",
			on ? "on" : "off", output->name);
		return false;
	}
	wlr_output_state_finish(&state);

	if (on) {
		taiji_output_backlight_on();
		struct wlr_scene_output *scene_output =
			wlr_scene_get_scene_output(server->scene, output);
		if (scene_output != NULL) {
			wlr_damage_ring_add_whole(&scene_output->damage_ring);
		}
		taiji_blur_mark_force(server, output);
	}
	wlr_log(WLR_INFO, "taiji: output power %s (%s)",
		on ? "on" : "off", output->name);
	return true;
}

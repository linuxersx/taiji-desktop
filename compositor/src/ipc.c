#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/un.h>
#include <unistd.h>

#include <wayland-server-core.h>
#include <wayland-server.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/log.h>

#include "taiji-compositor/ipc.h"
#include "taiji-compositor/osd.h"
#include "taiji-compositor/output.h"
#include "taiji-compositor/server.h"
#include "taiji-compositor/view.h"
#include "taiji-compositor/xwayland.h"

static void json_escape(char *out, size_t out_size, const char *in) {
	size_t j = 0;
	if (in == NULL) {
		in = "";
	}
	for (size_t i = 0; in[i] != '\0' && j + 2 < out_size; i++) {
		unsigned char c = (unsigned char)in[i];
		if (c == '"' || c == '\\') {
			out[j++] = '\\';
			out[j++] = (char)c;
		} else if (c < 0x20) {
			if (j + 6 >= out_size) {
				break;
			}
			j += (size_t)snprintf(out + j, out_size - j, "\\u%04x", c);
		} else {
			out[j++] = (char)c;
		}
	}
	out[j] = '\0';
}

static struct taiji_view *find_view(struct taiji_server *server,
		const char *target) {
	if (target == NULL || target[0] == '\0') {
		return taiji_focused_view(server);
	}
	char *end = NULL;
	long pid = strtol(target, &end, 10);
	bool numeric = end != NULL && *end == '\0' && pid > 0;

	struct taiji_view *view;
	wl_list_for_each(view, &server->views, link) {
		if (!view->mapped) {
			continue;
		}
		if (numeric && view->pid == (pid_t)pid) {
			return view;
		}
		if (!numeric) {
			const char *app_id = view->xdg_toplevel->app_id;
			const char *title = view->xdg_toplevel->title;
			if ((app_id != NULL && strstr(app_id, target) != NULL) ||
					(title != NULL && strstr(title, target) != NULL)) {
				return view;
			}
		}
	}
	return NULL;
}

static void view_rect(struct taiji_view *view, int *x, int *y,
		int *width, int *height) {
	struct wlr_box box = {0};
	struct wlr_box *geo = &view->xdg_toplevel->base->geometry;
	int lx = 0, ly = 0;
	if (wlr_scene_node_coords(&view->scene_tree->node, &lx, &ly)) {
		*x = lx;
		*y = ly;
	} else {
		*x = view->scene_tree->node.x;
		*y = view->scene_tree->node.y;
	}
	if (view->fullscreen &&
			!wl_list_empty(&view->server->outputs)) {
		struct taiji_output *output = wl_container_of(
			view->server->outputs.next, output, link);
		wlr_output_layout_get_box(view->server->output_layout,
			output->wlr_output, &box);
		*width = box.width;
		*height = box.height;
	} else {
		*width = geo->width > 0 ? geo->width :
			(int)view->saved_width;
		*height = geo->height > 0 ? geo->height :
			(int)view->saved_height;
	}
}

static void x11_view_rect(struct taiji_x11_view *view, int *x, int *y,
		int *width, int *height) {
	int lx = 0, ly = 0;
	if (wlr_scene_node_coords(&view->scene_tree->node, &lx, &ly)) {
		*x = lx;
		*y = ly;
	} else {
		*x = view->scene_tree->node.x;
		*y = view->scene_tree->node.y;
	}
	if (view->fullscreen && !wl_list_empty(&view->server->outputs)) {
		struct taiji_output *output = wl_container_of(
			view->server->outputs.next, output, link);
		struct wlr_box box = {0};
		wlr_output_layout_get_box(view->server->output_layout,
			output->wlr_output, &box);
		*width = box.width;
		*height = box.height;
	} else {
		*width = view->xsurface->width;
		*height = view->xsurface->height;
	}
}

static struct taiji_x11_view *focused_x11(struct taiji_server *server) {
	return taiji_x11_view_from_surface(
		server->seat->keyboard_state.focused_surface);
}

static size_t append_windows_json(struct taiji_server *server, char *out,
		size_t out_size) {
	struct taiji_view *focused_view = taiji_focused_view(server);
	size_t used = 0;
	used += (size_t)snprintf(out + used, out_size - used, "\"nodes\":[");
	bool first = true;
	struct taiji_view *view;
	wl_list_for_each(view, &server->views, link) {
		if (!view->mapped) {
			continue;
		}
		int x, y, width, height;
		view_rect(view, &x, &y, &width, &height);
		char app_id[256], title[512];
		json_escape(app_id, sizeof(app_id), view->xdg_toplevel->app_id);
		json_escape(title, sizeof(title), view->xdg_toplevel->title);
		used += (size_t)snprintf(out + used, out_size - used,
			"%s{\"id\":%d,\"pid\":%d,\"app_id\":\"%s\",\"name\":\"%s\","
			"\"type\":\"con\",\"focused\":%s,\"visible\":%s,"
			"\"workspace\":\"%s\",\"fullscreen\":%s,"
			"\"rect\":{\"x\":%d,\"y\":%d,\"width\":%d,\"height\":%d}}",
			first ? "" : ",", (int)view->pid, (int)view->pid,
			app_id, title,
			view == focused_view ? "true" : "false",
			view->workspace == server->active_workspace ? "true" : "false",
			taiji_workspace_name(view->workspace),
			view->fullscreen ? "true" : "false",
			x, y, width, height);
		first = false;
		if (used >= out_size) {
			break;
		}
	}
	struct taiji_x11_view *xv;
	struct taiji_x11_view *focused_xv = focused_x11(server);
	wl_list_for_each(xv, &server->x11_views, link) {
		if (!xv->mapped) {
			continue;
		}
		int x, y, width, height;
		x11_view_rect(xv, &x, &y, &width, &height);
		char class_name[256], title[512];
		json_escape(class_name, sizeof(class_name), xv->xsurface->class);
		json_escape(title, sizeof(title), xv->xsurface->title);
		used += (size_t)snprintf(out + used, out_size - used,
			"%s{\"id\":%d,\"pid\":%d,\"app_id\":\"%s\",\"name\":\"%s\","
			"\"type\":\"con\",\"focused\":%s,\"visible\":%s,"
			"\"workspace\":\"%s\",\"fullscreen\":%s,\"x11\":true,"
			"\"rect\":{\"x\":%d,\"y\":%d,\"width\":%d,\"height\":%d}}",
			first ? "" : ",", (int)xv->pid, (int)xv->pid, class_name, title,
			xv == focused_xv ? "true" : "false",
			xv->workspace == server->active_workspace ? "true" : "false",
			taiji_workspace_name(xv->workspace),
			xv->fullscreen ? "true" : "false",
			x, y, width, height);
		first = false;
		if (used >= out_size) {
			break;
		}
	}
	used += (size_t)snprintf(out + used, out_size - used, "]");
	return used;
}

static size_t get_tree_json(struct taiji_server *server, char *out,
		size_t out_size) {
	size_t used = 0;
	used += (size_t)snprintf(out + used, out_size - used,
		"{\"type\":\"root\",\"name\":\"root\",\"workspace\":\"%s\",",
		taiji_workspace_name(server->active_workspace));
	used += append_windows_json(server, out + used, out_size - used);
	used += (size_t)snprintf(out + used, out_size - used, "}\n");
	return used;
}

static size_t get_outputs_json(struct taiji_server *server, char *out,
		size_t out_size) {
	size_t used = 0;
	used += (size_t)snprintf(out + used, out_size - used, "[");
	bool first = true;
	struct taiji_output *output;
	wl_list_for_each(output, &server->outputs, link) {
		struct wlr_box box = {0};
		wlr_output_layout_get_box(server->output_layout,
			output->wlr_output, &box);
		used += (size_t)snprintf(out + used, out_size - used,
			"%s{\"name\":\"%s\",\"focused\":true,\"scale\":%.4f,"
			"\"rect\":{\"x\":%d,\"y\":%d,\"width\":%d,\"height\":%d}}",
			first ? "" : ",", output->wlr_output->name,
			output->wlr_output->scale, box.x, box.y, box.width, box.height);
		first = false;
		if (used >= out_size) {
			break;
		}
	}
	used += (size_t)snprintf(out + used, out_size - used, "]\n");
	return used;
}

static size_t query_focused(struct taiji_server *server, char *out,
		size_t out_size) {
	struct taiji_view *view = taiji_focused_view(server);
	struct taiji_x11_view *xv = view == NULL ? focused_x11(server) : NULL;
	if (view == NULL && xv == NULL) {
		return (size_t)snprintf(out, out_size,
			"ok focused=none workspace=%s scale=%.4f\n",
			taiji_workspace_name(server->active_workspace),
			server->output_scale);
	}
	if (xv != NULL) {
		int x, y, width, height;
		x11_view_rect(xv, &x, &y, &width, &height);
		char class_name[256], title[512];
		json_escape(class_name, sizeof(class_name), xv->xsurface->class);
		json_escape(title, sizeof(title), xv->xsurface->title);
		return (size_t)snprintf(out, out_size,
			"ok focused=1 app_id=%s title=\"%s\" pid=%d workspace=%s "
			"x=%d y=%d width=%d height=%d fullscreen=%d x11=1\n",
			class_name, title, (int)xv->pid,
			taiji_workspace_name(xv->workspace), x, y, width, height,
			xv->fullscreen);
	}
	int x, y, width, height;
	view_rect(view, &x, &y, &width, &height);
	char app_id[256], title[512];
	json_escape(app_id, sizeof(app_id), view->xdg_toplevel->app_id);
	json_escape(title, sizeof(title), view->xdg_toplevel->title);
	return (size_t)snprintf(out, out_size,
		"ok focused=1 app_id=%s title=\"%s\" pid=%d workspace=%s "
		"x=%d y=%d width=%d height=%d fullscreen=%d\n",
		app_id, title, (int)view->pid,
		taiji_workspace_name(view->workspace), x, y, width, height,
		view->fullscreen);
}

static void handle_command(struct taiji_server *server, char *line,
		char *out, size_t out_size, int client, bool *deferred) {
	*deferred = false;
	char *save = NULL;
	char *cmd = strtok_r(line, " \t\r\n", &save);
	if (cmd == NULL) {
		snprintf(out, out_size, "error empty\n");
		return;
	}

	if (strcmp(cmd, "ping") == 0) {
		snprintf(out, out_size, "ok pong\n");
	} else if (strcmp(cmd, "workspace") == 0) {
		char *name = strtok_r(NULL, " \t\r\n", &save);
		int ws = taiji_workspace_from_name(name);
		if (ws < 0) {
			snprintf(out, out_size, "error unknown-workspace\n");
			return;
		}
		taiji_workspace_switch(server, (enum taiji_workspace)ws);
		snprintf(out, out_size, "ok workspace=%s\n",
			taiji_workspace_name((enum taiji_workspace)ws));
	} else if (strcmp(cmd, "focus") == 0) {
		char *target = strtok_r(NULL, " \t\r\n", &save);
		if (target != NULL && strcmp(target, "next") == 0) {
			taiji_focus_next(server);
			snprintf(out, out_size, "ok\n");
			return;
		}
		struct taiji_view *view = find_view(server, target);
		struct taiji_x11_view *xv = view == NULL ?
			taiji_x11_find_view(server, target) : NULL;
		if (view == NULL && xv == NULL) {
			snprintf(out, out_size, "error no-such-window\n");
			return;
		}
		if (view != NULL) {
			if (view->workspace != server->active_workspace) {
				taiji_workspace_switch(server, view->workspace);
			}
			taiji_focus_view(view);
			snprintf(out, out_size, "ok app_id=%s pid=%d\n",
				view->xdg_toplevel->app_id != NULL ?
				view->xdg_toplevel->app_id : "?", (int)view->pid);
		} else {
			if (xv->workspace != server->active_workspace) {
				taiji_workspace_switch(server, xv->workspace);
			}
			taiji_x11_focus(xv);
			snprintf(out, out_size, "ok app_id=%s pid=%d x11=1\n",
				xv->xsurface->class != NULL ? xv->xsurface->class : "?",
				(int)xv->pid);
		}
	} else if (strcmp(cmd, "fullscreen") == 0) {
		char *which = strtok_r(NULL, " \t\r\n", &save);
		char *state = strtok_r(NULL, " \t\r\n", &save);
		struct taiji_view *view = (which != NULL &&
			strcmp(which, "focused") != 0) ?
			find_view(server, which) : taiji_focused_view(server);
		struct taiji_x11_view *xv = NULL;
		if (view == NULL) {
			xv = (which != NULL && strcmp(which, "focused") != 0) ?
				taiji_x11_find_view(server, which) : focused_x11(server);
		}
		if (view == NULL && xv == NULL) {
			snprintf(out, out_size, "error no-focused-window\n");
			return;
		}
		bool on = state == NULL || strcmp(state, "on") == 0 ||
			strcmp(state, "true") == 0;
		if (view != NULL) {
			taiji_view_set_fullscreen(view, on);
		} else {
			xv->fullscreen = on;
			wlr_xwayland_surface_set_fullscreen(xv->xsurface, on);
			taiji_x11_views_apply_geometry(server);
			if (!on) {
				wlr_xwayland_surface_configure(xv->xsurface, 64, 48, 720, 460);
			}
		}
		snprintf(out, out_size, "ok fullscreen=%d\n", on);
	} else if (strcmp(cmd, "set-output-transform") == 0) {
		char *value = strtok_r(NULL, " \t\r\n", &save);
		if (value == NULL) {
			snprintf(out, out_size, "error missing-transform\n");
			return;
		}
		int transform = -1;
		if (strcmp(value, "normal") == 0 || strcmp(value, "0") == 0) {
			transform = WL_OUTPUT_TRANSFORM_NORMAL;
		} else if (strcmp(value, "left") == 0 || strcmp(value, "90") == 0) {
			transform = WL_OUTPUT_TRANSFORM_90;
		} else if (strcmp(value, "upside-down") == 0 ||
				strcmp(value, "180") == 0) {
			transform = WL_OUTPUT_TRANSFORM_180;
		} else if (strcmp(value, "right") == 0 ||
				strcmp(value, "270") == 0) {
			transform = WL_OUTPUT_TRANSFORM_270;
		} else if (strcmp(value, "auto") != 0) {
			snprintf(out, out_size, "error invalid-transform\n");
			return;
		}
		taiji_server_set_output_transform(server, transform);
		snprintf(out, out_size, "ok transform=%s\n", value);
	} else if (strcmp(cmd, "set-output-scale") == 0) {
		char *value = strtok_r(NULL, " \t\r\n", &save);
		if (value == NULL) {
			snprintf(out, out_size, "error missing-scale\n");
			return;
		}
		char *end = NULL;
		double scale = strtod(value, &end);
		if (end == value || scale <= 0.0) {
			snprintf(out, out_size, "error invalid-scale\n");
			return;
		}
		taiji_server_set_output_scale(server, scale);
		snprintf(out, out_size, "ok scale=%.2f\n", scale);
	} else if (strcmp(cmd, "set-output-power") == 0) {
		char *value = strtok_r(NULL, " \t\r\n", &save);
		if (value == NULL) {
			snprintf(out, out_size, "error missing-power\n");
			return;
		}
		bool on = false;
		if (strcmp(value, "off") == 0) {
			on = false;
		} else if (strcmp(value, "on") == 0) {
			on = true;
		} else {
			snprintf(out, out_size, "error invalid-power\n");
			return;
		}
		if (server->output_power_pending) {
			snprintf(out, out_size, "error busy\n");
			return;
		}
		if (wl_list_empty(&server->outputs)) {
			snprintf(out, out_size, "error no-output\n");
			return;
		}
		/* Do not commit from the IPC callback: a DRM modeset waits for the
		 * pending page flip, whose completion needs this event loop.  Stop
		 * queueing frames and let the timer commit once the last flip has
		 * retired, then answer the client. */
		server->output_power_pending = true;
		server->output_power_on = on;
		server->output_power_client = client;
		server->output_power_pause = true;
		if (!on) {
			/* Darken immediately; the CRTC disable takes ~0.5 s. */
			taiji_output_backlight_off();
		}
		if (server->output_power_timer != NULL) {
			wl_event_source_timer_update(server->output_power_timer, 60);
		}
		*deferred = true;
	} else if (strcmp(cmd, "query") == 0) {
		char *what = strtok_r(NULL, " \t\r\n", &save);
		if (what != NULL && strcmp(what, "focused") == 0) {
			query_focused(server, out, out_size);
		} else if (what != NULL && strcmp(what, "windows") == 0) {
			get_tree_json(server, out, out_size);
		} else {

			snprintf(out, out_size, "error usage: query focused|windows\n");
		}
	} else if (strcmp(cmd, "get_tree") == 0) {
		get_tree_json(server, out, out_size);
	} else if (strcmp(cmd, "get_outputs") == 0) {
		get_outputs_json(server, out, out_size);
	} else if (strcmp(cmd, "osd") == 0) {
		char *kind = strtok_r(NULL, " \t\r\n", &save);
		if (kind != NULL && strcmp(kind, "hide") == 0) {
			taiji_osd_hide(server);
			snprintf(out, out_size, "ok osd=hidden\n");
			return;
		}
		int percent = 50;
		int muted = 0;
		char *value = strtok_r(NULL, " \t\r\n", &save);
		if (value != NULL) {
			percent = atoi(value);
		}
		char *mute = strtok_r(NULL, " \t\r\n", &save);
		if (mute != NULL) {
			muted = atoi(mute);
		}
		bool brightness = kind != NULL && strcmp(kind, "brightness") == 0;
		taiji_osd_show(server, percent, brightness, muted != 0);
		snprintf(out, out_size, "ok osd=%s percent=%d\n",
			brightness ? "brightness" : "volume", percent);
	} else if (strcmp(cmd, "workspaces") == 0) {
		snprintf(out, out_size, "ok active=%s workspaces=taiji,app,taiji-transition\n",
			taiji_workspace_name(server->active_workspace));
	} else {
		snprintf(out, out_size, "error unknown-command\n");
	}
}

static int handle_ipc_accept(int fd, uint32_t mask, void *data) {
	struct taiji_server *server = data;
	(void)mask;

	int client = accept4(fd, NULL, NULL, SOCK_CLOEXEC);
	if (client < 0) {
		return 0;
	}
	struct timeval timeout = { .tv_sec = 2, .tv_usec = 0 };
	setsockopt(client, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof(timeout));

	char line[1024] = {0};
	ssize_t n = recv(client, line, sizeof(line) - 1, 0);
	if (n > 0) {
		char reply[8192];
		bool deferred = false;
		handle_command(server, line, reply, sizeof(reply), client, &deferred);
		if (deferred) {
			/* The output-power timer writes the reply and closes it. */
			return 0;
		}
		size_t len = strlen(reply);
		size_t off = 0;
		while (off < len) {
			ssize_t written = write(client, reply + off, len - off);
			if (written <= 0) {
				break;
			}
			off += (size_t)written;
		}
	}
	close(client);
	return 0;
}

void taiji_ipc_finish_output_power(struct taiji_server *server, bool ok,
		const char *err) {
	int client = server->output_power_client;
	bool on = server->output_power_on;
	server->output_power_client = -1;
	server->output_power_pending = false;
	if (client < 0) {
		return;
	}
	char reply[160];
	if (ok) {
		snprintf(reply, sizeof(reply), "ok output-power=%s\n",
			on ? "on" : "off");
	} else {
		snprintf(reply, sizeof(reply), "error %s\n",
			err != NULL && err[0] != '\0' ? err : "output-power-failed");
	}
	size_t len = strlen(reply), off = 0;
	while (off < len) {
		ssize_t written = write(client, reply + off, len - off);
		if (written <= 0) {
			break;
		}
		off += (size_t)written;
	}
	close(client);

	if (on) {
		/* Resume the normal frame path and repaint everything. */
		server->output_power_pause = false;
		if (!wl_list_empty(&server->outputs)) {
			struct taiji_output *out =
				wl_container_of(server->outputs.next, out, link);
			struct wlr_scene_output *scene_output =
				wlr_scene_get_scene_output(server->scene, out->wlr_output);
			if (scene_output != NULL) {
				wlr_damage_ring_add_whole(&scene_output->damage_ring);
			}
			if (out->wlr_output != NULL) {
				wlr_output_schedule_frame(out->wlr_output);
			}
		}
	}
}

static int output_power_timer_cb(void *data) {
	struct taiji_server *server = data;
	if (!server->output_power_pending) {
		return 0;
	}
	bool on = server->output_power_on;
	char err[128] = {0};
	bool ok = taiji_output_set_power(server, on, err, sizeof(err));
	server->output_power_pause = !on && ok;
	taiji_ipc_finish_output_power(server, ok, err);
	return 0;
}

bool taiji_ipc_init(struct taiji_server *server) {
	unlink(server->ipc_path);
	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0) {
		wlr_log_errno(WLR_ERROR, "IPC socket");
		return false;
	}
	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", server->ipc_path);
	if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0 || listen(fd, 16) != 0) {
		wlr_log_errno(WLR_ERROR, "bind/listen IPC %s", server->ipc_path);
		close(fd);
		return false;
	}
	chmod(server->ipc_path, 0600);

	server->output_power_client = -1;
	server->output_power_pending = false;
	server->output_power_pause = false;
	server->output_power_timer = wl_event_loop_add_timer(
		wl_display_get_event_loop(server->wl_display),
		output_power_timer_cb, server);

	server->ipc_fd = fd;
	server->ipc_source = wl_event_loop_add_fd(
		wl_display_get_event_loop(server->wl_display), fd,
		WL_EVENT_READABLE, handle_ipc_accept, server);
	if (server->ipc_source == NULL) {
		close(fd);
		server->ipc_fd = -1;
		unlink(server->ipc_path);
		return false;
	}
	wlr_log(WLR_INFO, "control socket: %s", server->ipc_path);
	return true;
}

void taiji_ipc_fini(struct taiji_server *server) {
	if (server->ipc_source != NULL) {
		wl_event_source_remove(server->ipc_source);
		server->ipc_source = NULL;
	}
	if (server->ipc_fd >= 0) {
		close(server->ipc_fd);
		server->ipc_fd = -1;
	}
	if (server->ipc_path[0] != '\0') {
		unlink(server->ipc_path);
	}
}

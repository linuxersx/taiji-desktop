#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <fcntl.h>
#include <math.h>
#include <poll.h>
#include <stdarg.h>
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
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/log.h>

#include "taiji-compositor/blur.h"
#include "taiji-compositor/ipc.h"
#include "taiji-compositor/osd.h"
#include "taiji-compositor/output.h"
#include "taiji-compositor/server.h"
#include "taiji-compositor/thumbnail.h"
#include "taiji-compositor/view.h"
#include "taiji-compositor/xwayland.h"

#define IPC_MAX_LINE 1024
#define IPC_CLIENT_TIMEOUT_MS 2000
#define IPC_WRITE_POLL_MS 20

static bool buf_append(char *out, size_t out_size, size_t *used,
		const char *fmt, ...) __attribute__((format(printf, 4, 5)));

static bool buf_append(char *out, size_t out_size, size_t *used,
		const char *fmt, ...) {
	if (out == NULL || out_size == 0 || used == NULL || *used >= out_size) {
		return false;
	}
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(out + *used, out_size - *used, fmt, ap);
	va_end(ap);
	if (n < 0) {
		out[*used] = '\0';
		return false;
	}
	if ((size_t)n >= out_size - *used) {
		*used = out_size - 1;
		out[*used] = '\0';
		return false;
	}
	*used += (size_t)n;
	return true;
}

static bool ipc_write_all(int fd, const char *data, size_t len) {
	if (fd < 0 || data == NULL) {
		return false;
	}
	size_t off = 0;
	int retries = 0;
	while (off < len) {
		ssize_t n = send(fd, data + off, len - off,
			MSG_NOSIGNAL | MSG_DONTWAIT);
		if (n > 0) {
			off += (size_t)n;
			continue;
		}
		if (n < 0 && errno == EINTR) {
			continue;
		}
		if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
			if (++retries > 5) {
				return false;
			}
			struct pollfd pfd = { .fd = fd, .events = POLLOUT };
			int pr = poll(&pfd, 1, IPC_WRITE_POLL_MS);
			if (pr < 0 && errno == EINTR) {
				retries--;
				continue;
			}
			if (pr <= 0) {
				return false;
			}
			continue;
		}
		return false;
	}
	return true;
}

static void ipc_write_close(int client, const char *reply) {
	if (client < 0) {
		return;
	}
	if (reply != NULL) {
		ipc_write_all(client, reply, strlen(reply));
	}
	close(client);
}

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
	if ((view->fullscreen || view->fill_output) &&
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
	if (!buf_append(out, out_size, &used, "\"nodes\":[")) {
		return used;
	}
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
		char node[2048];
		int n = snprintf(node, sizeof(node),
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
		if (n < 0 || (size_t)n >= sizeof(node)) {
			break;
		}
		if (!buf_append(out, out_size, &used, "%s", node)) {
			break;
		}
		first = false;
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
		char node[2048];
		int n = snprintf(node, sizeof(node),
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
		if (n < 0 || (size_t)n >= sizeof(node)) {
			break;
		}
		if (!buf_append(out, out_size, &used, "%s", node)) {
			break;
		}
		first = false;
	}
	buf_append(out, out_size, &used, "]");
	return used;
}

static size_t get_tree_json(struct taiji_server *server, char *out,
		size_t out_size) {
	size_t used = 0;
	if (!buf_append(out, out_size, &used,
			"{\"type\":\"root\",\"name\":\"root\",\"workspace\":\"%s\",",
			taiji_workspace_name(server->active_workspace))) {
		return used;
	}
	used += append_windows_json(server, out + used, out_size - used);
	if (used < out_size) {
		buf_append(out, out_size, &used, "}\n");
	}
	return used;
}

static size_t get_outputs_json(struct taiji_server *server, char *out,
		size_t out_size) {
	size_t used = 0;
	if (!buf_append(out, out_size, &used, "[")) {
		return used;
	}
	bool first = true;
	struct taiji_output *output;
	wl_list_for_each(output, &server->outputs, link) {
		struct wlr_box box = {0};
		wlr_output_layout_get_box(server->output_layout,
			output->wlr_output, &box);
		char node[512];
		int n = snprintf(node, sizeof(node),
			"%s{\"name\":\"%s\",\"focused\":true,\"scale\":%.4f,"
			"\"rect\":{\"x\":%d,\"y\":%d,\"width\":%d,\"height\":%d}}",
			first ? "" : ",", output->wlr_output->name,
			output->wlr_output->scale, box.x, box.y, box.width, box.height);
		if (n < 0 || (size_t)n >= sizeof(node)) {
			break;
		}
		if (!buf_append(out, out_size, &used, "%s", node)) {
			break;
		}
		first = false;
	}
	buf_append(out, out_size, &used, "]\n");
	return used;
}

static size_t get_output_refresh_modes(struct taiji_server *server,
		char *out, size_t out_size) {
	if (wl_list_empty(&server->outputs)) {
		return (size_t)snprintf(out, out_size, "error no-output\n");
	}
	struct taiji_output *outp =
		wl_container_of(server->outputs.next, outp, link);
	struct wlr_output *o = outp->wlr_output;
	int rates[32];
	int nr = 0;
	int cur_w = 0, cur_h = 0;
	struct wlr_output_mode *cm = o->current_mode;
	if (cm == NULL) cm = wlr_output_preferred_mode(o);
	if (cm != NULL) {
		cur_w = cm->width;
		cur_h = cm->height;
	}
	struct wlr_output_mode *m;
	wl_list_for_each(m, &o->modes, link) {
		if (m->refresh <= 0) continue;
		if (cur_w > 0 && (m->width != cur_w || m->height != cur_h))
			continue;
		int hz = (m->refresh + 500) / 1000;
		if (hz <= 0) continue;
		bool dup = false;
		for (int i = 0; i < nr; i++)
			if (rates[i] == hz) { dup = true; break; }
		if (!dup && nr < 32) rates[nr++] = hz;
	}
	if (nr == 0 && o->refresh > 0) {
		int hz = (o->refresh + 500) / 1000;
		if (hz > 0) rates[nr++] = hz;
	}
	for (int i = 1; i < nr; i++) {
		int v = rates[i], j = i - 1;
		while (j >= 0 && rates[j] > v) {
			rates[j + 1] = rates[j];
			j--;
		}
		rates[j + 1] = v;
	}
	int cur = o->refresh > 0 ? (o->refresh + 500) / 1000 : 0;
	size_t used = (size_t)snprintf(out, out_size, "ok current=%d modes=", cur);
	for (int i = 0; i < nr && used < out_size; i++)
		used += (size_t)snprintf(out + used, out_size - used, "%s%d",
			i ? "," : "", rates[i]);
	if (used < out_size)
		used += (size_t)snprintf(out + used, out_size - used, "\n");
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
	} else if (strcmp(cmd, "view-seq") == 0) {
		char *name = strtok_r(NULL, " \t\r\n", &save);
		int ws = taiji_workspace_from_name(name != NULL ? name : "taiji");
		if (ws < 0) {
			snprintf(out, out_size, "error unknown-workspace\n");
			return;
		}
		uint64_t seq = taiji_workspace_latest_seq(server,
			(enum taiji_workspace)ws);
		snprintf(out, out_size, "ok seq=%llu\n",
			(unsigned long long)seq);
	} else if (strcmp(cmd, "workspace-when-committed") == 0) {
		char *name = strtok_r(NULL, " \t\r\n", &save);
		char *seq_arg = strtok_r(NULL, " \t\r\n", &save);
		int ws = taiji_workspace_from_name(name);
		if (ws < 0) {
			snprintf(out, out_size, "error unknown-workspace\n");
			return;
		}
		uint64_t min_seq = 0;
		if (seq_arg != NULL) {
			char *end = NULL;
			unsigned long long v = strtoull(seq_arg, &end, 10);
			if (end != seq_arg && (end == NULL || *end == '\0'))
				min_seq = (uint64_t)v;
		}
		if (server->deferred_ws_pending || server->output_power_pending) {
			snprintf(out, out_size, "error busy\n");
			return;
		}
		if (server->deferred_ws_timer == NULL) {
			snprintf(out, out_size, "error unavailable\n");
			return;
		}
		uint64_t cur = taiji_workspace_latest_seq(server,
			(enum taiji_workspace)ws);
		if (min_seq == 0 || cur > min_seq) {
			taiji_workspace_switch(server, (enum taiji_workspace)ws);
			snprintf(out, out_size, "ok workspace=%s immediate=1\n",
				taiji_workspace_name((enum taiji_workspace)ws));
			return;
		}
		server->deferred_ws_pending = true;
		server->deferred_ws_kind = 0;
		server->deferred_ws = (enum taiji_workspace)ws;
		server->deferred_ws_min_seq = min_seq;
		server->deferred_ws_client = client;
		if (server->deferred_ws_timer != NULL)
			wl_event_source_timer_update(server->deferred_ws_timer, 500);
		*deferred = true;
	} else if (strcmp(cmd, "overlay") == 0) {
		char *state_arg = strtok_r(NULL, " \t\r\n", &save);
		bool on = state_arg != NULL && strcmp(state_arg, "on") == 0;
		taiji_workspace_set_overlay(server, on);
		snprintf(out, out_size, "ok overlay=%s\n", on ? "on" : "off");
	} else if (strcmp(cmd, "overlay-when-committed") == 0) {
		char *state_arg = strtok_r(NULL, " \t\r\n", &save);
		char *seq_arg = strtok_r(NULL, " \t\r\n", &save);
		bool on = state_arg == NULL || strcmp(state_arg, "on") == 0;
		if (!on) {
			taiji_ipc_cancel_deferred_workspace(server,
				"error cancelled\n");
			taiji_workspace_set_overlay(server, false);
			snprintf(out, out_size, "ok overlay=off\n");
			return;
		}
		uint64_t min_seq = 0;
		if (seq_arg != NULL) {
			char *end = NULL;
			unsigned long long v = strtoull(seq_arg, &end, 10);
			if (end != seq_arg && (end == NULL || *end == '\0'))
				min_seq = (uint64_t)v;
		}
		if (server->deferred_ws_pending || server->output_power_pending) {
			snprintf(out, out_size, "error busy\n");
			return;
		}
		if (server->deferred_ws_timer == NULL) {
			snprintf(out, out_size, "error unavailable\n");
			return;
		}
		uint64_t cur = taiji_workspace_latest_seq(server,
			TAIJI_WORKSPACE_TAIJI);
		if (min_seq == 0 || cur > min_seq) {
			taiji_workspace_set_overlay(server, true);
			snprintf(out, out_size, "ok overlay=on immediate=1\n");
			return;
		}
		server->deferred_ws_pending = true;
		server->deferred_ws_kind = 1;
		server->deferred_ws = TAIJI_WORKSPACE_TAIJI;
		server->deferred_ws_min_seq = min_seq;
		server->deferred_ws_client = client;
		if (server->deferred_ws_timer != NULL)
			wl_event_source_timer_update(server->deferred_ws_timer, 500);
		*deferred = true;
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
			if (view->fill_output) {
				/* Chromium-style views keep their own toolbar/menu instead
				 * of the xdg fullscreen state; launchers still send
				 * "fullscreen on" after the window maps, so keep filling
				 * the output while ignoring the client fullscreen toggle. */
				taiji_view_apply_geometry(view);
			} else {
				taiji_view_set_fullscreen(view, on);
			}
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
		if (!taiji_server_set_output_transform(server, transform)) {
			snprintf(out, out_size, "error commit-failed\n");
			return;
		}
		snprintf(out, out_size, "ok transform=%s\n", value);
	} else if (strcmp(cmd, "set-output-scale") == 0) {
		char *value = strtok_r(NULL, " \t\r\n", &save);
		if (value == NULL) {
			snprintf(out, out_size, "error missing-scale\n");
			return;
		}
		char *end = NULL;
		double scale = strtod(value, &end);
		if (end == value || end == NULL || *end != '\0' ||
				!isfinite(scale) || scale < 0.5 || scale > 4.0) {
			snprintf(out, out_size, "error invalid-scale\n");
			return;
		}
		if (!taiji_server_set_output_scale(server, scale)) {
			snprintf(out, out_size, "error commit-failed\n");
			return;
		}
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
		if (server->output_power_pending || server->deferred_ws_pending) {
			snprintf(out, out_size, "error busy\n");
			return;
		}
		if (server->output_power_timer == NULL) {
			snprintf(out, out_size, "error unavailable\n");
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
	} else if (strcmp(cmd, "capture") == 0) {
		char *target = strtok_r(NULL, " \t\r\n", &save);
		char *out_path = strtok_r(NULL, " \t\r\n", &save);
		char *maxw_arg = strtok_r(NULL, " \t\r\n", &save);
		char *pgid_arg = strtok_r(NULL, " \t\r\n", &save);
		char *full_arg = strtok_r(NULL, " \t\r\n", &save);
		if (out_path == NULL || out_path[0] == '\0') {
			snprintf(out, out_size,
				"error usage: capture TARGET OUT [MAX_W] [PGID] [FULL_OUT]\n");
			return;
		}
		int max_width = 0;
		if (maxw_arg != NULL && strcmp(maxw_arg, "-") != 0) {
			max_width = atoi(maxw_arg);
			if (max_width < 0) max_width = 0;
		}
		pid_t pgid = 0;
		if (pgid_arg != NULL && strcmp(pgid_arg, "-") != 0) {
			long pg = strtol(pgid_arg, NULL, 10);
			if (pg > 0) pgid = (pid_t)pg;
		}
		const char *full_out = (full_arg != NULL &&
			full_arg[0] != '\0' && strcmp(full_arg, "-") != 0) ?
			full_arg : NULL;
		if (target != NULL && (target[0] == '\0' ||
				strcmp(target, "-") == 0)) {
			target = NULL;
		}
		char terr[64] = {0};
		if (taiji_thumbnail_capture(server, target, pgid, out_path,
				max_width, full_out, terr, sizeof(terr))) {
			snprintf(out, out_size, "ok capture=1\n");
		} else {
			snprintf(out, out_size, "error %s\n",
				terr[0] != '\0' ? terr : "capture-failed");
		}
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
	} else if (strcmp(cmd, "output-modes") == 0) {
		get_output_refresh_modes(server, out, out_size);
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
	} else if (strcmp(cmd, "dialog-cards") == 0) {
		/* dialog-cards <n> [x y w h r]... : per-pill glass geometry for the
		 * dialog layer; n=0 restores the single-sheet plate material. */
		char *tok = strtok_r(NULL, " \t\r\n", &save);
		int n = tok != NULL ? atoi(tok) : 0;
		if (n < 0) n = 0;
		if (n > TAIJI_DIALOG_CARDS_MAX) n = TAIJI_DIALOG_CARDS_MAX;
		struct taiji_glass_card cards[TAIJI_DIALOG_CARDS_MAX];
		int got = 0;
		for (int i = 0; i < n; i++) {
			char *t[5];
			for (int k = 0; k < 5; k++)
				t[k] = strtok_r(NULL, " \t\r\n", &save);
			if (t[4] == NULL) break;
			cards[got].x = atoi(t[0]);
			cards[got].y = atoi(t[1]);
			cards[got].w = atoi(t[2]);
			cards[got].h = atoi(t[3]);
			cards[got].radius = atoi(t[4]);
			got++;
		}
		server->dialog_card_count = got;
		if (got > 0)
			memcpy(server->dialog_cards, cards,
				sizeof(cards[0]) * (size_t)got);
		taiji_blur_mark_dirty(server, NULL);
		snprintf(out, out_size, "ok dialog-cards=%d\n", got);
	} else {
		snprintf(out, out_size, "error unknown-command\n");
	}
}

struct ipc_client {
	struct taiji_server *server;
	int fd;
	char line[IPC_MAX_LINE];
	size_t len;
	struct wl_event_source *source;
	struct wl_event_source *timer;
};

static void ipc_client_destroy(struct ipc_client *client, bool close_fd) {
	if (client == NULL) {
		return;
	}
	if (client->source != NULL) {
		wl_event_source_remove(client->source);
		client->source = NULL;
	}
	if (client->timer != NULL) {
		wl_event_source_remove(client->timer);
		client->timer = NULL;
	}
	if (close_fd && client->fd >= 0) {
		close(client->fd);
	}
	client->fd = -1;
	free(client);
}

static int ipc_client_timeout_cb(void *data) {
	struct ipc_client *client = data;
	if (client == NULL) {
		return 0;
	}
	int cfd = client->fd;
	client->fd = -1;
	ipc_client_destroy(client, false);
	ipc_write_close(cfd, "error timeout\n");
	return 0;
}

static int ipc_client_readable(int fd, uint32_t mask, void *data) {
	struct ipc_client *client = data;
	struct taiji_server *server = client->server;
	(void)fd;

	bool got_line = false;
	bool eof = false;
	bool too_long = false;
	for (;;) {
		if (client->len >= sizeof(client->line) - 1) {
			too_long = true;
			break;
		}
		ssize_t n = recv(client->fd, client->line + client->len,
			sizeof(client->line) - 1 - client->len, MSG_DONTWAIT);
		if (n > 0) {
			client->len += (size_t)n;
			client->line[client->len] = '\0';
			char *nl = memchr(client->line, '\n', client->len);
			if (nl != NULL) {
				*nl = '\0';
				client->len = (size_t)(nl - client->line);
				got_line = true;
				break;
			}
			if (client->len >= sizeof(client->line) - 1) {
				too_long = true;
				break;
			}
			continue;
		}
		if (n == 0) {
			eof = true;
			break;
		}
		if (errno == EINTR) {
			continue;
		}
		if (errno == EAGAIN || errno == EWOULDBLOCK) {
			break;
		}
		ipc_client_destroy(client, true);
		return 0;
	}

	if (too_long) {
		int cfd = client->fd;
		client->fd = -1;
		ipc_client_destroy(client, false);
		ipc_write_close(cfd, "error line-too-long\n");
		return 0;
	}
	if (!got_line && eof && client->len > 0) {
		client->line[client->len] = '\0';
		got_line = true;
	}
	if (!got_line) {
		if (eof || (mask & (WL_EVENT_HANGUP | WL_EVENT_ERROR))) {
			ipc_client_destroy(client, true);
		}
		return 0;
	}

	char line[IPC_MAX_LINE];
	size_t line_len = client->len;
	if (line_len >= sizeof(line)) {
		line_len = sizeof(line) - 1;
	}
	memcpy(line, client->line, line_len);
	line[line_len] = '\0';
	int cfd = client->fd;
	client->fd = -1;
	ipc_client_destroy(client, false);

	char reply[8192];
	reply[0] = '\0';
	bool deferred = false;
	handle_command(server, line, reply, sizeof(reply), cfd, &deferred);
	if (deferred) {
		/* The deferred command owns the client fd and writes the reply
		 * from its timer/commit callback. */
		return 0;
	}
	ipc_write_close(cfd, reply);
	return 0;
}

static int handle_ipc_accept(int fd, uint32_t mask, void *data) {
	struct taiji_server *server = data;
	(void)mask;

	int client_fd = accept4(fd, NULL, NULL, SOCK_CLOEXEC | SOCK_NONBLOCK);
	if (client_fd < 0) {
		return 0;
	}
	struct ipc_client *client = calloc(1, sizeof(*client));
	if (client == NULL) {
		close(client_fd);
		return 0;
	}
	client->server = server;
	client->fd = client_fd;
	struct wl_event_loop *loop =
		wl_display_get_event_loop(server->wl_display);
	client->source = wl_event_loop_add_fd(loop, client_fd,
		WL_EVENT_READABLE, ipc_client_readable, client);
	client->timer = wl_event_loop_add_timer(loop, ipc_client_timeout_cb,
		client);
	if (client->source == NULL || client->timer == NULL) {
		ipc_client_destroy(client, true);
		return 0;
	}
	wl_event_source_timer_update(client->timer, IPC_CLIENT_TIMEOUT_MS);
	return 0;
}

void taiji_ipc_cancel_deferred_workspace(struct taiji_server *server,
		const char *reply) {
	if (server == NULL || !server->deferred_ws_pending) {
		return;
	}
	int client = server->deferred_ws_client;
	server->deferred_ws_pending = false;
	server->deferred_ws_client = -1;
	server->deferred_ws_kind = 0;
	if (server->deferred_ws_timer != NULL) {
		wl_event_source_timer_update(server->deferred_ws_timer, 0);
	}
	ipc_write_close(client, reply != NULL ? reply : "error cancelled\n");
}

static void finish_deferred_workspace(struct taiji_server *server,
		bool committed) {
	if (server == NULL || !server->deferred_ws_pending) return;
	int client = server->deferred_ws_client;
	int kind = server->deferred_ws_kind;
	enum taiji_workspace ws = server->deferred_ws;
	server->deferred_ws_pending = false;
	server->deferred_ws_client = -1;
	server->deferred_ws_kind = 0;
	if (server->deferred_ws_timer != NULL)
		wl_event_source_timer_update(server->deferred_ws_timer, 0);
	char reply[160];
	if (kind == 1) {
		taiji_workspace_set_overlay(server, true);
		snprintf(reply, sizeof(reply), "ok overlay=on %s\n",
			committed ? "committed=1" : "timeout=1");
		if (!committed)
			wlr_log(WLR_INFO, "overlay switch timed out waiting for commit");
	} else {
		taiji_workspace_switch(server, ws);
		snprintf(reply, sizeof(reply), "ok workspace=%s %s\n",
			taiji_workspace_name(ws),
			committed ? "committed=1" : "timeout=1");
		if (!committed)
			wlr_log(WLR_INFO, "workspace switch timed out waiting for commit");
	}
	ipc_write_close(client, reply);
}

void taiji_ipc_workspace_commit(struct taiji_server *server,
		enum taiji_workspace workspace, uint64_t seq) {
	if (server == NULL || !server->deferred_ws_pending) return;
	if (workspace != server->deferred_ws) return;
	if (seq <= server->deferred_ws_min_seq) return;
	finish_deferred_workspace(server, true);
}

static int deferred_ws_timer_cb(void *data) {
	struct taiji_server *server = data;
	finish_deferred_workspace(server, false);
	return 0;
}

void taiji_ipc_finish_output_power(struct taiji_server *server, bool ok,
		const char *err) {
	if (server == NULL) {
		return;
	}
	int client = server->output_power_client;
	bool on = server->output_power_on;
	server->output_power_client = -1;
	server->output_power_pending = false;
	if (server->output_power_timer != NULL) {
		wl_event_source_timer_update(server->output_power_timer, 0);
	}
	if (client >= 0) {
		char reply[160];
		if (ok) {
			snprintf(reply, sizeof(reply), "ok output-power=%s\n",
				on ? "on" : "off");
		} else {
			snprintf(reply, sizeof(reply), "error %s\n",
				err != NULL && err[0] != '\0' ?
				err : "output-power-failed");
		}
		ipc_write_close(client, reply);
	}

	/* Only a successful power-off keeps the frame path paused.  Any failure
	 * (or a successful power-on) must resume normal commits. */
	server->output_power_pause = !on && ok;
	if (!server->output_power_pause) {
		struct taiji_output *out;
		wl_list_for_each(out, &server->outputs, link) {
			if (out->wlr_output == NULL) {
				continue;
			}
			struct wlr_scene_output *scene_output =
				wlr_scene_get_scene_output(server->scene, out->wlr_output);
			if (scene_output != NULL) {
				wlr_damage_ring_add_whole(&scene_output->damage_ring);
			}
			wlr_output_schedule_frame(out->wlr_output);
		}
	}
}

static int output_power_timer_cb(void *data) {
	struct taiji_server *server = data;
	if (server == NULL || !server->output_power_pending) {
		return 0;
	}
	bool on = server->output_power_on;
	char err[128] = {0};
	bool ok = taiji_output_set_power(server, on, err, sizeof(err));
	taiji_ipc_finish_output_power(server, ok, err);
	return 0;
}

bool taiji_ipc_init(struct taiji_server *server) {
	if (server == NULL || server->wl_display == NULL) {
		return false;
	}
	server->output_power_client = -1;
	server->output_power_pending = false;
	server->output_power_pause = false;
	server->deferred_ws_client = -1;
	server->deferred_ws_pending = false;
	server->deferred_ws_kind = 0;
	server->overlay_active = false;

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
		unlink(server->ipc_path);
		return false;
	}
	chmod(server->ipc_path, 0600);
	server->ipc_socket_created = true;

	struct wl_event_loop *loop =
		wl_display_get_event_loop(server->wl_display);
	server->output_power_timer = wl_event_loop_add_timer(loop,
		output_power_timer_cb, server);
	server->deferred_ws_timer = wl_event_loop_add_timer(loop,
		deferred_ws_timer_cb, server);
	if (server->output_power_timer == NULL ||
			server->deferred_ws_timer == NULL) {
		wlr_log(WLR_ERROR, "failed to create IPC timers");
		if (server->output_power_timer != NULL) {
			wl_event_source_remove(server->output_power_timer);
			server->output_power_timer = NULL;
		}
		if (server->deferred_ws_timer != NULL) {
			wl_event_source_remove(server->deferred_ws_timer);
			server->deferred_ws_timer = NULL;
		}
		close(fd);
		unlink(server->ipc_path);
		server->ipc_socket_created = false;
		return false;
	}

	server->ipc_fd = fd;
	server->ipc_source = wl_event_loop_add_fd(loop, fd,
		WL_EVENT_READABLE, handle_ipc_accept, server);
	if (server->ipc_source == NULL) {
		wl_event_source_remove(server->output_power_timer);
		server->output_power_timer = NULL;
		wl_event_source_remove(server->deferred_ws_timer);
		server->deferred_ws_timer = NULL;
		close(fd);
		server->ipc_fd = -1;
		unlink(server->ipc_path);
		server->ipc_socket_created = false;
		return false;
	}
	wlr_log(WLR_INFO, "control socket: %s", server->ipc_path);
	return true;
}

void taiji_ipc_fini(struct taiji_server *server) {
	if (server == NULL) {
		return;
	}
	if (server->deferred_ws_timer != NULL) {
		wl_event_source_remove(server->deferred_ws_timer);
		server->deferred_ws_timer = NULL;
	}
	if (server->deferred_ws_pending || server->deferred_ws_client >= 0) {
		server->deferred_ws_pending = false;
		if (server->deferred_ws_client >= 0) {
			close(server->deferred_ws_client);
		}
		server->deferred_ws_client = -1;
	}
	server->deferred_ws_kind = 0;

	if (server->output_power_timer != NULL) {
		wl_event_source_remove(server->output_power_timer);
		server->output_power_timer = NULL;
	}
	if (server->output_power_pending || server->output_power_client >= 0) {
		server->output_power_pending = false;
		if (server->output_power_client >= 0) {
			close(server->output_power_client);
		}
		server->output_power_client = -1;
	}
	server->output_power_pause = false;

	if (server->ipc_source != NULL) {
		wl_event_source_remove(server->ipc_source);
		server->ipc_source = NULL;
	}
	if (server->ipc_fd >= 0) {
		close(server->ipc_fd);
		server->ipc_fd = -1;
	}
	if (server->ipc_socket_created && server->ipc_path[0] != '\0') {
		unlink(server->ipc_path);
	}
	server->ipc_socket_created = false;
}

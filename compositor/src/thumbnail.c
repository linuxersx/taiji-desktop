#define _POSIX_C_SOURCE 200809L

#include <drm_fourcc.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <png.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <wayland-server-protocol.h>
#include <wlr/render/wlr_texture.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_compositor.h>
#include <wlr/types/wlr_damage_ring.h>
#include <wlr/types/wlr_output.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_xdg_shell.h>
#include <wlr/util/box.h>
#include <wlr/util/log.h>
#include <wlr/util/transform.h>

#include "taiji-compositor/output.h"
#include "taiji-compositor/server.h"
#include "taiji-compositor/thumbnail.h"
#include "taiji-compositor/view.h"
#include "taiji-compositor/xwayland.h"

struct thumb_target {
	struct wlr_scene_tree *scene_tree;
	struct wlr_scene_tree *workspace_tree;
	enum taiji_workspace workspace;
	bool is_taiji;
	bool is_x11;
	int x, y, width, height; /* logical layout coordinates */
};

struct saved_node {
	struct wlr_scene_node *node;
	bool enabled;
};

struct saved_list {
	struct saved_node *items;
	size_t count;
	size_t cap;
};

static void set_err(char *err, size_t err_size, const char *msg) {
	if (err != NULL && err_size > 0) {
		snprintf(err, err_size, "%s", msg != NULL ? msg : "failed");
	}
}

static bool saved_add(struct saved_list *list, struct wlr_scene_node *node) {
	if (node == NULL) {
		return true;
	}
	for (size_t i = 0; i < list->count; i++) {
		if (list->items[i].node == node) {
			return true;
		}
	}
	if (list->count == list->cap) {
		size_t ncap = list->cap == 0 ? 32 : list->cap * 2;
		struct saved_node *nitems = realloc(list->items,
			ncap * sizeof(*nitems));
		if (nitems == NULL) {
			return false;
		}
		list->items = nitems;
		list->cap = ncap;
	}
	list->items[list->count].node = node;
	list->items[list->count].enabled = node->enabled;
	list->count++;
	return true;
}

static bool saved_set(struct saved_list *list, struct wlr_scene_node *node,
		bool enabled) {
	if (node == NULL) {
		return true;
	}
	/* If the node cannot be recorded, leave it enabled state untouched so
	 * saved_restore can never leave the scene desynchronised. */
	if (!saved_add(list, node)) {
		return false;
	}
	wlr_scene_node_set_enabled(node, enabled);
	return true;
}

static void saved_restore(struct saved_list *list) {
	for (size_t i = 0; i < list->count; i++) {
		wlr_scene_node_set_enabled(list->items[i].node,
			list->items[i].enabled);
	}
	free(list->items);
	list->items = NULL;
	list->count = 0;
	list->cap = 0;
}

static bool app_id_is_taiji(const char *app_id, const char *title) {
	if (app_id != NULL && (strcasecmp(app_id, "taiji") == 0 ||
			strstr(app_id, "taiji") != NULL)) {
		return true;
	}
	if (title != NULL && (strstr(title, "Taiji") != NULL ||
			strstr(title, "太极") != NULL)) {
		return true;
	}
	return false;
}

static bool pid_matches(pid_t view_pid, pid_t pid, pid_t pgid) {
	if (view_pid <= 0) {
		return false;
	}
	if (pid > 0 && view_pid == pid) {
		return true;
	}
	if (pgid > 0) {
		if (view_pid == pgid) {
			return true;
		}
		pid_t vpg = getpgid(view_pid);
		if (vpg > 0 && vpg == pgid) {
			return true;
		}
	}
	if (pid > 0) {
		pid_t vpg = getpgid(view_pid);
		if (vpg > 0 && vpg == pid) {
			return true;
		}
	}
	return false;
}

static bool fill_xdg_target(struct taiji_server *server,
		struct taiji_view *view, struct thumb_target *out) {
	if (view == NULL || !view->mapped || view->scene_tree == NULL ||
			view->xdg_toplevel == NULL) {
		return false;
	}
	struct wlr_surface *surface = view->xdg_toplevel->base->surface;
	if (surface == NULL || !surface->mapped || surface->buffer == NULL) {
		return false;
	}
	out->scene_tree = view->scene_tree;
	out->workspace = view->workspace;
	out->is_x11 = false;
	out->scene_tree = view->scene_tree;
	out->is_taiji = app_id_is_taiji(view->xdg_toplevel->app_id,
		view->xdg_toplevel->title) || view->workspace == TAIJI_WORKSPACE_TAIJI;
	if (view->fullscreen || view->fill_output) {
		struct taiji_output *toutput = wl_container_of(
			server->outputs.next, toutput, link);
		struct wlr_box box = {0};
		wlr_output_layout_get_box(server->output_layout,
			toutput->wlr_output, &box);
		out->x = box.x;
		out->y = box.y;
		out->width = box.width;
		out->height = box.height;
	} else {
		out->x = view->scene_tree->node.x;
		out->y = view->scene_tree->node.y;
		struct wlr_box *geo = &view->xdg_toplevel->base->geometry;
		out->width = geo->width > 0 ? geo->width : (int)view->saved_width;
		out->height = geo->height > 0 ? geo->height : (int)view->saved_height;
		if (out->width <= 0) out->width = surface->current.width;
		if (out->height <= 0) out->height = surface->current.height;
	}
	if (out->width < 2 || out->height < 2) {
		return false;
	}
	return true;
}

static bool fill_x11_target(struct taiji_server *server,
		struct taiji_x11_view *view, struct thumb_target *out) {
	if (view == NULL || !view->mapped || view->scene_tree == NULL ||
			view->xsurface == NULL) {
		return false;
	}
	struct wlr_surface *surface = view->xsurface->surface;
	if (surface == NULL || !surface->mapped || surface->buffer == NULL) {
		return false;
	}
	out->scene_tree = view->scene_tree;
	out->workspace = view->workspace;
	out->is_x11 = true;
	out->is_taiji = app_id_is_taiji(view->xsurface->class,
		view->xsurface->title) || view->workspace == TAIJI_WORKSPACE_TAIJI;
	if (view->fullscreen) {
		struct taiji_output *toutput = wl_container_of(
			server->outputs.next, toutput, link);
		struct wlr_box box = {0};
		wlr_output_layout_get_box(server->output_layout,
			toutput->wlr_output, &box);
		out->x = box.x;
		out->y = box.y;
		out->width = box.width;
		out->height = box.height;
	} else {
		out->x = view->scene_tree->node.x;
		out->y = view->scene_tree->node.y;
		out->width = view->xsurface->width > 0 ? view->xsurface->width :
			(int)view->saved_width;
		out->height = view->xsurface->height > 0 ? view->xsurface->height :
			(int)view->saved_height;
		if (out->width <= 0) out->width = surface->current.width;
		if (out->height <= 0) out->height = surface->current.height;
	}
	if (out->width < 2 || out->height < 2) {
		return false;
	}
	return true;
}

static bool find_target(struct taiji_server *server, const char *target,
		pid_t pgid, struct thumb_target *out) {
	memset(out, 0, sizeof(*out));
	if (target == NULL || *target == '\0' ||
			strcmp(target, "focused") == 0) {
		struct wlr_surface *focused =
			server->seat != NULL ?
			server->seat->keyboard_state.focused_surface : NULL;
		struct taiji_view *view = taiji_view_from_surface(focused);
		if (view != NULL && fill_xdg_target(server, view, out)) {
			return true;
		}
		struct taiji_x11_view *xv =
			taiji_x11_view_from_surface(focused);
		if (xv != NULL && fill_x11_target(server, xv, out)) {
			return true;
		}
		if (view == NULL && xv == NULL) {
			return false;
		}
		/* Focused surface exists but no ready buffer yet. */
		return false;
	}
	if (strcmp(target, "taiji") == 0 || strcmp(target, "self") == 0) {
		/* Prefer the real Taiji toplevel. */
		struct taiji_view *view;
		wl_list_for_each(view, &server->views, link) {
			if (!view->mapped) continue;
			const char *id = view->xdg_toplevel != NULL ?
				view->xdg_toplevel->app_id : NULL;
			const char *title = view->xdg_toplevel != NULL ?
				view->xdg_toplevel->title : NULL;
			if ((id != NULL && strcasecmp(id, "taiji") == 0) ||
					app_id_is_taiji(id, title)) {
				if (fill_xdg_target(server, view, out)) return true;
			}
		}
		struct taiji_x11_view *xv;
		wl_list_for_each(xv, &server->x11_views, link) {
			if (!xv->mapped) continue;
			if (app_id_is_taiji(xv->xsurface->class, xv->xsurface->title)) {
				if (fill_x11_target(server, xv, out)) return true;
			}
		}
		/* Fall back to any view on Taiji's workspace. */
		wl_list_for_each(view, &server->views, link) {
			if (view->workspace == TAIJI_WORKSPACE_TAIJI &&
					fill_xdg_target(server, view, out)) return true;
		}
		wl_list_for_each(xv, &server->x11_views, link) {
			if (xv->workspace == TAIJI_WORKSPACE_TAIJI &&
					fill_x11_target(server, xv, out)) return true;
		}
		return false;
	}
	char *end = NULL;
	long pid_value = strtol(target, &end, 10);
	if (end == target || (end != NULL && *end != '\0') || pid_value <= 0) {
		return false;
	}
	pid_t pid = (pid_t)pid_value;
	struct taiji_view *view;
	wl_list_for_each(view, &server->views, link) {
		if (!view->mapped) continue;
		if (pid_matches(view->pid, pid, pgid)) {
			if (fill_xdg_target(server, view, out)) return true;
		}
	}
	struct taiji_x11_view *xv;
	wl_list_for_each(xv, &server->x11_views, link) {
		if (!xv->mapped) continue;
		if (pid_matches(xv->pid, pid, pgid)) {
			if (fill_x11_target(server, xv, out)) return true;
		}
	}
	return false;
}

static bool readback_format_supported(uint32_t format) {
	return format == DRM_FORMAT_ABGR8888 ||
		format == DRM_FORMAT_XBGR8888 ||
		format == DRM_FORMAT_ARGB8888 ||
		format == DRM_FORMAT_XRGB8888;
}

static bool pixel_buffer_size_valid(int w, int h, size_t bpp) {
	if (w <= 0 || h <= 0 || bpp == 0) {
		return false;
	}
	if ((size_t)w > SIZE_MAX / (size_t)h) {
		return false;
	}
	size_t pixels = (size_t)w * (size_t)h;
	return pixels <= SIZE_MAX / bpp;
}

static uint32_t readback_to_argb(uint32_t v, uint32_t format) {
	if (format == DRM_FORMAT_ABGR8888 || format == DRM_FORMAT_XBGR8888) {
		uint32_t a = format == DRM_FORMAT_XBGR8888 ? 0xffu :
			((v >> 24) & 0xffu);
		uint32_t r = v & 0xffu;
		uint32_t g = (v >> 8) & 0xffu;
		uint32_t b = (v >> 16) & 0xffu;
		return (a << 24) | (r << 16) | (g << 8) | b;
	}
	if (format == DRM_FORMAT_XRGB8888) {
		return v | 0xff000000u;
	}
	if (format == DRM_FORMAT_ARGB8888) {
		return v;
	}
	return v | 0xff000000u;
}

static uint8_t *downscale_rgba(const uint8_t *src, int sw, int sh,
		int dw, int dh) {
	uint8_t *dst = malloc((size_t)dw * (size_t)dh * 4u);
	if (dst == NULL) {
		return NULL;
	}
	for (int dy = 0; dy < dh; dy++) {
		int y0 = (int)((long long)dy * sh / dh);
		int y1 = (int)(((long long)dy + 1) * sh + dh - 1) / dh;
		if (y1 <= y0) y1 = y0 + 1;
		if (y1 > sh) y1 = sh;
		for (int dx = 0; dx < dw; dx++) {
			int x0 = (int)((long long)dx * sw / dw);
			int x1 = (int)(((long long)dx + 1) * sw + dw - 1) / dw;
			if (x1 <= x0) x1 = x0 + 1;
			if (x1 > sw) x1 = sw;
			uint64_t r = 0, g = 0, b = 0, a = 0;
			int n = 0;
			for (int sy = y0; sy < y1; sy++) {
				const uint8_t *row = src + ((size_t)sy * (size_t)sw +
					(size_t)x0) * 4u;
				for (int sx = x0; sx < x1; sx++) {
					r += row[0]; g += row[1];
					b += row[2]; a += row[3];
					row += 4;
					n++;
				}
			}
			uint8_t *d = dst + ((size_t)dy * (size_t)dw +
				(size_t)dx) * 4u;
			if (n > 0) {
				d[0] = (uint8_t)(r / (uint64_t)n);
				d[1] = (uint8_t)(g / (uint64_t)n);
				d[2] = (uint8_t)(b / (uint64_t)n);
				d[3] = (uint8_t)(a / (uint64_t)n);
			} else {
				d[0] = d[1] = d[2] = 0;
				d[3] = 255;
			}
		}
	}
	return dst;
}

static bool write_png_atomic(const char *path, const uint8_t *rgba,
		int width, int height) {
	if (path == NULL || *path == '\0' || width <= 0 || height <= 0) {
		return false;
	}
	char tmp[PATH_MAX];
	size_t n = strlen(path);
	if (n + 32 >= sizeof(tmp)) {
		return false;
	}
	snprintf(tmp, sizeof(tmp), "%s.tmp.%d", path, (int)getpid());
	png_image image;
	memset(&image, 0, sizeof(image));
	image.version = PNG_IMAGE_VERSION;
	image.width = (png_uint_32)width;
	image.height = (png_uint_32)height;
	image.format = PNG_FORMAT_RGBA;
	if (!png_image_write_to_file(&image, tmp, 0, rgba, width * 4, NULL)) {
		unlink(tmp);
		return false;
	}
	chmod(tmp, 0600);
	if (rename(tmp, path) != 0) {
		unlink(tmp);
		return false;
	}
	return true;
}

bool taiji_thumbnail_capture(struct taiji_server *server, const char *target,
		pid_t pgid, const char *out, int max_width, const char *full_out,
		char *err, size_t err_size) {
	if (server == NULL || out == NULL || *out == '\0') {
		set_err(err, err_size, "usage");
		return false;
	}
	if (wl_list_empty(&server->outputs)) {
		set_err(err, err_size, "no-output");
		return false;
	}
	struct taiji_output *toutput = wl_container_of(
		server->outputs.next, toutput, link);
	if (toutput->wlr_output == NULL || !toutput->wlr_output->enabled) {
		set_err(err, err_size, "output-off");
		return false;
	}
	struct wlr_scene_output *scene_output = wlr_scene_get_scene_output(
		server->scene, toutput->wlr_output);
	if (scene_output == NULL) {
		set_err(err, err_size, "no-scene-output");
		return false;
	}
	struct thumb_target tt;
	if (!find_target(server, target, pgid, &tt)) {
		set_err(err, err_size, "no-view");
		return false;
	}
	struct wlr_output *output = toutput->wlr_output;

	/* Isolate exactly the target view (and the wallpaper behind Taiji) for
	 * this offscreen render.  All toggles are restored immediately after
	 * wlr_scene_output_build_state(), which only renders into a buffer and
	 * never commits the real output. */
	struct saved_list saved = {0};
	bool saved_ok = true;
	struct wlr_scene_tree *roots[] = {
		server->background_tree, server->layer_background_tree,
		server->layer_bottom_tree, server->toplevel_tree,
		server->layer_top_tree, server->blur_tree,
		server->layer_overlay_tree, server->osd_tree,
	};
	for (size_t i = 0; i < sizeof(roots) / sizeof(roots[0]); i++) {
		if (roots[i] != NULL) {
			saved_ok = saved_set(&saved, &roots[i]->node, false) &&
				saved_ok;
		}
	}
	if (server->toplevel_tree != NULL) {
		saved_ok = saved_set(&saved, &server->toplevel_tree->node, true) &&
			saved_ok;
	}
	if (tt.is_taiji && server->background_tree != NULL) {
		saved_ok = saved_set(&saved, &server->background_tree->node, true) &&
			saved_ok;
	}
	for (int i = 0; i < TAIJI_WORKSPACE_COUNT; i++) {
		if (server->workspace_trees[i] != NULL) {
			saved_ok = saved_set(&saved,
				&server->workspace_trees[i]->node,
				i == (int)tt.workspace) && saved_ok;
		}
	}
	struct taiji_view *view;
	wl_list_for_each(view, &server->views, link) {
		if (view->scene_tree != NULL) {
			saved_ok = saved_set(&saved, &view->scene_tree->node,
				view->scene_tree == tt.scene_tree) && saved_ok;
		}
	}
	struct taiji_x11_view *xv;
	wl_list_for_each(xv, &server->x11_views, link) {
		if (xv->scene_tree != NULL) {
			saved_ok = saved_set(&saved, &xv->scene_tree->node,
				xv->scene_tree == tt.scene_tree) && saved_ok;
		}
	}
	if (tt.scene_tree != NULL) {
		saved_ok = saved_set(&saved, &tt.scene_tree->node, true) && saved_ok;
	}
	if (!saved_ok) {
		saved_restore(&saved);
		set_err(err, err_size, "oom");
		return false;
	}

	wlr_damage_ring_add_whole(&scene_output->damage_ring);
	struct wlr_output_state state;
	wlr_output_state_init(&state);
	struct wlr_scene_timer scene_timer = {0};
	struct wlr_scene_output_state_options scene_opts = {
		.timer = &scene_timer,
	};
	bool built = wlr_scene_output_build_state(scene_output, &state,
		&scene_opts);
	saved_restore(&saved);
	wlr_scene_timer_finish(&scene_timer);
	wlr_damage_ring_add_whole(&scene_output->damage_ring);
	wlr_output_schedule_frame(output);
	if (!built || state.buffer == NULL) {
		set_err(err, err_size, "render-failed");
		wlr_output_state_finish(&state);
		return false;
	}

	struct wlr_buffer *captured = wlr_buffer_lock(state.buffer);
	struct wlr_texture *texture = wlr_texture_from_buffer(server->renderer,
		captured);
	if (texture == NULL) {
		wlr_buffer_unlock(captured);
		wlr_output_state_finish(&state);
		set_err(err, err_size, "texture-failed");
		return false;
	}
	int raw_w = captured->width;
	int raw_h = captured->height;
	if (raw_w <= 0 || raw_h <= 0) {
		wlr_texture_destroy(texture);
		wlr_buffer_unlock(captured);
		wlr_output_state_finish(&state);
		set_err(err, err_size, "empty-buffer");
		return false;
	}
	uint32_t read_format = wlr_texture_preferred_read_format(texture);
	if (!readback_format_supported(read_format) ||
			!pixel_buffer_size_valid(raw_w, raw_h, 4u)) {
		wlr_texture_destroy(texture);
		wlr_buffer_unlock(captured);
		wlr_output_state_finish(&state);
		set_err(err, err_size, "unsupported-format");
		return false;
	}
	uint32_t *raw = malloc((size_t)raw_w * (size_t)raw_h * 4u);
	if (raw == NULL) {
		wlr_texture_destroy(texture);
		wlr_buffer_unlock(captured);
		wlr_output_state_finish(&state);
		set_err(err, err_size, "oom");
		return false;
	}
	struct wlr_box src_box = { .x = 0, .y = 0,
		.width = raw_w, .height = raw_h };
	struct wlr_texture_read_pixels_options read_opts = {
		.data = raw,
		.format = read_format,
		.stride = (uint32_t)raw_w * 4u,
		.src_box = src_box,
	};
	bool read_ok = wlr_texture_read_pixels(texture, &read_opts);
	wlr_texture_destroy(texture);
	wlr_buffer_unlock(captured);
	wlr_output_state_finish(&state);
	if (!read_ok) {
		free(raw);
		set_err(err, err_size, "read-failed");
		return false;
	}

	int up_w = 0, up_h = 0;
	wlr_output_transformed_resolution(output, &up_w, &up_h);
	double scale = output->scale > 0.0 ? output->scale : 1.0;
	int crop_x = (int)lround((double)(tt.x - scene_output->x) * scale);
	int crop_y = (int)lround((double)(tt.y - scene_output->y) * scale);
	int crop_w = (int)lround((double)tt.width * scale);
	int crop_h = (int)lround((double)tt.height * scale);
	/* Clamp crop into the upright output. */
	if (crop_x < 0) { crop_w += crop_x; crop_x = 0; }
	if (crop_y < 0) { crop_h += crop_y; crop_y = 0; }
	if (crop_x + crop_w > up_w) crop_w = up_w - crop_x;
	if (crop_y + crop_h > up_h) crop_h = up_h - crop_y;
	if (crop_w < 2 || crop_h < 2) {
		free(raw);
		set_err(err, err_size, "empty-crop");
		return false;
	}

	if (!pixel_buffer_size_valid(crop_w, crop_h, 4u)) {
		free(raw);
		set_err(err, err_size, "empty-crop");
		return false;
	}
	uint8_t *upright = malloc((size_t)crop_w * (size_t)crop_h * 4u);
	if (upright == NULL) {
		free(raw);
		set_err(err, err_size, "oom");
		return false;
	}
	enum wl_output_transform inv = wlr_output_transform_invert(
		output->transform);
	for (int y = 0; y < crop_h; y++) {
		int uy = crop_y + y;
		uint8_t *dst_row = upright + (size_t)y * (size_t)crop_w * 4u;
		for (int x = 0; x < crop_w; x++) {
			int ux = crop_x + x;
			int bx = ux, by = uy;
			if (inv != WL_OUTPUT_TRANSFORM_NORMAL) {
				struct wlr_box one = {
					.x = ux, .y = uy,
					.width = 1, .height = 1,
				};
				struct wlr_box rawbox;
				wlr_box_transform(&rawbox, &one, inv, up_w, up_h);
				bx = rawbox.x;
				by = rawbox.y;
			}
			uint8_t *d = dst_row + (size_t)x * 4u;
			if (bx < 0 || by < 0 || bx >= raw_w || by >= raw_h) {
				d[0] = d[1] = d[2] = 0;
				d[3] = 255;
				continue;
			}
			uint32_t p = readback_to_argb(
				raw[(size_t)by * (size_t)raw_w + (size_t)bx],
				read_format);
			d[0] = (uint8_t)((p >> 16) & 0xffu);
			d[1] = (uint8_t)((p >> 8) & 0xffu);
			d[2] = (uint8_t)(p & 0xffu);
			d[3] = 255;
		}
	}
	free(raw);

	bool ok = true;
	if (full_out != NULL && *full_out != '\0') {
		if (!write_png_atomic(full_out, upright, crop_w, crop_h)) {
			ok = false;
			set_err(err, err_size, "write-failed");
		}
	}
	if (ok) {
		int dst_w = crop_w;
		int dst_h = crop_h;
		const uint8_t *saved = upright;
		uint8_t *scaled = NULL;
		if (max_width > 0 && max_width < crop_w) {
			dst_w = max_width;
			dst_h = (int)((long long)crop_h * dst_w / crop_w);
			if (dst_h < 1) dst_h = 1;
			scaled = downscale_rgba(upright, crop_w, crop_h,
				dst_w, dst_h);
			if (scaled == NULL) {
				ok = false;
				set_err(err, err_size, "oom");
			} else {
				saved = scaled;
			}
		}
		if (ok && !write_png_atomic(out, saved, dst_w, dst_h)) {
			ok = false;
			set_err(err, err_size, "write-failed");
		}
		free(scaled);
	}
	free(upright);
	if (ok) {
		wlr_log(WLR_INFO, "thumbnail: target=%s -> %s (%dx%d)",
			target != NULL ? target : "focused", out, crop_w, crop_h);
	}
	return ok;
}

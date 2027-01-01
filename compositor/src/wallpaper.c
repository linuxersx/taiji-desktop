#define _POSIX_C_SOURCE 200809L

#include <drm_fourcc.h>
#include <png.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include <wlr/interfaces/wlr_buffer.h>
#include <wlr/types/wlr_buffer.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/util/box.h>
#include <wlr/util/log.h>

#include "taiji-compositor/server.h"

struct wallpaper_buffer {
	struct wlr_buffer base;
	uint32_t *data;
	uint32_t format;
};

static struct wallpaper_buffer *g_buffer;
static struct wlr_scene_buffer *g_node;
static char g_marker_path[512];
static char g_request_path[512];
static char g_current_path[512];
static char g_failed_path[512];
static struct wl_event_source *g_timer;

/* Decode bounds: reject oversized PNGs before allocating the full RGBA buffer
 * (a small compressed PNG can otherwise expand to hundreds of MB). */
#define WALLPAPER_MAX_DIM 8192u
#define WALLPAPER_MAX_PIXELS (32u * 1024u * 1024u)

static void wallpaper_buffer_destroy(struct wlr_buffer *wlr_buffer) {
	struct wallpaper_buffer *buffer =
		wl_container_of(wlr_buffer, buffer, base);
	wlr_buffer_finish(wlr_buffer);
	free(buffer->data);
	free(buffer);
}

static bool wallpaper_buffer_begin_data_ptr_access(struct wlr_buffer *wlr_buffer,
		uint32_t flags, void **data, uint32_t *format, size_t *stride) {
	struct wallpaper_buffer *buffer =
		wl_container_of(wlr_buffer, buffer, base);
	(void)flags;
	if (data != NULL) *data = buffer->data;
	if (format != NULL) *format = buffer->format;
	if (stride != NULL) *stride = (size_t)buffer->base.width * 4u;
	return true;
}

static void wallpaper_buffer_end_data_ptr_access(struct wlr_buffer *wlr_buffer) {
	(void)wlr_buffer;
}

static const struct wlr_buffer_impl wallpaper_buffer_impl = {
	.destroy = wallpaper_buffer_destroy,
	.begin_data_ptr_access = wallpaper_buffer_begin_data_ptr_access,
	.end_data_ptr_access = wallpaper_buffer_end_data_ptr_access,
};

static struct wallpaper_buffer *load_png(const char *path, int target_w, int target_h) {
	png_image image;
	memset(&image, 0, sizeof(image));
	image.version = PNG_IMAGE_VERSION;
	if (!png_image_begin_read_from_file(&image, path)) {
		wlr_log(WLR_ERROR, "wallpaper: cannot read %s", path);
		return NULL;
	}
	if (image.width == 0 || image.height == 0 ||
			image.width > WALLPAPER_MAX_DIM ||
			image.height > WALLPAPER_MAX_DIM ||
			(uint64_t)image.width * (uint64_t)image.height >
				WALLPAPER_MAX_PIXELS) {
		wlr_log(WLR_ERROR, "wallpaper: %s dimensions too large (%ux%u)",
			path, image.width, image.height);
		png_image_free(&image);
		return NULL;
	}
	/* PNG_FORMAT_RGBA stores bytes R,G,B,A, which is exactly what
	 * DRM_FORMAT_ABGR8888 describes (32-bit ABGR packed little-endian).
	 * Do not use DRM_FORMAT_RGBA8888 here: wlroots' GLES renderer rejects it
	 * with "Unsupported pixel format ... RA24". */
	image.format = PNG_FORMAT_RGBA;
	size_t size = PNG_IMAGE_SIZE(image);
	if (size == 0 || size > (size_t)WALLPAPER_MAX_PIXELS * 4u) {
		wlr_log(WLR_ERROR, "wallpaper: %s decode size invalid", path);
		png_image_free(&image);
		return NULL;
	}
	uint8_t *pixels = malloc(size);
	if (pixels == NULL) {
		png_image_free(&image);
		return NULL;
	}
	if (!png_image_finish_read(&image, NULL, pixels, 0, NULL)) {
		wlr_log(WLR_ERROR, "wallpaper: cannot decode %s", path);
		free(pixels);
		png_image_free(&image);
		return NULL;
	}
	/* The scene scales the wallpaper to the output anyway.  Pre-scale a
	 * larger source to the output box so we do not keep a full 1080p RGBA
	 * buffer resident on smaller handheld panels. */
	if (target_w > 0 && target_h > 0 &&
			((int)image.width > target_w || (int)image.height > target_h)) {
		int sw = (int)image.width, sh = (int)image.height;
		int dw = target_w, dh = target_h;
		uint8_t *scaled = malloc((size_t)dw * (size_t)dh * 4u);
		if (scaled != NULL) {
			for (int y = 0; y < dh; y++) {
				int sy = (int)((long long)y * sh / dh);
				if (sy >= sh) sy = sh - 1;
				const uint8_t *srow = pixels + (size_t)sy * (size_t)sw * 4u;
				uint8_t *drow = scaled + (size_t)y * (size_t)dw * 4u;
				for (int x = 0; x < dw; x++) {
					int sx = (int)((long long)x * sw / dw);
					if (sx >= sw) sx = sw - 1;
					memcpy(drow + (size_t)x * 4u,
					       srow + (size_t)sx * 4u, 4u);
				}
			}
			free(pixels);
			pixels = scaled;
			image.width = (png_uint_32)dw;
			image.height = (png_uint_32)dh;
		}
	}
	struct wallpaper_buffer *buffer = calloc(1, sizeof(*buffer));
	if (buffer == NULL) {
		free(pixels);
		png_image_free(&image);
		return NULL;
	}
	buffer->data = (uint32_t *)pixels;
	buffer->format = DRM_FORMAT_ABGR8888;
	wlr_buffer_init(&buffer->base, &wallpaper_buffer_impl,
		(int)image.width, (int)image.height);
	png_image_free(&image);
	return buffer;
}

static void update_marker(bool live) {
	if (g_marker_path[0] == '\0') return;
	if (!live) {
		unlink(g_marker_path);
		return;
	}
	FILE *f = fopen(g_marker_path, "w");
	if (f == NULL) return;
	fputs("gpu\n", f);
	fclose(f);
}

static void update_node(struct taiji_server *server) {
	if (g_buffer == NULL || server->output_layout == NULL) return;

	struct wlr_box box;
	wlr_output_layout_get_box(server->output_layout, NULL, &box);
	if (box.width <= 0 || box.height <= 0) {
		/* No output has settled yet (DRM outputs appear after backend start).
		 * Keep the texture and wait for the layout-change signal. */
		if (g_node != NULL) wlr_scene_node_set_enabled(&g_node->node, false);
		update_marker(false);
		return;
	}

	/* The wallpaper is normally decoded before the DRM output reports its
	 * mode, so scale it once the real output box is known. */
	if ((int)g_buffer->base.width > box.width ||
			(int)g_buffer->base.height > box.height) {
		struct wallpaper_buffer *smaller =
			load_png(g_current_path, box.width, box.height);
		if (smaller != NULL) {
			struct wallpaper_buffer *old = g_buffer;
			g_buffer = smaller;
			if (g_node != NULL)
				wlr_scene_buffer_set_buffer(g_node, &g_buffer->base);
			if (old != NULL) wlr_buffer_drop(&old->base);
		}
	}
	if (g_node == NULL) {
		g_node = wlr_scene_buffer_create(server->background_tree, &g_buffer->base);
		if (g_node == NULL) {
			update_marker(false);
			return;
		}
		wlr_scene_buffer_set_filter_mode(g_node, WLR_SCALE_FILTER_BILINEAR);
	}
	wlr_scene_buffer_set_dest_size(g_node, box.width, box.height);
	wlr_scene_node_set_position(&g_node->node, box.x, box.y);
	wlr_scene_node_set_enabled(&g_node->node, true);
	update_marker(true);
	wlr_log(WLR_INFO, "wallpaper: %dx%d -> %dx%d at %d,%d",
		g_buffer->base.width, g_buffer->base.height,
		box.width, box.height, box.x, box.y);
}

static void layout_changed(struct wl_listener *listener, void *data) {
	struct taiji_server *server =
		wl_container_of(listener, server, wallpaper_layout_change);
	(void)data;
	update_node(server);
}

static void write_path_marker(const char *path) {
	const char *rt = getenv("XDG_RUNTIME_DIR");
	if (rt == NULL || *rt == '\0') return;
	char pd[512], pp[512];
	snprintf(pd, sizeof(pd), "%s/taiji", rt);
	mkdir(pd, 0700);
	snprintf(pp, sizeof(pp), "%s/wallpaper_path", pd);
	FILE *pf = fopen(pp, "w");
	if (pf != NULL) {
		fprintf(pf, "%s", path);
		fclose(pf);
	}
}

static bool read_request_path(char *out, size_t out_size) {
	out[0] = '\0';
	if (g_request_path[0] == '\0') return false;
	FILE *f = fopen(g_request_path, "r");
	if (f == NULL) return false;
	if (fgets(out, (int)out_size, f) == NULL) out[0] = '\0';
	fclose(f);
	size_t n = strlen(out);
	while (n > 0 && (out[n - 1] == '\n' || out[n - 1] == '\r' ||
			out[n - 1] == ' ' || out[n - 1] == '\t')) {
		out[--n] = '\0';
	}
	return out[0] != '\0';
}

static bool wallpaper_load(struct taiji_server *server, const char *path) {
	if (server == NULL || path == NULL || *path == '\0') return false;
	if (g_buffer != NULL && strcmp(path, g_current_path) == 0) return true;
	int target_w = 0, target_h = 0;
	if (server->output_layout != NULL) {
		struct wlr_box box;
		wlr_output_layout_get_box(server->output_layout, NULL, &box);
		if (box.width > 0 && box.height > 0) {
			target_w = box.width;
			target_h = box.height;
		}
	}
	struct wallpaper_buffer *buf = load_png(path, target_w, target_h);
	if (buf == NULL) return false;
	struct wallpaper_buffer *old = g_buffer;
	g_buffer = buf;
	if (g_node != NULL) {
		wlr_scene_buffer_set_buffer(g_node, &g_buffer->base);
		wlr_scene_buffer_set_filter_mode(g_node, WLR_SCALE_FILTER_BILINEAR);
	}
	if (old != NULL) wlr_buffer_drop(&old->base);
	snprintf(g_current_path, sizeof(g_current_path), "%s", path);
	write_path_marker(path);
	update_node(server);
	wlr_log(WLR_INFO, "wallpaper: %s loaded", path);
	return true;
}

/* The UI requests the theme artwork at runtime (e.g. Paper White) through
 * $XDG_RUNTIME_DIR/taiji/wallpaper_request.  Poll it cheaply so switching
 * themes updates the compositor backdrop without restarting the session. */
static int wallpaper_timer_cb(void *data) {
	struct taiji_server *server = data;
	if (g_timer != NULL) wl_event_source_timer_update(g_timer, 200);
	char path[512];
	if (!read_request_path(path, sizeof(path))) return 0;
	if (g_current_path[0] != '\0' && strcmp(path, g_current_path) == 0) return 0;
	if (strcmp(path, g_failed_path) == 0) return 0;
	if (access(path, R_OK) != 0) {
		snprintf(g_failed_path, sizeof(g_failed_path), "%s", path);
		return 0;
	}
	if (wallpaper_load(server, path)) {
		g_failed_path[0] = '\0';
	} else {
		snprintf(g_failed_path, sizeof(g_failed_path), "%s", path);
	}
	return 0;
}

void taiji_wallpaper_init(struct taiji_server *server) {
	const char *rt = getenv("XDG_RUNTIME_DIR");
	if (rt != NULL && *rt != '\0') {
		char dir[512];
		snprintf(dir, sizeof(dir), "%s/taiji", rt);
		mkdir(dir, 0700);
		snprintf(g_marker_path, sizeof(g_marker_path), "%s/wallpaper_live", dir);
		snprintf(g_request_path, sizeof(g_request_path),
		         "%s/wallpaper_request", dir);
	}
	/* Clear a marker left by a previous compositor before deciding whether
	 * the new wallpaper layer is actually live. */
	update_marker(false);
	g_current_path[0] = '\0';
	g_failed_path[0] = '\0';

	if (server->output_layout != NULL) {
		taiji_list_remove_safe(&server->wallpaper_layout_change.link);
		server->wallpaper_layout_change.notify = layout_changed;
		wl_signal_add(&server->output_layout->events.change,
			&server->wallpaper_layout_change);
	}
	server->wallpaper_inited = true;

	const char *env_path = getenv("TGD_WALLPAPER_FILE");
	if (env_path != NULL && *env_path != '\0') {
		/* Explicit override wins; never let a theme request replace it. */
		wallpaper_load(server, env_path);
		return;
	}

	char initial[512] = {0};
	char requested[512];
	if (read_request_path(requested, sizeof(requested)) &&
			access(requested, R_OK) == 0) {
		snprintf(initial, sizeof(initial), "%s", requested);
	} else {
		const char *fallback =
			"/usr/share/taiji/assets/wallpapers/deep-space.png";
		if (access(fallback, R_OK) == 0)
			snprintf(initial, sizeof(initial), "%s", fallback);
	}
	if (initial[0] != '\0') wallpaper_load(server, initial);

	if (g_request_path[0] != '\0') {
		g_timer = wl_event_loop_add_timer(
			wl_display_get_event_loop(server->wl_display),
			wallpaper_timer_cb, server);
		if (g_timer != NULL) wl_event_source_timer_update(g_timer, 200);
	}
}

void taiji_wallpaper_fini(struct taiji_server *server) {
	if (g_timer != NULL) {
		wl_event_source_remove(g_timer);
		g_timer = NULL;
	}
	if (server != NULL) {
		taiji_list_remove_safe(&server->wallpaper_layout_change.link);
	}
	if (g_node != NULL) {
		wlr_scene_node_destroy(&g_node->node);
		g_node = NULL;
	}
	if (g_buffer != NULL) {
		wlr_buffer_drop(&g_buffer->base);
		g_buffer = NULL;
	}
	update_marker(false);
	g_marker_path[0] = '\0';
	g_request_path[0] = '\0';
	g_current_path[0] = '\0';
	g_failed_path[0] = '\0';
	if (server != NULL) {
		server->wallpaper_inited = false;
	}
}

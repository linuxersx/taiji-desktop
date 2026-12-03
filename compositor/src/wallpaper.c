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

static struct wallpaper_buffer *load_png(const char *path) {
	png_image image;
	memset(&image, 0, sizeof(image));
	image.version = PNG_IMAGE_VERSION;
	if (!png_image_begin_read_from_file(&image, path)) {
		wlr_log(WLR_ERROR, "wallpaper: cannot read %s", path);
		return NULL;
	}
	/* PNG_FORMAT_RGBA stores bytes R,G,B,A, which is exactly what
	 * DRM_FORMAT_ABGR8888 describes (32-bit ABGR packed little-endian).
	 * Do not use DRM_FORMAT_RGBA8888 here: wlroots' GLES renderer rejects it
	 * with "Unsupported pixel format ... RA24". */
	image.format = PNG_FORMAT_RGBA;
	size_t size = PNG_IMAGE_SIZE(image);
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

void taiji_wallpaper_init(struct taiji_server *server) {
	const char *rt = getenv("XDG_RUNTIME_DIR");
	if (rt != NULL && *rt != '\0') {
		char dir[512];
		snprintf(dir, sizeof(dir), "%s/taiji", rt);
		mkdir(dir, 0700);
		snprintf(g_marker_path, sizeof(g_marker_path), "%s/wallpaper_live", dir);
	}
	/* Clear a marker left by a previous compositor before deciding whether
	 * the new wallpaper layer is actually live. */
	update_marker(false);

	const char *path = getenv("TGD_WALLPAPER_FILE");
	char fallback[512];
	if (path == NULL || *path == '\0') {
		snprintf(fallback, sizeof(fallback),
		         "/usr/share/taiji/assets/wallpapers/deep-space.png");
		if (access(fallback, R_OK) == 0) path = fallback;
	}
	if (path == NULL || *path == '\0') return;
	{
		const char *rt2 = getenv("XDG_RUNTIME_DIR");
		if (rt2 && *rt2) {
			char pd[512], pp[512];
			snprintf(pd, sizeof(pd), "%s/taiji", rt2);
			snprintf(pp, sizeof(pp), "%s/wallpaper_path", pd);
			FILE *pf = fopen(pp, "w");
			if (pf) { fprintf(pf, "%s", path); fclose(pf); }
		}
	}
	g_buffer = load_png(path);
	if (g_buffer == NULL) return;

	if (server->output_layout == NULL) return;
	server->wallpaper_layout_change.notify = layout_changed;
	wl_signal_add(&server->output_layout->events.change,
		&server->wallpaper_layout_change);

	update_node(server);
	wlr_log(WLR_INFO, "wallpaper: %s loaded", path);
}

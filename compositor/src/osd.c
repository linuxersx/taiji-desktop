#include <stdio.h>

#include <wayland-server-core.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>

#include "taiji-compositor/osd.h"
#include "taiji-compositor/output.h"
#include "taiji-compositor/server.h"

#define OSD_W 320
#define OSD_H 88
#define OSD_MARGIN 24
#define OSD_HIDE_MS 2000

static int osd_timeout(void *data) {
	struct taiji_server *server = data;
	taiji_osd_hide(server);
	return 0;
}

void taiji_osd_init(struct taiji_server *server) {
	server->osd_tree = wlr_scene_tree_create(&server->scene->tree);
	if (server->osd_tree == NULL) {
		return;
	}
	float bg[4] = { 0.06f, 0.08f, 0.12f, 0.96f };
	float fill[4] = { 0.22f, 0.78f, 0.94f, 1.0f };
	server->osd_bg = wlr_scene_rect_create(server->osd_tree, OSD_W, OSD_H, bg);
	server->osd_fill = wlr_scene_rect_create(server->osd_tree, OSD_W - 32,
		OSD_H - 46, fill);
	if (server->osd_bg != NULL) {
		wlr_scene_node_set_position(&server->osd_bg->node, 0, 0);
	}
	if (server->osd_fill != NULL) {
		wlr_scene_node_set_position(&server->osd_fill->node, 16, OSD_H - 30);
	}
	wlr_scene_node_set_enabled(&server->osd_tree->node, false);
	server->osd_source = wl_event_loop_add_timer(
		wl_display_get_event_loop(server->wl_display), osd_timeout, server);
}

void taiji_osd_show(struct taiji_server *server, int percent, bool brightness,
		bool muted) {
	if (server->osd_tree == NULL || server->osd_bg == NULL ||
			server->osd_fill == NULL) {
		return;
	}
	if (percent < 0) {
		percent = 0;
	}
	if (percent > 100) {
		percent = 100;
	}
	if (!wl_list_empty(&server->outputs)) {
		struct taiji_output *output = wl_container_of(
			server->outputs.next, output, link);
		struct wlr_box box = {0};
		wlr_output_layout_get_box(server->output_layout,
			output->wlr_output, &box);
		if (box.width > 0 && box.height > 0) {
			int x = box.x + box.width - OSD_W - OSD_MARGIN;
			int y = box.y + OSD_MARGIN;
			if (x < box.x) {
				x = box.x;
			}
			wlr_scene_node_set_position(&server->osd_tree->node, x, y);
		}
	}
	float fill[4] = { 0.22f, 0.78f, 0.94f, 1.0f }; /* volume, cyan */
	if (brightness) {
		fill[0] = 1.0f; fill[1] = 0.76f; fill[2] = 0.24f;
	}
	if (muted) {
		fill[0] = 0.55f; fill[1] = 0.58f; fill[2] = 0.62f;
	}
	wlr_scene_rect_set_color(server->osd_bg, (float[4]){
		0.06f, 0.08f, 0.12f, 0.96f });
	wlr_scene_rect_set_color(server->osd_fill, fill);
	int width = (OSD_W - 32) * percent / 100;
	if (width < 1) {
		width = 1;
	}
	wlr_scene_rect_set_size(server->osd_fill, width, OSD_H - 46);
	wlr_scene_node_set_enabled(&server->osd_tree->node, true);
	if (server->osd_source != NULL) {
		wl_event_source_timer_update(server->osd_source, OSD_HIDE_MS);
	}
}

void taiji_osd_hide(struct taiji_server *server) {
	if (server->osd_tree != NULL) {
		wlr_scene_node_set_enabled(&server->osd_tree->node, false);
	}
	if (server->osd_source != NULL) {
		wl_event_source_timer_update(server->osd_source, 0);
	}
}

void taiji_osd_fini(struct taiji_server *server) {
	if (server->osd_source != NULL) {
		wl_event_source_remove(server->osd_source);
		server->osd_source = NULL;
	}
}

#ifndef TAIJI_COMPOSITOR_SERVER_H
#define TAIJI_COMPOSITOR_SERVER_H

#include <stdbool.h>
#include <stdint.h>
#include <sys/types.h>

#include <wayland-server-core.h>
#include <wlr/backend.h>
#include <wlr/render/allocator.h>
#include <wlr/render/wlr_renderer.h>
#include <wlr/types/wlr_cursor.h>
#include <wlr/types/wlr_output_layout.h>
#include <wlr/types/wlr_scene.h>
#include <wlr/types/wlr_seat.h>
#include <wlr/types/wlr_virtual_keyboard_v1.h>
#include <wlr/types/wlr_virtual_pointer_v1.h>
#include <wlr/types/wlr_xcursor_manager.h>
#include <wlr/types/wlr_xdg_output_v1.h>
#include <wlr/types/wlr_xdg_shell.h>

/* Safe wayland list removal: tolerates never-linked or already-removed links. */
static inline bool taiji_link_linked(struct wl_list *link) {
	return link != NULL && link->next != NULL && link->prev != NULL &&
		!wl_list_empty(link);
}

static inline void taiji_list_remove_safe(struct wl_list *link) {
	if (link == NULL) {
		return;
	}
	if (taiji_link_linked(link)) {
		wl_list_remove(link);
	}
	wl_list_init(link);
}

struct taiji_view;
struct taiji_output;
struct taiji_keyboard;
struct taiji_layer_surface;
struct taiji_x11_view;
struct taiji_blur_buffer;
struct taiji_text_input_bridge;
struct wlr_layer_shell_v1;
struct wlr_viewporter;
struct wlr_fractional_scale_manager_v1;
struct wlr_xdg_decoration_manager_v1;
struct wlr_xwayland;
struct wlr_compositor;

#define TAIJI_DEFAULT_SOCKET "wayland-taiji"
#define TAIJI_DEFAULT_STARTUP_CMD "weston-terminal"
#define TAIJI_DEFAULT_WINDOW_WIDTH 720
#define TAIJI_DEFAULT_WINDOW_HEIGHT 460
#define TAIJI_DEFAULT_IPC_SOCKET "taiji-compositor.sock"

enum taiji_workspace {
	TAIJI_WORKSPACE_TAIJI = 0,
	TAIJI_WORKSPACE_APP,
	TAIJI_WORKSPACE_TRANSITION,
	TAIJI_WORKSPACE_COUNT,
};

const char *taiji_workspace_name(enum taiji_workspace workspace);
int taiji_workspace_from_name(const char *name);

enum taiji_node_type {
	TAIJI_NODE_VIEW,
	TAIJI_NODE_X11_VIEW,
	TAIJI_NODE_LAYER,
};

struct taiji_scene_tag {
	enum taiji_node_type type;
	void *data;
};

enum taiji_cursor_mode {
	TAIJI_CURSOR_PASSTHROUGH,
	TAIJI_CURSOR_MOVE,
	TAIJI_CURSOR_RESIZE,
};

struct taiji_config {
	const char *socket_name;
	const char *startup_cmd;
	const char *initial_workspace;
	const char *ipc_path;
	double output_scale;
	int orientation_override; /* -1 auto, else WL_OUTPUT_TRANSFORM_* */
	int repaint_hz;
	bool spawn_client;
	bool debug;
};

struct taiji_server;
void taiji_wallpaper_init(struct taiji_server *server);
void taiji_wallpaper_fini(struct taiji_server *server);

/* Per-button glass cards supplied by the dialog client (e.g. the power
 * menu pills).  Coordinates are layer-local logical pixels. */
#define TAIJI_DIALOG_CARDS_MAX 16
struct taiji_glass_card { int x, y, w, h, radius; };

struct taiji_server {
	struct wl_display *wl_display;
	struct wlr_backend *backend;
	struct wlr_renderer *renderer;
	struct wlr_allocator *allocator;
	struct wlr_compositor *compositor;

	struct wlr_scene *scene;
	struct wlr_scene_output_layout *scene_layout;
	/* Scene order: wallpaper, layer background/bottom, workspace toplevels,
	 * layer top/overlay. Layer-shell surfaces stay above workspaces. */
	struct wlr_scene_tree *background_tree;
	struct wlr_scene_rect *background_rect;
	struct wlr_scene_tree *layer_background_tree;
	struct wlr_scene_tree *layer_bottom_tree;
	struct wlr_scene_tree *toplevel_tree;
	struct wlr_scene_tree *workspace_trees[TAIJI_WORKSPACE_COUNT];
	struct wlr_scene_tree *layer_top_tree;
	/* Backdrop-blur surface for the taiji-osd layer, drawn between TOP and
	 * OVERLAY so the translucent OSD card sees a blurred scene behind it. */
	struct wlr_scene_tree *blur_tree;
	struct wlr_scene_buffer *blur_node;
	struct taiji_blur_buffer *blur_buffer;
	int blur_rect_x, blur_rect_y, blur_rect_w, blur_rect_h;
	struct taiji_glass_card dialog_cards[TAIJI_DIALOG_CARDS_MAX];
	int dialog_card_count;
	struct wlr_scene_tree *layer_overlay_tree;
	struct wlr_scene_tree *osd_tree;
	struct wlr_scene_rect *osd_bg;
	struct wlr_scene_rect *osd_fill;
	enum taiji_workspace active_workspace;

	struct wlr_output_layout *output_layout;
	struct wl_listener wallpaper_layout_change;
	struct wl_listener background_layout_change;
	struct wl_listener osd_layout_change;
	struct wlr_xdg_shell *xdg_shell;
	struct wlr_layer_shell_v1 *layer_shell;
	struct wlr_viewporter *viewporter;
	struct wlr_fractional_scale_manager_v1 *fractional_scale_mgr;
	struct wlr_xdg_decoration_manager_v1 *decoration_mgr;
	struct wlr_xwayland *xwayland;

	struct wlr_seat *seat;
	struct wlr_cursor *cursor;
	struct wlr_xcursor_manager *cursor_mgr;

	struct wlr_virtual_keyboard_manager_v1 *virtual_keyboard_mgr;
	struct wlr_virtual_pointer_manager_v1 *virtual_pointer_mgr;
	struct taiji_text_input_bridge *text_input_bridge;

	struct wl_list outputs;   /* taiji_output.link */
	struct wl_list views;     /* taiji_view.link, mapped only */
	struct wl_list keyboards; /* taiji_keyboard.link */
	struct wl_list layer_surfaces; /* taiji_layer_surface.link */
	struct wl_list x11_views; /* taiji_x11_view.link, mapped only */
	struct wl_list input_trackers; /* taiji_input_tracker.link */

	struct wl_listener new_output;
	struct wl_listener new_xdg_toplevel;
	struct wl_listener new_xdg_popup;
	struct wl_listener new_input;
	struct wl_listener new_virtual_keyboard;
	struct wl_listener new_virtual_pointer;
	struct wl_listener new_layer_surface;
	struct wl_listener new_decoration;
	struct wl_listener new_x11_surface;
	struct wl_listener xwayland_ready;
	struct wl_listener xwayland_destroy;

	struct wl_listener cursor_motion;
	struct wl_listener cursor_motion_absolute;
	struct wl_listener cursor_button;
	struct wl_listener cursor_axis;
	struct wl_listener cursor_frame;
	struct wl_listener cursor_touch_down;
	struct wl_listener cursor_touch_up;
	struct wl_listener cursor_touch_motion;
	struct wl_listener cursor_touch_cancel;
	struct wl_listener cursor_touch_frame;

	struct wl_listener seat_request_cursor;
	struct wl_listener seat_pointer_focus_change;
	struct wl_listener seat_request_set_selection;

	bool has_pointer;
	bool has_keyboard;
	bool has_touch;
	int pointer_count;
	int touch_count;
	bool keyboard_focus_dirty;

	enum taiji_cursor_mode cursor_mode;
	struct taiji_view *grabbed_view;
	double grab_x, grab_y;
	struct wlr_box grab_geobox;
	uint32_t resize_edges;

	struct taiji_config config;
	char socket[108];
	char ipc_path[108];
	char xwayland_display_file[108];
	int ipc_fd;
	pid_t child_pid;
	double output_scale;
	int orientation_override; /* -1 auto, else WL_OUTPUT_TRANSFORM_* */
	int repaint_hz;

	/* Deferred output-power IPC: stop issuing frames, let the pending page
	 * flip retire, then commit from a short timer and answer the client. */
	int deferred_ws_client;
	bool deferred_ws_pending;
	int deferred_ws_kind; /* 0 = workspace switch, 1 = overlay on */
	enum taiji_workspace deferred_ws;
	uint64_t deferred_ws_min_seq;
	struct wl_event_source *deferred_ws_timer;
	bool overlay_active;

	int output_power_client;
	bool output_power_pending;
	bool output_power_on;
	bool output_power_pause;
	struct wl_event_source *output_power_timer;

	struct wl_event_source *ipc_source;
	struct wl_event_source *repaint_source;
	struct wl_event_source *osd_source;
	struct wl_event_source *sigint_source;
	struct wl_event_source *sigterm_source;
	struct wl_event_source *sigchld_source;
	struct wl_event_source *trim_source;
	bool ipc_socket_created;
	bool wallpaper_inited;
};

bool taiji_server_init(struct taiji_server *server,
	const struct taiji_config *config);
bool taiji_server_start(struct taiji_server *server);
void taiji_server_run(struct taiji_server *server);
void taiji_server_fini(struct taiji_server *server);

void taiji_server_spawn_client(struct taiji_server *server);
void taiji_server_terminate(struct taiji_server *server);

void taiji_workspace_switch(struct taiji_server *server,
	enum taiji_workspace workspace);
void taiji_workspace_focus(struct taiji_server *server);
struct taiji_view *taiji_focused_view(struct taiji_server *server);
bool taiji_server_set_output_scale(struct taiji_server *server, double scale);
bool taiji_server_set_output_transform(struct taiji_server *server,
	int transform_override);
uint64_t taiji_workspace_latest_seq(struct taiji_server *server,
	enum taiji_workspace workspace);
/* Temporarily composite the Taiji workspace above the active app workspace
 * without changing active_workspace (used for the in-app screenshot preview). */
void taiji_workspace_set_overlay(struct taiji_server *server, bool on);

#endif

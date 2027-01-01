#define _POSIX_C_SOURCE 200809L

#include <getopt.h>
#ifdef __linux__
#include <malloc.h>
#endif
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <wlr/util/log.h>

#include "taiji-compositor/server.h"

static void usage(const char *argv0) {
	fprintf(stderr,
		"Usage: %s [options]\n"
		"\n"
		"  -s COMMAND   startup client (default: $TAIJI_STARTUP_CMD or '%s')\n"
		"  -S SOCKET    Wayland socket name (default: $TAIJI_SOCKET or '%s')\n"
		"  -w NAME      initial workspace: taiji|app|taiji-transition\n"
		"  -I PATH      control socket path/name (default: %s)\n"
		"  -r SCALE     output scale (default: $TAIJI_OUTPUT_SCALE or 1.0)\n"
		"  -O ORIENT    auto|normal|left|right|upside-down (default: auto)\n"
		"  -n           do not spawn a startup client\n"
		"  -d           verbose wlroots logging\n"
		"  -h           show this help\n"
		"\n"
		"Nested mode:\n"
		"  WLR_BACKENDS=wayland WAYLAND_DISPLAY=wayland-1 XDG_RUNTIME_DIR=/run/user/1000 \\\n"
		"    %s -s weston-terminal\n"
		"\n"
		"Headless smoke test:\n"
		"  WLR_BACKENDS=headless WLR_HEADLESS_OUTPUTS=1 WLR_RENDERER=pixman \\\n"
		"    %s -n\n",
		argv0, TAIJI_DEFAULT_STARTUP_CMD, TAIJI_DEFAULT_SOCKET,
		TAIJI_DEFAULT_IPC_SOCKET, argv0, argv0);
}

static int parse_orientation(const char *value) {
	if (value == NULL || *value == '\0' || strcmp(value, "auto") == 0) {
		return -1;
	}
	if (strcmp(value, "normal") == 0 || strcmp(value, "0") == 0) {
		return 0;
	}
	if (strcmp(value, "left") == 0 || strcmp(value, "90") == 0) {
		return 90;
	}
	if (strcmp(value, "upside-down") == 0 || strcmp(value, "180") == 0) {
		return 180;
	}
	if (strcmp(value, "right") == 0 || strcmp(value, "270") == 0) {
		return 270;
	}
	return -1;
}

static double parse_scale(const char *value) {
	char *end = NULL;
	double scale = value != NULL ? strtod(value, &end) : 0.0;
	if (end == value || scale < 0.5 || scale > 4.0) {
		return 1.0;
	}
	return scale;
}

int main(int argc, char *argv[]) {
#ifdef __linux__
    /* Many short-lived GTK/Pango/audio threads would otherwise create one
     * 64 MB malloc arena each; keep the arena count small to cut RSS/PSS. */
    mallopt(M_ARENA_MAX, 2);
#endif

	signal(SIGPIPE, SIG_IGN);
	struct taiji_config config = {
		.socket_name = getenv("TAIJI_SOCKET"),
		.startup_cmd = getenv("TAIJI_STARTUP_CMD"),
		.initial_workspace = getenv("TAIJI_WORKSPACE"),
		.ipc_path = getenv("TAIJI_IPC_SOCKET"),
		.output_scale = parse_scale(getenv("TAIJI_OUTPUT_SCALE")),
		.orientation_override = -1,
		.repaint_hz = getenv("TAIJI_REPAINT_HZ") != NULL ?
			atoi(getenv("TAIJI_REPAINT_HZ")) : 30,
		.spawn_client = getenv("TAIJI_NO_CLIENT") == NULL,
		.debug = false,
	};

	if (getenv("TAIJI_OUTPUT_TRANSFORM") != NULL) {
		config.orientation_override = parse_orientation(
			getenv("TAIJI_OUTPUT_TRANSFORM"));
	} else {
		config.orientation_override = parse_orientation(
			getenv("TAIJI_ORIENTATION"));
	}

	int c;
	while ((c = getopt(argc, argv, "s:S:w:I:r:O:ndh")) != -1) {
		switch (c) {
		case 's':
			config.startup_cmd = optarg;
			config.spawn_client = true;
			break;
		case 'S':
			config.socket_name = optarg;
			break;
		case 'w':
			config.initial_workspace = optarg;
			break;
		case 'I':
			config.ipc_path = optarg;
			break;
		case 'r':
			config.output_scale = parse_scale(optarg);
			break;
		case 'O':
			config.orientation_override = parse_orientation(optarg);
			break;
		case 'n':
			config.spawn_client = false;
			break;
		case 'd':
			config.debug = true;
			break;
		case 'h':
			usage(argv[0]);
			return 0;
		default:
			usage(argv[0]);
			return 1;
		}
	}
	if (optind < argc) {
		usage(argv[0]);
		return 1;
	}

	if (config.startup_cmd == NULL) {
		config.startup_cmd = TAIJI_DEFAULT_STARTUP_CMD;
	}
	if (!config.spawn_client) {
		config.startup_cmd = NULL;
	}

	wlr_log_init(config.debug ? WLR_DEBUG : WLR_INFO, NULL);

	struct taiji_server server;
	if (!taiji_server_init(&server, &config)) {
		wlr_log(WLR_ERROR, "compositor init failed");
		taiji_server_fini(&server);
		return 1;
	}
	if (!taiji_server_start(&server)) {
		wlr_log(WLR_ERROR, "compositor backend failed to start");
		taiji_server_fini(&server);
		return 1;
	}

	wlr_log(WLR_INFO, "Taiji compositor (phase 1) ready on %s",
		server.socket);
	taiji_server_run(&server);

	wlr_log(WLR_INFO, "shutting down");
	taiji_server_fini(&server);
	return 0;
}

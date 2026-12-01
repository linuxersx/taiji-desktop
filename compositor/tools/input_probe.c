#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <linux/input-event-codes.h>
#include <sys/mman.h>
#include <wayland-client.h>
#include <xkbcommon/xkbcommon.h>

#include "virtual-keyboard-unstable-v1-client-protocol.h"
#include "wlr-virtual-pointer-unstable-v1-client-protocol.h"

struct probe {
	struct wl_display *display;
	struct wl_registry *registry;
	struct wl_seat *seat;
	struct zwp_virtual_keyboard_manager_v1 *keyboard_manager;
	struct zwlr_virtual_pointer_manager_v1 *pointer_manager;
};

static uint32_t now_ms(void) {
	struct timespec ts;
	clock_gettime(CLOCK_MONOTONIC, &ts);
	return (uint32_t)(ts.tv_sec * 1000 + ts.tv_nsec / 1000000);
}

static void registry_global(void *data, struct wl_registry *registry,
		uint32_t name, const char *interface, uint32_t version) {
	struct probe *probe = data;
	(void)version;

	if (strcmp(interface, wl_seat_interface.name) == 0) {
		probe->seat = wl_registry_bind(registry, name,
			&wl_seat_interface, 1);
	} else if (strcmp(interface,
			zwp_virtual_keyboard_manager_v1_interface.name) == 0) {
		probe->keyboard_manager = wl_registry_bind(registry, name,
			&zwp_virtual_keyboard_manager_v1_interface, 1);
	} else if (strcmp(interface,
			zwlr_virtual_pointer_manager_v1_interface.name) == 0) {
		probe->pointer_manager = wl_registry_bind(registry, name,
			&zwlr_virtual_pointer_manager_v1_interface, 1);
	}
}

static void registry_global_remove(void *data, struct wl_registry *registry,
		uint32_t name) {
	(void)data;
	(void)registry;
	(void)name;
}

static const struct wl_registry_listener registry_listener = {
	.global = registry_global,
	.global_remove = registry_global_remove,
};

static void seat_capabilities(void *data, struct wl_seat *seat,
		uint32_t caps) {
	(void)data;
	(void)seat;
	fprintf(stderr, "input-probe: seat caps=0x%x\n", caps);
}

static void seat_name(void *data, struct wl_seat *seat, const char *name) {
	(void)data;
	(void)seat;
	fprintf(stderr, "input-probe: seat name=%s\n", name);
}

static const struct wl_seat_listener seat_listener = {
	.capabilities = seat_capabilities,
	.name = seat_name,
};

static int send_keymap(struct zwp_virtual_keyboard_v1 *keyboard,
		struct xkb_keymap *keymap) {
	char *text = xkb_keymap_get_as_string(keymap,
		XKB_KEYMAP_FORMAT_TEXT_V1);
	if (text == NULL) {
		fprintf(stderr, "input-probe: keymap serialization failed\n");
		return -1;
	}
	size_t size = strlen(text) + 1;

	int fd = memfd_create("taiji-virtual-keymap", MFD_CLOEXEC);
	if (fd < 0) {
		fprintf(stderr, "input-probe: memfd_create: %s\n", strerror(errno));
		free(text);
		return -1;
	}
	if (ftruncate(fd, (off_t)size) != 0) {
		fprintf(stderr, "input-probe: ftruncate: %s\n", strerror(errno));
		close(fd);
		free(text);
		return -1;
	}
	void *map = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
	if (map == MAP_FAILED) {
		fprintf(stderr, "input-probe: mmap: %s\n", strerror(errno));
		close(fd);
		free(text);
		return -1;
	}
	memcpy(map, text, size);
	munmap(map, size);
	free(text);
	lseek(fd, 0, SEEK_SET);

	zwp_virtual_keyboard_v1_keymap(keyboard,
		WL_KEYBOARD_KEYMAP_FORMAT_XKB_V1, fd, (uint32_t)size);
	close(fd);
	return 0;
}

static bool find_keycode(struct xkb_keymap *keymap, xkb_keysym_t keysym,
		uint32_t *keycode_out, int *level_out) {
	xkb_keycode_t min = xkb_keymap_min_keycode(keymap);
	xkb_keycode_t max = xkb_keymap_max_keycode(keymap);

	for (xkb_keycode_t keycode = min; keycode <= max; keycode++) {
		for (int level = 0; level <= 1; level++) {
			const xkb_keysym_t *syms = NULL;
			int nsyms = xkb_keymap_key_get_syms_by_level(keymap,
				keycode, 0, level, &syms);
			for (int i = 0; i < nsyms; i++) {
				if (syms[i] == keysym) {
					*keycode_out = keycode;
					*level_out = level;
					return true;
				}
			}
		}
	}
	return false;
}

static void send_key_xkb(struct zwp_virtual_keyboard_v1 *keyboard,
		uint32_t xkb_keycode, uint32_t state) {
	zwp_virtual_keyboard_v1_key(keyboard, now_ms(), xkb_keycode - 8, state);
}

static void send_key_evdev(struct zwp_virtual_keyboard_v1 *keyboard,
		uint32_t evdev_keycode, uint32_t state) {
	zwp_virtual_keyboard_v1_key(keyboard, now_ms(), evdev_keycode, state);
}

static int type_text(struct probe *probe, struct xkb_keymap *keymap,
		const char *text) {
	struct zwp_virtual_keyboard_v1 *keyboard =
		zwp_virtual_keyboard_manager_v1_create_virtual_keyboard(
			probe->keyboard_manager, probe->seat);
	if (keyboard == NULL) {
		fprintf(stderr, "input-probe: virtual keyboard creation failed\n");
		return -1;
	}
	if (send_keymap(keyboard, keymap) != 0) {
		zwp_virtual_keyboard_v1_destroy(keyboard);
		return -1;
	}
	wl_display_roundtrip(probe->display);

	for (const char *p = text; *p != '\0'; p++) {
		xkb_keysym_t keysym = xkb_utf32_to_keysym((uint32_t)(unsigned char)*p);
		if (keysym == XKB_KEY_NoSymbol) {
			fprintf(stderr, "input-probe: no keysym for '%c'\n", *p);
			continue;
		}
		uint32_t keycode = 0;
		int level = 0;
		if (!find_keycode(keymap, keysym, &keycode, &level)) {
			fprintf(stderr, "input-probe: no keycode for '%c'\n", *p);
			continue;
		}
		if (level == 1) {
			send_key_evdev(keyboard, KEY_LEFTSHIFT,
				WL_KEYBOARD_KEY_STATE_PRESSED);
			zwp_virtual_keyboard_v1_modifiers(keyboard, 1, 0, 0, 0);
		}
		send_key_xkb(keyboard, keycode, WL_KEYBOARD_KEY_STATE_PRESSED);
		send_key_xkb(keyboard, keycode, WL_KEYBOARD_KEY_STATE_RELEASED);
		if (level == 1) {
			send_key_evdev(keyboard, KEY_LEFTSHIFT,
				WL_KEYBOARD_KEY_STATE_RELEASED);
			zwp_virtual_keyboard_v1_modifiers(keyboard, 0, 0, 0, 0);
		}
		wl_display_flush(probe->display);
		struct timespec delay = { .tv_sec = 0, .tv_nsec = 25000000 };
		nanosleep(&delay, NULL);
	}

	send_key_evdev(keyboard, KEY_ENTER, WL_KEYBOARD_KEY_STATE_PRESSED);
	send_key_evdev(keyboard, KEY_ENTER, WL_KEYBOARD_KEY_STATE_RELEASED);
	wl_display_flush(probe->display);
	fprintf(stderr, "input-probe: typed %zu characters + Enter\n",
		strlen(text));

	struct timespec delay = { .tv_sec = 0, .tv_nsec = 150000000 };
	nanosleep(&delay, NULL);
	zwp_virtual_keyboard_v1_destroy(keyboard);
	wl_display_roundtrip(probe->display);
	return 0;
}

static int click_pointer(struct probe *probe, double nx, double ny) {
	struct zwlr_virtual_pointer_v1 *pointer =
		zwlr_virtual_pointer_manager_v1_create_virtual_pointer(
			probe->pointer_manager, probe->seat);
	if (pointer == NULL) {
		fprintf(stderr, "input-probe: virtual pointer creation failed\n");
		return -1;
	}

	const uint32_t extent = 1000;
	uint32_t x = (uint32_t)(nx * extent);
	uint32_t y = (uint32_t)(ny * extent);
	zwlr_virtual_pointer_v1_motion_absolute(pointer, now_ms(), x, y,
		extent, extent);
	zwlr_virtual_pointer_v1_frame(pointer);
	wl_display_flush(probe->display);

	struct timespec delay = { .tv_sec = 0, .tv_nsec = 200000000 };
	nanosleep(&delay, NULL);

	zwlr_virtual_pointer_v1_button(pointer, now_ms(), BTN_LEFT,
		WL_POINTER_BUTTON_STATE_PRESSED);
	zwlr_virtual_pointer_v1_frame(pointer);
	wl_display_flush(probe->display);
	delay.tv_nsec = 80000000;
	nanosleep(&delay, NULL);
	zwlr_virtual_pointer_v1_button(pointer, now_ms(), BTN_LEFT,
		WL_POINTER_BUTTON_STATE_RELEASED);
	zwlr_virtual_pointer_v1_frame(pointer);
	wl_display_flush(probe->display);

	fprintf(stderr, "input-probe: pointer click at %.3f,%.3f\n", nx, ny);
	delay.tv_nsec = 100000000;
	nanosleep(&delay, NULL);
	zwlr_virtual_pointer_v1_destroy(pointer);
	wl_display_roundtrip(probe->display);
	return 0;
}

static void usage(const char *argv0) {
	fprintf(stderr,
		"Usage: %s [--text TEXT] [--click X Y] [--no-click] [--no-keys]\n"
		"  Coordinates for --click are normalized 0..1 across the output.\n",
		argv0);
}

int main(int argc, char *argv[]) {
	const char *text = "echo PHASE1_KEY_OK";
	double click_x = 0.40, click_y = 0.40;
	bool do_click = true, do_keys = true;

	for (int i = 1; i < argc; i++) {
		if (strcmp(argv[i], "--text") == 0 && i + 1 < argc) {
			text = argv[++i];
		} else if (strcmp(argv[i], "--click") == 0 && i + 2 < argc) {
			click_x = strtod(argv[++i], NULL);
			click_y = strtod(argv[++i], NULL);
		} else if (strcmp(argv[i], "--no-click") == 0) {
			do_click = false;
		} else if (strcmp(argv[i], "--no-keys") == 0) {
			do_keys = false;
		} else {
			usage(argv[0]);
			return 2;
		}
	}

	struct probe probe = {0};
	probe.display = wl_display_connect(NULL);
	if (probe.display == NULL) {
		fprintf(stderr, "input-probe: cannot connect to %s\n",
			getenv("WAYLAND_DISPLAY") != NULL ?
			getenv("WAYLAND_DISPLAY") : "(unset WAYLAND_DISPLAY)");
		return 1;
	}
	probe.registry = wl_display_get_registry(probe.display);
	wl_registry_add_listener(probe.registry, &registry_listener, &probe);
	wl_display_roundtrip(probe.display);
	wl_display_roundtrip(probe.display);

	if (probe.seat == NULL) {
		fprintf(stderr, "input-probe: compositor did not advertise wl_seat\n");
		return 1;
	}
	wl_seat_add_listener(probe.seat, &seat_listener, &probe);
	wl_display_roundtrip(probe.display);

	if (do_click) {
		if (probe.pointer_manager == NULL) {
			fprintf(stderr, "input-probe: no wlr virtual pointer manager\n");
			return 1;
		}
		if (click_pointer(&probe, click_x, click_y) != 0) {
			return 1;
		}
	}

	if (do_keys) {
		if (probe.keyboard_manager == NULL) {
			fprintf(stderr, "input-probe: no virtual keyboard manager\n");
			return 1;
		}
		struct xkb_context *context =
			xkb_context_new(XKB_CONTEXT_NO_FLAGS);
		struct xkb_keymap *keymap = xkb_keymap_new_from_names(context,
			NULL, XKB_KEYMAP_COMPILE_NO_FLAGS);
		if (keymap == NULL) {
			fprintf(stderr, "input-probe: failed to build keymap\n");
			return 1;
		}
		int ret = type_text(&probe, keymap, text);
		xkb_keymap_unref(keymap);
		xkb_context_unref(context);
		if (ret != 0) {
			return 1;
		}
	}

	fprintf(stderr, "input-probe: done\n");
	wl_display_disconnect(probe.display);
	return 0;
}

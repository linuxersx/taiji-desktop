#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <xcb/xcb.h>

int main(void) {
	int screen_num = 0;
	xcb_connection_t *c = xcb_connect(NULL, &screen_num);
	if (xcb_connection_has_error(c)) {
		fprintf(stderr, "x11-probe: cannot connect to X\n");
		return 1;
	}
	const xcb_setup_t *setup = xcb_get_setup(c);
	xcb_screen_iterator_t iter = xcb_setup_roots_iterator(setup);
	for (int i = 0; i < screen_num; i++) {
		xcb_screen_next(&iter);
	}
	xcb_screen_t *screen = iter.data;

	uint32_t values[] = { screen->white_pixel, XCB_EVENT_MASK_EXPOSURE |
		XCB_EVENT_MASK_KEY_PRESS | XCB_EVENT_MASK_BUTTON_PRESS |
		XCB_EVENT_MASK_STRUCTURE_NOTIFY | XCB_EVENT_MASK_FOCUS_CHANGE };
	xcb_window_t win = xcb_generate_id(c);
	xcb_create_window(c, XCB_COPY_FROM_PARENT, win, screen->root,
		64, 48, 640, 480, 0, XCB_WINDOW_CLASS_INPUT_OUTPUT,
		screen->root_visual, XCB_CW_BACK_PIXEL | XCB_CW_EVENT_MASK, values);
	xcb_change_property(c, XCB_PROP_MODE_REPLACE, win, XCB_ATOM_WM_NAME,
		XCB_ATOM_STRING, 8, strlen("x11-probe"), "x11-probe");
	xcb_map_window(c, win);
	xcb_flush(c);

	fprintf(stderr, "x11-probe: window 0x%x mapped on screen %d\n", win, screen_num);
	for (;;) {
		xcb_generic_event_t *ev = xcb_wait_for_event(c);
		if (ev == NULL) {
			break;
		}
		uint8_t type = ev->response_type & 0x7f;
		if (type == XCB_KEY_PRESS) {
			xcb_key_press_event_t *k = (void *)ev;
			fprintf(stderr, "x11-probe: KEY keycode=%u\n", k->detail);
			uint32_t color[] = { 0x00ff0000 };
			xcb_change_window_attributes(c, win, XCB_CW_BACK_PIXEL, color);
			xcb_clear_area(c, 0, win, 0, 0, 0, 0);
			xcb_flush(c);
		} else if (type == XCB_BUTTON_PRESS) {
			xcb_button_press_event_t *b = (void *)ev;
			fprintf(stderr, "x11-probe: BUTTON button=%u at %d,%d\n",
				b->detail, b->event_x, b->event_y);
			uint32_t color[] = { 0x0000ff00 };
			xcb_change_window_attributes(c, win, XCB_CW_BACK_PIXEL, color);
			xcb_clear_area(c, 0, win, 0, 0, 0, 0);
			xcb_flush(c);
		} else if (type == XCB_FOCUS_IN) {
			fprintf(stderr, "x11-probe: FOCUS_IN\n");
		} else if (type == XCB_EXPOSE) {
			xcb_clear_area(c, 0, win, 0, 0, 0, 0);
			xcb_flush(c);
		}
		free(ev);
	}
	xcb_disconnect(c);
	return 0;
}

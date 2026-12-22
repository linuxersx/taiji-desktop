#include <fcntl.h>
#include <sys/ioctl.h>
#include <linux/input.h>
#include <linux/uinput.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>

static void emit(int fd, int type, int code, int value) {
	struct input_event ev = { .type = type, .code = code, .value = value };
	write(fd, &ev, sizeof(ev));
}
static void syn(int fd) { emit(fd, EV_SYN, SYN_REPORT, 0); }
static void sleep_ms(long ms) { struct timespec ts={0,ms*1000000}; nanosleep(&ts,NULL); }

int main(int argc, char **argv) {
	int fd = open("/dev/uinput", O_WRONLY | O_NONBLOCK);
	if (fd < 0) { perror("open uinput"); return 1; }
	ioctl(fd, UI_SET_EVBIT, EV_SYN);
	ioctl(fd, UI_SET_EVBIT, EV_KEY);
	ioctl(fd, UI_SET_EVBIT, EV_ABS);
	ioctl(fd, UI_SET_KEYBIT, BTN_TOUCH);
	ioctl(fd, UI_SET_PROPBIT, INPUT_PROP_DIRECT);
	int codes[] = { ABS_MT_SLOT, ABS_MT_TRACKING_ID, ABS_MT_POSITION_X,
		ABS_MT_POSITION_Y, ABS_X, ABS_Y };
	for (unsigned i = 0; i < sizeof(codes)/sizeof(codes[0]); i++)
		ioctl(fd, UI_SET_ABSBIT, codes[i]);
	struct uinput_abs_setup ax = { .code = ABS_MT_POSITION_X,
		.absinfo = { .minimum = 0, .maximum = 1279, .resolution = 1 } };
	struct uinput_abs_setup ay = { .code = ABS_MT_POSITION_Y,
		.absinfo = { .minimum = 0, .maximum = 719, .resolution = 1 } };
	struct uinput_abs_setup ax2 = { .code = ABS_X,
		.absinfo = { .minimum = 0, .maximum = 1279, .resolution = 1 } };
	struct uinput_abs_setup ay2 = { .code = ABS_Y,
		.absinfo = { .minimum = 0, .maximum = 719, .resolution = 1 } };
	ioctl(fd, UI_ABS_SETUP, &ax); ioctl(fd, UI_ABS_SETUP, &ay);
	ioctl(fd, UI_ABS_SETUP, &ax2); ioctl(fd, UI_ABS_SETUP, &ay2);
	struct uinput_setup us = {0};
	snprintf(us.name, UINPUT_MAX_NAME_SIZE, "taiji-test-touch");
	us.id.bustype = BUS_VIRTUAL; us.id.vendor = 0x1; us.id.product = 0x1;
	ioctl(fd, UI_DEV_SETUP, &us);
	if (ioctl(fd, UI_DEV_CREATE) < 0) { perror("UI_DEV_CREATE"); return 1; }
	sleep_ms(800);
	if (argc > 1 && strcmp(argv[1], "hold") == 0) {
		fprintf(stderr, "uinput touch ready\n");
		sleep(15);
		ioctl(fd, UI_DEV_DESTROY); close(fd); return 0;
	}
	const char *dir = argc > 1 ? argv[1] : "left";
	if ((strcmp(dir, "down") == 0) && argc > 3) {
		int x = atoi(argv[2]), y = atoi(argv[3]);
		emit(fd, EV_ABS, ABS_MT_SLOT, 0);
		emit(fd, EV_ABS, ABS_MT_TRACKING_ID, 1);
		emit(fd, EV_ABS, ABS_MT_POSITION_X, x);
		emit(fd, EV_ABS, ABS_MT_POSITION_Y, y);
		emit(fd, EV_KEY, BTN_TOUCH, 1); syn(fd);
		sleep(8);
		emit(fd, EV_ABS, ABS_MT_TRACKING_ID, -1);
		emit(fd, EV_KEY, BTN_TOUCH, 0); syn(fd);
		sleep_ms(300); ioctl(fd, UI_DEV_DESTROY); close(fd); return 0;
	}
	if (strcmp(dir, "tap") == 0 && argc > 3) {
		int x = atoi(argv[2]), y = atoi(argv[3]);
		emit(fd, EV_ABS, ABS_MT_SLOT, 0);
		emit(fd, EV_ABS, ABS_MT_TRACKING_ID, 1);
		emit(fd, EV_ABS, ABS_MT_POSITION_X, x);
		emit(fd, EV_ABS, ABS_MT_POSITION_Y, y);
		emit(fd, EV_KEY, BTN_TOUCH, 1); syn(fd); sleep_ms(100);
		emit(fd, EV_ABS, ABS_MT_TRACKING_ID, -1);
		emit(fd, EV_KEY, BTN_TOUCH, 0); syn(fd);
		sleep_ms(300); ioctl(fd, UI_DEV_DESTROY); close(fd); return 0;
	}
	int y = 230;
	int start = strcmp(dir, "right") == 0 ? 150 : 1100;
	int end = strcmp(dir, "right") == 0 ? 1100 : 150;
	emit(fd, EV_ABS, ABS_MT_SLOT, 0);
	emit(fd, EV_ABS, ABS_MT_TRACKING_ID, 1);
	emit(fd, EV_ABS, ABS_MT_POSITION_X, start);
	emit(fd, EV_ABS, ABS_MT_POSITION_Y, y);
	emit(fd, EV_KEY, BTN_TOUCH, 1); syn(fd); sleep_ms(80);
	for (int i = 1; i <= 12; i++) {
		int x = start + (end - start) * i / 12;
		emit(fd, EV_ABS, ABS_MT_POSITION_X, x);
		emit(fd, EV_ABS, ABS_MT_POSITION_Y, y); syn(fd); sleep_ms(16);
	}
	emit(fd, EV_ABS, ABS_MT_TRACKING_ID, -1);
	emit(fd, EV_KEY, BTN_TOUCH, 0); syn(fd);
	sleep_ms(300);
	ioctl(fd, UI_DEV_DESTROY); close(fd);
	return 0;
}

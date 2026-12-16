#define _POSIX_C_SOURCE 200809L

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

static void usage(const char *argv0) {
	fprintf(stderr,
		"Usage: %s [--socket PATH] COMMAND [ARGS...]\n"
		"Commands: workspace NAME | workspace-when-committed NAME SEQ | view-seq NAME\n"
		"          overlay on|off | overlay-when-committed on SEQ\n"
		"          focus next|APP_ID | fullscreen [on|off]\n"
		"          query focused | query windows | get_tree | get_outputs\n"
		"          capture TARGET OUT [MAX_W] [PGID] [FULL_OUT]\n"
		"          set-output-scale F | set-output-transform normal|90|180|270|auto\n"
		"          set-output-power off|on\n"
		"          workspaces | ping\n"
		"Socket defaults to $TAIJI_COMPOSITOR_SOCKET or\n"
		"$XDG_RUNTIME_DIR/taiji-compositor.sock\n",
		argv0);
}

int main(int argc, char *argv[]) {
	const char *socket_path = getenv("TAIJI_COMPOSITOR_SOCKET");
	int argi = 1;

	if (argi < argc && (strcmp(argv[argi], "--help") == 0 ||
			strcmp(argv[argi], "-h") == 0)) {
		usage(argv[0]);
		return 0;
	}

	if (argi < argc && strcmp(argv[argi], "--socket") == 0) {
		if (argi + 1 >= argc) {
			usage(argv[0]);
			return 2;
		}
		socket_path = argv[argi + 1];
		argi += 2;
	}
	if (socket_path == NULL || socket_path[0] == '\0') {
		const char *runtime = getenv("XDG_RUNTIME_DIR");
		static char fallback[256];
		snprintf(fallback, sizeof(fallback), "%s/taiji-compositor.sock",
			runtime != NULL ? runtime : "/tmp");
		socket_path = fallback;
	}
	if (argi >= argc) {
		usage(argv[0]);
		return 2;
	}

	char command[1024] = {0};
	size_t used = 0;
	for (int i = argi; i < argc; i++) {
		int n = snprintf(command + used, sizeof(command) - used, "%s%s",
			i == argi ? "" : " ", argv[i]);
		if (n < 0 || (size_t)n >= sizeof(command) - used) {
			fprintf(stderr, "taiji-ctl: command too long\n");
			return 2;
		}
		used += (size_t)n;
	}
	snprintf(command + used, sizeof(command) - used, "\n");

	int fd = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
	if (fd < 0) {
		perror("taiji-ctl: socket");
		return 1;
	}
	struct sockaddr_un addr = { .sun_family = AF_UNIX };
	snprintf(addr.sun_path, sizeof(addr.sun_path), "%s", socket_path);
	if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
		fprintf(stderr, "taiji-ctl: cannot connect to %s: %s\n",
			socket_path, strerror(errno));
		close(fd);
		return 1;
	}
	if (write(fd, command, strlen(command)) < 0) {
		perror("taiji-ctl: write");
		close(fd);
		return 1;
	}

	char reply[8192];
	size_t total = 0;
	ssize_t n;
	while ((n = read(fd, reply + total, sizeof(reply) - 1 - total)) > 0) {
		total += (size_t)n;
		if (total >= sizeof(reply) - 1) {
			break;
		}
	}
	reply[total] = '\0';
	fputs(reply, stdout);
	close(fd);

	int failed = strncmp(reply, "error", 5) == 0;
	return failed ? 1 : 0;
}

#ifndef TAIJI_COMPOSITOR_IPC_H
#define TAIJI_COMPOSITOR_IPC_H

#include "taiji-compositor/server.h"

bool taiji_ipc_init(struct taiji_server *server);
void taiji_ipc_fini(struct taiji_server *server);

/* Answer a deferred set-output-power request after its DRM commit. */
void taiji_ipc_finish_output_power(struct taiji_server *server, bool ok,
	const char *err);

#endif

#ifndef TAIJI_COMPOSITOR_OSD_H
#define TAIJI_COMPOSITOR_OSD_H

#include "taiji-compositor/server.h"

void taiji_osd_init(struct taiji_server *server);
void taiji_osd_fini(struct taiji_server *server);
void taiji_osd_show(struct taiji_server *server, int percent, bool brightness,
	bool muted);
void taiji_osd_hide(struct taiji_server *server);

#endif

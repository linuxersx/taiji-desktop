#ifndef TAIJI_COMPOSITOR_THUMBNAIL_H
#define TAIJI_COMPOSITOR_THUMBNAIL_H

#include <stdbool.h>
#include <stddef.h>
#include <sys/types.h>

#include "taiji-compositor/server.h"

/* Render one mapped view (or Taiji itself) into a PNG thumbnail directly from
 * the compositor's scene graph.  This works even when the view's workspace is
 * hidden, avoids wlr-screencopy/grim timing and focus races, and returns the
 * exact content the compositor holds for that window.
 *
 * target: NULL/""/"focused", "taiji"/"self", or a numeric pid.
 * pgid:   optional process-group id used to match a managed app whose view
 *         belongs to a child process (ignored when <= 0).
 * out:    destination PNG; scaled down to max_width (if > 0) preserving aspect.
 * full_out: optional second full-resolution PNG written in the same render.
 */
bool taiji_thumbnail_capture(struct taiji_server *server, const char *target,
		pid_t pgid, const char *out, int max_width, const char *full_out,
		char *err, size_t err_size);

#endif

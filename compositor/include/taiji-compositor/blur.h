#ifndef TAIJI_COMPOSITOR_BLUR_H
#define TAIJI_COMPOSITOR_BLUR_H

#include <stdbool.h>

#include "taiji-compositor/server.h"

struct wlr_output;

/* Backdrop glass for layer-shell surfaces whose namespace is "taiji-osd".
 *
 * The scene behind the OSD is rendered once, the region under the OSD is
 * read back, box-blurred on the CPU and inserted into the scene just below the
 * overlay layer.  The OSD's own translucent card then samples that blurred
 * backdrop.  The capture is refreshed when the OSD appears or changes size.
 */
void taiji_blur_init(struct taiji_server *server);
/* Optional early call right after the renderer is created, while the GLES
 * context is still current. */
void taiji_blur_gpu_init(struct taiji_server *server);
/* True when the GPU liquid-glass material compiled and is usable. */
bool taiji_blur_gpu_ready(void);
void taiji_blur_fini(struct taiji_server *server);

/* Ask for a new snapshot for the output that owns this layer surface. */
void taiji_blur_mark_dirty(struct taiji_server *server, struct wlr_output *output);
/* Force a refresh even if the OSD rect did not change (used on map/unmap). */
void taiji_blur_mark_force(struct taiji_server *server, struct wlr_output *output);

/* Called from a frame handler before the scene commit. */
void taiji_blur_before_commit(struct taiji_server *server,
	struct wlr_output *output);

#endif

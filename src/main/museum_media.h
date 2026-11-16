// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_MUSEUM_MEDIA_H
#define TAIJI_MUSEUM_MEDIA_H

#include <stdbool.h>
#include <stddef.h>

struct App;

/* Unpack a user-supplied media pack zip into the config directory, validate
 * <game_id>/<region>/<kind>.webp and switch Taiji to it. Runs in a worker
 * thread; call museum_media_poll() from the frame loop. */
void museum_media_import_start(struct App *app, const char *zip_path);
void museum_media_poll(struct App *app);

/* Apply config.media_dir to the 3D layer (also used at startup). */
void museum_media_apply(struct App *app);

/* Count .webp files under a pack root and pick the actual image root.
 * Returns 0 when the layout is not a media pack. */
int museum_media_scan(const char *root, char *image_root, size_t image_root_size);

#endif

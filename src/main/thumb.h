// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_THUMB_H
#define TAIJI_THUMB_H

/* Return a small cached WebP thumbnail for an image, or NULL when the source
 * is unsupported/unreadable.  The returned string is heap allocated.
 * If out_aspect is non-NULL it receives width / height of the image. */
char *thumb_ensure(const char *src_path, float *out_aspect);
/* Gallery/screenshot thumbnail (max 480 px, cached under taiji/shots). */
char *thumb_ensure_shots(const char *src_path);

/* Best-effort cleanup of stale thumbnail files older than max_age_days. */
void thumb_prune(int max_age_days);

#endif

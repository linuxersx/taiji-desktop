// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_USER_AVATAR_H
#define TAIJI_USER_AVATAR_H

#include <stdbool.h>
#include <stddef.h>

/* Resolve the current user's Linux avatar and return a cached square PNG
 * suitable for LVGL.  Sources (newest mtime wins):
 *   - AccountsService org.freedesktop.Accounts User.Icon (KDE/GNOME)
 *   - ~/.face.icon / ~/.face (SDDM & classic desktop)
 *   - /usr/share/sddm/faces/<user>.face.icon (or FacesDir from sddm.conf)
 * Returns NULL when no custom avatar is configured.  Returned pointer is a
 * static buffer valid until the next call. */
const char *user_avatar_ui_path(void);

/* Normalize an image (PNG/JPG/WebP/BMP, center-cropped square 512px PNG),
 * write ~/.face + ~/.face.icon and push it to AccountsService via D-Bus. */
bool user_avatar_set_file(const char *src_path, char *err, size_t err_size);

/* Clear ~/.face / ~/.face.icon and AccountsService icon (back to default). */
bool user_avatar_reset(char *err, size_t err_size);

/* Built-in avatar list from <assets>/avatars, sorted by filename. */
void user_avatar_builtin_rescan(void);
int user_avatar_builtin_count(void);
const char *user_avatar_builtin_path(int index);
const char *user_avatar_builtin_label(int index);

#endif

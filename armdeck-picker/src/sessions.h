// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_SESSION_PICKER_SESSIONS_H
#define TAIJI_SESSION_PICKER_SESSIONS_H

#include <stdbool.h>
#include <stddef.h>

#ifndef PATH_MAX
#define PATH_MAX 4096
#endif

typedef enum {
    SESSION_TYPE_WAYLAND = 0,
    SESSION_TYPE_X11 = 1,
} SessionType;

typedef struct {
    char id[160];        /* desktop file id, without ".desktop" */
    char name[256];      /* localized Name */
    char comment[512];   /* localized Comment, may be empty */
    char exec[512];
    char desktop_names[256];
    char path[PATH_MAX];
    SessionType type;
} Session;

typedef struct {
    Session *items;
    int count;
    int cap;
} SessionList;

/* Scan the system and per-user wayland-sessions/xsessions directories.
 * Hidden and NoDisplay entries are skipped, as are entries whose TryExec is
 * not runnable. Duplicate desktop ids keep the first (user) entry. The result
 * is sorted Wayland first, then X11, alphabetically by display name. */
void session_list_discover(SessionList *list);
void session_list_free(SessionList *list);

/* First Wayland session, falling back to the first X11 session. -1 if empty. */
int session_list_default_index(const SessionList *list);

const char *session_type_name(SessionType type);

/* Resolve the user SDDM should log in: TAIJI_PICKER_USER, then
 * /etc/armdeck-picker.conf User= (or the legacy
 * /etc/taiji/session-picker.conf), then the first regular account, then
 * "armdeck". Returns a malloc'd string. */
char *picker_target_user(void);

typedef struct {
    char **names;
    int count;
    int cap;
} UserList;

/* Regular login users (uid >= 1000, existing home), sorted by name. */
void picker_list_users(UserList *list);
void picker_user_list_free(UserList *list);

/* Config dir from TAIJI_PICKER_CONF_DIR, else /etc. The autologin drop-in is
 * written to <dir>/sddm.conf.d/10-taiji-autologin.conf. Returns malloc'd. */
char *picker_config_dir(void);

/* Auto-start timeout in seconds: TAIJI_PICKER_TIMEOUT, then Timeout= in
 * /etc/armdeck-picker.conf (legacy /etc/taiji/session-picker.conf), then 5.
 * 0 disables the countdown. */
int picker_config_timeout(void);

/* Path used for Timeout= persistence: <config-dir>/armdeck-picker.conf. */
char *picker_timeout_config_path(void);
/* Atomically update Timeout= while preserving other config lines. */
bool picker_save_timeout(int seconds, char *err, size_t err_size);

/* Atomically replace the SDDM autologin drop-in. Other SDDM drop-ins are
 * untouched. On failure returns false and fills err. */
bool picker_write_autologin(const char *session_id, const char *user,
                            char *err, size_t err_size);

/* Persistent picker default, stored as one desktop id without ".desktop" in
 * <config-dir>/armdeck-picker/default-session. */
char *picker_default_session_path(void);
char *picker_read_default_session(void);
bool picker_write_default_session(const char *session_id,
                                  char *err, size_t err_size);

#endif

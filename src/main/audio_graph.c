// SPDX-License-Identifier: GPL-3.0-or-later
#define _GNU_SOURCE
#include "audio_graph.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

static bool command_exists(const char *name)
{
    const char *path = getenv("PATH");
    if (!path) path = "/usr/bin:/bin";
    char *copy = strdup(path);
    if (!copy) return false;
    bool found = false;
    char *save = NULL;
    for (char *dir = strtok_r(copy, ":", &save); dir;
         dir = strtok_r(NULL, ":", &save)) {
        char full[1024];
        snprintf(full, sizeof(full), "%s/%s", dir, name);
        if (access(full, X_OK) == 0) { found = true; break; }
    }
    free(copy);
    return found;
}

static int run_cmd(const char *cmd)
{
    FILE *f = popen(cmd, "r");
    if (!f) return -1;
    char buf[256];
    while (fgets(buf, sizeof(buf), f)) {}
    int rc = pclose(f);
    if (rc < 0) return -1;
    if (WIFEXITED(rc)) return WEXITSTATUS(rc);
    return 1;
}

/* Parse "Volume: 0.40" / optional "[MUTED]" from wpctl get-volume. */
static void node_read_volume(AudioNode *n)
{
    if (!n || n->id <= 0) return;
    char cmd[128];
    snprintf(cmd, sizeof(cmd), "wpctl get-volume %d 2>/dev/null", n->id);
    FILE *f = popen(cmd, "r");
    if (!f) return;
    char line[256];
    if (fgets(line, sizeof(line), f)) {
        const char *p = strstr(line, "Volume:");
        float v = 0.0f;
        if (p && sscanf(p + 7, "%f", &v) == 1) {
            int pct = (int)lroundf(v * 100.0f);
            if (pct < 0) pct = 0;
            if (pct > 100) pct = 100;
            n->percent = pct;
        }
        n->muted = strstr(line, "[MUTED]") != NULL;
    }
    pclose(f);
}

static void append_node(AudioNode *arr, int *count, int max, int id,
                        const char *name, int percent, bool muted,
                        bool is_default)
{
    if (*count >= max) return;
    AudioNode *n = &arr[(*count)++];
    memset(n, 0, sizeof(*n));
    n->id = id;
    snprintf(n->name, sizeof(n->name), "%s", name);
    n->percent = percent;
    n->muted = muted;
    n->is_default = is_default;
}

/* One line of "wpctl status":
 *   " │  *   59. 内置音频 Pro                    [vol: 0.70]"
 * The tree glyphs and the optional '*' are ignored. */
static bool parse_node_line(const char *line, int *id, char *name,
                            size_t name_size, int *percent, bool *muted,
                            bool *is_default, bool *has_vol)
{
    *id = 0;
    name[0] = '\0';
    *percent = -1;
    *muted = false;
    *has_vol = false;
    *is_default = false;

    const char *p = line;
    const char *star = strchr(p, '*');
    const char *dot = NULL;
    for (const char *q = p; *q; q++) {
        if (!isdigit((unsigned char)*q)) continue;
        char *end = NULL;
        long v = strtol(q, &end, 10);
        if (end && *end == '.' && v > 0) {
            *id = (int)v;
            dot = end;
            break;
        }
        while (isdigit((unsigned char)*q)) q++;
    }
    if (*id <= 0 || !dot) return false;
    if (star && star < dot) *is_default = true;

    const char *nm = dot + 1;
    while (*nm == ' ') nm++;
    const char *end = nm + strlen(nm);
    const char *br = strchr(nm, '[');
    if (br) end = br;
    while (end > nm && (end[-1] == ' ' || end[-1] == '\t')) end--;
    size_t len = (size_t)(end - nm);
    if (len >= name_size) len = name_size - 1;
    memcpy(name, nm, len);
    name[len] = '\0';

    const char *vol = strstr(line, "[vol:");
    if (vol) {
        float v = 0.0f;
        if (sscanf(vol + 5, "%f", &v) == 1) {
            int pct = (int)lroundf(v * 100.0f);
            if (pct < 0) pct = 0;
            if (pct > 100) pct = 100;
            *percent = pct;
            *has_vol = true;
        }
    }
    *muted = strstr(line, "[MUTED]") != NULL;
    return name[0] != '\0';
}

void audio_graph_poll(AudioGraph *g)
{
    if (!g) return;
    memset(g, 0, sizeof(*g));
    if (!command_exists("wpctl")) return;

    FILE *f = popen("wpctl status 2>/dev/null", "r");
    if (!f) return;

    enum { SEC_NONE, SEC_SINKS, SEC_SOURCES, SEC_APPS } sec = SEC_NONE;
    char line[512];
    while (fgets(line, sizeof(line), f)) {
        if (strstr(line, "Sinks:")) { sec = SEC_SINKS; continue; }
        if (strstr(line, "Sources:")) { sec = SEC_SOURCES; continue; }
        if (strstr(line, "Streams:")) { sec = SEC_APPS; continue; }
        if (strstr(line, "Devices:") || strstr(line, "Filters:") ||
            strstr(line, "Video")) { sec = SEC_NONE; continue; }
        if (sec == SEC_NONE) continue;
        if (sec == SEC_APPS && strstr(line, " > ")) continue;

        int id = 0, pct = -1;
        char name[96];
        bool muted = false, def = false, has_vol = false;
        if (!parse_node_line(line, &id, name, sizeof(name), &pct, &muted,
                             &def, &has_vol))
            continue;
        if (sec == SEC_APPS && strcmp(name, "taiji") == 0) continue;

        if (sec == SEC_SINKS) {
            append_node(g->sinks, &g->sink_count, AUDIO_MAX_SINKS, id, name,
                        pct < 0 ? 0 : pct, muted, def);
        } else if (sec == SEC_SOURCES) {
            append_node(g->sources, &g->source_count, AUDIO_MAX_SOURCES, id,
                        name, pct < 0 ? 0 : pct, muted, def);
        } else {
            append_node(g->apps, &g->app_count, AUDIO_MAX_APPS, id, name,
                        pct < 0 ? 0 : pct, muted, def);
        }
    }
    pclose(f);

    for (int i = 0; i < g->sink_count; i++) node_read_volume(&g->sinks[i]);
    for (int i = 0; i < g->source_count; i++) node_read_volume(&g->sources[i]);
    for (int i = 0; i < g->app_count; i++) node_read_volume(&g->apps[i]);
    g->available = g->sink_count > 0 || g->source_count > 0 ||
                   g->app_count > 0;
}

bool audio_set_default_sink(int id)
{
    if (id <= 0) return false;
    char cmd[128];
    snprintf(cmd, sizeof(cmd), "wpctl set-default %d >/dev/null 2>&1", id);
    return run_cmd(cmd) == 0;
}

bool audio_set_node_volume(int id, int percent)
{
    if (id <= 0) return false;
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    char cmd[160];
    snprintf(cmd, sizeof(cmd),
             "wpctl set-volume %d %d%% >/dev/null 2>&1", id, percent);
    return run_cmd(cmd) == 0;
}

bool audio_toggle_node_mute(int id)
{
    if (id <= 0) return false;
    char cmd[160];
    snprintf(cmd, sizeof(cmd),
             "wpctl set-mute %d toggle >/dev/null 2>&1", id);
    return run_cmd(cmd) == 0;
}

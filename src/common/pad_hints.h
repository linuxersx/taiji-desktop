// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_PAD_HINTS_H
#define TAIJI_PAD_HINTS_H

/* Controller-glyph helpers shared by the main app and the separate overlay
 * clients (taiji-control / taiji-dialog).  The main app writes the connected
 * controller family into a tiny runtime file; overlays read it so their key
 * hints follow the same Xbox / PlayStation / Switch labels as the main UI. */
#include <stdio.h>
#include <stdlib.h>
#include <stdbool.h>
#include <string.h>

static inline void pad_hints_write_family(int family)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return;
    char path[512];
    snprintf(path, sizeof(path), "%s/taiji/pad_family", rt);
    FILE *f = fopen(path, "w");
    if (!f) return;
    fprintf(f, "%d\n", family);
    fclose(f);
}

static inline int pad_hints_read_family(void)
{
    const char *pk = getenv("TAIJI_PAD_KIND");
    if (pk && *pk) {
        if (strcmp(pk, "xbox") == 0) return 1;
        if (strcmp(pk, "ps") == 0) return 2;
        if (strcmp(pk, "switch") == 0) return 3;
        if (strcmp(pk, "generic") == 0) return 0;
    }
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return 0;
    char path[512];
    snprintf(path, sizeof(path), "%s/taiji/pad_family", rt);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    int family = 0;
    if (fscanf(f, "%d", &family) != 1) family = 0;
    fclose(f);
    if (family < 0 || family > 3) family = 0;
    return family;
}

static inline const char *pad_hints_label(int family, char kind)
{
    switch (kind) {
        case 'A': return family == 2 ? "×" : "A";
        case 'B': return family == 2 ? "○" : "B";
        case 'X': return family == 2 ? "□" : "X";
        case 'Y': return family == 2 ? "△" : "Y";
        case 'S': /* Start / + / Options / Menu */
            if (family == 1) return "Menu";
            if (family == 2) return "Options";
            if (family == 3) return "+";
            return "Start";
        case 'K': /* Back / - / Create / View */
            if (family == 1) return "View";
            if (family == 2) return "Create";
            if (family == 3) return "-";
            return "Back";
        case 'L': /* left shoulder */
            if (family == 1) return "LB";
            if (family == 3) return "L";
            return "L1";
        case 'R': /* right shoulder */
            if (family == 1) return "RB";
            if (family == 3) return "R";
            return "R1";
        case 'G':
            if (family == 2) return "PS";
            if (family == 3) return "Home";
            return "Guide";
        default: return "";
    }
}

/* Replace semantic words like "A 连接", "Start 操作" in an already-translated
 * hint string with the connected controller's glyphs. */
static inline void pad_hints_apply(int family, const char *src, char *out,
                                   size_t out_size)
{
    if (!out || out_size == 0) return;
    if (!src) src = "";
    size_t w = 0;
    const char *p = src;
#define PAD_APPEND_REP(rep) do { \
        const char *r_ = (rep); \
        size_t rn_ = strlen(r_); \
        if (w + rn_ + 1 >= out_size) rn_ = out_size - 1 - w; \
        memcpy(out + w, r_, rn_); \
        w += rn_; \
    } while (0)
    while (*p && w + 1 < out_size) {
        bool boundary = (p == src || p[-1] == ' ' || p[-1] == '/' ||
                         p[-1] == '(');
        const char *rep = NULL;
        int skip = 0;
        if (boundary) {
            if (p[0] == 'A' && p[1] == ' ') { rep = pad_hints_label(family, 'A'); skip = 2; }
            else if (p[0] == 'B' && p[1] == ' ') { rep = pad_hints_label(family, 'B'); skip = 2; }
            else if (p[0] == 'X' && p[1] == ' ') { rep = pad_hints_label(family, 'X'); skip = 2; }
            else if (p[0] == 'Y' && p[1] == ' ') { rep = pad_hints_label(family, 'Y'); skip = 2; }
            else if (strncmp(p, "Start ", 6) == 0) { rep = pad_hints_label(family, 'S'); skip = 6; }
            else if (strncmp(p, "Back ", 5) == 0) { rep = pad_hints_label(family, 'K'); skip = 5; }
            else if (strncmp(p, "Select ", 7) == 0) { rep = pad_hints_label(family, 'K'); skip = 7; }
            else if (strncmp(p, "Guide ", 6) == 0) { rep = pad_hints_label(family, 'G'); skip = 6; }
        }
        if (rep && skip > 0) {
            PAD_APPEND_REP(rep);
            if (w + 1 < out_size) out[w++] = ' ';
            p += skip;
            continue;
        }
        out[w++] = *p++;
    }
    out[w] = '\0';
#undef PAD_APPEND_REP
}

#endif

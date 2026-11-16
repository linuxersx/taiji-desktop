/* SPDX-License-Identifier: GPL-3.0-or-later
 * museum_game_detail.h -- one catalog game flattened for the museum detail
 * page and the shelf eyebrow.  Plain C so both the C ABI and the LVGL UI can
 * share it without pulling C++ types across.
 */
#ifndef TAIJI_MUSEUM_GAME_DETAIL_H
#define TAIJI_MUSEUM_GAME_DETAIL_H

#include <stdint.h>

#define MUSEUM_DETAIL_TITLE 256
#define MUSEUM_DETAIL_SUMMARY 2048
#define MUSEUM_DETAIL_REGION 16
#define MUSEUM_DETAIL_VERSION_LABEL 64

/* Bits in MuseumGameDetail.media_mask.  The values are stable because the
 * media viewer maps them to pm_media kinds. */
#define MUSEUM_MEDIA_SCREENSHOT 1
#define MUSEUM_MEDIA_LABEL 2
#define MUSEUM_MEDIA_BOX_FRONT 4

typedef struct MuseumGameDetail {
    int64_t id;                                     /* catalog game id (mapping cache key) */
    char title[MUSEUM_DETAIL_TITLE];               /* display_name_zh */
    char title_en[MUSEUM_DETAIL_TITLE];            /* display_name_en */
    char original_name[MUSEUM_DETAIL_TITLE];
    char series[128];
    char subseries[128];                           /* reserved: catalog has no subseries column yet */
    char publisher[128];
    char genres[128];                              /* primary_genre only until V2 */
    char summary[MUSEUM_DETAIL_SUMMARY];           /* zh, falling back to en */
    int year;
    char region[MUSEUM_DETAIL_REGION];             /* current version's region code */
    int version_count;
    int version_index;                             /* 0-based */
    char version_label[MUSEUM_DETAIL_VERSION_LABEL]; /* 日版 • Rev 1 (no 版本 i/N prefix) */
    int favorite;
    int media_mask; /* MUSEUM_MEDIA_* bits for the current version */
} MuseumGameDetail;

#endif /* TAIJI_MUSEUM_GAME_DETAIL_H */

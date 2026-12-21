// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_LIBRARY_H
#define TAIJI_LIBRARY_H

#include "config.h"
#include "model.h"

typedef void (*ScanProgressCb)(void *userdata, const char *message, int percent);

void library_init(Library *lib);
void library_free(Library *lib);

/* Full rescan of configured roots. Replaces the in-memory library. */
bool library_scan(Library *lib, const Config *cfg, ScanProgressCb cb, void *userdata);

bool library_load_cache(Library *lib);
void library_save_cache(const Library *lib);
void library_save_game(const Game *game);
/* Drop game records whose ROM file no longer exists (or has empty metadata)
 * and persist the cleaned library. Returns the number of removed entries. */
int library_prune_missing(Library *lib);
/* Clear all imported game-library data (games/platforms/cover links) from
 * the database and memory, returning the library to the un-imported state.
 * Actual ROM/cover files on disk are never modified or deleted. */
void library_clear_data(Library *lib);
/* Remove imported-media references and cover associations from the database
 * only. Actual cover/ROM files on disk are never touched or deleted. */
int library_clear_media(Library *lib, const char *media_dir);

Game *library_find_game(Library *lib, const char *id);
Platform *library_find_platform(Library *lib, const char *id);
GameList library_query(Library *lib, const char *platform_id, SortMode sort,
                       FilterMode filter, const char *query);
void game_list_free(GameList *list);
/* Stable-partition pinned ("固定到首页") games to the front. */
void game_list_fixed_first(GameList *list);

void library_note_play(Library *lib, Game *game, int64_t seconds);
void library_toggle_favorite(Library *lib, Game *game);
int library_total_games(const Library *lib);
int library_favorites_count(const Library *lib);
int64_t library_total_play_seconds(const Library *lib);
const char *game_cover_path(const Game *game);

#endif

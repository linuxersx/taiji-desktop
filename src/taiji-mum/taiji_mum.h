/* SPDX-License-Identifier: GPL-3.0-or-later
 * taiji-mum: in-process Pocket Museum 3D core for Taiji. */
#ifndef TAIJI_MUM_H
#define TAIJI_MUM_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <SDL.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct TaijiMum TaijiMum;

TaijiMum *taiji_mum_create(SDL_Window *window, int width, int height,
                           const char *data_dir, char *error, size_t error_size);
void taiji_mum_destroy(TaijiMum *m);
bool taiji_mum_valid(const TaijiMum *m);
const char *taiji_mum_gpu_name(const TaijiMum *m);

void taiji_mum_resize(TaijiMum *m, int width, int height);
void taiji_mum_set_enabled(TaijiMum *m, bool enabled);
void taiji_mum_set_picker(TaijiMum *m, bool on, int index);
void taiji_mum_set_theme_accent(TaijiMum *m, uint32_t accent, uint32_t accent2);
void taiji_mum_update(TaijiMum *m, double dt);

/* overlay: ARGB8888, top-down, stride in pixels. The GPU composites it over
 * the 3D scene and swaps the SDL window. */
void taiji_mum_present(TaijiMum *m, const uint32_t *overlay, int width,
                       int height, int stride);

#ifdef __cplusplus
}
#endif

#endif

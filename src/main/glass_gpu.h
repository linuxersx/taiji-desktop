// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_GLASS_GPU_H
#define TAIJI_GLASS_GPU_H

#include <stdbool.h>
#include <stdint.h>

/* One crop of live liquid glass to render from a shared backdrop image.
 *
 * All rectangles are in LVGL framebuffer pixels.  `dst` receives `w * h`
 * ARGB8888 (0xAARRGGBB) pixels, exactly the layout used by the baked
 * ui_glass_backdrop path, so the two materials are drop-in interchangeable. */
typedef struct {
    int x, y, w, h;      /* rect in output/framebuffer space */
    int radius;          /* logical corner radius, framebuffer px */
    int kind;            /* GLASS_* kind (see ui_glass_backdrop.h) */
    int tint;            /* 0..255 surface tint strength */
    uint32_t tint_color; /* 0xRRGGBB tint mixed into the glass body */
    float slab_amt;      /* neutral frosted slab lift 0..1 */
    uint32_t slab_color; /* 0xRRGGBB neutral slab colour */
    bool liquid;         /* pill/dock material */
    bool active;         /* accent-tinted selected state */
    bool is_bar;         /* long horizontal bar (less rim lens) */
    bool card;           /* raised card: deeper bevel / rim / inner shade */
    uint32_t *dst;       /* w*h ARGB8888 output */
} GlassGpuJob;

/* Lazily create a surfaceless EGL/GLES2 context and the glass shader.
 * Safe to call repeatedly.  Returns false (and keeps the baked path alive)
 * when the platform has no usable GLES2 stack. */
bool glass_gpu_init(void);
bool glass_gpu_ready(void);
void glass_gpu_shutdown(void);

/* Render every job from `src` (ARGB8888, top-down, sw x sh) and write the
 * finished glass pixels into each job->dst.  Returns false if the GPU pass
 * could not run; callers must then keep/restore their previous material. */
bool glass_gpu_render(const uint32_t *src, int sw, int sh, int out_w,
                      int out_h, const GlassGpuJob *jobs, int job_count);
/* Force the cached backdrop texture to be re-uploaded (wallpaper changed). */
void glass_gpu_invalidate_source(void);

#endif /* TAIJI_GLASS_GPU_H */

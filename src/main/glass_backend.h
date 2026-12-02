// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_GLASS_BACKEND_H
#define TAIJI_GLASS_BACKEND_H

#include <stdbool.h>

typedef enum {
    GLASS_BACKEND_GPU_LIQUID = 0, /* compositor-rendered live glass */
    GLASS_BACKEND_BAKED,          /* current CPU-baked glass */
    GLASS_BACKEND_SOLID           /* translucent solid fallback */
} GlassBackend;

void glass_backend_init(void);
GlassBackend glass_backend_active(void);
const char *glass_backend_name(GlassBackend backend);
/* True once the compositor advertises a live glass protocol. */
bool glass_backend_gpu_available(void);

#endif

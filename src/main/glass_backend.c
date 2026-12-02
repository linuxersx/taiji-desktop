// SPDX-License-Identifier: GPL-3.0-or-later
#include "glass_backend.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static GlassBackend g_backend = GLASS_BACKEND_BAKED;
static bool g_gpu_available;
static bool g_initialized;

bool glass_backend_gpu_available(void)
{
    return g_gpu_available;
}

const char *glass_backend_name(GlassBackend backend)
{
    switch (backend) {
    case GLASS_BACKEND_GPU_LIQUID: return "gpu-liquid";
    case GLASS_BACKEND_SOLID: return "solid";
    default: return "baked";
    }
}

/* The compositor writes this capability file once its live glass material is
 * ready.  It is the only cross-process signal; a stale file is impossible
 * inside a session because $XDG_RUNTIME_DIR is per-login. */
static bool detect_gpu_protocol(void)
{
    const char *rt = getenv("XDG_RUNTIME_DIR");
    if (!rt || !*rt) return false;
    char path[512];
    snprintf(path, sizeof(path), "%s/taiji/glass_live", rt);
    FILE *f = fopen(path, "r");
    if (!f) return false;
    char buf[32] = {0};
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    if (n == 0) return true;
    return strstr(buf, "gpu") != NULL;
}

void glass_backend_init(void)
{
    if (g_initialized) return;
    g_initialized = true;
    g_gpu_available = detect_gpu_protocol();

    const char *force = getenv("TAIJI_GLASS");
    if (force && strcmp(force, "solid") == 0) {
        g_backend = GLASS_BACKEND_SOLID;
    } else if (force && strcmp(force, "baked") == 0) {
        g_backend = GLASS_BACKEND_BAKED;
    } else if (force && strcmp(force, "gpu") == 0) {
        g_backend = g_gpu_available ? GLASS_BACKEND_GPU_LIQUID
                                    : GLASS_BACKEND_BAKED;
    } else {
        /* Auto: the compositor capability is the switch.  Without it the
         * baked material is byte-for-byte the old path. */
        g_backend = g_gpu_available ? GLASS_BACKEND_GPU_LIQUID
                                    : GLASS_BACKEND_BAKED;
    }
    fprintf(stderr, "[glass] backend=%s gpu_available=%d\n",
            glass_backend_name(g_backend), g_gpu_available ? 1 : 0);
}

GlassBackend glass_backend_active(void)
{
    if (!g_initialized) glass_backend_init();
    return g_backend;
}

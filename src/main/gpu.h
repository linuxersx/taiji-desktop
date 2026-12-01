// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_GPU_H
#define TAIJI_GPU_H

#include <stdbool.h>
#include <stddef.h>

#define GPU_MODE_AUTO 0
#define GPU_MODE_SAVER 1
#define GPU_MODE_PERFORMANCE 2
#define GPU_MODE_NONE -1

typedef struct {
    bool available;
    bool modes[3];
    int mode;                 /* GPU_MODE_* or GPU_MODE_NONE */
    char name[64];            /* Mali-G31 / Adreno / AMD Radeon ... */
    char backend[64];         /* devfreq / kgsl / amdgpu */
    char detail[192];         /* backend detail shown in the card */

    /* devfreq */
    char devfreq_dir[384];
    char governor_path[512];
    char original_governor[64];
    char auto_governor[64];
    char saver_governor[64];
    char perf_governor[64];

    /* downstream KGSL power levels */
    char min_level_path[512];
    char max_level_path[512];
    int orig_min_level;
    int orig_max_level;
    int max_level;

    /* MediaTek GED boost/ceiling levels */
    char mtk_boost_path[512];
    char mtk_upbound_path[512];
    int mtk_levels;
    int mtk_orig_boost;
    int mtk_orig_upbound;

    /* Direct maximum-frequency control */
    bool freq_control;
    bool freq_is_level;
    int freq_count;
    long freqs[32];
    long max_freq;
    long cur_freq;
    int freq_max_index;
    int freq_orig_index;
    long freq_default_max;
} GpuState;

void gpu_init(GpuState *out);
void gpu_poll(GpuState *out);
bool gpu_set(GpuState *out, int mode, char *error, size_t error_size);
const char *gpu_mode_label(int mode);
const char *gpu_mode_hint(int mode);
int gpu_mode_count(const GpuState *state);
int gpu_mode_at(const GpuState *state, int index);
bool gpu_has_freq_control(const GpuState *state);
bool gpu_freq_is_level(const GpuState *state);
int gpu_freq_count(const GpuState *state);
long gpu_freq_at(const GpuState *state, int index);
int gpu_freq_current_index(const GpuState *state);
bool gpu_set_max_freq(GpuState *state, int index, char *error, size_t error_size);
bool gpu_restore_max_freq(GpuState *state, char *error, size_t error_size);

#endif

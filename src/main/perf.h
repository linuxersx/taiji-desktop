// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_PERF_H
#define TAIJI_PERF_H

#include <stdbool.h>
#include <stddef.h>

#define PERF_MODE_SAVER 0
#define PERF_MODE_BALANCED 1
#define PERF_MODE_PERFORMANCE 2
#define PERF_MODE_NONE -1

#define PERF_MAX_CLUSTERS 8
#define PERF_MAX_FREQS 32

typedef struct {
    char policy[32];       /* policy0 / policy4 / cpu0 */
    char path[384];        /* .../cpufreq */
    char label[24];        /* 小核 / 大核 / 超大核 / Cluster N */
    long min_freq;
    long max_freq;
    long cur_freq;
    long default_max;
    int freq_count;
    long freqs[PERF_MAX_FREQS];
} PerfCluster;

typedef struct {
    bool available;
    bool modes[3];
    int mode;              /* PERF_MODE_* or PERF_MODE_NONE */
    char backend[64];      /* power-profiles-daemon / platform_profile / cpufreq */
    char detail[160];      /* human readable backend detail */
    int cluster_count;
    PerfCluster clusters[PERF_MAX_CLUSTERS];
} PerfState;

void perf_init(PerfState *out);
void perf_poll(PerfState *out);
void perf_refresh_clusters(PerfState *out);
bool perf_set(PerfState *out, int mode, char *error, size_t error_size);
const char *perf_mode_label(int mode);
const char *perf_mode_hint(int mode);
int perf_mode_count(const PerfState *state);
int perf_mode_at(const PerfState *state, int index);
int perf_cluster_count(const PerfState *state);
const PerfCluster *perf_cluster_at(const PerfState *state, int index);
bool perf_set_cluster_max(PerfState *state, int index, long hz,
                          char *error, size_t error_size);
bool perf_restore_cluster_max(PerfState *state, int index,
                              char *error, size_t error_size);

#endif

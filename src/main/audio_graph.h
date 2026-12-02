// SPDX-License-Identifier: GPL-3.0-or-later
#ifndef TAIJI_AUDIO_GRAPH_H
#define TAIJI_AUDIO_GRAPH_H

#include <stdbool.h>

#define AUDIO_MAX_SINKS   12
#define AUDIO_MAX_SOURCES 12
#define AUDIO_MAX_APPS    24

typedef struct {
    int id;
    char name[96];
    int percent;      /* 0..100 */
    bool muted;
    bool is_default;
} AudioNode;

typedef struct {
    AudioNode sinks[AUDIO_MAX_SINKS];
    int sink_count;
    AudioNode sources[AUDIO_MAX_SOURCES];
    int source_count;
    AudioNode apps[AUDIO_MAX_APPS];
    int app_count;
    bool available;
} AudioGraph;

void audio_graph_poll(AudioGraph *g);
bool audio_set_default_sink(int id);
bool audio_set_node_volume(int id, int percent);
bool audio_toggle_node_mute(int id);

#endif

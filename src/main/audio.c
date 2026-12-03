// SPDX-License-Identifier: GPL-3.0-or-later
#include "audio.h"
#include "util.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static SDL_AudioStream *g_stream;
static bool g_enabled = true;
static int g_volume = 60;
static Uint8 *g_clip[SND_COUNT];
static Uint32 g_clip_len[SND_COUNT];

static const char *CLIP_NAMES[SND_COUNT] = {
    "sounds/nav.wav", "sounds/nav_strong.wav", "sounds/enter.wav", "sounds/back.wav"
};

bool audio_init(void)
{
    if (SDL_WasInit(SDL_INIT_AUDIO) == 0 && !SDL_InitSubSystem(SDL_INIT_AUDIO)) {
        fprintf(stderr, "[taiji] audio unavailable: %s\n", SDL_GetError());
        return false;
    }
    SDL_AudioSpec want;
    SDL_zero(want);
    want.freq = 44100;
    want.format = SDL_AUDIO_S16;
    want.channels = 2;
    g_stream = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK,
                                         &want, NULL, NULL);
    if (!g_stream) {
        fprintf(stderr, "[taiji] audio device unavailable: %s\n", SDL_GetError());
        return false;
    }
    SDL_ResumeAudioStreamDevice(g_stream);
    SDL_AudioSpec have;
    if (!SDL_GetAudioStreamFormat(g_stream, NULL, &have)) have = want;

    for (int i = 0; i < SND_COUNT; i++) {
        char *path = asset_path(CLIP_NAMES[i]);
        SDL_AudioSpec spec;
        Uint8 *buf = NULL;
        Uint32 len = 0;
        if (!SDL_LoadWAV(path, &spec, &buf, &len)) {
            fprintf(stderr, "[taiji] cannot load %s: %s\n", path, SDL_GetError());
            free(path);
            continue;
        }
        SDL_AudioStream *conv = SDL_CreateAudioStream(&spec, &have);
        if (conv &&
            SDL_PutAudioStreamData(conv, buf, (int)len) &&
            SDL_FlushAudioStream(conv)) {
            int avail = SDL_GetAudioStreamAvailable(conv);
            if (avail > 0) {
                Uint8 *out = SDL_malloc((size_t)avail);
                if (out && SDL_GetAudioStreamData(conv, out, avail) == avail) {
                    g_clip[i] = out;
                    g_clip_len[i] = (Uint32)avail;
                } else {
                    SDL_free(out);
                }
            }
        }
        if (conv) SDL_DestroyAudioStream(conv);
        SDL_free(buf);
        free(path);
    }
    return true;
}

void audio_shutdown(void)
{
    if (g_stream) {
        SDL_DestroyAudioStream(g_stream);
        g_stream = NULL;
    }
    for (int i = 0; i < SND_COUNT; i++) {
        if (g_clip[i]) { SDL_free(g_clip[i]); g_clip[i] = NULL; }
        g_clip_len[i] = 0;
    }
}

void audio_play(SoundId id)
{
    if (!g_enabled || !g_stream || id < 0 || id >= SND_COUNT || !g_clip[id]) return;
    if ((Uint32)SDL_GetAudioStreamQueued(g_stream) > g_clip_len[id] * 3)
        SDL_ClearAudioStream(g_stream);
    if (g_volume >= 100) {
        SDL_PutAudioStreamData(g_stream, g_clip[id], (int)g_clip_len[id]);
    } else {
        int16_t *tmp = (int16_t *)malloc(g_clip_len[id]);
        if (tmp) {
            const int16_t *src = (const int16_t *)g_clip[id];
            size_t samples = g_clip_len[id] / sizeof(int16_t);
            for (size_t i = 0; i < samples; i++)
                tmp[i] = (int16_t)((int)src[i] * g_volume / 100);
            SDL_PutAudioStreamData(g_stream, tmp, (int)g_clip_len[id]);
            free(tmp);
        }
    }
    SDL_ResumeAudioStreamDevice(g_stream);
}

void audio_set_enabled(bool enabled) { g_enabled = enabled; }
void audio_set_volume(int percent)
{
    if (percent < 0) percent = 0;
    if (percent > 100) percent = 100;
    g_volume = percent;
}
bool audio_enabled(void) { return g_enabled; }

// Turns packets of sound that arrive unevenly into a steady stream.
#pragma once
#include <os/lock.h>
#include <stdbool.h>
#include <stdint.h>
#include "wire.h"

#define SOUND_SLOTS 128 // 640 ms

typedef struct {
    os_unfair_lock mu;
    WireAudio slot[SOUND_SLOTS];
    uint32_t top, first; // newest number, and the oldest one still of use
    bool playing;
    double at;     // frame that plays next, counted from number 0
    double target; // frames to keep waiting; grows when the network stalls
    double level;  // frames waiting, smoothed
    uint64_t dry;  // when it ran out, 0 when it did not
    uint64_t calm; // time of the last change to `target`
    uint64_t stalls;
    float last[2], gain;
} Sound;

void sound_init(Sound *s);
void sound_put(Sound *s, const WireAudio *a, uint64_t now);
// Fills `n` frames. Called by the sound hardware's thread.
void sound_get(Sound *s, float *left, float *right, uint32_t n, uint64_t now);

// virtio-snd over vhost-user: one 48 kHz stereo output that plays into the network.
#pragma once
#include "vhost.h"
#include "wire.h"

#define SND_QUEUES 4

typedef struct {
    VuDev vu;
    pthread_cond_t go;
    bool running;
    bool have; // `cur` is a guest buffer, taken up to `at`
    VuElem cur;
    size_t at, size;
    // Gets every 5 ms of sound as it plays, on the sound thread.
    void (*sink)(const int16_t *pcm, uint32_t flags);
} SndDev;

void snd_init(SndDev *d, int sock, void (*sink)(const int16_t *pcm, uint32_t flags));
void snd_kick(SndDev *d, int queue);
// The VM closed the device.
void snd_gone(SndDev *d);
void *snd_run(void *dev);

// virtio-input keyboard and tablet over vhost-user.
#pragma once
#include "vhost.h"
#include "wire.h"

typedef struct {
    VuDev vu;
    int kind;
    uint8_t select, subsel;
    // Events that wait for guest buffers.
    WireEvent wait[1024];
    uint32_t wait_head, wait_tail;
    // Keys held down, released when the client goes away.
    uint8_t held[96];
} InputDev;

void input_init(InputDev *d, int sock, int kind);
// Accepts one event. Events reach the guest when a SYN arrives.
void input_event(InputDev *d, const WireEvent *e);
void input_release_all(InputDev *d);
// Call on a kick from the event queue or the status queue.
void input_kick(InputDev *d, int queue);

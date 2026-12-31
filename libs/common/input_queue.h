// Unacknowledged input, shared by the SDL and Apple clients. The caller
// serializes push, packet and acknowledge with its output lock.
#pragma once
#include <stdbool.h>
#include "wire.h"

enum { INPUT_CAPACITY = 1024, INPUT_CODES = 0x300 };

typedef struct {
    WireEvent events[INPUT_CAPACITY];
    uint32_t head, tail, down;
    bool held[DEV_COUNT][INPUT_CODES], pending[DEV_COUNT];
} InputQueue;

// One device per group: a key/button change or motion, optionally followed
// by SYN_REPORT. SDL can also send the sync separately after several moves.
static inline bool input_push(InputQueue *q, const WireEvent *events, uint32_t count) {
    if (!count || count > INPUT_MAX || events->dev >= DEV_COUNT) return false;
    uint16_t dev = events->dev, code = events->code;
    bool key = events->type == 1, down = events->value != 0;
    bool pending = events[count - 1].type != 0;
    if (!events->type && !q->pending[dev]) return false;
    if (key && (code >= INPUT_CODES || q->held[dev][code] == down)) return false;
    uint32_t pressed = q->down;
    if (key) pressed = down ? pressed + 1 : pressed - 1;
    // Even when ACKs stall, leave space to release every held key and
    // button, plus a sync for each unfinished group. Dropping a release
    // would leave a modifier held or a drag active on the host.
    uint32_t reserve = 2 * pressed;
    for (int i = 0; i < DEV_COUNT; i++) reserve += i == dev ? pending : q->pending[i];
    if (q->tail - q->head + count + reserve > INPUT_CAPACITY) return false;
    if (key) q->held[dev][code] = down;
    q->down = pressed;
    q->pending[dev] = pending;
    for (uint32_t i = 0; i < count; i++) q->events[q->tail++ % INPUT_CAPACITY] = events[i];
    return true;
}

static inline void input_packet(const InputQueue *q, WireInput *in) {
    in->first = q->head;
    in->count = q->tail - q->head;
    if (in->count > INPUT_MAX) in->count = INPUT_MAX;
    for (uint32_t i = 0; i < in->count; i++) in->events[i] = q->events[(q->head + i) % INPUT_CAPACITY];
}

static inline bool input_acknowledge(InputQueue *q, uint32_t next) {
    if (next - q->head <= q->tail - q->head) q->head = next;
    return q->head != q->tail;
}

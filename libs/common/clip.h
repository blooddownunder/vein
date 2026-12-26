// Moves one clipboard at a time over a lossy link. The same on both ends. See docs/PROTOCOL.md.
#pragma once
#include <stdlib.h>
#include <string.h>
#include "wire.h"

#define CLIP_WINDOW (64 * CLIP_PART)

typedef struct {
    uint32_t id, kind, len, acked, sent;
    uint8_t *data;
    uint64_t moved; // time of the last progress
} ClipOut;

typedef struct {
    uint32_t id, kind, len, next;
    uint8_t *data;
} ClipIn;

// Replaces what is being sent. Takes `data`, from malloc.
static inline void clip_offer(ClipOut *o, uint32_t kind, uint8_t *data, uint32_t len, uint64_t now) {
    free(o->data);
    *o = (ClipOut){o->id + 1, kind, len, 0, 0, data, now};
}

static inline void clip_stop(ClipOut *o) {
    free(o->data);
    *o = (ClipOut){.id = o->id};
}

static inline bool clip_busy(const ClipOut *o) { return o->data && o->acked < o->len; }

// Writes the next part to send into `p` and returns its size, or 0 when there is nothing to send now.
static inline size_t clip_next(ClipOut *o, uint8_t p[sizeof(WireClip) + CLIP_PART], uint64_t now) {
    if (!clip_busy(o)) return 0;
    // No answer: go back to the first part that is missing.
    if (now - o->moved > 60000) o->sent = o->acked, o->moved = now;
    if (o->sent >= o->len || o->sent - o->acked >= CLIP_WINDOW) return 0;
    uint32_t n = o->len - o->sent < CLIP_PART ? o->len - o->sent : CLIP_PART;
    WireClip w = {o->id, o->kind, o->len, o->sent};
    memcpy(p, &w, sizeof w);
    memcpy(p + sizeof w, o->data + o->sent, n);
    o->sent += n;
    return sizeof w + n;
}

static inline void clip_acked(ClipOut *o, const WireClipAck *a, uint64_t now) {
    if (a->id != o->id || a->next <= o->acked || a->next > o->len) return;
    o->acked = a->next, o->moved = now;
    if (o->sent < o->acked) o->sent = o->acked;
    if (o->acked == o->len) clip_stop(o);
}

// Takes one part. Fills in the answer, and returns true when this part completes the clipboard in `in->data`.
static inline bool clip_take(ClipIn *in, const uint8_t *body, size_t n, WireClipAck *a) {
    WireClip w;
    *a = (WireClipAck){0, 0};
    if (n <= sizeof w) return false;
    memcpy(&w, body, sizeof w);
    n -= sizeof w;
    if (!w.len || w.len > CLIP_MAX || w.offset > w.len || n > w.len - w.offset) return false;
    if (w.id != in->id || !in->id) {
        // Parts of an older one may still be on their way.
        if (in->id && (int32_t)(w.id - in->id) < 0) return false;
        uint8_t *d = malloc(w.len);
        if (!d) return false;
        free(in->data);
        *in = (ClipIn){w.id, w.kind, w.len, 0, d};
    }
    bool done = false;
    if (in->data && w.len == in->len && w.offset == in->next && in->next < in->len) {
        memcpy(in->data + in->next, body + sizeof w, n);
        in->next += (uint32_t)n;
        done = in->next == in->len;
    }
    *a = (WireClipAck){in->id, in->next};
    return done;
}

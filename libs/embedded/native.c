//go:build vein

#include "bridge.h"
#include "nano.h"
#include <stdlib.h>
#include <string.h>

// The session owns the buffers. Blood borrows input directly for one call.
enum { INPUT = 1 << 20, VIDEO_OUTPUT = INPUT + 32768, OUTPUT = 4096 };
struct nv_core {
    uint8_t video[VIDEO_OUTPUT];
    union {
        uint8_t bytes[OUTPUT];
        uint32_t slots[16];
    } out;
    uint32_t sent[2048];
    uint8_t cache[16384], state[20], sound[6];
};

nv_core *nv_new(void) { return calloc(1, sizeof(nv_core)); }
void nv_free(nv_core *c) { free(c); }
uint8_t *nv_output(nv_core *c) { return c->out.bytes; }
uint8_t *nv_video_output(nv_core *c) { return c->video; }
void nv_reset_video(nv_core *c) { memset(c->cache, 0, sizeof c->cache); }

// Trap records are thread-local. Check before returning to the Go scheduler.
static int result(uint32_t n, uint32_t limit) {
    return blood_last_trap_code() || n > limit ? -1 : (int)n;
}

int nv_set_mode(nv_core *c, uint32_t id, uint32_t w, uint32_t h) {
    return result(nv_mode(id, w, h, c->out.bytes, OUTPUT), 12);
}

int nv_packetize(nv_core *c, const uint8_t *src, uint32_t len, uint32_t payload,
                 uint32_t picture, uint32_t id, uint32_t w, uint32_t h,
                 uint64_t asof, uint32_t need_key) {
    if (!len || len > INPUT) return 0;
    return result(nv_video(src, len, c->cache, sizeof c->cache, c->video, VIDEO_OUTPUT,
                           payload, picture, id, w, h, asof, need_key), VIDEO_OUTPUT);
}

int nv_reports(nv_core *c, const uint8_t *src, uint32_t len) {
    if (len < 8 || len > 776) return 0;
    return result(nv_input(src, len, c->state, sizeof c->state, c->out.bytes, OUTPUT), OUTPUT);
}

int nv_sound(nv_core *c, const uint8_t *pcm, uint32_t end) {
    return result(nv_audio(pcm, 960, end, c->sound, sizeof c->sound, c->out.bytes, OUTPUT), 968);
}

void nv_record(nv_core *c, uint32_t slot, uint32_t now) {
    c->sent[2 * (slot % 1024)] = now;
    c->sent[2 * (slot % 1024) + 1] = 0;
}

int nv_missing(nv_core *c, const uint8_t *ack, uint32_t len, uint64_t latest, uint32_t now) {
    if (len < 28 || len > 540) return 0;
    return result(nv_repair(ack, len, latest, now, c->sent, 2048, c->out.slots, 16), 16);
}

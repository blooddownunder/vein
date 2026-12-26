// Deterministic C ABI test. Compare stdout across architectures with cmp.
#include "bridge.h"
#include <assert.h>
#include <stdio.h>
#include <string.h>

int main(void) {
    nv_core *c = nv_new();
    assert(c);
    uint8_t *out = nv_output(c);
    const uint32_t id = 0x8000002a;
    const uint64_t asof = 0x123456789abcdef0ULL;
    assert(nv_set_mode(c, id, 1920, 1080) == 12);
    assert(!memcmp(out, &id, 4));
    fwrite(out, 1, 12, stdout);
    const uint8_t frame[] = {0,0,1,64,1,42, 0,0,1,66,1,42, 0,0,1,68,1,42, 0,0,1,38,1,99};
    out = nv_video_output(c);
    assert(nv_packetize(c, frame, sizeof frame, 1120, 1, id, 1920, 1080, asof, 1) == 1076);
    assert(!memcmp(out + 8, &asof, 8) && !memcmp(out + 16, &id, 4));
    fwrite(out, 1, 1076, stdout);
    assert(nv_packetize(c, frame + 18, 6, 1120, 2, id, 1920, 1080, asof, 1) == 1076);
    fwrite(out, 1, 1076, stdout);
    nv_reset_video(c);
    assert(!nv_packetize(c, frame + 18, 6, 1120, 3, id, 1920, 1080, asof, 1));
    out = nv_output(c);
    uint8_t input[32] = {[4]=2, [10]=1, [12]=30, [16]=1};
    assert(nv_reports(c, input, sizeof input) == 13 && out[7] == 4);
    fwrite(out, 1, 13, stdout);
    assert(nv_reports(c, input, sizeof input) == 4 && out[0] == 2);
    uint8_t ack[36] = {[0]=1, [8]=3, [24]=1, [28]=6};
    nv_record(c, 1, 10);
    nv_record(c, 2, 10);
    assert(nv_missing(c, ack, sizeof ack, 3, 20) == 1 && out[0] == 1);
    fwrite(out, 1, 4, stdout);
    uint8_t pcm[960] = {0};
    assert(!nv_sound(c, pcm, 0));
    pcm[0] = 42;
    pcm[959] = 81;
    assert(nv_sound(c, pcm, 0) == 968 && out[0] == 1 && out[8] == 42 && out[967] == 81);
    assert(nv_sound(c, pcm, 0) == 968 && out[0] == 2);
    memset(pcm, 0, sizeof pcm);
    assert(nv_sound(c, pcm, 1) == 968 && out[4] && out[0] == 3);
    fwrite(out, 1, 968, stdout);
    nv_free(c);
    return fflush(stdout) != 0;
}

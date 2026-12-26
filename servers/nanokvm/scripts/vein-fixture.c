// QEMU-only HDMI fixture for the packaged NanoKVM-Server. Each read returns
// one leased picture, with the second IDR gated on a real client request.
#include "kvm_vision.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>

static int enabled, requested, leased, count;

void kvmv_init(uint8_t level) { (void)level; }
void kvmv_deinit(void) { assert(!leased); }
uint8_t kvmv_hdmi_signal_active(void) { return enabled; }
uint8_t kvmv_hdmi_control(uint8_t on) { enabled = on; return 0; }
void kvmv_request_hevc_idr(void) { requested = 1; }

int kvmv_read_img(uint16_t width, uint16_t height, uint8_t codec,
                  uint16_t kbps, uint16_t fps, kvmv_frame_t *frame) {
    assert(enabled && !leased && !width && !height);
    assert(codec == 2 && kbps == 3000 && fps == 30);
    if ((count == 1 && !requested) || count >= 3) return IMG_NOT_EXIST;
    FILE *f = fopen(count == 2 ? "/predicted" : "/idr", "rb");
    assert(f);
    frame->data = malloc(65536);
    assert(frame->data);
    frame->size = fread(frame->data, 1, 65536, f);
    assert(frame->size && feof(f));
    fclose(f);
    frame->width = 640;
    frame->height = 360;
    frame->codec = codec;
    frame->token = ++count;
    leased = 1;
    return count == 3 ? IMG_H264_TYPE_PF : IMG_H264_TYPE_IF;
}

void kvmv_release_frame(kvmv_frame_t *frame) {
    assert(leased && frame->token == count && frame->codec == 2);
    free(frame->data);
    leased = 0;
}

void kvmv_stop_stream(uint8_t codec) {
    assert(codec == 2 && !leased && count == 3 && requested);
    count = requested = 0;
    FILE *marker = fopen("/stopped", "w");
    assert(marker);
    fclose(marker);
}

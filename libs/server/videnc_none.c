// For systems without a video encoder yet: the server keeps to tiles.
#include "videnc.h"
#include <stdio.h>

VideoEnc *videnc_open(const char *node, uint32_t w, uint32_t h, char *why, size_t n) {
    (void)node, (void)w, (void)h;
    snprintf(why, n, "this version cannot use this computer's video encoder yet");
    return NULL;
}
void videnc_close(VideoEnc *e) { (void)e; }
const char *videnc_name(const VideoEnc *e) { return (void)e, "none"; }
void videnc_size(const VideoEnc *e, uint32_t *w, uint32_t *h) { (void)e, *w = *h = 0; }
bool videnc_upload(VideoEnc *e, const uint8_t *y, const uint8_t *uv, uint32_t s) { return (void)e, (void)y, (void)uv, (void)s, false; }
bool videnc_encode(VideoEnc *e, bool k, uint32_t b, uint32_t f, const uint8_t **d, size_t *n) { return (void)e, (void)k, (void)b, (void)f, (void)d, (void)n, false; }

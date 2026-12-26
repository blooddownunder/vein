// HEVC pictures to pixel buffers with VideoToolbox.
#pragma once
#include <CoreVideo/CoreVideo.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct Decoder Decoder;
// `out` runs on VideoToolbox's thread, in order. `image` is NULL when a picture failed.
typedef void (*DecodeOut)(void *ctx, uint32_t picture, CVPixelBufferRef image);

Decoder *decoder_new(DecodeOut out, void *ctx);
// Waits for pictures under way.
void decoder_free(Decoder *d);
// Takes one Annex B access unit. False means it needs a key picture.
bool decoder_push(Decoder *d, uint32_t picture, bool key, const uint8_t *data, size_t len);

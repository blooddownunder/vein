// HEVC on the host's GPU through VA-API. Nothing here is needed to run: without a GPU the
// server keeps to tiles.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct VideoEnc VideoEnc;

// Tries `node`, or every render node when it is NULL. On failure `why` says what was missing.
VideoEnc *videnc_open(const char *node, uint32_t width, uint32_t height, char *why, size_t why_len);
void videnc_close(VideoEnc *e);
const char *videnc_name(const VideoEnc *e);
// The coded size, rounded up from the picture. Input planes must have this size.
void videnc_size(const VideoEnc *e, uint32_t *width, uint32_t *height);
// Copies one NV12 picture to the GPU. The input is free again when this returns.
bool videnc_upload(VideoEnc *e, const uint8_t *y, const uint8_t *uv, uint32_t stride);
// Encodes the uploaded picture. The data is valid until the next call. `key` starts the stream again.
bool videnc_encode(VideoEnc *e, bool key, uint32_t bits_per_second, uint32_t fps, const uint8_t **data, size_t *len);

// Pixel work on 16x16 BGRX tiles for the video path.
#pragma once
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// Copies the tile from `cur` to `prev` and says whether it differed.
bool tile_take(const uint8_t *cur, uint8_t *prev, size_t stride, uint32_t tw, uint32_t th);
// Full-range BT.709 NV12. A clipped tile repeats its last row and column.
void tile_nv12(const uint8_t *px, size_t stride, uint32_t tw, uint32_t th, uint8_t *y, uint8_t *uv, size_t out_stride);
// More colours than text and controls use.
bool tile_photo(const uint8_t *px, size_t stride, uint32_t tw, uint32_t th);
// A quick mark of 16 pixels, to see motion without comparing whole tiles.
uint32_t tile_mark(const uint8_t *px, size_t stride, uint32_t tw, uint32_t th);

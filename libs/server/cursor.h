// Fits a pointer image into the 64x64 that the wire has.
#pragma once
#include <string.h>
#include "wire.h"

static inline uint32_t cursor_half(uint32_t a, uint32_t b) { return ((a ^ b) & 0xfefefefe) / 2 + (a & b); }

// `px` is w * h BGRA with premultiplied alpha, and gets overwritten. `hx` and `hy` follow the image.
static inline void cursor_fit(uint32_t *px, uint32_t w, uint32_t h, uint32_t *hx, uint32_t *hy, uint32_t out[CURSOR_SIDE * CURSOR_SIDE]) {
    // Halve a pointer for a high-resolution screen until it fits.
    while (w > CURSOR_SIDE || h > CURSOR_SIDE) {
        uint32_t nw = (w + 1) / 2, nh = (h + 1) / 2;
        for (uint32_t y = 0; y < nh; y++)
            for (uint32_t x = 0; x < nw; x++) {
                uint32_t x1 = x * 2 + 1 < w ? x * 2 + 1 : x * 2, y1 = y * 2 + 1 < h ? y * 2 + 1 : y * 2;
                px[y * nw + x] = cursor_half(cursor_half(px[y * 2 * w + x * 2], px[y * 2 * w + x1]), cursor_half(px[y1 * w + x * 2], px[y1 * w + x1]));
            }
        w = nw, h = nh, *hx /= 2, *hy /= 2;
    }
    memset(out, 0, CURSOR_BYTES);
    for (uint32_t y = 0; y < h; y++) memcpy(out + y * CURSOR_SIDE, px + y * w, w * 4);
}

// Test frames, shared by the guest program and the pixel check.
#pragma once
#include <stdint.h>
#include <string.h>

#define BUFS 4
#define MOVIE_BUFS 24

// "movie" is a moving picture between still text. It plays forwards, then backwards.
static inline uint32_t bufs(const char *what) { return strcmp(what, "movie") ? BUFS : MOVIE_BUFS; }
static inline uint32_t buffer_of(const char *what, uint32_t count) {
    if (bufs(what) == BUFS) return count % BUFS;
    uint32_t k = count % (2 * MOVIE_BUFS - 2);
    return k < MOVIE_BUFS ? k : 2 * MOVIE_BUFS - 2 - k;
}
static inline uint32_t wave(uint32_t v, uint32_t period) {
    v = v % period * 510 / period;
    return v < 256 ? v : 510 - v;
}
// Two flat 8x8 blocks in the top-left corner: a 12-bit frame count, and the key light.
// The count uses 16 levels per channel, which lossy tiles keep apart.
#define LIGHT_X 16
#define STAMP_W 24

static inline uint32_t stamp_colour(uint32_t n) { return (n & 15) * 17 | (n >> 4 & 15) * 17 << 8 | (n >> 8 & 15) * 17 << 16; }
static inline uint32_t stamp_light(const uint8_t *px, uint32_t stride) { return px[4 * stride + (LIGHT_X + 4) * 4 + 1] >> 7; }
static inline uint32_t stamp_count(const uint8_t *px, uint32_t stride) {
    const uint8_t *p = px + 4 * stride + 16;
    return (p[0] + 8u) / 17 | (p[1] + 8u) / 17 << 4 | (p[2] + 8u) / 17 << 8;
}

static inline void paint(uint32_t *px, uint32_t pitch, uint32_t w, uint32_t h, const char *what, uint32_t i) {
    int rect = !strcmp(what, "rect"), photo = !strcmp(what, "photo"), idle = !strcmp(what, "idle"), movie = !strcmp(what, "movie");
    uint32_t seed = 7u + i;
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = 0; x < w; x++) {
            uint32_t v = 0x1e1e1e, sx = x + (rect || idle || movie ? 0 : i * 9);
            if (photo) {
                seed ^= seed << 13, seed ^= seed >> 17, seed ^= seed << 5;
                uint32_t a = (x + i * 5) * 255 / (w + 64), b = y * 255 / h, n = seed & 3;
                v = ((a + n) & 255) | (((a + b) / 2 + n) & 255) << 8 | ((b + n) & 255) << 16;
            } else {
                uint32_t k = (sx / 9 * 2654435761u) ^ (y / 18 * 40503u), s = sx % 9 * 7 + y % 18 * 3 + (k >> 8);
                if (y % 18 < 13 && (k & 3)) v = s % 5 < 2 ? 0xd4d4d4 : s % 5 == 2 ? 0x808080 : v;
            }
            if (movie && x >= w / 10 && x < w * 9 / 10 && y >= h / 8 && y < h * 7 / 8) {
                uint32_t a = wave(x + i * 6, 700), b = wave(y * 2 + x / 3 + i * 4, 900), c = wave((x + i * 9) / 3 ^ (y / 3), 128);
                v = (a * 3 + c) / 4 | (b * 3 + c) / 4 << 8 | ((a + b) / 2 * 3 + c) / 4 << 16;
            }
            if (rect && x >= 400 + i * 40 && x < 600 + i * 40 && y >= 300 && y < 400) v = 0x3366cc;
            px[y * pitch + x] = v;
        }
}

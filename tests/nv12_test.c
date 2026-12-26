#include "nv12.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static uint8_t clamp(double v) { v = floor(v + 0.5); return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v; }
int main(void) {
    uint8_t px[16 * 80], y[16 * 32], uv[8 * 32], p2[16 * 80];
    int worst = 0;
    for (int k = 0; k < 20000; k++) {
        for (size_t i = 0; i < sizeof px; i++) px[i] = k < 8 ? (uint8_t)(k & 1 << (i % 4) ? 255 : 0) : (uint8_t)rand();
        unsigned tw = k % 5 == 4 ? 1 + rand() % 16 : 16, th = k % 7 == 6 ? 1 + rand() % 16 : 16;
        tile_nv12(px, 80, tw, th, y, uv, 32);
        for (unsigned r = 0; r < 16; r++) for (unsigned c = 0; c < 16; c++) {
            uint8_t *q = px + (r < th ? r : th - 1) * 80 + (c < tw ? c : tw - 1) * 4;
            int d = abs(y[r * 32 + c] - clamp(.0722 * q[0] + .7152 * q[1] + .2126 * q[2]));
            if (d > worst) worst = d;
        }
        for (unsigned r = 0; r < 16; r += 2) for (unsigned c = 0; c < 16; c += 2) {
            double s[3] = {0};
            for (unsigned i = 0; i < 4; i++) { unsigned rr = r + i / 2, cc = c + i % 2; uint8_t *q = px + (rr < th ? rr : th - 1) * 80 + (cc < tw ? cc : tw - 1) * 4; for (int j = 0; j < 3; j++) s[j] += q[j] / 4.0; }
            int b = abs(uv[r / 2 * 32 + c] - clamp(.5 * s[0] - .3854 * s[1] - .1146 * s[2] + 128)), e = abs(uv[r / 2 * 32 + c + 1] - clamp(-.0458 * s[0] - .4542 * s[1] + .5 * s[2] + 128));
            if (b > worst) worst = b;
            if (e > worst) worst = e;
        }
    }
    memset(p2, 0, sizeof p2);
    int bad = !tile_take(px, p2, 80, 16, 16) || tile_take(px, p2, 80, 16, 16) || (px[15 * 80 + 63] ^= 1, !tile_take(px, p2, 80, 16, 16)) || !tile_photo(px, 80, 16, 16);
    memset(px, 7, sizeof px); bad |= tile_photo(px, 80, 16, 16);
    struct timespec a, b; clock_gettime(CLOCK_MONOTONIC, &a);
    for (int i = 0; i < 1440000; i++) tile_nv12(px, 80, 16, 16, y, uv, 32), px[i % 1000]++;
    clock_gettime(CLOCK_MONOTONIC, &b);
    printf("worst error %d, helpers %s, 1440p on one thread %.2f ms\n", worst, bad ? "BAD" : "ok", ((b.tv_sec - a.tv_sec) * 1e3 + (b.tv_nsec - a.tv_nsec) * 1e-6) / 100);
    return worst > 2 || bad;
}

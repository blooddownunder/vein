// Compares a client dump with the frame the guest drew. usage: check DUMP CONTENT
#include <stdio.h>
#include <stdlib.h>
#include "paint.h"

int main(int argc, char **argv) {
    uint32_t w, h;
    FILE *f = argc == 3 ? fopen(argv[1], "rb") : NULL;
    if (!f || fread(&w, 4, 1, f) != 1 || fread(&h, 4, 1, f) != 1) return 2;
    uint32_t *got = malloc(w * h * 4ul), *want = malloc(w * h * 4ul);
    if (fread(got, 4, w * h, f) != w * h) return 2;
    // The stamp names the buffer.
    uint32_t b = buffer_of(argv[2], stamp_count((uint8_t *)got, w * 4)), bad = 0, peak = 0;
    paint(want, w, w, h, argv[2], b);
    for (uint32_t y = 0; y < h; y++)
        for (uint32_t x = y < 8 ? STAMP_W : 0; x < w; x++)
            for (int s = 0; s < 24; s += 8) {
                int d = abs((int)(got[y * w + x] >> s & 255) - (int)(want[y * w + x] >> s & 255));
                bad += d != 0;
                if (d > (int)peak) peak = (uint32_t)d;
            }
    printf("check: %ux%u, buffer %u: %u wrong channel values, largest error %u: %s\n", w, h, b, bad, peak, bad ? "NOT EXACT" : "exact");
    return bad != 0;
}

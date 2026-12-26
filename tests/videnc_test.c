// Encodes raw NV12 from stdin. usage: videnc_test WxH MBITS OUT.hevc [FRAMES]
#include "videnc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
static double ms(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec * 1e-6; }
int main(int c, char **v) {
    unsigned w, h, cw, ch;
    char why[200] = "";
    if (c < 4 || sscanf(v[1], "%ux%u", &w, &h) != 2) return 2;
    VideoEnc *e = videnc_open(getenv("NODE"), w, h, why, sizeof why);
    if (!e) return fprintf(stderr, "no encoder: %s\n", why), 1;
    videnc_size(e, &cw, &ch);
    fprintf(stderr, "%s, coded %ux%u\n", videnc_name(e), cw, ch);
    uint8_t *in = malloc(w * h * 3 / 2), *y = calloc(cw * ch, 3) /* room */, *uv = y + cw * ch;
    FILE *o = fopen(v[3], "wb");
    int n = 0, max = c > 4 ? atoi(v[4]) : 1 << 30, bps = atoi(v[2]) * 1000000;
    double up = 0, en = 0, worst = 0;
    size_t total = 0, big = 0;
    for (; n < max && fread(in, w * h * 3 / 2, 1, stdin) == 1; n++) {
        for (unsigned r = 0; r < h; r++) memcpy(y + r * cw, in + r * w, w);
        for (unsigned r = 0; r < h / 2; r++) memcpy(uv + r * cw, in + w * h + r * w, w);
        const uint8_t *d;
        size_t len;
        double a = ms();
        if (!videnc_upload(e, y, uv, cw)) return fprintf(stderr, "upload failed at %d\n", n), 1;
        double b = ms();
        if (!videnc_encode(e, n == 0, bps, 60, &d, &len)) return fprintf(stderr, "encode failed at %d\n", n), 1;
        double f = ms();
        up += b - a, en += f - b, worst = f - a > worst && n ? f - a : worst;
        total += len;
        if (n && len > big) big = len;
        if (n < 3) fprintf(stderr, "frame %d: %zu bytes, upload %.2f ms, encode %.2f ms\n", n, len, b - a, f - b);
        fwrite(d, len, 1, o);
    }
    if (n) fprintf(stderr, "%d frames: upload %.2f ms, encode %.2f ms, worst %.2f ms, %.1f Mb/s at 60 fps, largest P %zu bytes\n", n, up / n, en / n, worst, total * 8.0 * 60 / n / 1e6, big);
    fclose(o);
    videnc_close(e);
}

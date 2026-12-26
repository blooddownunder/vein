// On the Mac: encodes moving pictures with libs/server/videnc_vt.c and decodes them with the apps' decoder.
// clang -O2 -Ilibs/server -Ilibs/client -Ilibs/common tests/videnc_vt_test.c libs/server/videnc_vt.c libs/server/nv12.c libs/client/Decode.c -framework VideoToolbox -framework CoreMedia -framework CoreVideo -framework CoreFoundation
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "Decode.h"
#include "nv12.h"
#include "videnc.h"
static uint8_t *ref[8];
static uint32_t W, H;
static int bad, seen;
static double worst = 99, sum;
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec * 1e3 + t.tv_nsec * 1e-6; }
static void out(void *ctx, uint32_t id, CVPixelBufferRef im) {
    (void)ctx;
    if (!im) { bad++; return; }
    CVPixelBufferLockBaseAddress(im, kCVPixelBufferLock_ReadOnly);
    const uint8_t *p = CVPixelBufferGetBaseAddressOfPlane(im, 0), *r = ref[id % 8];
    size_t s = CVPixelBufferGetBytesPerRowOfPlane(im, 0);
    double e = 0;
    for (uint32_t y = 0; y < H; y += 3) for (uint32_t x = 0; x < W; x += 3) { double d = (double)p[y * s + x] - r[y * W + x]; e += d * d; }
    e /= (H / 3.0) * (W / 3.0);
    double q = e ? 10 * log10(65025 / e) : 99;
    if (q < worst) worst = q;
    sum += q, seen++;
    CVPixelBufferUnlockBaseAddress(im, kCVPixelBufferLock_ReadOnly);
}
int main(int argc, char **argv) {
    uint32_t w = argc > 1 ? (uint32_t)atoi(argv[1]) : 1920, h = argc > 2 ? (uint32_t)atoi(argv[2]) : 1080, rate = argc > 3 ? (uint32_t)atoi(argv[3]) * 1000000 : 40000000;
    char why[200];
    VideoEnc *e = videnc_open(NULL, w, h, why, sizeof why);
    if (!e) return puts(why), 1;
    videnc_size(e, &W, &H);
    uint32_t *px = malloc((size_t)W * H * 4);
    for (int i = 0; i < 8; i++) ref[i] = malloc((size_t)W * H * 3 / 2);
    Decoder *d = decoder_new(out, NULL);
    size_t bytes = 0, first = 0;
    double up = 0, enc = 0, top = 0;
    for (uint32_t n = 1; n <= 240; n++) {
        for (uint32_t y = 0; y < H; y++) for (uint32_t x = 0; x < W; x++) {
            uint32_t a = (uint32_t)(128 + 100 * sinf((x + n * 7) * 0.013f) * cosf((y + n * 3) * 0.017f)), b = (x + n * 4) >> 3 ^ y >> 3;
            px[y * W + x] = a << 16 | (b & 255) << 8 | ((a + b) & 255);
        }
        uint8_t *y8 = ref[n % 8];
        for (uint32_t y = 0; y < H; y += 16) for (uint32_t x = 0; x < W; x += 16) tile_nv12((uint8_t *)(px + y * W + x), W * 4, 16, 16, y8 + y * W + x, y8 + W * H + y / 2 * W + x, W);
        const uint8_t *data;
        size_t len;
        double t0 = now();
        bool ok = videnc_upload(e, y8, y8 + W * H, W);
        double t1 = now();
        bool key = n == 1 || n == 120;
        ok = ok && videnc_encode(e, key, rate, 60, &data, &len);
        double t2 = now();
        if (!ok) return printf("picture %u failed\n", n), 1;
        up += t1 - t0, enc += t2 - t1;
        if (t2 - t1 > top && n > 5) top = t2 - t1;
        if (n == 1) first = len;
        bytes += len;
        if (!decoder_push(d, n, key, data, len)) return printf("picture %u: the decoder refused it\n", n), 1;
    }
    decoder_free(d);
    printf("%ux%u: upload %.2f ms, encode %.2f ms (worst %.1f), first %zu KB, %.1f Mb/s of %u, decoded %d, failed %d, PSNR %.1f dB, worst %.1f\n", w, h, up / 240, enc / 240, top, first / 1024, bytes * 8.0 * 60 / 240 / 1e6, rate / 1000000, seen, bad, sum / seen, worst);
    videnc_close(e);
}

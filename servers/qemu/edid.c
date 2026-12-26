#include "edid.h"
#include <string.h>

static void checksum(uint8_t *b) {
    uint8_t sum = 0;
    for (int i = 0; i < 127; i++) sum = (uint8_t)(sum + b[i]);
    b[127] = (uint8_t)(0 - sum);
}

static void put16(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

int edid_build(uint8_t e[256], uint32_t w, uint32_t h, uint32_t hz) {
    // Reduced blanking: the link is virtual, so the porches only need to be legal.
    const uint32_t hb = 80, hfp = 8, hsw = 32, vb = 40, vfp = 8, vsw = 8;
    uint32_t clock10k = (uint32_t)((uint64_t)(w + hb) * (h + vb) * hz / 10000);
    static const uint8_t magic[8] = {0, 255, 255, 255, 255, 255, 255, 0};
    memset(e, 0, 256);
    memcpy(e, magic, 8);
    // Manufacturer "VEN".
    put16(e + 8, 0xae58);
    e[10] = 1;
    e[16] = 1, e[17] = 36;
    e[18] = 1, e[19] = 4;
    e[20] = 0xa5;
    e[21] = 60, e[22] = 34;
    e[23] = 120;
    // sRGB, preferred timing is native.
    e[24] = 0x06;
    static const uint8_t srgb[10] = {0xee, 0x91, 0xa3, 0x54, 0x4c, 0x99, 0x26, 0x0f, 0x50, 0x54};
    memcpy(e + 25, srgb, 10);
    memset(e + 38, 1, 16);
    uint8_t *d = e + 54;
    int ext = clock10k > 65535 || w > 4095 || h > 4095;
    // The base block carries a 60 Hz fallback when the wanted mode needs an extension.
    uint32_t base = ext ? (uint32_t)((uint64_t)(w + hb) * (h + vb) * 60 / 10000) : clock10k;
    if (base <= 65535 && w <= 4095 && h <= 4095) {
        put16(d, base);
        d[2] = (uint8_t)w, d[3] = (uint8_t)hb, d[4] = (uint8_t)((w >> 8) << 4 | hb >> 8);
        d[5] = (uint8_t)h, d[6] = (uint8_t)vb, d[7] = (uint8_t)((h >> 8) << 4 | vb >> 8);
        d[8] = (uint8_t)hfp, d[9] = (uint8_t)hsw, d[10] = (uint8_t)(vfp << 4 | vsw);
        d[12] = 88, d[13] = 80, d[14] = 0x21;
        d[17] = 0x1a;
    } else {
        d[3] = 0x10;
    }
    uint8_t *r = e + 72;
    r[3] = 0xfd;
    r[5] = 24, r[6] = (uint8_t)(hz > 255 ? 255 : hz), r[7] = 30, r[8] = 255, r[9] = 255, r[10] = 1;
    memset(r + 11, ' ', 7);
    r[11] = 0x0a;
    uint8_t *n = e + 90;
    n[3] = 0xfc;
    memcpy(n + 5, "Vein\n        ", 13);
    e[108 + 3] = 0x10;
    e[126] = (uint8_t)ext;
    checksum(e);
    if (!ext) return 128;

    // DisplayID 1.3 with one type I detailed timing.
    uint8_t *x = e + 128;
    x[0] = 0x70;
    x[1] = 0x13, x[2] = 23, x[3] = 3;
    x[5] = 0x03, x[7] = 20;
    uint8_t *t = x + 8;
    uint32_t c = clock10k - 1;
    t[0] = (uint8_t)c, t[1] = (uint8_t)(c >> 8), t[2] = (uint8_t)(c >> 16);
    t[3] = 0x80;
    put16(t + 4, w - 1), put16(t + 6, hb - 1), put16(t + 8, (hfp - 1) | 0x8000), put16(t + 10, hsw - 1);
    put16(t + 12, h - 1), put16(t + 14, vb - 1), put16(t + 16, vfp - 1), put16(t + 18, vsw - 1);
    uint8_t sum = 0;
    for (int i = 1; i < 28; i++) sum = (uint8_t)(sum + x[i]);
    x[28] = (uint8_t)(0 - sum);
    checksum(x);
    return 256;
}

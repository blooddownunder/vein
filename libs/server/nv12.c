#include "nv12.h"
#include <string.h>

#if defined __x86_64__ && !defined NV12_PLAIN
#include <immintrin.h>

#define AVX2 __attribute__((target("avx2")))

AVX2 bool tile_take(const uint8_t *cur, uint8_t *prev, size_t stride, uint32_t tw, uint32_t th) {
    if (tw < 16) {
        bool diff = false;
        for (uint32_t r = 0; r < th; r++, cur += stride, prev += stride) diff |= memcmp(cur, prev, tw * 4) != 0, memcpy(prev, cur, tw * 4);
        return diff;
    }
    __m256i any = _mm256_setzero_si256();
    for (uint32_t r = 0; r < th; r++, cur += stride, prev += stride) {
        __m256i a = _mm256_loadu_si256((const __m256i *)cur), b = _mm256_loadu_si256((const __m256i *)(cur + 32));
        any = _mm256_or_si256(any, _mm256_xor_si256(a, _mm256_loadu_si256((const __m256i *)prev)));
        any = _mm256_or_si256(any, _mm256_xor_si256(b, _mm256_loadu_si256((const __m256i *)(prev + 32))));
        _mm256_storeu_si256((__m256i *)prev, a);
        _mm256_storeu_si256((__m256i *)(prev + 32), b);
    }
    return !_mm256_testz_si256(any, any);
}

// Weights times 32768, as B, G, R, X.
AVX2 static inline __m256i dot(__m256i v, __m256i k, int bias) {
    const __m256i z = _mm256_setzero_si256();
    __m256i s = _mm256_hadd_epi32(_mm256_madd_epi16(_mm256_unpacklo_epi8(v, z), k), _mm256_madd_epi16(_mm256_unpackhi_epi8(v, z), k));
    return _mm256_srai_epi32(_mm256_add_epi32(s, _mm256_set1_epi32((bias << 15) + (1 << 14))), 15);
}

AVX2 void tile_nv12(const uint8_t *px, size_t stride, uint32_t tw, uint32_t th, uint8_t *y, uint8_t *uv, size_t out) {
    uint32_t tmp[256];
    if (tw < 16 || th < 16) {
        for (uint32_t r = 0; r < 16; r++) {
            const uint8_t *row = px + (r < th ? r : th - 1) * stride;
            for (uint32_t c = 0; c < 16; c++) memcpy(&tmp[r * 16 + c], row + (c < tw ? c : tw - 1) * 4, 4);
        }
        px = (const uint8_t *)tmp, stride = 64;
    }
    const __m256i ky = _mm256_setr_epi16(2366, 23436, 6966, 0, 2366, 23436, 6966, 0, 2366, 23436, 6966, 0, 2366, 23436, 6966, 0);
    const __m256i kb = _mm256_setr_epi16(16384, -12630, -3754, 0, 16384, -12630, -3754, 0, 16384, -12630, -3754, 0, 16384, -12630, -3754, 0);
    const __m256i kr = _mm256_setr_epi16(-1502, -14882, 16384, 0, -1502, -14882, 16384, 0, -1502, -14882, 16384, 0, -1502, -14882, 16384, 0);
    const __m256i order = _mm256_setr_epi32(0, 4, 1, 5, 0, 4, 1, 5);
    for (uint32_t r = 0; r < 16; r += 2) {
        const uint8_t *p = px + r * stride;
        __m256i a0 = _mm256_loadu_si256((const __m256i *)p), b0 = _mm256_loadu_si256((const __m256i *)(p + 32));
        __m256i a1 = _mm256_loadu_si256((const __m256i *)(p + stride)), b1 = _mm256_loadu_si256((const __m256i *)(p + stride + 32));
        // Two rows of 16 lumas. The packs work in 128-bit lanes, so put the order right at the end.
        __m256i t = _mm256_packus_epi16(_mm256_packs_epi32(dot(a0, ky, 0), dot(b0, ky, 0)), _mm256_setzero_si256());
        __m256i u = _mm256_packus_epi16(_mm256_packs_epi32(dot(a1, ky, 0), dot(b1, ky, 0)), _mm256_setzero_si256());
        _mm_storeu_si128((__m128i *)(y + r * out), _mm256_castsi256_si128(_mm256_permutevar8x32_epi32(t, order)));
        _mm_storeu_si128((__m128i *)(y + (r + 1) * out), _mm256_castsi256_si128(_mm256_permutevar8x32_epi32(u, order)));
        // Average each 2x2 block, then one chroma pair per block.
        __m256 a = _mm256_castsi256_ps(_mm256_avg_epu8(a0, a1)), b = _mm256_castsi256_ps(_mm256_avg_epu8(b0, b1));
        __m256i even = _mm256_castps_si256(_mm256_shuffle_ps(a, b, 0x88)), odd = _mm256_castps_si256(_mm256_shuffle_ps(a, b, 0xdd));
        __m256i m = _mm256_permute4x64_epi64(_mm256_avg_epu8(even, odd), 0xd8);
        __m256i cb = dot(m, kb, 128), cr = dot(m, kr, 128);
        __m256i w = _mm256_packus_epi32(cb, cr); // lanes: b0-3 r0-3 | b4-7 r4-7
        w = _mm256_min_epi16(w, _mm256_set1_epi16(255));
        __m256i pair = _mm256_or_si256(_mm256_unpacklo_epi16(w, _mm256_srli_si256(w, 8)), _mm256_setzero_si256());
        __m256i bytes = _mm256_packus_epi16(pair, pair);
        _mm_storeu_si128((__m128i *)(uv + r / 2 * out), _mm256_castsi256_si128(_mm256_permute4x64_epi64(bytes, 0x08)));
    }
}

#else
// The same results in plain C, which compilers turn into good NEON code.
bool tile_take(const uint8_t *cur, uint8_t *prev, size_t stride, uint32_t tw, uint32_t th) {
    bool diff = false;
    for (uint32_t r = 0; r < th; r++, cur += stride, prev += stride)
        if (memcmp(cur, prev, tw * 4)) diff = true, memcpy(prev, cur, tw * 4);
    return diff;
}

static inline uint8_t clamp(int v) { return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v); }
static inline int avg(int a, int b) { return (a + b + 1) >> 1; }

void tile_nv12(const uint8_t *px, size_t stride, uint32_t tw, uint32_t th, uint8_t *y, uint8_t *uv, size_t out) {
    uint32_t tmp[256];
    if (tw < 16 || th < 16) {
        for (uint32_t r = 0; r < 16; r++) {
            const uint8_t *row = px + (r < th ? r : th - 1) * stride;
            for (uint32_t c = 0; c < 16; c++) memcpy(&tmp[r * 16 + c], row + (c < tw ? c : tw - 1) * 4, 4);
        }
        px = (const uint8_t *)tmp, stride = 64;
    }
    for (uint32_t r = 0; r < 16; r++) {
        const uint8_t *p = px + r * stride;
        for (uint32_t c = 0; c < 16; c++) y[r * out + c] = clamp((p[c * 4] * 2366 + p[c * 4 + 1] * 23436 + p[c * 4 + 2] * 6966 + (1 << 14)) >> 15);
    }
    for (uint32_t r = 0; r < 8; r++) {
        const uint8_t *p = px + r * 2 * stride, *q = p + stride;
        uint8_t *o = uv + r * out;
        for (uint32_t c = 0; c < 8; c++, p += 8, q += 8) {
            int m[3];
            for (int k = 0; k < 3; k++) m[k] = avg(avg(p[k], q[k]), avg(p[k + 4], q[k + 4]));
            o[c * 2] = clamp((m[0] * 16384 - m[1] * 12630 - m[2] * 3754 + (128 << 15) + (1 << 14)) >> 15);
            o[c * 2 + 1] = clamp((m[0] * -1502 - m[1] * 14882 + m[2] * 16384 + (128 << 15) + (1 << 14)) >> 15);
        }
    }
}
#endif

bool tile_photo(const uint8_t *px, size_t stride, uint32_t tw, uint32_t th) {
    uint32_t seen[64], n = 0;
    uint64_t used = 0;
    for (uint32_t r = 0; r < th; r += 2)
        for (uint32_t c = r / 2 & 1; c < tw; c += 2) {
            uint32_t v;
            memcpy(&v, px + r * stride + c * 4, 4);
            v = (v & 0xffffff) + 1;
            uint32_t h = v * 0x9e3779b1u >> 26;
            while (used >> h & 1 && seen[h] != v) h = (h + 1) & 63;
            if (used >> h & 1) continue;
            used |= 1ull << h, seen[h] = v;
            if (++n > 16) return true;
        }
    return false;
}

uint32_t tile_mark(const uint8_t *px, size_t stride, uint32_t tw, uint32_t th) {
    uint32_t m = 0;
    for (uint32_t r = 1; r < 16; r += 4)
        for (uint32_t c = r / 4; c < 16; c += 4) {
            uint32_t v;
            memcpy(&v, px + (r < th ? r : th - 1) * stride + (c < tw ? c : tw - 1) * 4, 4);
            m = (m ^ (v & 0xffffff)) * 0x9e3779b1u, m ^= m >> 15;
        }
    return m;
}

#include "Decode.h"
#include <VideoToolbox/VideoToolbox.h>
#include <stdlib.h>
#include <string.h>

struct Decoder {
    DecodeOut out;
    void *ctx;
    CMVideoFormatDescriptionRef format;
    VTDecompressionSessionRef session;
};

static void done(void *ctx, void *frame, OSStatus status, VTDecodeInfoFlags info, CVImageBufferRef image, CMTime pts, CMTime length) {
    (void)info, (void)pts, (void)length;
    Decoder *d = ctx;
    d->out(d->ctx, (uint32_t)(uintptr_t)frame, status == noErr ? image : NULL);
}

Decoder *decoder_new(DecodeOut out, void *ctx) {
    Decoder *d = calloc(1, sizeof *d);
    if (d) d->out = out, d->ctx = ctx;
    return d;
}

static void end_session(Decoder *d) {
    if (d->session) {
        VTDecompressionSessionWaitForAsynchronousFrames(d->session);
        VTDecompressionSessionInvalidate(d->session);
        CFRelease(d->session);
        d->session = NULL;
    }
    if (d->format) CFRelease(d->format), d->format = NULL;
}

void decoder_free(Decoder *d) {
    if (!d) return;
    end_session(d);
    free(d);
}

// Finds the next NAL unit at or after *at. Returns its start and sets *size, or NULL at the end.
static const uint8_t *next_nal(const uint8_t *p, size_t len, size_t *at, size_t *size) {
    size_t i = *at;
    while (i + 3 <= len && !(p[i] == 0 && p[i + 1] == 0 && p[i + 2] == 1)) i++;
    if (i + 3 > len) return NULL;
    size_t from = i + 3, end = len;
    // Jump from zero to zero: pictures are large and this runs for each one.
    for (const uint8_t *z = p + from; (z = memchr(z, 0, len - (size_t)(z - p))) != NULL; z++) {
        size_t k = (size_t)(z - p);
        if (k + 3 <= len && z[1] == 0 && z[2] == 1) {
            end = k;
            break;
        }
    }
    *at = end;
    while (end > from && p[end - 1] == 0) end--;
    *size = end - from;
    return p + from;
}

static bool start(Decoder *d, const uint8_t *data, size_t len) {
    const uint8_t *set[3] = {0}, *n;
    size_t size[3] = {0}, at = 0, k;
    while ((n = next_nal(data, len, &at, &k))) {
        int type = k > 2 ? n[0] >> 1 & 63 : 0;
        if (type >= 32 && type <= 34) set[type - 32] = n, size[type - 32] = k;
    }
    if (!set[0] || !set[1] || !set[2]) return d->session != NULL;
    CMVideoFormatDescriptionRef f = NULL;
    if (CMVideoFormatDescriptionCreateFromHEVCParameterSets(NULL, 3, set, size, 4, NULL, &f)) return false;
    if (d->session && VTDecompressionSessionCanAcceptFormatDescription(d->session, f)) {
        CFRelease(d->format);
        d->format = f;
        return true;
    }
    end_session(d);
    d->format = f;
    const void *k1[] = {kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferMetalCompatibilityKey, kCVPixelBufferIOSurfacePropertiesKey};
    int32_t nv12 = kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
    CFNumberRef num = CFNumberCreate(NULL, kCFNumberSInt32Type, &nv12);
    CFDictionaryRef empty = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    const void *v1[] = {num, kCFBooleanTrue, empty};
    CFDictionaryRef want = CFDictionaryCreate(NULL, k1, v1, 3, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
    VTDecompressionOutputCallbackRecord cb = {done, d};
    OSStatus s = VTDecompressionSessionCreate(NULL, f, NULL, want, &cb, &d->session);
    CFRelease(num), CFRelease(empty), CFRelease(want);
    if (s) return d->session = NULL, false;
    VTSessionSetProperty(d->session, kVTDecompressionPropertyKey_RealTime, kCFBooleanTrue);
    return true;
}

bool decoder_push(Decoder *d, uint32_t picture, bool key, const uint8_t *data, size_t len) {
    if (key && !start(d, data, len)) return false;
    if (!d->session) return false;
    // Annex B start codes become lengths. Parameter sets are in the format.
    uint8_t *buf = malloc(len + 16);
    if (!buf) return false;
    const uint8_t *n;
    size_t at = 0, k, out = 0;
    while ((n = next_nal(data, len, &at, &k))) {
        int type = k > 2 ? n[0] >> 1 & 63 : 63;
        if (type >= 32) continue;
        if (out + 4 + k > len + 16) break;
        buf[out] = (uint8_t)(k >> 24), buf[out + 1] = (uint8_t)(k >> 16), buf[out + 2] = (uint8_t)(k >> 8), buf[out + 3] = (uint8_t)k;
        memcpy(buf + out + 4, n, k);
        out += 4 + k;
    }
    CMBlockBufferRef block = NULL;
    CMSampleBufferRef sample = NULL;
    // The block owns `buf` and frees it.
    if (!out || CMBlockBufferCreateWithMemoryBlock(NULL, buf, len + 16, kCFAllocatorMalloc, NULL, 0, out, 0, &block)) {
        free(buf);
        return false;
    }
    OSStatus s = CMSampleBufferCreateReady(NULL, block, d->format, 1, 0, NULL, 1, &out, &sample);
    if (!s) s = VTDecompressionSessionDecodeFrame(d->session, sample, kVTDecodeFrame_EnableAsynchronousDecompression | kVTDecodeFrame_1xRealTimePlayback, (void *)(uintptr_t)picture, NULL);
    if (sample) CFRelease(sample);
    CFRelease(block);
    // iOS takes the hardware away in the background. The next key picture starts over.
    if (s == kVTInvalidSessionErr) end_session(d);
    return !s;
}

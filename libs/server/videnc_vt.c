// videnc.h on VideoToolbox, for the video hardware in every Mac with Apple silicon.
#include "videnc.h"
#include <VideoToolbox/VideoToolbox.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct VideoEnc {
    VTCompressionSessionRef vt;
    uint32_t w, h, rate, fps;
    CVPixelBufferRef in;
    int64_t n;
    uint8_t *out;
    size_t len, cap;
    bool ok;
};

static bool add(VideoEnc *e, const void *d, size_t n) {
    if (e->len + n > e->cap) {
        uint8_t *p = realloc(e->out, e->cap = (e->len + n) * 2);
        if (!p) return false;
        e->out = p;
    }
    memcpy(e->out + e->len, d, n);
    e->len += n;
    return true;
}

// VideoToolbox puts a length before each NAL unit. The wire has start codes.
static void coded(void *ctx, void *frame, OSStatus st, VTEncodeInfoFlags flags, CMSampleBufferRef s) {
    (void)frame;
    VideoEnc *e = ctx;
    static const uint8_t start[4] = {0, 0, 0, 1};
    if (st || !s || flags & kVTEncodeInfo_FrameDropped) return;
    CFArrayRef at = CMSampleBufferGetSampleAttachmentsArray(s, false);
    CFDictionaryRef a = at && CFArrayGetCount(at) ? CFArrayGetValueAtIndex(at, 0) : NULL;
    bool key = !a || CFDictionaryGetValue(a, kCMSampleAttachmentKey_NotSync) != kCFBooleanTrue, ok = true;
    if (key) {
        CMFormatDescriptionRef f = CMSampleBufferGetFormatDescription(s);
        size_t n = 0;
        ok = !CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(f, 0, NULL, NULL, &n, NULL);
        for (size_t i = 0; i < n && ok; i++) {
            const uint8_t *p;
            size_t k;
            ok = !CMVideoFormatDescriptionGetHEVCParameterSetAtIndex(f, i, &p, &k, NULL, NULL) && add(e, start, 4) && add(e, p, k);
        }
    }
    CMBlockBufferRef b = CMSampleBufferGetDataBuffer(s), flat = NULL;
    char *p;
    size_t len = 0;
    if (!ok || !b || CMBlockBufferCreateContiguous(NULL, b, NULL, NULL, 0, 0, 0, &flat)) return;
    if (!CMBlockBufferGetDataPointer(flat, 0, NULL, &len, &p)) {
        for (size_t i = 0; ok && i + 4 <= len;) {
            uint32_t k;
            memcpy(&k, p + i, 4);
            k = CFSwapInt32BigToHost(k), i += 4;
            ok = k <= len - i && add(e, start, 4) && add(e, p + i, k);
            i += k;
        }
        e->ok = ok;
    }
    CFRelease(flat);
}

static void set(VideoEnc *e, CFStringRef k, CFTypeRef v) { VTSessionSetProperty(e->vt, k, v); }
static void set_int(VideoEnc *e, CFStringRef k, int32_t v) {
    CFNumberRef n = CFNumberCreate(NULL, kCFNumberSInt32Type, &v);
    set(e, k, n);
    CFRelease(n);
}

VideoEnc *videnc_open(const char *node, uint32_t w, uint32_t h, char *why, size_t why_len) {
    (void)node;
    VideoEnc *e = calloc(1, sizeof *e);
    if (!e) abort();
    e->w = (w + 15) & ~15u, e->h = (h + 15) & ~15u;
    const void *k[] = {kVTVideoEncoderSpecification_RequireHardwareAcceleratedVideoEncoder, kVTVideoEncoderSpecification_EnableLowLatencyRateControl};
    const void *v[] = {kCFBooleanTrue, kCFBooleanTrue};
    OSStatus st = -1;
    // Older chips have no low-latency mode for HEVC.
    for (int n = 2; n > 0 && st; n--) {
        CFDictionaryRef spec = CFDictionaryCreate(NULL, k, v, n, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        st = VTCompressionSessionCreate(NULL, (int32_t)e->w, (int32_t)e->h, kCMVideoCodecType_HEVC, spec, NULL, NULL, coded, e, &e->vt);
        CFRelease(spec);
    }
    if (st) {
        snprintf(why, why_len, "VideoToolbox cannot encode %ux%u: error %d", w, h, (int)st);
        free(e);
        return NULL;
    }
    set(e, kVTCompressionPropertyKey_RealTime, kCFBooleanTrue);
    set(e, kVTCompressionPropertyKey_AllowFrameReordering, kCFBooleanFalse);
    set(e, kVTCompressionPropertyKey_ProfileLevel, kVTProfileLevel_HEVC_Main_AutoLevel);
    set(e, kVTCompressionPropertyKey_PrioritizeEncodingSpeedOverQuality, kCFBooleanTrue);
    // A key picture only when the server asks for one.
    set_int(e, kVTCompressionPropertyKey_MaxKeyFrameInterval, INT32_MAX);
    set(e, kVTCompressionPropertyKey_ColorPrimaries, kCMFormatDescriptionColorPrimaries_ITU_R_709_2);
    set(e, kVTCompressionPropertyKey_TransferFunction, kCMFormatDescriptionTransferFunction_ITU_R_709_2);
    set(e, kVTCompressionPropertyKey_YCbCrMatrix, kCMFormatDescriptionYCbCrMatrix_ITU_R_709_2);
    VTCompressionSessionPrepareToEncodeFrames(e->vt);
    return e;
}

void videnc_close(VideoEnc *e) {
    if (!e) return;
    VTCompressionSessionInvalidate(e->vt);
    CFRelease(e->vt);
    if (e->in) CVPixelBufferRelease(e->in);
    free(e->out);
    free(e);
}

const char *videnc_name(const VideoEnc *e) { return (void)e, "VideoToolbox"; }
void videnc_size(const VideoEnc *e, uint32_t *w, uint32_t *h) { *w = e->w, *h = e->h; }

bool videnc_upload(VideoEnc *e, const uint8_t *y, const uint8_t *uv, uint32_t stride) {
    if (e->in) CVPixelBufferRelease(e->in), e->in = NULL;
    // Full range must be in the buffer's format. The session converts nothing then.
    static const uint32_t fmt = kCVPixelFormatType_420YpCbCr8BiPlanarFullRange;
    static CVPixelBufferPoolRef pool;
    static uint32_t pw, ph;
    if (!pool || pw != e->w || ph != e->h) {
        if (pool) CVPixelBufferPoolRelease(pool), pool = NULL;
        pw = e->w, ph = e->h;
        CFNumberRef f = CFNumberCreate(NULL, kCFNumberSInt32Type, &fmt), w = CFNumberCreate(NULL, kCFNumberSInt32Type, &pw), h = CFNumberCreate(NULL, kCFNumberSInt32Type, &ph);
        CFDictionaryRef none = CFDictionaryCreate(NULL, NULL, NULL, 0, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        const void *k[] = {kCVPixelBufferPixelFormatTypeKey, kCVPixelBufferWidthKey, kCVPixelBufferHeightKey, kCVPixelBufferIOSurfacePropertiesKey}, *v[] = {f, w, h, none};
        CFDictionaryRef d = CFDictionaryCreate(NULL, k, v, 4, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks);
        CVPixelBufferPoolCreate(NULL, NULL, d, &pool);
        CFRelease(d), CFRelease(none), CFRelease(f), CFRelease(w), CFRelease(h);
    }
    if (!pool || CVPixelBufferPoolCreatePixelBuffer(NULL, pool, &e->in)) return false;
    CVBufferSetAttachment(e->in, kCVImageBufferColorPrimariesKey, kCVImageBufferColorPrimaries_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
    CVBufferSetAttachment(e->in, kCVImageBufferTransferFunctionKey, kCVImageBufferTransferFunction_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
    CVBufferSetAttachment(e->in, kCVImageBufferYCbCrMatrixKey, kCVImageBufferYCbCrMatrix_ITU_R_709_2, kCVAttachmentMode_ShouldPropagate);
    CVPixelBufferLockBaseAddress(e->in, 0);
    for (int p = 0; p < 2; p++) {
        uint8_t *to = CVPixelBufferGetBaseAddressOfPlane(e->in, (size_t)p);
        size_t step = CVPixelBufferGetBytesPerRowOfPlane(e->in, (size_t)p);
        const uint8_t *from = p ? uv : y;
        for (uint32_t r = 0; r < (p ? e->h / 2 : e->h); r++) memcpy(to + r * step, from + (size_t)r * stride, e->w);
    }
    CVPixelBufferUnlockBaseAddress(e->in, 0);
    return true;
}

bool videnc_encode(VideoEnc *e, bool key, uint32_t bps, uint32_t fps, const uint8_t **data, size_t *len) {
    // Setting a rate costs time, so follow only real changes.
    if (bps > e->rate + e->rate / 20 || bps < e->rate - e->rate / 20) set_int(e, kVTCompressionPropertyKey_AverageBitRate, (int32_t)(bps > INT32_MAX ? INT32_MAX : bps)), e->rate = bps;
    if (fps > e->fps + e->fps / 8 || fps < e->fps - e->fps / 8) set_int(e, kVTCompressionPropertyKey_ExpectedFrameRate, (int32_t)fps), e->fps = fps;
    const void *k = kVTEncodeFrameOptionKey_ForceKeyFrame, *v = kCFBooleanTrue;
    CFDictionaryRef opt = key ? CFDictionaryCreate(NULL, &k, &v, 1, &kCFTypeDictionaryKeyCallBacks, &kCFTypeDictionaryValueCallBacks) : NULL;
    e->len = 0, e->ok = false;
    OSStatus st = VTCompressionSessionEncodeFrame(e->vt, e->in, CMTimeMake(e->n++, (int32_t)(fps ? fps : 60)), kCMTimeInvalid, opt, NULL, NULL);
    if (!st) st = VTCompressionSessionCompleteFrames(e->vt, kCMTimeInvalid);
    if (opt) CFRelease(opt);
    *data = e->out, *len = e->len;
    return !st && e->ok;
}

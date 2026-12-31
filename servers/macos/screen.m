// Takes the Mac's screen and sound with ScreenCaptureKit, and the pointer from the window server.
#import <AppKit/AppKit.h>
#import <IOKit/pwr_mgt/IOPMLib.h>
#import <ScreenCaptureKit/ScreenCaptureKit.h>
#include "server.h"
#include "plat.h"
#include "mac_input.h"
#include "mac.h"
#include "screen.h"

@interface Taker : NSObject <SCStreamOutput, SCStreamDelegate>
@end

static struct {
    dispatch_queue_t q, sound_q;
    Taker *taker;
    SCStream *stream;
    bool on, starting, whole;
    uint32_t attempt;
    // Only on sound_q: callbacks from a stopped stream can still arrive.
    SCStream *audioStream;
    uint32_t generation, have;
    int16_t pcm[AUDIO_FRAMES * 2];
    CVPixelBufferRef front; // the server reads this one
    CGDirectDisplayID display, wanted;
    size_t w, h;
    double scale;
    uint64_t last;
    dispatch_source_t tick, pointerTick;
    IOPMAssertionID awake;
    // Only on the pointer's timer.
    uint32_t shape[CURSOR_SIDE * CURSOR_SIDE];
    int hot_x, hot_y;
    bool shown;
    CGPoint at;
} C;

static void start(void);
static void start_timers(void);

// The chosen screen while it is there, or else the main one.
static CGDirectDisplayID which(void) { return C.wanted && CGDisplayIsActive(C.wanted) ? C.wanted : CGMainDisplayID(); }

static void drop_front(void) {
    server_lock();
    server_screen(NULL, 0, 0, 0);
    server_unlock();
    if (C.front) CVPixelBufferUnlockBaseAddress(C.front, kCVPixelBufferLock_ReadOnly), CVPixelBufferRelease(C.front);
    C.front = NULL;
}

static void stop(void) {
    C.attempt++;
    C.starting = false;
    if (C.tick) {
        dispatch_source_cancel(C.tick);
        dispatch_source_cancel(C.pointerTick);
        C.tick = C.pointerTick = nil;
    }
    SCStream *s = C.stream;
    C.stream = nil;
    dispatch_async(C.sound_q, ^{
        if (C.audioStream) server_sound_for(C.generation, NULL, AUDIO_END);
        C.audioStream = nil;
        C.have = 0;
    });
    if (s) [s stopCaptureWithCompletionHandler:^(NSError *e) { (void)e; }];
    drop_front();
}

static void again(void) {
    // The screen went to sleep, changed its size, or was pulled out.
    stop();
    dispatch_after(dispatch_time(DISPATCH_TIME_NOW, NSEC_PER_SEC / 2), C.q, ^{ if (C.on) start(); });
}

// Pressing Stop from the menu bar or declining a permission prompt also
// ends control and clipboard access. Do not start another capture on retry.
static bool endedByOwner(NSError *error) {
    if (!error || (error.code != SCStreamErrorUserStopped && error.code != SCStreamErrorUserDeclined &&
                   CGPreflightScreenCaptureAccess())) return false;
    C.on = false;
    mac_share_allow(false);
    [NSUserDefaults.standardUserDefaults setBool:NO forKey:@"share"];
    stop();
    return true;
}

static void show(CMSampleBufferRef s) {
    CVPixelBufferRef px = CMSampleBufferGetImageBuffer(s);
    NSArray *all = (__bridge NSArray *)CMSampleBufferGetSampleAttachmentsArray(s, false);
    NSDictionary *info = all.firstObject;
    if (!px || [info[SCStreamFrameInfoStatus] integerValue] != SCFrameStatusComplete) return;
    size_t w = CVPixelBufferGetWidth(px), h = CVPixelBufferGetHeight(px);
    if (w > SERVER_MAX_DIM || h > SERVER_MAX_DIM || CVPixelBufferLockBaseAddress(px, kCVPixelBufferLock_ReadOnly)) return;
    CVPixelBufferRetain(px);
    NSArray *dirty = info[SCStreamFrameInfoDirtyRects];
    server_lock();
    server_idle();
    server_screen(CVPixelBufferGetBaseAddress(px), (uint32_t)w, (uint32_t)h, (uint32_t)CVPixelBufferGetBytesPerRow(px));
    if (C.whole || !dirty || dirty.count > 256) server_damage(0, 0, (uint32_t)w, (uint32_t)h);
    else
        for (NSDictionary *d in dirty) {
            CGRect r;
            if (!CGRectMakeWithDictionaryRepresentation((__bridge CFDictionaryRef)d, &r)) continue;
            r = CGRectIntersection(CGRectInset(CGRectIntegral(r), -1, -1), CGRectMake(0, 0, w, h));
            if (!CGRectIsEmpty(r)) server_damage((uint32_t)r.origin.x, (uint32_t)r.origin.y, (uint32_t)r.size.width, (uint32_t)r.size.height);
        }
    server_frame();
    server_unlock();
    C.whole = false, C.last = now_us();
    if (C.front) CVPixelBufferUnlockBaseAddress(C.front, kCVPixelBufferLock_ReadOnly), CVPixelBufferRelease(C.front);
    C.front = px;
}

static void play(CMSampleBufferRef s) {
    struct { AudioBufferList l; AudioBuffer more; } b;
    CMBlockBufferRef keep = NULL;
    if (CMSampleBufferGetAudioBufferListWithRetainedBlockBuffer(s, NULL, &b.l, sizeof b, NULL, NULL, kCMSampleBufferFlag_AudioBufferList_Assure16ByteAlignment, &keep)) return;
    const AudioStreamBasicDescription *f = CMAudioFormatDescriptionGetStreamBasicDescription(CMSampleBufferGetFormatDescription(s));
    if (f && f->mFormatFlags & kAudioFormatFlagIsFloat && f->mBitsPerChannel == 32 && f->mChannelsPerFrame && b.l.mNumberBuffers) {
        bool apart = f->mFormatFlags & kAudioFormatFlagIsNonInterleaved;
        uint32_t step = apart ? 1 : f->mChannelsPerFrame;
        const float *l = b.l.mBuffers[0].mData, *r = apart && b.l.mNumberBuffers > 1 ? b.l.mBuffers[1].mData : l && f->mChannelsPerFrame > 1 && !apart ? l + 1 : l;
        CMItemCount n = CMSampleBufferGetNumSamples(s);
        for (CMItemCount i = 0; l && r && i < n; i++) {
            float v[2] = {l[(size_t)i * step], r[(size_t)i * step]};
            for (int k = 0; k < 2; k++) C.pcm[C.have * 2 + k] = (int16_t)(v[k] >= 1 ? 32767 : v[k] <= -1 ? -32768 : lrintf(v[k] * 32767));
            if (++C.have == AUDIO_FRAMES) server_sound_for(C.generation, C.pcm, 0), C.have = 0;
        }
    }
    if (keep) CFRelease(keep);
}

@implementation Taker
- (void)stream:(SCStream *)stream didOutputSampleBuffer:(CMSampleBufferRef)s ofType:(SCStreamOutputType)type {
    if (type == SCStreamOutputTypeAudio && stream == C.audioStream) play(s);
    if (type == SCStreamOutputTypeScreen && stream == C.stream) show(s);
}
- (void)stream:(SCStream *)stream didStopWithError:(NSError *)error {
    dispatch_async(C.q, ^{
        if (stream != C.stream) return;
        server_say("the screen stopped: %s", error.localizedDescription.UTF8String);
        if (!endedByOwner(error)) again();
    });
}
@end

static void start(void) {
    if (C.starting || C.stream) return;
    C.starting = true;
    uint32_t attempt = ++C.attempt;
    [SCShareableContent getShareableContentExcludingDesktopWindows:NO onScreenWindowsOnly:YES completionHandler:^(SCShareableContent *all, NSError *error) {
        dispatch_async(C.q, ^{
            if (attempt != C.attempt) return;
            C.starting = false;
            if (!C.on) return;
            if (endedByOwner(error)) return;
            SCDisplay *d = nil;
            CGDirectDisplayID main = which();
            for (SCDisplay *x in all.displays)
                if (!d || x.displayID == main) d = x;
            if (!d) {
                mac_screen_error(error ? "Allow screen recording for Vein Server in System Settings." : "This Mac has no screen that is on.");
                if (error) server_say("cannot take the screen: %s", error.localizedDescription.UTF8String);
                return again();
            }
            CGDisplayModeRef m = CGDisplayCopyDisplayMode(d.displayID);
            size_t w = m ? CGDisplayModeGetPixelWidth(m) : (size_t)d.width, h = m ? CGDisplayModeGetPixelHeight(m) : (size_t)d.height;
            if (m) CGDisplayModeRelease(m);
            if (w != C.w || h != C.h) server_say("screen %zux%zu", w, h);
            C.w = w, C.h = h, C.display = d.displayID, C.scale = (double)w / (double)d.width;
            mac_input_display(d.displayID);
            SCStreamConfiguration *cfg = [SCStreamConfiguration new];
            cfg.width = w, cfg.height = h;
            cfg.pixelFormat = kCVPixelFormatType_32BGRA;
            cfg.colorSpaceName = kCGColorSpaceSRGB;
            cfg.showsCursor = NO;
            cfg.minimumFrameInterval = CMTimeMake(1, 120);
            cfg.queueDepth = 5;
            cfg.captureResolution = SCCaptureResolutionBest;
            cfg.capturesAudio = YES, cfg.sampleRate = AUDIO_RATE, cfg.channelCount = 2;
            // A viewer can connect between the creation of a QR code and the
            // next UI refresh. Exclude our process, including newly opened sheets.
            NSMutableArray<SCRunningApplication *> *hidden = [NSMutableArray array];
            for (SCRunningApplication *app in all.applications)
                if (app.processID == NSProcessInfo.processInfo.processIdentifier) [hidden addObject:app];
            SCContentFilter *filter = [[SCContentFilter alloc] initWithDisplay:d excludingApplications:hidden exceptingWindows:@[]];
            SCStream *s = [[SCStream alloc] initWithFilter:filter configuration:cfg delegate:C.taker];
            NSError *e = nil;
            if (![s addStreamOutput:C.taker type:SCStreamOutputTypeScreen sampleHandlerQueue:C.q error:&e]) {
                if (endedByOwner(e)) return;
                mac_screen_error("Cannot capture this display. Check Screen Recording permission.");
                return again();
            }
            if ([s addStreamOutput:C.taker type:SCStreamOutputTypeAudio sampleHandlerQueue:C.sound_q error:&e]) {
                dispatch_async(C.sound_q, ^{ C.audioStream = s; C.have = 0; });
            } else {
                server_say("no sound: %s", e.localizedDescription.UTF8String);
            }
            C.stream = s, C.whole = true;
            start_timers();
            [s startCaptureWithCompletionHandler:^(NSError *bad) {
                dispatch_async(C.q, ^{
                    if (s != C.stream) return;
                    if (!bad) return mac_screen_error("");
                    if (endedByOwner(bad)) return;
                    server_say("cannot take the screen: %s", bad.localizedDescription.UTF8String);
                    mac_screen_error("Allow screen recording for Vein Server in System Settings.");
                    again();
                });
            }];
        });
    }];
}

// The pointer has no events of its own, so look 60 times a second. A new image is rare.
static void pointer(CGDirectDisplayID display, double scale) {
    static uint32_t img[CURSOR_SIDE * CURSOR_SIDE];
    @autoreleasepool {
        CGEventRef e = CGEventCreate(NULL);
        if (!e) return;
        CGPoint p = CGEventGetLocation(e);
        CFRelease(e);
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Wdeprecated-declarations"
        NSCursor *cur = NSCursor.currentSystemCursor;
        bool on = CGCursorIsVisible();
#pragma clang diagnostic pop
        if (!cur) cur = NSCursor.arrowCursor;
        NSSize size = cur.image.size;
        double k = scale > 0 ? scale : 1;
        // Too large for the wire: shrink it.
        double fit = CURSOR_SIDE / (fmax(size.width, size.height) * k);
        if (fit < 1) k *= fit;
        memset(img, 0, sizeof img);
        static CGColorSpaceRef rgb;
        if (!rgb) rgb = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
        CGContextRef c = CGBitmapContextCreate(img, CURSOR_SIDE, CURSOR_SIDE, 8, CURSOR_SIDE * 4, rgb, (CGBitmapInfo)kCGImageAlphaPremultipliedFirst | kCGBitmapByteOrder32Little);
        NSRect r = NSMakeRect(0, CURSOR_SIDE - size.height * k, size.width * k, size.height * k);
        CGImageRef one = [cur.image CGImageForProposedRect:&r context:nil hints:@{NSImageHintCTM: ({ NSAffineTransform *t = [NSAffineTransform transform]; [t scaleBy:k]; t; })}];
        if (one) CGContextSetInterpolationQuality(c, kCGInterpolationHigh), CGContextDrawImage(c, NSMakeRect(0, CURSOR_SIDE - size.height * k, size.width * k, size.height * k), one);
        CGContextRelease(c);
        int hx = (int)(cur.hotSpot.x * k), hy = (int)(cur.hotSpot.y * k);
        bool fresh = on != C.shown || hx != C.hot_x || hy != C.hot_y || memcmp(img, C.shape, sizeof img);
        if (!fresh && CGPointEqualToPoint(p, C.at)) return;
        CGRect b = CGDisplayBounds(display);
        server_lock();
        if (fresh) server_cursor(on ? (const uint8_t *)img : NULL, (uint32_t)hx, (uint32_t)hy);
        server_cursor_at((int32_t)((p.x - b.origin.x) * scale), (int32_t)((p.y - b.origin.y) * scale));
        server_unlock();
        memcpy(C.shape, img, sizeof img);
        C.shown = on, C.hot_x = hx, C.hot_y = hy, C.at = p;
    }
}

// Runs four times a second.
static void look(void) {
    if (!C.on || !C.stream) return;
    CGDisplayModeRef m = CGDisplayCopyDisplayMode(which());
    size_t w = m ? CGDisplayModeGetPixelWidth(m) : 0, h = m ? CGDisplayModeGetPixelHeight(m) : 0;
    if (m) CGDisplayModeRelease(m);
    if (w && (w != C.w || h != C.h || which() != C.display)) return again();
    // macOS may drop a frame, and what changed with it. Once things are still, compare everything.
    if (C.last && now_us() - C.last > 200000) {
        C.last = 0;
        server_lock();
        server_damage(0, 0, (uint32_t)C.w, (uint32_t)C.h);
        server_frame();
        server_unlock();
    }
}

// Only a live capture needs screen checks and pointer updates. Both timers
// are created and cancelled on C.q, even when a display change restarts it.
static void start_timers(void) {
    C.tick = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, C.q);
    dispatch_source_set_timer(C.tick, DISPATCH_TIME_NOW, NSEC_PER_SEC / 4, NSEC_PER_SEC / 20);
    dispatch_source_set_event_handler(C.tick, ^{ look(); });
    dispatch_resume(C.tick);
    C.pointerTick = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, dispatch_get_main_queue());
    dispatch_source_set_timer(C.pointerTick, DISPATCH_TIME_NOW, NSEC_PER_SEC / 60, NSEC_PER_MSEC);
    CGDirectDisplayID display = C.display;
    double scale = C.scale;
    dispatch_async(dispatch_get_main_queue(), ^{ C.shown = false, C.at = CGPointMake(-1, -1); memset(C.shape, 0, sizeof C.shape); });
    dispatch_source_set_event_handler(C.pointerTick, ^{ pointer(display, scale); });
    dispatch_resume(C.pointerTick);
}

void mac_screen_start(void) {
    C.q = dispatch_queue_create("vein.screen", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
    C.sound_q = dispatch_queue_create("vein.sound", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
    C.taker = [Taker new];
}

void mac_screen_display(uint32_t id) {
    // The app chooses the screen before the first start, when there is no queue yet.
    if (!C.q) {
        C.wanted = id;
        return;
    }
    dispatch_async(C.q, ^{ C.wanted = id; });
}

void mac_screen_on(bool on) {
    uint32_t generation = server_media_generation();
    dispatch_async(C.q, ^{
        dispatch_async(C.sound_q, ^{
            if (C.generation != generation) C.generation = generation, C.have = 0;
        });
        if (on && C.on) return;
        C.on = on;
        if (!on) {
            stop();
            if (C.awake) IOPMAssertionRelease(C.awake), C.awake = 0;
            return;
        }
        // Wake the screen, and keep it on while someone looks at it.
        IOPMAssertionID a = 0;
        IOPMAssertionDeclareUserActivity(CFSTR("Vein client connected"), kIOPMUserActiveRemote, &a);
        if (!C.awake) IOPMAssertionCreateWithName(kIOPMAssertPreventUserIdleDisplaySleep, kIOPMAssertionLevelOn, CFSTR("Vein client connected"), &C.awake);
        start();
    });
}

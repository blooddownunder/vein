// The Mac's clipboard: text and pictures, both ways.
#import <AppKit/AppKit.h>
#include "server.h"
#include "mac_clip.h"

static NSInteger seen = -1;
static NSTimer *timer;
static uint32_t current;

static void look(void) {
    if (!current || current != server_clip_session()) return;
    NSPasteboard *b = NSPasteboard.generalPasteboard;
    if (b.changeCount == seen) return;
    seen = b.changeCount;
    // Password managers mark what must not leave this program.
    for (NSString *t in b.types)
        if ([t isEqualToString:@"org.nspasteboard.ConcealedType"] || [t isEqualToString:@"org.nspasteboard.TransientType"]) return;
    NSString *s = [b stringForType:NSPasteboardTypeString];
    NSData *d = s.length ? [s dataUsingEncoding:NSUTF8StringEncoding] : nil;
    uint32_t kind = CLIP_TEXT;
    if (!d) {
        kind = CLIP_PNG;
        d = [b dataForType:NSPasteboardTypePNG];
        NSData *tiff = d ? nil : [b dataForType:NSPasteboardTypeTIFF];
        if (tiff) d = [[NSBitmapImageRep imageRepWithData:tiff] representationUsingType:NSBitmapImageFileTypePNG properties:@{}];
    }
    if (!d.length || d.length > CLIP_MAX) return;
    server_lock();
    server_clip(current, kind, d.bytes, (uint32_t)d.length);
    server_unlock();
}

void mac_clip_on(uint32_t session) {
    dispatch_async(dispatch_get_main_queue(), ^{
        if (current == session) return;
        current = session;
        if (!session) {
            [timer invalidate];
            timer = nil;
        } else {
            // What was copied before the client came stays here.
            seen = NSPasteboard.generalPasteboard.changeCount;
            if (!timer) timer = [NSTimer scheduledTimerWithTimeInterval:0.25 repeats:YES block:^(NSTimer *t) { (void)t; look(); }];
        }
    });
}

void mac_clip_put(uint32_t kind, uint8_t *data, uint32_t len) {
    uint32_t session = server_clip_session();
    NSData *d = [NSData dataWithBytesNoCopy:data length:len freeWhenDone:YES];
    dispatch_async(dispatch_get_main_queue(), ^{
        if (!session || session != server_clip_session()) return;
        NSPasteboard *b = NSPasteboard.generalPasteboard;
        NSString *s = kind == CLIP_TEXT ? [[NSString alloc] initWithData:d encoding:NSUTF8StringEncoding] : nil;
        if (kind == CLIP_TEXT && !s) return;
        [b clearContents];
        if (s) [b setString:s forType:NSPasteboardTypeString];
        else [b setData:d forType:NSPasteboardTypePNG];
        seen = b.changeCount;
    });
}

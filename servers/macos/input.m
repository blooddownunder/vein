// Presses keys and moves the pointer with CGEvent, from Linux evdev events.
#import <AppKit/AppKit.h>
#import <IOKit/hidsystem/IOHIDLib.h>
#import <IOKit/hidsystem/ev_keymap.h>
#include <stdatomic.h>
#include "wire.h"
#include "mac_input.h"

enum { SYN = 0, KEY = 1, REL = 2, ABS = 3, HWHEEL = 6, WHEEL = 8, WHEEL_FINE = 11, HWHEEL_FINE = 12 };

// The evdev code of each Mac key.
static const uint8_t mac_keys[128] = {
    30, 31, 32, 33, 35, 34, 44, 45, 46, 47, 86, 48, 16, 17, 18, 19, // 0x00 A S D F H G Z X C V § B Q W E R
    21, 20, 2, 3, 4, 5, 7, 6, 13, 10, 8, 12, 9, 11, 27, 24, // 0x10 Y T 1 2 3 4 6 5 = 9 7 - 8 0 ] O
    22, 26, 23, 25, 28, 38, 36, 40, 37, 39, 43, 51, 53, 49, 50, 52, // 0x20 U [ I P Return L J ' K ; \ , / N M .
    15, 57, 41, 14, 0, 1, 126, 125, 42, 58, 56, 29, 54, 100, 97, 0, // 0x30 Tab Space ` Delete - Esc RCmd Cmd Shift Caps Opt Ctrl RShift ROpt RCtrl Fn
    187, 83, 0, 55, 0, 78, 0, 69, 0, 0, 0, 98, 96, 0, 74, 188, // 0x40 F17 . - * - + - Clear - - - / Enter - - F18
    189, 117, 82, 79, 80, 81, 75, 76, 77, 71, 190, 72, 73, 0, 0, 0, // 0x50 F19 = 0 1 2 3 4 5 6 7 F20 8 9
    63, 64, 65, 61, 66, 67, 0, 87, 0, 183, 186, 184, 0, 68, 0, 88, // 0x60 F5 F6 F7 F3 F8 F9 - F11 - F13 F16 F14 - F10 - F12
    0, 185, 110, 102, 104, 111, 62, 107, 60, 109, 59, 105, 106, 108, 103, 0, // 0x70 - F15 Help Home PgUp Del F4 End F2 PgDn F1 arrows
};
static uint8_t to_mac[256];

static struct {
    dispatch_queue_t q;
    _Atomic uint32_t generation;
    CGEventSourceRef src;
    dispatch_source_t again;
    uint16_t repeat;
    CGEventFlags mods;
    bool held[256], button[5], caps, fine, move;
    CGDirectDisplayID display;
    CGPoint at, down_at;
    double down_time;
    int64_t clicks;
    int32_t x, y;
    double rest_x, rest_y;
} I;

static const struct { uint8_t code; CGEventFlags flag; } mods[] = {
    {29, kCGEventFlagMaskControl | NX_DEVICELCTLKEYMASK}, {97, kCGEventFlagMaskControl | NX_DEVICERCTLKEYMASK},
    {42, kCGEventFlagMaskShift | NX_DEVICELSHIFTKEYMASK}, {54, kCGEventFlagMaskShift | NX_DEVICERSHIFTKEYMASK},
    {56, kCGEventFlagMaskAlternate | NX_DEVICELALTKEYMASK}, {100, kCGEventFlagMaskAlternate | NX_DEVICERALTKEYMASK},
    {125, kCGEventFlagMaskCommand | NX_DEVICELCMDKEYMASK}, {126, kCGEventFlagMaskCommand | NX_DEVICERCMDKEYMASK},
};

static void post(CGEventRef e, CGEventFlags keep) {
    if (!e) return;
    CGEventSetFlags(e, (CGEventGetFlags(e) & keep) | I.mods | (I.caps ? kCGEventFlagMaskAlphaShift : 0) | kCGEventFlagMaskNonCoalesced);
    CGEventPost(kCGHIDEventTap, e);
    CFRelease(e);
}

static void media(int key, bool down) {
    NSEvent *e = [NSEvent otherEventWithType:NSEventTypeSystemDefined location:NSZeroPoint modifierFlags:(down ? 0xa00 : 0xb00) timestamp:0 windowNumber:0 context:nil
                                     subtype:8 data1:(key << 16 | (down ? 0xa00 : 0xb00)) data2:-1];
    CGEventPost(kCGHIDEventTap, e.CGEvent);
}

static void caps_lock(void) {
    io_connect_t c;
    io_service_t s = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching(kIOHIDSystemClass));
    if (!s) return;
    if (!IOServiceOpen(s, mach_task_self(), kIOHIDParamConnectType, &c)) {
        bool on = false;
        IOHIDGetModifierLockState(c, kIOHIDCapsLockState, &on);
        IOHIDSetModifierLockState(c, kIOHIDCapsLockState, !on);
        I.caps = !on;
        IOServiceClose(c);
    }
    IOObjectRelease(s);
}

static void key(uint16_t c, bool down, bool again) {
    CGEventRef e = CGEventCreateKeyboardEvent(I.src, to_mac[c], down);
    if (again) CGEventSetIntegerValueField(e, kCGKeyboardEventAutorepeat, 1);
    post(e, kCGEventFlagMaskNumericPad | kCGEventFlagMaskSecondaryFn);
}

static void stop_repeat(void) {
    if (I.again) dispatch_source_cancel(I.again), I.again = nil;
    I.repeat = 0;
}

static void press(uint16_t c, bool down) {
    if (I.held[c] == down) return;
    I.held[c] = down;
    switch (c) {
    case 58: if (down) caps_lock(); return;
    case 113: return media(NX_KEYTYPE_MUTE, down);
    case 114: return media(NX_KEYTYPE_SOUND_DOWN, down);
    case 115: return media(NX_KEYTYPE_SOUND_UP, down);
    case 163: return media(NX_KEYTYPE_NEXT, down);
    case 164: return media(NX_KEYTYPE_PLAY, down);
    case 165: return media(NX_KEYTYPE_PREVIOUS, down);
    case 224: return media(NX_KEYTYPE_BRIGHTNESS_DOWN, down);
    case 225: return media(NX_KEYTYPE_BRIGHTNESS_UP, down);
    }
    if (to_mac[c] == 255) return;
    for (size_t i = 0; i < sizeof mods / sizeof *mods; i++)
        if (mods[i].code == c) {
            I.mods = 0;
            for (size_t j = 0; j < sizeof mods / sizeof *mods; j++)
                if (I.held[mods[j].code]) I.mods |= mods[j].flag;
            return key(c, down, false);
        }
    key(c, down, false);
    if (!down) {
        if (I.repeat == c) stop_repeat();
        return;
    }
    // A real keyboard repeats by itself. This one has to do it here.
    stop_repeat();
    double delay = NSEvent.keyRepeatDelay, gap = NSEvent.keyRepeatInterval;
    if (delay <= 0 || gap <= 0 || delay > 10) return;
    I.repeat = c;
    I.again = dispatch_source_create(DISPATCH_SOURCE_TYPE_TIMER, 0, 0, I.q);
    dispatch_source_set_timer(I.again, dispatch_time(DISPATCH_TIME_NOW, (int64_t)(delay * 1e9)), (uint64_t)(gap * 1e9), 1000000);
    uint32_t generation = atomic_load(&I.generation);
    dispatch_source_set_event_handler(I.again, ^{ if (I.repeat == c && atomic_load(&I.generation) == generation) key(c, true, true); });
    dispatch_resume(I.again);
}

static void mouse(CGEventType t, CGMouseButton b, int64_t clicks) {
    CGEventRef e = CGEventCreateMouseEvent(I.src, t, I.at, b);
    if (e && clicks) CGEventSetIntegerValueField(e, kCGMouseEventClickState, clicks);
    post(e, 0);
}

static void move(void) {
    if (!I.move) return;
    I.move = false;
    CGRect r = CGDisplayBounds(I.display);
    I.at = CGPointMake(r.origin.x + I.x * (r.size.width - 1) / 32767, r.origin.y + I.y * (r.size.height - 1) / 32767);
    // A moving pointer with a button down is another kind of event.
    if (I.button[0]) mouse(kCGEventLeftMouseDragged, kCGMouseButtonLeft, I.clicks);
    else if (I.button[1]) mouse(kCGEventRightMouseDragged, kCGMouseButtonRight, I.clicks);
    else if (I.button[2] || I.button[3] || I.button[4]) mouse(kCGEventOtherMouseDragged, I.button[2] ? kCGMouseButtonCenter : I.button[3] ? 3 : 4, I.clicks);
    else mouse(kCGEventMouseMoved, kCGMouseButtonLeft, 0);
}

static void button(int b, bool down) {
    if (I.button[b] == down) return;
    move();
    I.button[b] = down;
    if (down) {
        // macOS leaves counting clicks to whoever makes them.
        double now = NSProcessInfo.processInfo.systemUptime;
        bool near = fabs(I.at.x - I.down_at.x) < 5 && fabs(I.at.y - I.down_at.y) < 5;
        I.clicks = near && now - I.down_time < NSEvent.doubleClickInterval ? I.clicks + 1 : 1;
        I.down_time = now, I.down_at = I.at;
    }
    if (b == 0) mouse(down ? kCGEventLeftMouseDown : kCGEventLeftMouseUp, kCGMouseButtonLeft, I.clicks);
    else if (b == 1) mouse(down ? kCGEventRightMouseDown : kCGEventRightMouseUp, kCGMouseButtonRight, I.clicks);
    else mouse(down ? kCGEventOtherMouseDown : kCGEventOtherMouseUp, b == 2 ? kCGMouseButtonCenter : (CGMouseButton)b, I.clicks);
}

static void wheel(double x, double y) {
    // 120 is one notch, which is 40 points here.
    I.rest_x += x / 3, I.rest_y += y / 3;
    int32_t dx = (int32_t)I.rest_x, dy = (int32_t)I.rest_y;
    if (!dx && !dy) return;
    I.rest_x -= dx, I.rest_y -= dy;
    // A positive horizontal step goes left on a Mac.
    post(CGEventCreateScrollWheelEvent2(I.src, kCGScrollEventUnitPixel, 2, dy, -dx, 0), 0);
}

static void take(WireEvent e) {
    if (e.type == SYN) return move();
    if (e.type == KEY && (e.value == 0 || e.value == 1)) {
        if (e.dev == DEV_KEYBOARD && e.code >= 1 && e.code < 249) press(e.code, e.value);
        else if (e.dev == DEV_TABLET && e.code >= 0x110 && e.code <= 0x114) button(e.code - 0x110, e.value);
    } else if (e.type == ABS && e.dev == DEV_TABLET && e.code < 2 && e.value >= 0 && e.value <= 32767) {
        *(e.code ? &I.y : &I.x) = e.value;
        I.move = true;
    } else if (e.type == REL && e.dev == DEV_TABLET && e.value > -100000 && e.value < 100000) {
        // Clients that send fine steps send whole notches too.
        if (e.code == WHEEL_FINE || e.code == HWHEEL_FINE) I.fine = true;
        if (e.code == WHEEL_FINE || (e.code == WHEEL && !I.fine)) wheel(0, e.code == WHEEL ? e.value * 120 : e.value);
        if (e.code == HWHEEL_FINE || (e.code == HWHEEL && !I.fine)) wheel(e.code == HWHEEL ? e.value * 120 : e.value, 0);
    }
}

void mac_input_start(void) {
    memset(to_mac, 255, sizeof to_mac);
    for (int i = 0; i < 128; i++)
        if (mac_keys[i]) to_mac[mac_keys[i]] = (uint8_t)i;
    I.q = dispatch_queue_create("vein.input", dispatch_queue_attr_make_with_qos_class(DISPATCH_QUEUE_SERIAL, QOS_CLASS_USER_INTERACTIVE, 0));
    I.src = CGEventSourceCreate(kCGEventSourceStateHIDSystemState);
    // The person at the Mac can keep using it.
    if (I.src) CGEventSourceSetLocalEventsSuppressionInterval(I.src, 0);
    I.display = CGMainDisplayID();
}

void mac_input_display(CGDirectDisplayID d) { dispatch_async(I.q, ^{ I.display = d; }); }
void mac_input(const WireEvent *e) {
    WireEvent v = *e;
    uint32_t generation = atomic_load(&I.generation);
    dispatch_async(I.q, ^{ if (generation == atomic_load(&I.generation)) take(v); });
}
void mac_input_release(void) {
    atomic_fetch_add(&I.generation, 1);
    dispatch_async(I.q, ^{
        stop_repeat();
        I.move = I.fine = false;
        for (uint16_t c = 0; c < 256; c++)
            if (I.held[c]) press(c, false);
        for (int b = 0; b < 5; b++)
            if (I.button[b]) button(b, false);
        I.rest_x = I.rest_y = 0;
        I.clicks = 0;
    });
}

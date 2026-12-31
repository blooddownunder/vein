// Presses keys and moves the pointer with SendInput, from Linux evdev events.
#include "win.h"

enum { SYN = 0, KEY = 1, REL = 2, ABS = 3, HWHEEL = 6, WHEEL = 8, WHEEL_FINE = 11, HWHEEL_FINE = 12 };
#define E0 0x100
#define VK 0x200

// evdev codes from 1 to 88 are PC scan codes, except these. The rest have an E0 before them, or a virtual key.
static uint16_t scan(uint16_t c) {
    static const uint16_t more[] = {
        [69] = VK | VK_NUMLOCK, [84] = 0, [85] = 0x76, [89] = 0x73, [90] = 0x78, [91] = 0x77, [92] = 0x79, [93] = 0x70, [94] = 0x7b,
        [96] = E0 | 0x1c, [97] = E0 | 0x1d, [98] = E0 | 0x35, [99] = E0 | 0x37, [100] = E0 | 0x38, [102] = E0 | 0x47, [103] = E0 | 0x48,
        [104] = E0 | 0x49, [105] = E0 | 0x4b, [106] = E0 | 0x4d, [107] = E0 | 0x4f, [108] = E0 | 0x50, [109] = E0 | 0x51, [110] = E0 | 0x52,
        [111] = E0 | 0x53, [113] = E0 | 0x20, [114] = E0 | 0x2e, [115] = E0 | 0x30, [117] = 0x59, [119] = VK | VK_PAUSE, [121] = 0x7e,
        [122] = 0xf2, [123] = 0xf1, [124] = 0x7d, [125] = E0 | 0x5b, [126] = E0 | 0x5c, [127] = E0 | 0x5d, [140] = E0 | 0x21,
        [155] = E0 | 0x6c, [156] = E0 | 0x66, [158] = E0 | 0x6a, [159] = E0 | 0x69, [163] = E0 | 0x19, [164] = E0 | 0x22, [165] = E0 | 0x10,
        [166] = E0 | 0x24, [172] = E0 | 0x32, [173] = E0 | 0x67, [183] = 0x64, [184] = 0x65, [185] = 0x66, [186] = 0x67, [187] = 0x68,
        [188] = 0x69, [189] = 0x6a, [190] = 0x6b, [191] = 0x6c, [192] = 0x6d, [193] = 0x6e, [194] = 0x76, [217] = E0 | 0x65,
    };
    if (c < sizeof more / sizeof *more && more[c]) return more[c];
    return c >= 1 && c <= 88 && c != 84 ? c : 0;
}

#define WAIT 1024
static struct {
    pthread_mutex_t mu;
    HANDLE go;
    WireEvent wait[WAIT];
    uint32_t head, tail;
    bool release;

    // Only on the input thread.
    INPUT out[64];
    UINT n;
    int32_t x, y;
    bool move, fine;
    bool held[256 + 5];
    uint16_t repeat;
    uint64_t repeat_at;
} I = {.mu = SRWLOCK_INIT};

static void flush(void) {
    if (I.n && SendInput(I.n, I.out, sizeof *I.out) != I.n) {
        static uint64_t told;
        if (now_us() - told > 10000000) told = now_us(), server_say("Windows refused some input: error %lu", GetLastError());
    }
    I.n = 0;
}

static INPUT *add(DWORD type) {
    if (I.n == 64) flush();
    I.out[I.n] = (INPUT){.type = type};
    return &I.out[I.n++];
}

static void key(uint16_t code, bool down) {
    uint16_t s = scan(code);
    if (!s) return;
    KEYBDINPUT *k = &add(INPUT_KEYBOARD)->ki;
    if (s & VK) k->wVk = s & 255, k->dwFlags = k->wVk == VK_NUMLOCK ? KEYEVENTF_EXTENDEDKEY : 0;
    else k->wScan = s & 255, k->dwFlags = KEYEVENTF_SCANCODE | (s & E0 ? KEYEVENTF_EXTENDEDKEY : 0);
    if (!down) k->dwFlags |= KEYEVENTF_KEYUP;
}

static void button(uint16_t code, bool down) {
    static const DWORD flag[] = {MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_MIDDLEDOWN, MOUSEEVENTF_XDOWN, MOUSEEVENTF_XDOWN};
    // The pointer is where it was when Windows was told last.
    int b = code - 0x110;
    // Left and right mean the first and second button, and Windows swaps them for a left-handed mouse.
    if (b < 2 && GetSystemMetrics(SM_SWAPBUTTON)) b = !b;
    MOUSEINPUT *m = &add(INPUT_MOUSE)->mi;
    m->dwFlags = down ? flag[b] : flag[b] << 1;
    if (b > 2) m->mouseData = b == 3 ? XBUTTON1 : XBUTTON2;
}

static void move(void) {
    if (!I.move) return;
    I.move = false;
    pthread_mutex_lock(&win_area_mu);
    RECT r = win_area;
    pthread_mutex_unlock(&win_area_mu);
    if (r.right <= r.left) return;
    int64_t vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    int64_t vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    if (vw < 1 || vh < 1) return;
    int64_t px = r.left + ((int64_t)I.x * (r.right - r.left - 1) + 16383) / 32767, py = r.top + ((int64_t)I.y * (r.bottom - r.top - 1) + 16383) / 32767;
    MOUSEINPUT *m = &add(INPUT_MOUSE)->mi;
    m->dx = (LONG)(((px - vx) * 65536 + 32768) / vw), m->dy = (LONG)(((py - vy) * 65536 + 32768) / vh);
    m->dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
}

static void wheel(int32_t v, DWORD flag) {
    MOUSEINPUT *m = &add(INPUT_MOUSE)->mi;
    m->mouseData = (DWORD)v, m->dwFlags = flag;
}

static void press(uint16_t c, bool down) {
    uint16_t slot = c < 256 ? c : (uint16_t)(256 + c - 0x110);
    if (I.held[slot] == down) return;
    I.held[slot] = down;
    if (c >= 256) {
        move();
        button(c, down);
        return;
    }
    // Windows keeps these two from programs that press keys.
    if (down && c == 38 && (I.held[125] || I.held[126])) LockWorkStation();
    if (down && c == 111 && (I.held[29] || I.held[97]) && (I.held[56] || I.held[100])) win_sas();
    key(c, down);
    // A real keyboard repeats by itself. This one has to do it here.
    if (down) {
        int d = 1;
        SystemParametersInfoW(SPI_GETKEYBOARDDELAY, 0, &d, 0);
        I.repeat = c, I.repeat_at = now_us() + (uint64_t)(d + 1) * 250000;
    } else if (I.repeat == c) {
        I.repeat = 0;
    }
}

static void take(const WireEvent *e) {
    if (e->type == SYN) return move();
    if (e->type == KEY && (e->value == 0 || e->value == 1)) {
        if (e->dev == DEV_KEYBOARD ? e->code >= 1 && e->code < 249 : e->code >= 0x110 && e->code <= 0x114) press(e->code, e->value);
    } else if (e->type == ABS && e->dev == DEV_TABLET && e->code < 2 && e->value >= 0 && e->value <= 32767) {
        *(e->code ? &I.y : &I.x) = e->value;
        I.move = true;
    } else if (e->type == REL && e->dev == DEV_TABLET && e->value > -100000 && e->value < 100000) {
        // Clients that send fine steps send whole notches too.
        if (e->code == WHEEL_FINE || e->code == HWHEEL_FINE) I.fine = true;
        if (e->code == WHEEL_FINE || (e->code == WHEEL && !I.fine)) wheel(e->code == WHEEL ? e->value * 120 : e->value, MOUSEEVENTF_WHEEL);
        if (e->code == HWHEEL_FINE || (e->code == HWHEEL && !I.fine)) wheel(e->code == HWHEEL ? e->value * 120 : e->value, MOUSEEVENTF_HWHEEL);
    }
}

static void *run(void *arg) {
    (void)arg;
    plat_exact();
    for (;;) {
        uint64_t now = now_us();
        DWORD ms = !I.repeat ? INFINITE : I.repeat_at > now ? (DWORD)((I.repeat_at - now + 999) / 1000) : 0;
        WaitForSingleObject(I.go, ms);
        win_follow_desktop();
        for (;;) {
            pthread_mutex_lock(&I.mu);
            bool release = I.release, any = !release && I.head != I.tail;
            WireEvent e = {0};
            if (any) e = I.wait[I.head++ % WAIT];
            if (release) I.release = false;
            pthread_mutex_unlock(&I.mu);
            if (any) take(&e);
            if (release) {
                I.move = false;
                for (uint16_t c = 0; c < 261; c++)
                    if (I.held[c]) press(c < 256 ? c : (uint16_t)(0x110 + c - 256), false);
                I.fine = false;
                flush();
            }
            if (!any && !release) break;
        }
        if (I.repeat && now_us() >= I.repeat_at) {
            DWORD v = 31;
            SystemParametersInfoW(SPI_GETKEYBOARDSPEED, 0, &v, 0);
            key(I.repeat, true);
            // From 2.5 to 30 a second.
            I.repeat_at = now_us() + 1000000000ull / (2500 + 27500ull * (v > 31 ? 31 : v) / 31);
        }
        flush();
    }
    return NULL;
}

void input_push(const WireEvent *e) {
    pthread_mutex_lock(&I.mu);
    if (I.tail - I.head < WAIT) I.wait[I.tail++ % WAIT] = *e;
    else if (e->type == KEY && !e->value) I.head = I.tail, I.release = true; // never lose the end of a press
    pthread_mutex_unlock(&I.mu);
    if (e->type == SYN) SetEvent(I.go);
}

void input_release(void) {
    pthread_mutex_lock(&I.mu);
    I.head = I.tail;
    I.release = true;
    pthread_mutex_unlock(&I.mu);
    SetEvent(I.go);
}

void input_start(void) {
    I.go = CreateEventW(NULL, FALSE, FALSE, NULL);
    pthread_t t;
    pthread_create(&t, NULL, run, NULL);
}

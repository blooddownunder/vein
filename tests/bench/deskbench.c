// vein: the Vein client. `net` receives and decodes; the main thread draws and reads input.
#define _GNU_SOURCE
#include <SDL.h>
#include <errno.h>
#include <getopt.h>
#include <netdb.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "paint.h"
#include "keymap.h"
#include "seal.h"
#include "vein_core.h"
#include "wire.h"

#define MAX_PACKET 9200
#define SEEN_RING 8192
#define BATCH 64

static struct {
    int udp;
    uint8_t psk[VEIN_KEY];
    uint16_t mtu;
    SessionKeys keys;
    uint32_t session;
    Sealer out, in;
    pthread_mutex_t out_mu;
    uint64_t out_number;

    // Frame. `mu` guards it between decode and upload.
    pthread_mutex_t mu;
    uint32_t mode_id, width, height;
    uint64_t mode_number;
    uint8_t *fb;
    uint64_t *seen;
    size_t tiles;
    vein_Dirty dirty;
    bool resized;

    // Received packet numbers from `base` on.
    uint64_t base, largest;
    uint8_t got[SEEN_RING];

    uint32_t cursor_id, cursor_part;
    uint32_t cursor_pending;
    uint8_t cursor[CURSOR_BYTES];
    uint16_t hot_x, hot_y;
    bool cursor_on, cursor_new;

    // Input events not yet acknowledged.
    WireEvent ev[1024];
    uint32_t ev_head, ev_tail;
    uint64_t ev_sent;

    _Atomic bool quit;
    _Atomic uint64_t frames, bytes, packets, heard;
    uint32_t wake;
    bool bench;
} C;

static void fail(const char *s) {
    fprintf(stderr, "vein: %s\n", s);
    exit(1);
}

static void send_sealed(uint8_t type, const void *body, size_t len) {
    uint8_t buf[1600];
    pthread_mutex_lock(&C.out_mu);
    WireHead h = {type, VEIN_VERSION, 0, C.session, C.out_number++};
    size_t n = seal(&C.out, &h, body, len, buf);
    send(C.udp, buf, n, 0);
    pthread_mutex_unlock(&C.out_mu);
}

// ---------------------------------------------------------------------------
// Input

// Sends every unacknowledged event, so one lost packet costs nothing once the next arrives.
static void input_send(void) {
    WireInput in;
    pthread_mutex_lock(&C.out_mu);
    in.first = C.ev_head;
    in.count = C.ev_tail - C.ev_head;
    if (in.count > INPUT_MAX) in.count = INPUT_MAX;
    for (uint32_t i = 0; i < in.count; i++) in.events[i] = C.ev[(C.ev_head + i) % 1024];
    C.ev_sent = now_us();
    pthread_mutex_unlock(&C.out_mu);
    if (in.count) send_sealed(MSG_INPUT, &in, 8 + in.count * sizeof(WireEvent));
}

static void event(uint16_t dev, uint16_t type, uint16_t code, int32_t value) {
    pthread_mutex_lock(&C.out_mu);
    if (C.ev_tail - C.ev_head < 1024) C.ev[C.ev_tail++ % 1024] = (WireEvent){dev, type, code, 0, value};
    pthread_mutex_unlock(&C.out_mu);
}

static void sync_event(uint16_t dev) {
    event(dev, 0, 0, 0);
    input_send();
}

static void on_input_ack(uint32_t next) {
    pthread_mutex_lock(&C.out_mu);
    if (next - C.ev_head <= C.ev_tail - C.ev_head) C.ev_head = next;
    bool more = C.ev_head != C.ev_tail;
    pthread_mutex_unlock(&C.out_mu);
    if (more) input_send();
}

// ---------------------------------------------------------------------------
// Receive

static void note(uint64_t n, uint16_t age) {
    uint64_t floor = n - age;
    if (n > C.largest) C.largest = n;
    if (n >= C.base && n - C.base < SEEN_RING) C.got[n % SEEN_RING] = 1;
    // Everything below the server's floor is settled, whether it came or not.
    while (C.base <= C.largest && (C.base < floor || C.got[C.base % SEEN_RING])) C.got[C.base++ % SEEN_RING] = 0;
}

static void send_ack(void) {
    WireAck a = {.base = C.base, .largest = C.largest, .mode_id = C.mode_id, .cursor_id = C.cursor_id};
    uint64_t span = C.largest + 1 > C.base ? C.largest + 1 - C.base : 0;
    a.words = (uint32_t)((span + 63) / 64);
    if (a.words > ACK_WORDS) a.words = ACK_WORDS;
    for (uint32_t w = 0; w < a.words; w++) {
        uint64_t bits = 0;
        for (uint32_t i = 0; i < 64; i++) bits |= (uint64_t)C.got[(C.base + w * 64 + i) % SEEN_RING] << i;
        a.bits[w] = bits;
    }
    send_sealed(MSG_ACK, &a, offsetof(WireAck, bits) + a.words * 8);
}

static void on_mode(const WireMode *m, uint64_t number) {
    if (m->id == C.mode_id || number < C.mode_number || !m->width || !m->height || m->width > 8192 || m->height > 8192) return;
    pthread_mutex_lock(&C.mu);
    C.mode_id = m->id, C.mode_number = number;
    C.width = m->width, C.height = m->height;
    C.tiles = (size_t)((m->width + 15) / 16) * ((m->height + 15) / 16);
    free(C.fb), free(C.seen);
    C.fb = calloc(m->height, m->width * 4ull);
    C.seen = calloc(C.tiles, sizeof *C.seen);
    if (!C.fb || !C.seen) fail("out of memory");
    C.dirty = (vein_Dirty){0};
    C.resized = true;
    pthread_mutex_unlock(&C.mu);
}

static void on_cursor(const WireCursor *c) {
    if (c->id == C.cursor_id || c->offset % CURSOR_CHUNK || c->offset >= CURSOR_BYTES) return;
    if (c->id != C.cursor_pending) C.cursor_pending = c->id, C.cursor_part = 0;
    pthread_mutex_lock(&C.mu);
    memcpy(C.cursor + c->offset, c->bgra, CURSOR_CHUNK);
    C.cursor_part |= 1u << (c->offset / CURSOR_CHUNK);
    if (!c->visible || C.cursor_part == (1u << (CURSOR_BYTES / CURSOR_CHUNK)) - 1) {
        C.cursor_id = c->id;
        C.hot_x = c->hot_x, C.hot_y = c->hot_y;
        C.cursor_on = c->visible;
        C.cursor_new = true;
    }
    pthread_mutex_unlock(&C.mu);
}

static void wake(void) {
    if (C.bench) return;
    SDL_Event e = {.type = C.wake};
    SDL_PushEvent(&e);
}

// Bench results: distinct frame stamps, and the time each one appeared.
static struct {
    uint32_t stamp, frames;
    uint32_t lit;
    uint64_t pressed;
    uint32_t lat[4096], lats;
} B;

// Reads up to `max` packets. Only the first read waits.
static int receive(uint8_t *buf, int *len, int max) {
#ifdef __linux__
    struct mmsghdr m[BATCH] = {0};
    struct iovec v[BATCH];
    for (int i = 0; i < max; i++) {
        v[i] = (struct iovec){buf + (size_t)i * MAX_PACKET, MAX_PACKET};
        m[i].msg_hdr.msg_iov = &v[i], m[i].msg_hdr.msg_iovlen = 1;
    }
    int n = recvmmsg(C.udp, m, (unsigned)max, MSG_WAITFORONE, NULL);
    for (int i = 0; i < n; i++) len[i] = (int)m[i].msg_len;
    return n;
#else
    int n = 0;
    for (; n < max; n++) {
        len[n] = (int)recv(C.udp, buf + (size_t)n * MAX_PACKET, MAX_PACKET, n ? MSG_DONTWAIT : 0);
        if (len[n] <= 0) break;
    }
    return n;
#endif
}

static void bench_look(bool whole) {
    // Any desktop: every complete frame counts, and the first one after a key press ends the wait.
    if (!whole) return;
    B.frames++;
    if (B.pressed && B.lats < 4096) B.lat[B.lats++] = (uint32_t)(now_us() - B.pressed);
    B.pressed = 0;
    return;
    if (!C.fb || C.width < 640) return;
    uint32_t s = stamp_count(C.fb, C.width * 4), lit = stamp_light(C.fb, C.width * 4);
    if (whole && s != B.stamp) B.stamp = s, B.frames++;
    if (lit != B.lit) {
        B.lit = lit;
        if (B.pressed && B.lats < 4096) B.lat[B.lats++] = (uint32_t)(now_us() - B.pressed);
        B.pressed = 0;
    }
}

static bool on_packet(uint8_t *buf, size_t len) {
    static uint64_t shown;
    bool whole;
    WireHead h;
    uint8_t *body;
    if (len < sizeof h) return false;
    memcpy(&h, buf, sizeof h);
    if (h.session != C.session) return false;
    int n = unseal(&C.in, buf, len, &body);
    if (n < 0) return false;
    atomic_store(&C.heard, now_us());
    atomic_fetch_add(&C.packets, 1);
    atomic_fetch_add(&C.bytes, len);
    if (h.number < C.base || (h.number - C.base < SEEN_RING && C.got[h.number % SEEN_RING])) return true;
    switch (h.type) {
    case MSG_TILES:
        if (!C.fb || h.number < C.mode_number) return true;
        pthread_mutex_lock(&C.mu);
        if (vein_decode_packet(body, (size_t)n, h.number, C.width, C.height, C.width * 4, C.fb, (size_t)C.width * 4 * C.height, C.seen, C.tiles, &C.dirty) == UINT32_MAX)
            fprintf(stderr, "vein: malformed tile packet\n");
        pthread_mutex_unlock(&C.mu);
        break;
    case MSG_FRAME:
        atomic_fetch_add(&C.frames, 1);
        note(h.number, h.age);
        // Whole means the server sent every change and nothing before this packet is missing.
        whole = n == sizeof(WireFrame) && ((WireFrame *)body)->complete && C.base == h.number + 1;
        if (C.bench) bench_look(whole);
        // Show a partial frame only when whole ones are slow to come.
        if (whole || now_us() - shown > 8000) shown = now_us(), wake();
        return true;
    case MSG_MODE:
        if (n == sizeof(WireMode)) on_mode((WireMode *)body, h.number);
        break;
    case MSG_CURSOR:
        if (n == sizeof(WireCursor)) on_cursor((WireCursor *)body);
        wake();
        break;
    case MSG_INPUT_ACK:
        if (n == sizeof(WireInputAck)) on_input_ack(((WireInputAck *)body)->next);
        break;
    }
    note(h.number, h.age);
    return true;
}

static void *net(void *arg) {
    (void)arg;
    static uint8_t buf[BATCH * MAX_PACKET];
    int len[BATCH];
    blood_thread_enter();
    uint64_t acked = 0;
    while (!C.quit) {
        // One report per batch keeps the server's window moving.
        int k = receive(buf, len, BATCH);
        for (int i = 0; i < k; i++) on_packet(buf + (size_t)i * MAX_PACKET, (size_t)len[i]);
        uint64_t now = now_us();
        if (k > 0 || now - acked > 100000) send_ack(), acked = now;
        pthread_mutex_lock(&C.out_mu);
        bool resend = C.ev_head != C.ev_tail && now - C.ev_sent > 5000;
        pthread_mutex_unlock(&C.out_mu);
        if (resend) input_send();
        if (now - atomic_load(&C.heard) > 5000000) {
            fprintf(stderr, "vein: the server stopped answering\n");
            C.quit = true;
            wake();
        }
    }
    return NULL;
}

// ---------------------------------------------------------------------------
// Connect

static void set_timeout(int ms) {
    struct timeval tv = {ms / 1000, ms % 1000 * 1000};
    setsockopt(C.udp, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
}

static void dial(const char *target) {
    char host[256], port[16];
    snprintf(host, sizeof host, "%s", target);
    snprintf(port, sizeof port, "%d", VEIN_PORT);
    char *colon = strrchr(host, ':');
    if (colon && colon == strchr(host, ':')) *colon = 0, snprintf(port, sizeof port, "%s", colon + 1);
    struct addrinfo hint = {.ai_socktype = SOCK_DGRAM}, *list;
    if (getaddrinfo(host, port, &hint, &list)) fail("cannot resolve the host");
    C.udp = -1;
    for (struct addrinfo *a = list; a && C.udp < 0; a = a->ai_next) {
        C.udp = socket(a->ai_family, SOCK_DGRAM, 0);
        if (C.udp >= 0 && connect(C.udp, a->ai_addr, a->ai_addrlen)) close(C.udp), C.udp = -1;
    }
    freeaddrinfo(list);
    if (C.udp < 0) fail("cannot reach the host");
    // Take the largest buffer the system allows.
    for (int big = 16 << 20; big >= 1 << 20 && setsockopt(C.udp, SOL_SOCKET, SO_RCVBUF, &big, sizeof big); big /= 2) {}

    WireHello h = {.type = MSG_HELLO, .version = VEIN_VERSION, .mtu = C.mtu};
    EVP_PKEY *mine = eph_new(h.pub);
    hello_mac(&h, C.psk, h.mac);
    set_timeout(250);
    for (int i = 0; i < 20; i++) {
        send(C.udp, &h, sizeof h, 0);
        WireWelcome w;
        uint8_t mac[32];
        ssize_t n = recv(C.udp, &w, sizeof w, 0);
        if (n < 0 && errno == ECONNREFUSED) usleep(250000);
        if (n != sizeof w || w.type != MSG_WELCOME || w.version != VEIN_VERSION) continue;
        welcome_mac(&w, h.pub, C.psk, mac);
        if (!mac_equal(mac, w.mac)) continue;
        if (!keys_derive(&C.keys, mine, w.pub, C.psk, h.pub, w.pub)) continue;
        EVP_PKEY_free(mine);
        C.session = w.session;
        sealer_init(&C.out, C.keys.c2s, true);
        sealer_init(&C.in, C.keys.s2c, false);
        C.out_number = 1;
        C.base = 1;
        C.heard = now_us();
        // READY is what opens the session, so do not depend on one packet.
        for (int k = 0; k < 3; k++) send_sealed(MSG_READY, "", 0);
        set_timeout(5);
        return;
    }
    fail("no answer: check the host, the port and that both ends use the same key");
}

// ---------------------------------------------------------------------------
// Window

static SDL_Rect view;

static void place(SDL_Renderer *r) {
    int w, h;
    SDL_GetRendererOutputSize(r, &w, &h);
    if (!C.width) return;
    // Fill the window and keep the aspect ratio.
    if ((int64_t)w * C.height > (int64_t)h * C.width) view.h = h, view.w = (int)((int64_t)h * C.width / C.height);
    else view.w = w, view.h = (int)((int64_t)w * C.height / C.width);
    view.x = (w - view.w) / 2, view.y = (h - view.h) / 2;
}

static void pointer(SDL_Window *win, SDL_Renderer *r, int x, int y) {
    int ww, wh, rw, rh;
    SDL_GetWindowSize(win, &ww, &wh);
    SDL_GetRendererOutputSize(r, &rw, &rh);
    if (!view.w || !view.h || !ww || !wh) return;
    int64_t px = (int64_t)x * rw / ww - view.x, py = (int64_t)y * rh / wh - view.y;
    px = px < 0 ? 0 : px >= view.w ? view.w - 1 : px;
    py = py < 0 ? 0 : py >= view.h ? view.h - 1 : py;
    event(DEV_TABLET, 3, 0, (int32_t)(px * 32767 / (view.w > 1 ? view.w - 1 : 1)));
    event(DEV_TABLET, 3, 1, (int32_t)(py * 32767 / (view.h > 1 ? view.h - 1 : 1)));
}

static void set_cursor(void) {
    static SDL_Cursor *shown;
    static uint8_t px[CURSOR_BYTES];
    if (!C.cursor_on) {
        SDL_ShowCursor(SDL_DISABLE);
        return;
    }
    memcpy(px, C.cursor, sizeof px);
    SDL_Surface *s = SDL_CreateRGBSurfaceWithFormatFrom(px, CURSOR_SIDE, CURSOR_SIDE, 32, CURSOR_SIDE * 4, SDL_PIXELFORMAT_ARGB8888);
    SDL_Cursor *c = s ? SDL_CreateColorCursor(s, C.hot_x, C.hot_y) : NULL;
    if (c) {
        SDL_SetCursor(c);
        if (shown) SDL_FreeCursor(shown);
        shown = c;
    }
    SDL_FreeSurface(s);
    SDL_ShowCursor(SDL_ENABLE);
}

static void release_keys(void) {
    int n;
    const uint8_t *k = SDL_GetKeyboardState(&n);
    bool any = false;
    for (int i = 0; i < n; i++)
        if (k[i] && key_from_scancode((SDL_Scancode)i)) event(DEV_KEYBOARD, 1, key_from_scancode((SDL_Scancode)i), 0), any = true;
    if (any) sync_event(DEV_KEYBOARD);
}

static int run_window(bool full, bool stats, const char *title) {
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
    SDL_SetHint(SDL_HINT_GRAB_KEYBOARD, "1");
    SDL_SetHint(SDL_HINT_MOUSE_FOCUS_CLICKTHROUGH, "1");
    if (SDL_Init(SDL_INIT_VIDEO)) fail(SDL_GetError());
    C.wake = SDL_RegisterEvents(1);
    SDL_Window *win = SDL_CreateWindow(title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 800,
                                       SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI | (full ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0));
    // No vsync: a frame goes to the display when it arrives, not a refresh later.
    SDL_Renderer *r = win ? SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED) : NULL;
    if (win && !r) r = SDL_CreateRenderer(win, -1, 0);
    if (!r) fail(SDL_GetError());
    SDL_StopTextInput();
    SDL_Texture *tex = NULL;
    pthread_t t;
    pthread_create(&t, NULL, net, NULL);
    uint64_t shown = 0, tick = now_us();
    while (!C.quit) {
        SDL_Event e;
        bool draw = false, moved = false;
        if (!SDL_WaitEventTimeout(&e, 100)) e.type = 0;
        do {
            uint16_t code;
            switch (e.type) {
            case SDL_QUIT: C.quit = true; break;
            case SDL_KEYDOWN:
            case SDL_KEYUP:
                if (e.key.repeat) break;
                // Ctrl+Alt+F toggles full screen; Ctrl+Alt+Q quits.
                if ((e.key.keysym.mod & KMOD_CTRL) && (e.key.keysym.mod & KMOD_ALT) && (e.key.keysym.scancode == SDL_SCANCODE_F || e.key.keysym.scancode == SDL_SCANCODE_Q)) {
                    if (e.type == SDL_KEYUP) break;
                    release_keys();
                    if (e.key.keysym.scancode == SDL_SCANCODE_Q) C.quit = true;
                    else SDL_SetWindowFullscreen(win, (full = !full) ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
                    break;
                }
                if ((code = key_from_scancode(e.key.keysym.scancode))) {
                    event(DEV_KEYBOARD, 1, code, e.type == SDL_KEYDOWN);
                    sync_event(DEV_KEYBOARD);
                }
                break;
            case SDL_MOUSEMOTION:
                pointer(win, r, e.motion.x, e.motion.y);
                moved = true;
                break;
            case SDL_MOUSEBUTTONDOWN:
            case SDL_MOUSEBUTTONUP:
                pointer(win, r, e.button.x, e.button.y);
                code = e.button.button == SDL_BUTTON_LEFT ? 0x110 : e.button.button == SDL_BUTTON_RIGHT ? 0x111 : e.button.button == SDL_BUTTON_MIDDLE ? 0x112
                     : e.button.button == SDL_BUTTON_X1 ? 0x113 : 0x114;
                event(DEV_TABLET, 1, code, e.type == SDL_MOUSEBUTTONDOWN);
                sync_event(DEV_TABLET);
                moved = false;
                break;
            case SDL_MOUSEWHEEL: {
                static float ax, ay;
                int up = (int)(e.wheel.preciseY * 120), side = (int)(e.wheel.preciseX * 120);
                if (up) event(DEV_TABLET, 2, 0x0b, up);
                if (side) event(DEV_TABLET, 2, 0x0c, side);
                ay += e.wheel.preciseY, ax += e.wheel.preciseX;
                if ((int)ay) event(DEV_TABLET, 2, 8, (int)ay), ay -= (float)(int)ay;
                if ((int)ax) event(DEV_TABLET, 2, 6, (int)ax), ax -= (float)(int)ax;
                sync_event(DEV_TABLET);
                break;
            }
            case SDL_WINDOWEVENT:
                if (e.window.event == SDL_WINDOWEVENT_FOCUS_LOST) release_keys();
                draw = true;
                break;
            default:
                if (e.type == C.wake) draw = true;
            }
        } while (SDL_PollEvent(&e));
        if (moved) sync_event(DEV_TABLET);

        pthread_mutex_lock(&C.mu);
        if (C.resized) {
            if (tex) SDL_DestroyTexture(tex);
            tex = SDL_CreateTexture(r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, (int)C.width, (int)C.height);
            C.resized = false;
            C.dirty = (vein_Dirty){0, 0, C.width, C.height};
        }
        if (C.cursor_new) set_cursor(), C.cursor_new = false;
        if (tex && C.dirty.x1) {
            SDL_Rect q = {(int)C.dirty.x0, (int)C.dirty.y0, (int)(C.dirty.x1 - C.dirty.x0), (int)(C.dirty.y1 - C.dirty.y0)};
            SDL_UpdateTexture(tex, &q, C.fb + (size_t)q.y * C.width * 4 + (size_t)q.x * 4, (int)C.width * 4);
            C.dirty = (vein_Dirty){0};
            draw = true;
        }
        pthread_mutex_unlock(&C.mu);
        if (draw && tex) {
            place(r);
            SDL_RenderClear(r);
            SDL_RenderCopy(r, tex, NULL, &view);
            SDL_RenderPresent(r);
            shown++;
        }
        uint64_t now = now_us();
        if (stats && now - tick > 1000000) {
            static uint64_t f0, b0, s0;
            uint64_t f = C.frames, b = C.bytes;
            fprintf(stderr, "vein: %lu frames/s, %lu drawn/s, %.1f Mb/s\n", (unsigned long)(f - f0), (unsigned long)(shown - s0), (double)(b - b0) * 8e-6);
            f0 = f, b0 = b, s0 = shown, tick = now;
        }
    }
    pthread_join(t, NULL);
    SDL_Quit();
    return 0;
}

static int by_value(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

// Runs headless against tests/flip.c in the guest: frame rate first, then key-to-pixel latency.
static int run_bench(int seconds) {
    pthread_t t;
    pthread_create(&t, NULL, net, NULL);
    for (int i = 0; i < 20 && !B.frames && !C.quit; i++) usleep(50000);
    uint32_t f0 = B.frames;
    uint64_t t0 = now_us(), b0 = C.bytes;
    usleep((useconds_t)seconds * 1000000);
    double s = (double)(now_us() - t0) / 1e6;
    printf("vein: %.1f new frames/s, %.1f Mb/s\n", (B.frames - f0) / s, (double)(C.bytes - b0) * 8e-6 / s);
    fflush(stdout);
    for (int i = 0; i < 100 && !C.quit; i++) {
        B.pressed = now_us();
        event(DEV_KEYBOARD, 1, 45, 1), sync_event(DEV_KEYBOARD);
        event(DEV_KEYBOARD, 1, 45, 0), sync_event(DEV_KEYBOARD);
        for (int k = 0; k < 500 && B.pressed; k++) usleep(1000);
        usleep(60000 + (useconds_t)(i * 7919 % 23000));
    }
    qsort(B.lat, B.lats, sizeof *B.lat, by_value);
    if (B.lats) printf("vein: key to pixel %.1f ms median, %.1f ms p95, %u samples\n", B.lat[B.lats / 2] / 1e3, B.lat[B.lats * 95 / 100] / 1e3, B.lats);
    // Key S freezes the guest, so the dump shows one settled frame.
    event(DEV_KEYBOARD, 1, 31, 1), event(DEV_KEYBOARD, 1, 31, 0), sync_event(DEV_KEYBOARD);
    usleep(1500000);
    C.quit = true;
    pthread_join(t, NULL);
    return 0;
}

int main(int argc, char **argv) {
    static const struct option opts[] = {{"key", 1, 0, 'k'}, {"full", 0, 0, 'f'}, {"stats", 0, 0, 's'}, {"mtu", 1, 0, 'm'}, {"bench", 1, 0, 'b'}, {"dump", 1, 0, 'd'}, {0}};
    const char *key = NULL, *dump = NULL;
    bool full = false, stats = false;
    int o, seconds = 0;
    C.mtu = 1500;
    while ((o = getopt_long(argc, argv, "k:fsm:b:", opts, NULL)) != -1) switch (o) {
        case 'k': key = optarg; break;
        case 'f': full = true; break;
        case 's': stats = true; break;
        case 'm': C.mtu = (uint16_t)atoi(optarg); break;
        case 'b': seconds = atoi(optarg); break;
        case 'd': dump = optarg; break;
        default: goto usage;
        }
    if (optind != argc - 1 || !key) goto usage;
    if (!key_load(key, C.psk)) fail("cannot read the key file");
    pthread_mutex_init(&C.mu, NULL);
    pthread_mutex_init(&C.out_mu, NULL);
    C.bench = seconds > 0;
    dial(argv[optind]);
    int rc = seconds ? run_bench(seconds) : run_window(full, stats, argv[optind]);
    for (int i = 0; i < 3; i++) send_sealed(MSG_BYE, "", 0);
    FILE *f = dump ? fopen(dump, "wb") : NULL;
    if (f) {
        fwrite(&C.width, 4, 1, f), fwrite(&C.height, 4, 1, f);
        fwrite(C.fb, 4, (size_t)C.width * C.height, f);
        fclose(f);
    }
    return rc;
usage:
    fprintf(stderr, "usage: vein --key FILE [--full] [--stats] [--mtu 1500] HOST[:PORT]\n"
                    "  Ctrl+Alt+F  full screen    Ctrl+Alt+Q  quit\n");
    return 2;
}

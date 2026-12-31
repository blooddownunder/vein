// vein: the Vein client. `net` receives and decodes; the main thread draws and reads input.
#define _GNU_SOURCE
#include <SDL.h>
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <unistd.h>

#include "paint.h"
#include "input_queue.h"
#include "keymap.h"
#include "seal.h"
#include "udp_client.h"
#include "vein_core.h"
#include "wire.h"

#define MAX_PACKET 9200
#define SEEN_RING 8192
#define BATCH 64

static struct {
    int udp;
    uint8_t psk[VEIN_KEY];
    uint8_t invite[VEIN_KEY];
    bool pairing, managed, watch, takeover;
    int pending_fd;
    _Atomic uint32_t access;
    int result;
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
    _Atomic bool picture;

    // Received packet numbers from `base` on.
    uint64_t base, largest;
    uint8_t got[SEEN_RING];

    uint32_t cursor_id, cursor_part;
    uint32_t cursor_pending;
    uint8_t cursor[CURSOR_BYTES], cursor_buffer[CURSOR_BYTES];
    WireCursorPos position;
    uint64_t position_number;
    uint16_t hot_x, hot_y;
    bool cursor_on, cursor_new;

    // Input events not yet acknowledged.
    InputQueue input;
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

// Persist both keys before READY. A successful claim may be followed by a
// crash or a lost reply. Reopening --key then works on either side of READY.
static void credentials(const char *path, const char *token) {
    C.pending_fd = -1;
    char pending[74] = "pending ";
    if (token) {
        if (!key_load(token, C.invite)) fail("cannot read the invitation token file");
        if (!key_create(path)) fail("pairing needs a new --key file. To resume or reconnect, omit --pair.");
        for (int i = 0; i < VEIN_KEY; i++) snprintf(pending + 8 + 2 * i, 3, "%02x", C.invite[i]);
        pending[72] = '\n';
        int fd = open(path, O_WRONLY | O_APPEND | O_CLOEXEC | O_NOFOLLOW);
        if (fd < 0 || write(fd, pending, 73) != 73 || fsync(fd) || close(fd)) fail("cannot save the invitation");
    }
    if (!key_load(path, C.psk)) fail("cannot read the key file");
    struct stat st;
    if (lstat(path, &st) || !S_ISREG(st.st_mode) || st.st_size != 65 + 73) {
        if (token) fail("cannot save the device key");
        return;
    }
    int fd = open(path, O_RDWR | O_CLOEXEC | O_NOFOLLOW);
    if (fd < 0 || fstat(fd, &st) || st.st_uid != geteuid() || (st.st_mode & 0077) ||
        pread(fd, pending, 73, 65) != 73 || memcmp(pending, "pending ", 8) ||
        strspn(pending + 8, "0123456789abcdef") != 64 || pending[72] != '\n')
        fail("invalid pending key file; check its permissions and contents");
    for (int i = 0; i < VEIN_KEY; i++) sscanf(pending + 8 + 2 * i, "%2hhx", &C.invite[i]);
    C.pending_fd = fd;
    C.pairing = true;
}

static void confirmed(void) {
    if (ftruncate(C.pending_fd, 65) || fsync(C.pending_fd))
        fprintf(stderr, "vein: could not remove the used invitation from the key file\n");
    close(C.pending_fd);
    C.pairing = false;
    fprintf(stderr, "vein: paired. Use just --key next time.\n");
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
    input_packet(&C.input, &in);
    C.ev_sent = now_us();
    pthread_mutex_unlock(&C.out_mu);
    if (in.count) send_sealed(MSG_INPUT, &in, 8 + in.count * sizeof(WireEvent));
}

static void events(const WireEvent *group, uint32_t count) {
    if (C.managed && atomic_load(&C.access) != ACCESS_CONTROL) return;
    // Only finish a group or release previously pressed keys while waiting.
    if (!C.picture && group->type && !(group->type == 1 && !group->value)) return;
    pthread_mutex_lock(&C.out_mu);
    input_push(&C.input, group, count);
    pthread_mutex_unlock(&C.out_mu);
}

static void event(uint16_t dev, uint16_t type, uint16_t code, int32_t value) {
    events(&(WireEvent){dev, type, code, 0, value}, 1);
}

static void sync_event(uint16_t dev) {
    if (!C.input.pending[dev]) return;
    event(dev, 0, 0, 0);
    input_send();
}

static void on_input_ack(uint32_t next) {
    pthread_mutex_lock(&C.out_mu);
    bool more = input_acknowledge(&C.input, next);
    pthread_mutex_unlock(&C.out_mu);
    if (more) input_send();
}

// ---------------------------------------------------------------------------
// Receive

static void note(uint64_t n, uint16_t age) {
    if (age > n || n == UINT64_MAX) return;
    uint64_t floor = n - age;
    if (floor > C.base && floor - C.base >= SEEN_RING) {
        memset(C.got, 0, sizeof C.got);
        C.base = floor;
    }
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
    C.picture = false;
    C.resized = true;
    pthread_mutex_unlock(&C.mu);
}

static void on_cursor(const WireCursor *c) {
    if (c->id == C.cursor_id || c->offset % CURSOR_CHUNK || c->offset >= CURSOR_BYTES) return;
    if (C.cursor_pending && (int32_t)(c->id - C.cursor_pending) < 0) return;
    if (c->id != C.cursor_pending) C.cursor_pending = c->id, C.cursor_part = 0;
    memcpy(C.cursor_buffer + c->offset, c->bgra, CURSOR_CHUNK);
    C.cursor_part |= 1u << (c->offset / CURSOR_CHUNK);
    if (!c->visible || C.cursor_part == (1u << (CURSOR_BYTES / CURSOR_CHUNK)) - 1) {
        pthread_mutex_lock(&C.mu);
        if (c->visible) memcpy(C.cursor, C.cursor_buffer, CURSOR_BYTES);
        C.cursor_id = c->id;
        C.hot_x = c->hot_x, C.hot_y = c->hot_y;
        C.cursor_on = c->visible;
        C.cursor_new = true;
        pthread_mutex_unlock(&C.mu);
    }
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
    if (h.session != C.session || h.version != VEIN_VERSION) return false;
    int n = unseal(&C.in, buf, len, &body);
    if (n < 0) return false;
    atomic_store(&C.heard, now_us());
    atomic_fetch_add(&C.packets, 1);
    atomic_fetch_add(&C.bytes, len);
    if (C.managed && h.type == MSG_ACCESS && n == sizeof(WireAccess)) {
        WireAccess a;
        memcpy(&a, body, sizeof a);
        if (C.watch && a.state == ACCESS_CONTROL) a.state = ACCESS_VIEW;
        if (a.state != C.access && !C.quit) {
            C.access = a.state;
            if (C.pairing && a.state >= ACCESS_CONTROL && a.state <= ACCESS_MOVED)
                confirmed();
            if (a.state == ACCESS_VIEW || a.state == ACCESS_CONTROL) {
                fprintf(stderr, "vein: %s · server %.16s\n", a.state == ACCESS_VIEW ? "view only" : "connected", a.version);
            } else {
                fprintf(stderr, "vein: %s\n", a.state == ACCESS_BUSY ? "already in use. Choose --view-only or --take-over." :
                        a.state == ACCESS_MOVED ? "control moved to another device" :
                        a.state == ACCESS_FULL ? "all viewer slots are in use" : "sharing stopped, access revoked or invitation expired");
                C.result = 1;
                C.quit = true;
            }
            wake();
        }
    }
    if (h.number < C.base || (h.number - C.base < SEEN_RING && C.got[h.number % SEEN_RING])) return true;
    switch (h.type) {
    case MSG_TILES:
        if (!C.fb || h.number < C.mode_number) return true;
        pthread_mutex_lock(&C.mu);
        if (vein_decode_packet(body, (size_t)n, h.number, C.width, C.height, C.width * 4, C.fb, (size_t)C.width * 4 * C.height, C.seen, C.tiles, &C.dirty) == UINT32_MAX)
            fprintf(stderr, "vein: malformed tile packet\n");
        else if (C.dirty.x1) C.picture = true;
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
    case MSG_CURSOR_POS:
        if (n == sizeof C.position && h.number > C.position_number) {
            pthread_mutex_lock(&C.mu);
            C.position_number = h.number;
            memcpy(&C.position, body, n);
            pthread_mutex_unlock(&C.mu);
            if (C.access == ACCESS_VIEW) wake();
        }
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
        bool resend = C.input.head != C.input.tail && now - C.ev_sent > 5000;
        pthread_mutex_unlock(&C.out_mu);
        if (resend) input_send();
        if (now - atomic_load(&C.heard) > 5000000) {
            fprintf(stderr, "vein: the server stopped answering\n");
            C.result = 1;
            C.quit = true;
            wake();
        }
    }
    blood_thread_leave();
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
    if (strlen(target) >= sizeof host) fail("host too long");
    snprintf(host, sizeof host, "%s", target);
    snprintf(port, sizeof port, "%d", VEIN_PORT);
    char *colon = strrchr(host, ':');
    if (host[0] == '[') {
        char *end = strchr(host, ']');
        if (!end || (end[1] && end[1] != ':')) fail("use [IPv6]:PORT");
        if (end[1]) snprintf(port, sizeof port, "%s", end + 2);
        *end = 0;
        memmove(host, host + 1, strlen(host));
    } else if (colon && colon == strchr(host, ':')) *colon = 0, snprintf(port, sizeof port, "%s", colon + 1);
    if (!*host || strspn(port, "0123456789") != strlen(port) || !*port || strlen(port) > 5 || atoi(port) < 1 || atoi(port) > 65535)
        fail("use HOST:PORT");
    UdpTargets targets = {0};
    if (udp_resolve(&targets, host, port)) fail("cannot resolve the host");
    C.udp = -1;
    WireHello h = {.type = MSG_HELLO, .version = VEIN_VERSION, .mtu = C.mtu};
    Eph *mine = eph_new(h.pub);
    for (int i = 0; i < 20; i++) {
        bool claim = C.pairing && i % 2 == 0;
        if (C.udp < 0 || (targets.list->ai_next && (!C.pairing || claim))) {
            if (C.udp >= 0) close(C.udp);
            C.udp = udp_next(&targets);
            if (C.udp < 0) fail("cannot reach the host");
            // Take the largest buffer the system allows.
            for (int big = 16 << 20; big >= 1 << 20 && setsockopt(C.udp, SOL_SOCKET, SO_RCVBUF, &big, sizeof big); big /= 2) {}
            set_timeout(250);
        }
        const uint8_t *psk = claim ? C.invite : C.psk;
        hello_mac(&h, psk, h.mac);
        send(C.udp, &h, sizeof h, 0);
        WireWelcome w;
        uint8_t mac[32];
        ssize_t n = recv(C.udp, &w, sizeof w, 0);
        if (n < 0 && errno == ECONNREFUSED) usleep(250000);
        if (n != sizeof w || w.type != MSG_WELCOME || w.version != VEIN_VERSION) continue;
        welcome_mac(&w, h.pub, psk, mac);
        if (!mac_equal(mac, w.mac)) continue;
        if (!keys_derive(&C.keys, mine, w.pub, psk, h.pub, w.pub)) continue;
        udp_targets_free(&targets);
        C.managed = (w.zero & WELCOME_ACCESS) != 0;
        if (!C.managed && (C.pairing || C.watch || C.takeover)) fail("update the server to use invitations, view-only access or takeover");
        eph_free(mine);
        C.session = w.session;
        sealer_init(&C.out, C.keys.c2s, true);
        sealer_init(&C.in, C.keys.s2c, false);
        C.out_number = 1;
        C.base = 1;
        C.heard = now_us();
        // READY is what opens the session, so do not depend on one packet.
        WireClaim ready = {CAP_ACCESS | (C.watch ? CAP_VIEW : 0) | (C.takeover ? CAP_TAKE : 0), {0}};
        if (claim) memcpy(ready.key, C.psk, VEIN_KEY);
        for (int k = 0; k < 3; k++) send_sealed(MSG_READY, &ready, !C.managed ? 0 : claim ? sizeof ready : sizeof(WireReady));
        set_timeout(5);
        return;
    }
    fail(C.pairing ? "no answer: check the address and UDP port. Retry without --pair, or request a new invitation if it expired."
                   : "no answer: check the host, UDP port and saved key. Ask the owner to check access.");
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
    events((WireEvent[]){
        {DEV_TABLET, 3, 0, 0, (int32_t)(px * 32767 / (view.w > 1 ? view.w - 1 : 1))},
        {DEV_TABLET, 3, 1, 0, (int32_t)(py * 32767 / (view.h > 1 ? view.h - 1 : 1))}
    }, 2);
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

static void release_input(void) {
    for (uint16_t dev = 0; dev < DEV_COUNT; dev++) {
        for (uint16_t code = 0; code < INPUT_CODES; code++)
            if (C.input.held[dev][code]) event(dev, 1, code, 0);
        sync_event(dev);
    }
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
    SDL_Texture *tex = NULL, *remote = NULL;
    pthread_t t;
    pthread_create(&t, NULL, net, NULL);
    uint64_t shown = 0, tick = now_us(), help_at = tick + 3000000;
    bool watching = false;
    int title_state = -1;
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
                if (e.type == SDL_KEYDOWN && (e.key.keysym.mod & KMOD_CTRL) && (e.key.keysym.mod & KMOD_ALT) &&
                    (e.key.keysym.scancode == SDL_SCANCODE_F || e.key.keysym.scancode == SDL_SCANCODE_Q)) {
                    release_input();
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
                if (!C.picture || watching) break;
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
                if (e.window.event == SDL_WINDOWEVENT_FOCUS_LOST) release_input();
                draw = true;
                break;
            default:
                if (e.type == C.wake) draw = true;
            }
        } while (SDL_PollEvent(&e));
        if (moved) sync_event(DEV_TABLET);

        uint32_t access = C.access;
        if (!watching && access == ACCESS_VIEW) {
            remote = SDL_CreateTexture(r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STATIC, CURSOR_SIDE, CURSOR_SIDE);
            if (remote) SDL_SetTextureBlendMode(remote, SDL_BLENDMODE_BLEND);
            watching = draw = true;
        }
        SDL_Rect cursor = {0};
        pthread_mutex_lock(&C.mu);
        if (C.resized) {
            release_input();
            help_at = now_us() + 3000000;
            if (tex) SDL_DestroyTexture(tex);
            tex = NULL;
            view = (SDL_Rect){0};
            SDL_RenderClear(r);
            SDL_RenderPresent(r);
            SDL_ShowCursor(SDL_ENABLE);
            C.cursor_new = C.cursor_id != 0;
            C.resized = false;
        }
        int state = watching * 2 + C.picture;
        if (state != title_state) {
            char s[340];
            snprintf(s, sizeof s, "%s%s%s", title, watching ? " · View only" : "", C.picture ? "" : " · Waiting for display…");
            SDL_SetWindowTitle(win, s);
            title_state = state;
        }
        if (!tex && C.picture) {
            tex = SDL_CreateTexture(r, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, (int)C.width, (int)C.height);
            if (!tex) fail(SDL_GetError());
            C.dirty = (vein_Dirty){0, 0, C.width, C.height};
        }
        if (!tex && help_at && now_us() >= help_at) {
            fprintf(stderr, "vein: waiting for display pixels. Check screen sharing permission and wake the display. For a VM, check its display driver.\n");
            help_at = 0;
        }
        if (tex && C.cursor_new && (!C.managed || access)) {
            if (!watching) set_cursor();
            else if (remote && C.cursor_on) SDL_UpdateTexture(remote, NULL, C.cursor, CURSOR_SIDE * 4);
            C.cursor_new = false;
            draw = true;
        }
        if (tex && C.dirty.x1) {
            SDL_Rect q = {(int)C.dirty.x0, (int)C.dirty.y0, (int)(C.dirty.x1 - C.dirty.x0), (int)(C.dirty.y1 - C.dirty.y0)};
            SDL_UpdateTexture(tex, &q, C.fb + (size_t)q.y * C.width * 4 + (size_t)q.x * 4, (int)C.width * 4);
            C.dirty = (vein_Dirty){0};
            draw = true;
        }
        if (draw && tex) {
            place(r);
            if (remote && C.cursor_on && C.position_number && (uint32_t)C.position.x < C.width && (uint32_t)C.position.y < C.height) {
                cursor.x = view.x + (int)(((int64_t)C.position.x - C.hot_x) * view.w / C.width);
                cursor.y = view.y + (int)(((int64_t)C.position.y - C.hot_y) * view.h / C.height);
                cursor.w = cursor.h = (int)((int64_t)CURSOR_SIDE * view.w / C.width);
            }
        }
        pthread_mutex_unlock(&C.mu);
        if (draw && tex) {
            SDL_RenderClear(r);
            SDL_RenderCopy(r, tex, NULL, &view);
            if (cursor.w) SDL_RenderCopy(r, remote, NULL, &cursor);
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
    if (remote) SDL_DestroyTexture(remote);
    if (tex) SDL_DestroyTexture(tex);
    SDL_DestroyRenderer(r);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return C.result;
}

static int by_value(const void *a, const void *b) {
    uint32_t x = *(const uint32_t *)a, y = *(const uint32_t *)b;
    return (x > y) - (x < y);
}

// Runs headless against tests/flip.c in the guest: frame rate first, then key-to-pixel latency.
static int run_bench(int seconds) {
    pthread_t t;
    pthread_create(&t, NULL, net, NULL);
    for (int i = 0; i < 100 && !B.frames && !C.quit; i++) usleep(50000);
    uint32_t f0 = B.frames;
    uint64_t t0 = now_us(), b0 = C.bytes;
    usleep((useconds_t)seconds * 1000000);
    double s = (double)(now_us() - t0) / 1e6;
    printf("vein: %.1f new frames/s, %.1f Mb/s\n", (B.frames - f0) / s, (double)(C.bytes - b0) * 8e-6 / s);
    fflush(stdout);
    for (int i = 0; i < 100 && !C.quit; i++) {
        B.pressed = now_us();
        event(DEV_KEYBOARD, 1, 57, 1), sync_event(DEV_KEYBOARD);
        event(DEV_KEYBOARD, 1, 57, 0), sync_event(DEV_KEYBOARD);
        for (int k = 0; k < 500 && B.pressed; k++) usleep(1000);
        usleep(7000 + (useconds_t)(i * 7919 % 23000));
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
    static const struct option opts[] = {{"key", 1, 0, 'k'}, {"full", 0, 0, 'f'}, {"stats", 0, 0, 's'}, {"mtu", 1, 0, 'm'}, {"bench", 1, 0, 'b'}, {"dump", 1, 0, 'd'},
        {"pair", 1, 0, 'p'}, {"view-only", 0, 0, 'v'}, {"take-over", 0, 0, 't'}, {"version", 0, 0, 'V'}, {"help", 0, 0, 'h'}, {0}};
    const char *key = NULL, *dump = NULL, *invite = NULL;
    bool full = false, stats = false;
    int o, seconds = 0;
    C.mtu = 1500;
    while ((o = getopt_long(argc, argv, "k:fsm:b:", opts, NULL)) != -1) switch (o) {
        case 'k': key = optarg; break;
        case 'p': invite = optarg; break;
        case 'v': C.watch = true; break;
        case 't': C.takeover = true; break;
        case 'V': puts(VEIN_RELEASE); return 0;
        case 'h': goto usage;
        case 'f': full = true; break;
        case 's': stats = true; break;
        case 'm': C.mtu = (uint16_t)atoi(optarg); break;
        case 'b': seconds = atoi(optarg); break;
        case 'd': dump = optarg; break;
        default: goto usage;
        }
    if (optind != argc - 1 || !key || (C.watch && C.takeover)) goto usage;
    credentials(key, invite);
    pthread_mutex_init(&C.mu, NULL);
    pthread_mutex_init(&C.out_mu, NULL);
    C.bench = seconds > 0;
    dial(argv[optind]);
    int rc = seconds ? run_bench(seconds) : run_window(full, stats, argv[optind]);
    for (int i = 0; i < 3; i++) send_sealed(MSG_BYE, "", 0);
    if (dump && !C.picture) fail("no picture to save");
    FILE *f = dump ? fopen(dump, "wb") : NULL;
    if (f) {
        fwrite(&C.width, 4, 1, f), fwrite(&C.height, 4, 1, f);
        fwrite(C.fb, 4, (size_t)C.width * C.height, f);
        fclose(f);
    }
    return C.result ? C.result : rc;
usage:
    fprintf(stderr, "usage: vein --key FILE [--pair TOKENFILE] [--view-only | --take-over] [--full] [--stats] [--mtu 1500] HOST[:PORT]\n"
                    "  --pair reads a one-time 64-digit hex token and saves new credentials to --key FILE\n"
                    "  Ctrl+Alt+F  full screen    Ctrl+Alt+Q  quit\n");
    return argc == 2 && !strcmp(argv[1], "--help") ? 0 : 2;
}

// Port of clients/cli/client.c. Keep the two in step when the wire format changes.
#include "VeinCore.h"
#include <errno.h>
#include <netdb.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include "Decode.h"
#include "Sound.h"
#include "clip.h"
#include "vein_core.h"
#include "wire.h"

#define MAX_PACKET 2048
#define SEEN_RING 8192
#define BATCH 64
#define MTU 1500
#define EVENTS 1024
#define PICTURES 32
#define PART_MAX 1500

// A picture on its way in, and what to do with it when it is decoded.
typedef struct {
    uint32_t id, parts, got;
    uint8_t *data;
    uint16_t *len; // of each part, 0 until it arrives
    uint32_t cap;
    WireVideoHead head;
    uint8_t *mask;
    uint32_t mask_len;
    uint64_t pushed;
} Shot;

struct VeinClient {
    char host[256], port[8];
    uint8_t psk[VEIN_KEY];
    uint32_t caps;
    Sound sound;

    pthread_mutex_t clip_mu;
    ClipOut clip_out; // to the guest
    ClipIn clip_in;   // receive thread only
    ClipIn clip_got;  // whole, for the app
    int udp;
    uint32_t session;
    void *out, *in;
    pthread_mutex_t out_mu; // guards the sending side and the event ring
    uint64_t out_number;

    pthread_mutex_t mu; // guards the frame and the cursor
    uint32_t mode_id, width, height;
    uint64_t mode_number;
    uint8_t *fb;
    uint64_t *seen;
    size_t tiles;
    vein_Dirty dirty;
    bool show, held; // held: a partial frame waits for a whole one
    uint64_t shown;
    // Tiles that show video, and the newest packet number each one's video covers.
    uint8_t *owner;
    uint64_t *covers;
    uint32_t owned;
    CVPixelBufferRef video;
    bool video_new, owner_new;

    // Receive thread only, except that the decoder reads the picture it finished.
    Decoder *decoder;
    Shot pic[PICTURES];
    uint32_t next_picture;
    uint64_t key_asked;
    uint8_t *mask;
    uint32_t mask_len;
    WireStats server;
    bool server_new;

    uint64_t base, largest;
    uint8_t got[SEEN_RING];

    uint32_t cursor_id, cursor_part, cursor_pending;
    uint8_t cursor[CURSOR_BYTES];
    uint16_t hot_x, hot_y;
    bool cursor_on, cursor_new;

    WireEvent ev[EVENTS];
    uint32_t ev_head, ev_tail;
    uint64_t ev_sent;
    int wheel_x, wheel_y;

    _Atomic bool quit;
    _Atomic int state;
    _Atomic uint64_t bytes;
    _Atomic uint32_t input_us, decode_us;
    _Atomic bool key_wanted;
    uint64_t heard;
    uint8_t buf[BATCH * MAX_PACKET];
};

uint64_t now_us(void) { return clock_gettime_nsec_np(CLOCK_UPTIME_RAW) / 1000; }

static void send_sealed(VeinClient *c, uint8_t type, const void *body, size_t len) {
    uint8_t p[1600], iv[12] = {0};
    pthread_mutex_lock(&c->out_mu);
    if (c->out && sizeof(WireHead) + len + VEIN_TAG <= sizeof p) {
        WireHead h = {type, VEIN_VERSION, 0, c->session, c->out_number++};
        memcpy(p, &h, sizeof h);
        if (len) memcpy(p + sizeof h, body, len);
        memcpy(iv + 4, &h.number, 8);
        if (vc_seal(c->out, iv, p, sizeof h, p + sizeof h, len, p + sizeof h + len)) send(c->udp, p, sizeof h + len + VEIN_TAG, 0);
    }
    pthread_mutex_unlock(&c->out_mu);
}

// ---------------------------------------------------------------------------
// Input

// Sends every unacknowledged event, so one lost packet costs nothing once the next arrives.
static void input_send(VeinClient *c) {
    WireInput in;
    pthread_mutex_lock(&c->out_mu);
    in.first = c->ev_head;
    in.count = c->ev_tail - c->ev_head;
    if (in.count > INPUT_MAX) in.count = INPUT_MAX;
    for (uint32_t i = 0; i < in.count; i++) in.events[i] = c->ev[(c->ev_head + i) % EVENTS];
    c->ev_sent = now_us();
    pthread_mutex_unlock(&c->out_mu);
    if (in.count) send_sealed(c, MSG_INPUT, &in, 8 + in.count * sizeof(WireEvent));
}

static void events(VeinClient *c, const WireEvent *e, uint32_t n) {
    if (atomic_load(&c->state) != VEIN_CONNECTED) return;
    pthread_mutex_lock(&c->out_mu);
    // All or nothing: half a key press would leave the key down.
    if (EVENTS - (c->ev_tail - c->ev_head) >= n)
        for (uint32_t i = 0; i < n; i++) c->ev[c->ev_tail++ % EVENTS] = e[i];
    pthread_mutex_unlock(&c->out_mu);
    input_send(c);
}

void vein_key(VeinClient *c, uint16_t code, bool down) {
    events(c, (WireEvent[]){{DEV_KEYBOARD, 1, code, 0, down}, {DEV_KEYBOARD, 0, 0, 0, 0}}, 2);
}

void vein_pointer(VeinClient *c, int32_t x, int32_t y) {
    x = x < 0 ? 0 : x > 32767 ? 32767 : x;
    y = y < 0 ? 0 : y > 32767 ? 32767 : y;
    events(c, (WireEvent[]){{DEV_TABLET, 3, 0, 0, x}, {DEV_TABLET, 3, 1, 0, y}, {DEV_TABLET, 0, 0, 0, 0}}, 3);
}

void vein_button(VeinClient *c, uint16_t code, bool down) {
    events(c, (WireEvent[]){{DEV_TABLET, 1, code, 0, down}, {DEV_TABLET, 0, 0, 0, 0}}, 2);
}

void vein_wheel(VeinClient *c, int right, int up) {
    WireEvent e[5];
    uint32_t n = 0;
    c->wheel_x += right, c->wheel_y += up;
    if (up) e[n++] = (WireEvent){DEV_TABLET, 2, 0x0b, 0, up};
    if (right) e[n++] = (WireEvent){DEV_TABLET, 2, 0x0c, 0, right};
    if (c->wheel_y / 120) e[n++] = (WireEvent){DEV_TABLET, 2, 8, 0, c->wheel_y / 120}, c->wheel_y %= 120;
    if (c->wheel_x / 120) e[n++] = (WireEvent){DEV_TABLET, 2, 6, 0, c->wheel_x / 120}, c->wheel_x %= 120;
    if (!n) return;
    e[n++] = (WireEvent){DEV_TABLET, 0, 0, 0, 0};
    events(c, e, n);
}

static void on_input_ack(VeinClient *c, uint32_t next) {
    pthread_mutex_lock(&c->out_mu);
    bool waiting = c->ev_head != c->ev_tail;
    if (next - c->ev_head <= c->ev_tail - c->ev_head) c->ev_head = next;
    bool more = c->ev_head != c->ev_tail;
    if (waiting && !more) atomic_store(&c->input_us, (uint32_t)(now_us() - c->ev_sent));
    pthread_mutex_unlock(&c->out_mu);
    if (more) input_send(c);
}

// ---------------------------------------------------------------------------
// Sound and clipboard

void vein_sound(VeinClient *c, float *left, float *right, uint32_t frames) { sound_get(&c->sound, left, right, frames, now_us()); }

static void clip_pump(VeinClient *c) {
    uint8_t p[64][sizeof(WireClip) + CLIP_PART];
    size_t n[64];
    int k = 0;
    pthread_mutex_lock(&c->clip_mu);
    while (k < 64 && (n[k] = clip_next(&c->clip_out, p[k], now_us()))) k++;
    pthread_mutex_unlock(&c->clip_mu);
    for (int i = 0; i < k; i++) send_sealed(c, MSG_CLIP, p[i], n[i]);
}

void vein_clip_send(VeinClient *c, uint32_t kind, const uint8_t *data, size_t len) {
    if (!(c->caps & CAP_CLIP) || !len || len > CLIP_MAX) return;
    uint8_t *d = malloc(len);
    if (!d) return;
    memcpy(d, data, len);
    pthread_mutex_lock(&c->clip_mu);
    clip_offer(&c->clip_out, kind, d, (uint32_t)len, now_us());
    pthread_mutex_unlock(&c->clip_mu);
    // The receive thread sends it, within milliseconds.
}

bool vein_clip_busy(VeinClient *c) {
    pthread_mutex_lock(&c->clip_mu);
    bool busy = clip_busy(&c->clip_out);
    pthread_mutex_unlock(&c->clip_mu);
    return busy && vein_state(c) == VEIN_CONNECTED;
}

bool vein_clip_take(VeinClient *c, uint32_t *kind, uint8_t **data, size_t *len) {
    pthread_mutex_lock(&c->clip_mu);
    ClipIn g = c->clip_got;
    c->clip_got = (ClipIn){0};
    pthread_mutex_unlock(&c->clip_mu);
    *kind = g.kind, *data = g.data, *len = g.len;
    return g.data;
}

static void on_clip(VeinClient *c, const uint8_t *body, size_t n) {
    WireClipAck a;
    bool whole = clip_take(&c->clip_in, body, n, &a);
    if (a.id) send_sealed(c, MSG_CLIP_ACK, &a, sizeof a);
    if (!whole) return;
    pthread_mutex_lock(&c->clip_mu);
    free(c->clip_got.data);
    c->clip_got = c->clip_in;
    c->clip_in.data = NULL;
    pthread_mutex_unlock(&c->clip_mu);
}

// ---------------------------------------------------------------------------
// Receive

static void note(VeinClient *c, uint64_t n, uint16_t age) {
    uint64_t floor = n - age;
    if (n > c->largest) c->largest = n;
    if (n >= c->base && n - c->base < SEEN_RING) c->got[n % SEEN_RING] = 1;
    // Everything below the server's floor is settled, whether it came or not.
    while (c->base <= c->largest && (c->base < floor || c->got[c->base % SEEN_RING])) c->got[c->base++ % SEEN_RING] = 0;
}

static void send_ack(VeinClient *c) {
    WireAck a = {.base = c->base, .largest = c->largest, .mode_id = c->mode_id, .cursor_id = c->cursor_id};
    uint64_t span = c->largest + 1 > c->base ? c->largest + 1 - c->base : 0;
    a.words = (uint32_t)((span + 63) / 64);
    if (a.words > ACK_WORDS) a.words = ACK_WORDS;
    for (uint32_t w = 0; w < a.words; w++) {
        uint64_t bits = 0;
        for (uint32_t i = 0; i < 64; i++) bits |= (uint64_t)c->got[(c->base + w * 64 + i) % SEEN_RING] << i;
        a.bits[w] = bits;
    }
    send_sealed(c, MSG_ACK, &a, offsetof(WireAck, bits) + a.words * 8);
}

static void on_mode(VeinClient *c, const WireMode *m, uint64_t number) {
    if (m->id == c->mode_id || number < c->mode_number || !m->width || !m->height || m->width > 8192 || m->height > 8192) return;
    size_t tiles = (size_t)((m->width + 15) / 16) * ((m->height + 15) / 16);
    uint8_t *fb = calloc(m->height, m->width * 4ull);
    uint64_t *seen = calloc(tiles, sizeof *seen), *covers = calloc(tiles, sizeof *covers);
    uint8_t *owner = calloc(tiles, 1);
    // Not acknowledged when memory is short, so the server sends the mode again.
    if (!fb || !seen || !covers || !owner) {
        free(fb), free(seen), free(covers), free(owner);
        return;
    }
    pthread_mutex_lock(&c->mu);
    free(c->fb), free(c->seen), free(c->covers), free(c->owner);
    c->fb = fb, c->seen = seen, c->tiles = tiles, c->covers = covers, c->owner = owner, c->owned = 0;
    if (c->video) CVPixelBufferRelease(c->video), c->video = NULL;
    c->mode_id = m->id, c->mode_number = number;
    c->width = m->width, c->height = m->height;
    c->dirty = (vein_Dirty){0, 0, m->width, m->height};
    c->show = true;
    pthread_mutex_unlock(&c->mu);
}

static void on_cursor(VeinClient *c, const WireCursor *w) {
    if (w->id == c->cursor_id || w->offset % CURSOR_CHUNK || w->offset >= CURSOR_BYTES) return;
    if (w->id != c->cursor_pending) c->cursor_pending = w->id, c->cursor_part = 0;
    pthread_mutex_lock(&c->mu);
    memcpy(c->cursor + w->offset, w->bgra, CURSOR_CHUNK);
    c->cursor_part |= 1u << (w->offset / CURSOR_CHUNK);
    if (!w->visible || c->cursor_part == (1u << (CURSOR_BYTES / CURSOR_CHUNK)) - 1) {
        c->cursor_id = w->id;
        c->hot_x = w->hot_x, c->hot_y = w->hot_y;
        c->cursor_on = w->visible;
        c->cursor_new = true;
    }
    pthread_mutex_unlock(&c->mu);
}

// ---------------------------------------------------------------------------
// Video

// Runs on the decoder's thread: shows a picture on its tiles, except where exact pixels are newer.
static void on_image(void *ctx, uint32_t id, CVPixelBufferRef image) {
    VeinClient *c = ctx;
    Shot *p = &c->pic[id % PICTURES];
    if (!image) {
        atomic_store(&c->key_wanted, true);
        return;
    }
    uint32_t took = (uint32_t)(now_us() - p->pushed), was = atomic_load(&c->decode_us);
    atomic_store(&c->decode_us, was ? (was * 15 + took) / 16 : took);
    pthread_mutex_lock(&c->mu);
    if (p->head.mode_id == c->mode_id && p->mask_len == (c->tiles + 7) / 8) {
        for (size_t i = 0; i < c->tiles; i++) {
            if (!(p->mask[i / 8] >> (i % 8) & 1) || c->seen[i] > p->head.asof) continue;
            c->covers[i] = p->head.asof;
            if (!c->owner[i]) c->owner[i] = 1, c->owned++;
        }
        if (c->video) CVPixelBufferRelease(c->video);
        c->video = CVPixelBufferRetain(image);
        c->video_new = c->show = true;
    }
    pthread_mutex_unlock(&c->mu);
}

static void ask_key(VeinClient *c) {
    uint64_t now = now_us();
    if (now - c->key_asked < 200000) return;
    c->key_asked = now;
    send_sealed(c, MSG_KEY, "", 0);
}

static void finish_picture(VeinClient *c, Shot *p) {
    size_t len = 0;
    for (uint32_t i = 0; i < p->parts; i++) {
        memmove(p->data + len, p->data + (size_t)i * PART_MAX, p->len[i]);
        len += p->len[i];
    }
    if (len < sizeof p->head) return;
    memcpy(&p->head, p->data, sizeof p->head);
    size_t at = sizeof p->head + p->head.mask;
    if (at > len) return;
    if (p->head.mask) {
        uint8_t *m = realloc(c->mask, p->head.mask);
        if (!m) return;
        memcpy(c->mask = m, p->data + sizeof p->head, c->mask_len = p->head.mask);
    }
    uint8_t *m = realloc(p->mask, c->mask_len ? c->mask_len : 1);
    if (!m) return;
    p->mask = m;
    if (c->mask) memcpy(p->mask, c->mask, p->mask_len = c->mask_len);
    p->pushed = now_us();
    if (!decoder_push(c->decoder, p->id, p->head.key, p->data + at, len - at)) ask_key(c);
}

static void on_video(VeinClient *c, const uint8_t *body, size_t n) {
    WireVideo w;
    if (n <= sizeof w || n - sizeof w > PART_MAX || !c->decoder) return;
    memcpy(&w, body, sizeof w);
    n -= sizeof w;
    if (!w.picture || !w.parts || w.part >= w.parts || w.picture < c->next_picture) return;
    if (w.picture - c->next_picture >= PICTURES / 2) {
        // Too far behind to catch up.
        ask_key(c);
        return;
    }
    Shot *p = &c->pic[w.picture % PICTURES];
    if (p->id != w.picture) {
        if (w.parts > p->cap) {
            free(p->data), free(p->len);
            p->cap = w.parts * 2u;
            p->data = malloc((size_t)p->cap * PART_MAX);
            p->len = malloc(p->cap * sizeof *p->len);
            if (!p->data || !p->len) {
                free(p->data), free(p->len);
                p->data = NULL, p->len = NULL, p->cap = 0, p->id = 0;
                return;
            }
        }
        p->id = w.picture, p->parts = w.parts, p->got = 0;
        memset(p->len, 0, w.parts * sizeof *p->len);
    }
    if (w.parts != p->parts || p->len[w.part]) return;
    memcpy(p->data + (size_t)w.part * PART_MAX, body + sizeof w, n);
    p->len[w.part] = (uint16_t)n;
    p->got++;
    if (p->got == p->parts && w.picture != c->next_picture) {
        // A key picture needs none before it.
        memcpy(&p->head, p->data, sizeof p->head);
        if (p->head.key) c->next_picture = w.picture;
    }
    // Each picture builds on the one before, so they go to the decoder in order.
    while ((p = &c->pic[c->next_picture % PICTURES])->id == c->next_picture && p->got == p->parts) {
        finish_picture(c, p);
        c->next_picture++;
    }
}

// Exact tiles take over from the video. `d` covers what the packet wrote.
static void release_tiles(VeinClient *c, vein_Dirty d, uint64_t number) {
    if (!c->owned) return;
    uint32_t cols = (c->width + 15) / 16;
    for (uint32_t y = d.y0 / 16; y < (d.y1 + 15) / 16; y++)
        for (uint32_t x = d.x0 / 16; x < (d.x1 + 15) / 16; x++) {
            size_t i = (size_t)y * cols + x;
            if (c->owner[i] && c->seen[i] == number && number > c->covers[i]) c->owner[i] = 0, c->owned--, c->owner_new = true;
        }
}

static void grow(vein_Dirty *a, vein_Dirty b) {
    if (!b.x1) return;
    if (!a->x1) {
        *a = b;
        return;
    }
    if (b.x0 < a->x0) a->x0 = b.x0;
    if (b.y0 < a->y0) a->y0 = b.y0;
    if (b.x1 > a->x1) a->x1 = b.x1;
    if (b.y1 > a->y1) a->y1 = b.y1;
}

static void on_packet(VeinClient *c, uint8_t *p, size_t len) {
    WireHead h;
    uint8_t iv[12] = {0}, *body = p + sizeof h;
    if (len < sizeof h + VEIN_TAG) return;
    memcpy(&h, p, sizeof h);
    if (h.session != c->session) return;
    size_t n = len - sizeof h - VEIN_TAG;
    memcpy(iv + 4, &h.number, 8);
    if (!vc_open(c->in, iv, p, sizeof h, body, n, body + n)) return;
    c->heard = now_us();
    atomic_fetch_add(&c->bytes, len);
    if (h.number < c->base || (h.number - c->base < SEEN_RING && c->got[h.number % SEEN_RING])) return;
    switch (h.type) {
    case MSG_VIDEO:
        on_video(c, body, n);
        break;
    case MSG_AUDIO:
        if (n == sizeof(WireAudio)) sound_put(&c->sound, (const WireAudio *)body, c->heard);
        break;
    case MSG_CLIP:
        on_clip(c, body, n);
        break;
    case MSG_CLIP_ACK:
        if (n != sizeof(WireClipAck)) break;
        pthread_mutex_lock(&c->clip_mu);
        clip_acked(&c->clip_out, (const WireClipAck *)body, c->heard);
        pthread_mutex_unlock(&c->clip_mu);
        break;
    case MSG_STATS:
        if (n != sizeof c->server) break;
        pthread_mutex_lock(&c->mu);
        memcpy(&c->server, body, n);
        c->server_new = true;
        pthread_mutex_unlock(&c->mu);
        break;
    case MSG_TILES: {
        // Not noted, so the server sends these tiles again after the mode arrives.
        if (!c->fb || h.number < c->mode_number) return;
        pthread_mutex_lock(&c->mu);
        vein_Dirty d = {0};
        vein_decode_packet(body, n, h.number, c->width, c->height, c->width * 4, c->fb, (size_t)c->width * 4 * c->height, c->seen, c->tiles, &d);
        release_tiles(c, d, h.number);
        grow(&c->dirty, d);
        pthread_mutex_unlock(&c->mu);
        break;
    }
    case MSG_FRAME: {
        note(c, h.number, h.age);
        // Whole means the server sent every change and nothing before this packet is missing.
        bool whole = n == sizeof(WireFrame) && ((WireFrame *)body)->complete && c->base == h.number + 1;
        // Show a partial frame only when whole ones are slow to come.
        pthread_mutex_lock(&c->mu);
        if (whole || now_us() - c->shown > 8000) c->shown = now_us(), c->show = true;
        else c->held = true;
        pthread_mutex_unlock(&c->mu);
        return;
    }
    case MSG_MODE:
        if (n == sizeof(WireMode)) on_mode(c, (WireMode *)body, h.number);
        break;
    case MSG_CURSOR:
        if (n == sizeof(WireCursor)) on_cursor(c, (WireCursor *)body);
        break;
    case MSG_INPUT_ACK:
        if (n == sizeof(WireInputAck)) on_input_ack(c, ((WireInputAck *)body)->next);
        break;
    }
    note(c, h.number, h.age);
}

static void receive_loop(VeinClient *c) {
    uint64_t acked = 0;
    while (!atomic_load(&c->quit)) {
        // One report per batch keeps the server's window moving.
        int k = 0, len[BATCH];
        for (; k < BATCH; k++) {
            len[k] = (int)recv(c->udp, c->buf + (size_t)k * MAX_PACKET, MAX_PACKET, k ? MSG_DONTWAIT : 0);
            if (len[k] <= 0) break;
        }
        for (int i = 0; i < k; i++) on_packet(c, c->buf + (size_t)i * MAX_PACKET, (size_t)len[i]);
        // An unreachable network fails at once instead of waiting.
        if (!k && errno != EAGAIN && errno != EWOULDBLOCK) usleep(5000);
        uint64_t now = now_us();
        if (k > 0 || now - acked > 100000) send_ack(c), acked = now;
        pthread_mutex_lock(&c->out_mu);
        bool resend = c->ev_head != c->ev_tail && now - c->ev_sent > 5000;
        pthread_mutex_unlock(&c->out_mu);
        if (resend) input_send(c);
        if (atomic_exchange(&c->key_wanted, false)) ask_key(c);
        clip_pump(c);
        if (now - c->heard > 5000000) {
            atomic_store(&c->state, VEIN_LOST);
            return;
        }
    }
}

// ---------------------------------------------------------------------------
// Connect

static void set_timeout(int fd, int ms) {
    struct timeval tv = {ms / 1000, ms % 1000 * 1000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
}

static int open_udp(const char *host, const char *port) {
    struct addrinfo hint = {.ai_socktype = SOCK_DGRAM}, *list;
    if (getaddrinfo(host, port, &hint, &list)) return -1;
    int fd = -1;
    for (struct addrinfo *a = list; a && fd < 0; a = a->ai_next) {
        fd = socket(a->ai_family, SOCK_DGRAM, 0);
        if (fd >= 0 && connect(fd, a->ai_addr, a->ai_addrlen)) close(fd), fd = -1;
    }
    freeaddrinfo(list);
    if (fd < 0) return -1;
    // iOS shuts sockets down without Local Network permission and in the background. Sending then must fail, not kill the app.
    int on = 1;
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof on);
    for (int big = 8 << 20; big >= 1 << 18 && setsockopt(fd, SOL_SOCKET, SO_RCVBUF, &big, sizeof big); big /= 2) {}
    set_timeout(fd, 250);
    return fd;
}

static void hello_mac(const WireHello *h, const uint8_t psk[32], uint8_t out[32]) {
    uint8_t m[128];
    memcpy(m, "vein hello", 10);
    memcpy(m + 10, h, offsetof(WireHello, mac));
    vc_hmac(psk, m, 10 + offsetof(WireHello, mac), out);
}

static void welcome_mac(const WireWelcome *w, const uint8_t client_pub[32], const uint8_t psk[32], uint8_t out[32]) {
    uint8_t m[128];
    memcpy(m, "vein welcome", 12);
    memcpy(m + 12, w, offsetof(WireWelcome, mac));
    memcpy(m + 12 + offsetof(WireWelcome, mac), client_pub, 32);
    vc_hmac(psk, m, 44 + offsetof(WireWelcome, mac), out);
}

static bool dial(VeinClient *c) {
    WireHello h = {.type = MSG_HELLO, .version = VEIN_VERSION, .mtu = MTU};
    uint8_t secret[32], mac[32], keys[64];
    vc_keypair(secret, h.pub);
    hello_mac(&h, c->psk, h.mac);
    uint64_t start = now_us(), opened = 0;
    // Long enough to answer the Local Network question the first time.
    while (!atomic_load(&c->quit) && now_us() - start < 20000000) {
        if (c->udp < 0 || now_us() - opened > 2000000) {
            if (c->udp >= 0) close(c->udp);
            c->udp = open_udp(c->host, c->port);
            opened = now_us();
        }
        if (c->udp < 0) {
            usleep(250000);
            continue;
        }
        if (send(c->udp, &h, sizeof h, 0) < 0) {
            // A socket that was shut down never works again.
            if (errno == EPIPE) close(c->udp), c->udp = -1;
            usleep(200000);
            continue;
        }
        WireWelcome w;
        ssize_t n = recv(c->udp, &w, sizeof w, 0);
        if (n < 0 && errno != EAGAIN) usleep(200000);
        if (n != sizeof w || w.type != MSG_WELCOME || w.version != VEIN_VERSION) continue;
        welcome_mac(&w, h.pub, c->psk, mac);
        if (!vc_equal(mac, w.mac, 32) || !vc_derive(secret, w.pub, c->psk, h.pub, w.pub, keys)) continue;
        c->session = w.session;
        c->in = vc_key_new(keys + 32);
        pthread_mutex_lock(&c->out_mu);
        c->out = vc_key_new(keys);
        c->out_number = 1;
        pthread_mutex_unlock(&c->out_mu);
        c->base = 1;
        c->heard = now_us();
        // READY is what opens the session, so do not depend on one packet.
        WireReady ready = {CAP_STATS | (c->decoder ? CAP_VIDEO : 0) | c->caps};
        for (int k = 0; k < 3; k++) send_sealed(c, MSG_READY, &ready, sizeof ready);
        set_timeout(c->udp, 5);
        memset_s(secret, sizeof secret, 0, sizeof secret);
        memset_s(keys, sizeof keys, 0, sizeof keys);
        return true;
    }
    return false;
}

static void *run(void *arg) {
    VeinClient *c = arg;
    pthread_setname_np("vein");
    pthread_set_qos_class_self_np(QOS_CLASS_USER_INTERACTIVE, 0);
    blood_thread_enter();
    c->decoder = decoder_new(on_image, c);
    c->next_picture = 1;
    if (dial(c)) {
        atomic_store(&c->state, VEIN_CONNECTED);
        receive_loop(c);
        for (int i = 0; i < 3; i++) send_sealed(c, MSG_BYE, "", 0);
    } else {
        atomic_store(&c->state, VEIN_FAILED);
    }
    decoder_free(c->decoder);
    blood_thread_leave();
    // The app may still draw the last frame. It says when it is done.
    while (!atomic_load(&c->quit)) usleep(20000);
    if (c->udp >= 0) close(c->udp);
    if (c->out) vc_key_free(c->out);
    if (c->in) vc_key_free(c->in);
    if (c->video) CVPixelBufferRelease(c->video);
    for (int i = 0; i < PICTURES; i++) free(c->pic[i].data), free(c->pic[i].len), free(c->pic[i].mask);
    free(c->mask);
    clip_stop(&c->clip_out);
    free(c->clip_in.data), free(c->clip_got.data);
    pthread_mutex_destroy(&c->clip_mu);
    free(c->fb), free(c->seen), free(c->covers), free(c->owner);
    pthread_mutex_destroy(&c->mu), pthread_mutex_destroy(&c->out_mu);
    memset_s(c->psk, sizeof c->psk, 0, sizeof c->psk);
    free(c);
    return NULL;
}

VeinClient *vein_open(const char *host, uint16_t port, const uint8_t key[32], bool sound, bool clipboard) {
    VeinClient *c = calloc(1, sizeof *c);
    if (!c) return NULL;
    snprintf(c->host, sizeof c->host, "%s", host);
    snprintf(c->port, sizeof c->port, "%u", port);
    memcpy(c->psk, key, 32);
    c->udp = -1;
    c->caps = (sound ? CAP_AUDIO : 0) | (clipboard ? CAP_CLIP : 0);
    sound_init(&c->sound);
    pthread_mutex_init(&c->clip_mu, NULL);
    pthread_mutex_init(&c->mu, NULL);
    pthread_mutex_init(&c->out_mu, NULL);
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setstacksize(&a, 1 << 20);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    int bad = pthread_create(&t, &a, run, c);
    pthread_attr_destroy(&a);
    if (bad) free(c), c = NULL;
    return c;
}

void vein_close(VeinClient *c) { atomic_store(&c->quit, true); }
VeinState vein_state(VeinClient *c) { return (VeinState)atomic_load(&c->state); }
VeinStats vein_stats(VeinClient *c) {
    pthread_mutex_lock(&c->mu);
    WireStats w = c->server;
    bool have = c->server_new;
    pthread_mutex_unlock(&c->mu);
    os_unfair_lock_lock(&c->sound.mu);
    uint32_t ms = c->sound.playing ? (uint32_t)(c->sound.level / 48) : 0, stalls = (uint32_t)c->sound.stalls;
    os_unfair_lock_unlock(&c->sound.mu);
    return (VeinStats){.sound_ms = ms, .stalls = stalls, .input_us = atomic_load(&c->input_us), .decode_us = atomic_load(&c->decode_us), .bytes = atomic_load(&c->bytes), .server = have,
                       .now_us = w.now_us, .guest_frames = w.flushes, .sent = w.bytes, .tile_bytes = w.tile_bytes, .video_bytes = w.video_bytes, .tiles = w.tiles,
                       .video_tiles = w.video_tiles, .pictures = w.pictures, .packets = w.packets, .lost = w.lost, .rtt_us = w.rtt_us, .min_rtt_us = w.min_rtt_us,
                       .video_rate = w.video_rate, .encode_us = w.video_us, .video_now = w.mask, .lossy_now = w.lossy, .total_tiles = w.total};
}

bool vein_frame_begin(VeinClient *c, VeinFrame *f) {
    pthread_mutex_lock(&c->mu);
    vein_Dirty d = c->dirty;
    if (d.x1 > c->width) d.x1 = c->width;
    if (d.y1 > c->height) d.y1 = c->height;
    // The whole one may never come, when this was the last.
    if (c->held && now_us() - c->shown > 8000) c->shown = now_us(), c->show = true;
    if (c->show) c->held = false;
    bool tiles = d.x0 < d.x1 && d.y0 < d.y1;
    if (!c->show || !c->fb || !(tiles || c->video_new || c->owner_new)) {
        pthread_mutex_unlock(&c->mu);
        return false;
    }
    if (!tiles) d = (vein_Dirty){0};
    *f = (VeinFrame){c->fb, c->width, c->height, d.x0, d.y0, d.x1, d.y1, c->owner, (c->width + 15) / 16, (c->height + 15) / 16, c->owned, c->owned ? c->video : NULL};
    c->dirty = (vein_Dirty){0};
    c->show = c->video_new = c->owner_new = false;
    return true;
}

void vein_frame_end(VeinClient *c) { pthread_mutex_unlock(&c->mu); }

bool vein_cursor(VeinClient *c, uint8_t *bgra, int *hot_x, int *hot_y, bool *visible) {
    pthread_mutex_lock(&c->mu);
    bool fresh = c->cursor_new;
    if (fresh) {
        memcpy(bgra, c->cursor, CURSOR_BYTES);
        *hot_x = c->hot_x, *hot_y = c->hot_y, *visible = c->cursor_on;
        c->cursor_new = false;
    }
    pthread_mutex_unlock(&c->mu);
    return fresh;
}

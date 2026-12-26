// The Vein server. See server.h.
//
// Threads: `encoder` owns frame passes, workers help it with large frames, `video` compresses pictures,
// `rx` reads the socket. `mu` guards everything in `S` that is not atomic.
// Lock order: mu, then whatever the source locks in its callbacks.
#include "server.h"
#include <inttypes.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "clip.h"
#include "nv12.h"
#include "plat.h"
#include "seal.h"
#include "vein_core.h"
#include "videnc.h"
#undef near // a leftover in windows.h

#define TILE 16
#define MAX_DIM SERVER_MAX_DIM
#define MAX_ROWS (MAX_DIM / TILE)
#define MAX_COLS (MAX_DIM / TILE)
#define MAX_WORKERS 16
#define MAX_PACKET 9200
#define RECORD_MAX 771
#define CHUNK_ROWS 4
#define BATCH 64
#define RING 65536

#define VIDEO_KEEP 32    // pictures kept for resending
#define VIDEO_OPEN 8     // pictures on their way before the next one waits
#define VIDEO_START 256  // moving photo tiles that turn the video on
#define VIDEO_HOT 4      // changes in a row that make a tile moving
#define VIDEO_ANY 1500   // moving tiles of any kind, when the link cannot carry them exactly

#define ST_FORCE 1
#define ST_LOSSY 2

typedef struct {
    _Atomic uint8_t state;
    uint16_t size;
    uint32_t sent_us;         // just before the send
    _Atomic uint32_t gone_us; // just after it, valid once `gone`
    _Atomic uint8_t gone;
} Pkt;
enum { PKT_NONE, PKT_SENT, PKT_DONE };

typedef struct {
    bool active;
    uint32_t id, epoch;
    struct sockaddr_storage peer;
    socklen_t peer_len;
    SessionKeys keys;
    uint32_t payload;
    uint32_t mode_acked, cursor_acked;
    uint32_t input_next;
    uint64_t heard_us;
    uint64_t rx_top, rx_seen;
    uint32_t caps;
} Session;

typedef struct {
    uint32_t id;
    uint8_t *data;
    size_t len, cap;
    uint32_t parts, left; // left: parts not yet acknowledged
} Picture;

// What a packet number carried, when it was video.
typedef struct {
    uint32_t picture;
    uint16_t part;
} VideoRef;

typedef struct {
    Sealer sealer;
    uint32_t epoch;
    uint8_t *wire;
    uint8_t *out;
    size_t out_len;
    uint32_t *ends;
    size_t ends_len;
} Tx;

typedef struct {
    const uint8_t *cur;
    uint32_t stride, width, height, cols, rows;
    uint16_t x0[MAX_ROWS], x1[MAX_ROWS];
    uint16_t first[MAX_ROWS], count[MAX_ROWS];
    uint32_t chunks;
    uint64_t deadline;
    bool lossy;
    bool watch, video; // look for motion, draw on the canvas
    uint32_t ms;
    Session session;
    _Atomic uint32_t next, left, packets;
    _Atomic bool cut;
} Pass;

static struct {
    ServerConfig cfg;
    _Atomic bool closed;
    int workers;
    Sock udp;

    pthread_mutex_t mu;
    pthread_cond_t wake;
    pthread_cond_t idle;

    struct {
        const uint8_t *px;
        uint32_t w, h, stride;
    } scan;
    bool busy;

    // Damage by tile row, as a half-open tile span.
    uint16_t dx0[MAX_ROWS], dx1[MAX_ROWS];
    bool damaged;
    uint64_t flush_us;

    // Tile state, resized with the mode. Owned by the encoder while `busy`.
    uint32_t mode_id, mode_w, mode_h, mode_stride;
    uint8_t *prev, *state;
    uint32_t *sent;
    uint64_t *carrier;
    size_t tiles;
    uint32_t next_row;

    Session ses;
    uint32_t cursor_id;
    uint16_t hot_x, hot_y;
    bool cursor_on;
    uint8_t cursor[CURSOR_BYTES];

    _Atomic uint64_t number;
    Pkt *ring;
    _Atomic uint64_t floor, largest;
    _Atomic int64_t inflight;
    _Atomic uint32_t cwnd;
    // Set when a pass had to wait for the window.
    _Atomic bool limited;
    // Latest send time among acknowledged packets.
    uint32_t rack_us;
    uint32_t ssthresh, srtt_us, min_rtt_us;
    uint64_t min_rtt_at, cut_at, probed_at;
    bool blocked;
    bool waited;
    // Automatic lossy mode: tried when a full window holds motion under 60 passes/s, and kept
    // only if it makes passes at least a fifth faster.
    struct {
        bool on, judged;
        uint32_t slow, gap_us, lossless_us, passes;
        uint64_t last, since, hold;
    } soft;

    // Workers.
    Pass pass;
    pthread_mutex_t pool_mu;
    pthread_cond_t pool_go, pool_done;
    uint32_t pool_epoch;
    Tx tx[MAX_WORKERS + 5];

    // Video for tiles that keep moving. The encoder thread picks the tiles and draws them on
    // `canvas`. The video thread compresses it. Guarded by mu, except the tile arrays during a pass.
    struct {
        uint32_t cap; // bits per second
        VideoEnc *enc;
        uint32_t cw, ch;
        uint8_t *canvas;
        // Per tile. mask: shown by video. near: beside one. fresh: draw even if unchanged.
        uint8_t *mask, *near, *fresh, *act, *photo;
        uint32_t *last; // time of the last change, ms
        uint32_t *mark; // what the tile looked like at the last look
        uint16_t *still; // ms since a change within two tiles of it, up to 65535
        uint64_t drawn; // guest frames at the last look
        uint32_t count, moving;
        bool all;
        uint64_t looked;

        bool full; // canvas waits for the video thread
        bool busy, key;
        _Atomic bool touched;
        uint8_t *bits, *bits_sent;
        size_t bits_len;
        uint64_t asof, taken, gap_us;
        uint32_t shown;
        pthread_cond_t go, done;

        Picture pic[VIDEO_KEEP];
        uint32_t next, open;
        VideoRef *ref;
        uint32_t rate, bad;
        uint64_t rate_at, rate_lost, rate_number;
        uint32_t encode_us;
    } vid;

    struct {
        ClipOut out; // to the client
        ClipIn in;   // from the client
        bool sent;   // the client has sent one in this session
    } clip;
    struct {
        _Atomic uint64_t flushes, passes, frames, packets, bytes, lost, encode_us;
        _Atomic uint64_t tile_bytes, video_bytes, tiles, video_tiles, pictures;
    } st;
} S;

// A handshake that waits for READY.
static Session pending;

enum { TX_ENCODER = MAX_WORKERS, TX_SOURCE, TX_RX, TX_VIDEO, TX_SOUND };

void server_say(const char *f, ...) {
    va_list a;
    va_start(a, f);
    fputs("vein: ", stderr);
    vfprintf(stderr, f, a);
    fputc('\n', stderr);
    va_end(a);
}

static void *must(void *p) {
    if (!p) abort();
    return p;
}

// ---------------------------------------------------------------------------
// Sending

static void tx_key(Tx *t, const Session *s) {
    if (t->epoch == s->epoch && t->sealer.ctx) return;
    sealer_init(&t->sealer, s->keys.s2c, true);
    t->epoch = s->epoch;
}

static WireHead head_for(const Session *s, uint8_t type, uint64_t number) {
    uint64_t age = number - atomic_load(&S.floor);
    return (WireHead){type, VEIN_VERSION, (uint16_t)(age > 65535 ? 65535 : age), s->id, number};
}

static void track(uint64_t number, size_t size, VideoRef ref) {
    S.vid.ref[number % RING] = ref;
    Pkt *p = &S.ring[number % RING];
    p->size = (uint16_t)size;
    p->sent_us = (uint32_t)now_us();
    atomic_store(&p->gone, 0);
    atomic_fetch_add(&S.inflight, (int64_t)size);
    atomic_store(&p->state, PKT_SENT);
}

// Sends packets that are tracked, numbered from `base`.
static void send_tracked(const Session *s, uint64_t base, const Datagram *v, uint32_t n) {
    plat_send(S.udp, &s->peer, s->peer_len, v, n);
    uint32_t now = (uint32_t)now_us();
    for (uint32_t i = 0; i < n; i++) {
        Pkt *p = &S.ring[(base + i) % RING];
        atomic_store_explicit(&p->gone_us, now, memory_order_relaxed);
        atomic_store_explicit(&p->gone, 1, memory_order_release);
    }
}

// Sends one sealed control message.
static void send_msg(Tx *t, const Session *s, uint8_t type, const void *body, size_t len) {
    uint8_t buf[2048];
    tx_key(t, s);
    uint64_t number = atomic_fetch_add(&S.number, 1);
    WireHead h = head_for(s, type, number);
    size_t n = seal(&t->sealer, &h, body, len, buf);
    track(number, n, (VideoRef){0});
    send_tracked(s, number, &(Datagram){buf, n}, 1);
    atomic_fetch_add(&S.st.bytes, n);
}

// Seals and sends the packets of one chunk. `ends` are offsets in `t->out`.
static void send_tiles(Tx *t, const Session *s, uint64_t base, uint32_t count) {
    Datagram v[BATCH];
    tx_key(t, s);
    uint32_t from = 0;
    for (uint32_t i = 0; i < count;) {
        uint32_t k = 0;
        for (; k < BATCH && i < count; k++, i++) {
            uint8_t *w = t->wire + (size_t)k * MAX_PACKET;
            WireHead h = head_for(s, MSG_TILES, base + i);
            size_t n = seal(&t->sealer, &h, t->out + from, t->ends[i] - from, w);
            from = t->ends[i];
            v[k] = (Datagram){w, n};
            atomic_fetch_add_explicit(&S.st.bytes, n, memory_order_relaxed);
        }
        // Stamp just before the send, because loss detection compares send times.
        for (uint32_t j = 0; j < k; j++) {
            track(base + i - k + j, v[j].len, (VideoRef){0});
            atomic_fetch_add_explicit(&S.st.tile_bytes, v[j].len, memory_order_relaxed);
        }
        send_tracked(s, base + i - k, v, k);
    }
    atomic_fetch_add_explicit(&S.st.packets, count, memory_order_relaxed);
}

static size_t part_size(const Session *s) { return s->payload - sizeof(WireVideo); }

// Sends parts of a picture. Resending gives a part a new number.
static void send_parts(Tx *t, const Session *s, const Picture *pic, uint32_t from, uint32_t count) {
    Datagram v[BATCH];
    uint8_t body[MAX_PACKET];
    size_t room = part_size(s);
    tx_key(t, s);
    while (count) {
        uint32_t k = count < BATCH ? count : BATCH;
        uint64_t base = atomic_fetch_add(&S.number, k);
        for (uint32_t i = 0; i < k; i++) {
            size_t at = (from + i) * room, n = pic->len - at < room ? pic->len - at : room;
            WireVideo w = {pic->id, (uint16_t)(from + i), (uint16_t)pic->parts};
            memcpy(body, &w, sizeof w);
            memcpy(body + sizeof w, pic->data + at, n);
            WireHead h = head_for(s, MSG_VIDEO, base + i);
            uint8_t *to = t->wire + (size_t)i * MAX_PACKET;
            v[i] = (Datagram){to, seal(&t->sealer, &h, body, sizeof w + n, to)};
        }
        for (uint32_t i = 0; i < k; i++) {
            track(base + i, v[i].len, (VideoRef){pic->id, (uint16_t)(from + i)});
            atomic_fetch_add_explicit(&S.st.bytes, v[i].len, memory_order_relaxed);
            atomic_fetch_add_explicit(&S.st.video_bytes, v[i].len, memory_order_relaxed);
        }
        send_tracked(s, base, v, k);
        atomic_fetch_add_explicit(&S.st.packets, k, memory_order_relaxed);
        from += k, count -= k;
    }
}

// Called with mu held.
static Picture *picture_of(VideoRef r) {
    Picture *p = r.picture ? &S.vid.pic[r.picture % VIDEO_KEEP] : NULL;
    return p && p->id == r.picture && p->left ? p : NULL;
}

static void send_stats(Tx *t, const Session *s, uint64_t now) {
    WireStats w = {.now_us = now, .flushes = S.st.flushes, .bytes = S.st.bytes, .tile_bytes = S.st.tile_bytes, .video_bytes = S.st.video_bytes,
                   .tiles = S.st.tiles, .video_tiles = S.st.video_tiles, .pictures = S.st.pictures, .packets = atomic_load(&S.number), .lost = S.st.lost,
                   .rtt_us = S.srtt_us, .min_rtt_us = S.min_rtt_us, .window = atomic_load(&S.cwnd), .video_rate = S.vid.enc ? S.vid.rate : 0,
                   .video_us = S.vid.encode_us, .mask = S.vid.count, .total = (uint32_t)S.tiles};
    for (size_t i = 0; i < S.tiles; i++) w.lossy += (S.state[i] & ST_LOSSY) != 0;
    send_msg(t, s, MSG_STATS, &w, sizeof w);
}

static void send_mode(Tx *t, const Session *s) {
    WireMode m = {S.mode_id, (uint16_t)S.mode_w, (uint16_t)S.mode_h, S.cfg.hz * 1000};
    send_msg(t, s, MSG_MODE, &m, sizeof m);
}

static void send_cursor(Tx *t, const Session *s) {
    WireCursor c = {S.cursor_id, S.hot_x, S.hot_y, 0, S.cursor_on, {0}};
    for (uint32_t off = 0; off < CURSOR_BYTES; off += CURSOR_CHUNK) {
        c.offset = (uint16_t)off;
        memcpy(c.bgra, S.cursor + off, CURSOR_CHUNK);
        send_msg(t, s, MSG_CURSOR, &c, sizeof c);
        if (!S.cursor_on) break;
    }
}

// ---------------------------------------------------------------------------
// Sound and clipboard

void server_sound(const int16_t *pcm, uint32_t flags) {
    static WireAudio past[2];
    static uint32_t number, quiet;
    static bool silent = true;
    WireAudio w = {.flags = flags};
    bool sound = false;
    if (pcm) {
        memcpy(w.pcm, pcm, sizeof w.pcm);
        for (size_t i = 0; i < AUDIO_FRAMES * 2 && !sound; i++) sound = pcm[i] != 0;
    }
    quiet = sound ? 0 : quiet + 1;
    // Many programs play silence for hours. After 200 ms of it, stop sending.
    if (quiet >= 40) w.flags = AUDIO_END;
    if (silent && !sound) return;
    silent = w.flags & AUDIO_END;
    w.number = ++number;
    pthread_mutex_lock(&S.mu);
    if (S.ses.active && (S.ses.caps & CAP_AUDIO)) {
        Tx *t = &S.tx[TX_SOUND];
        send_msg(t, &S.ses, MSG_AUDIO, &w, sizeof w);
        // Once more, late enough that one bad moment on the link does not take both.
        if (past[number % 2].number) send_msg(t, &S.ses, MSG_AUDIO, &past[number % 2], sizeof w);
        if (silent) {
            send_msg(t, &S.ses, MSG_AUDIO, &past[(number + 1) % 2], sizeof w);
            send_msg(t, &S.ses, MSG_AUDIO, &w, sizeof w);
        }
    }
    pthread_mutex_unlock(&S.mu);
    past[number % 2] = w;
}

// Called with mu held.
static void clip_pump(Tx *t, uint64_t now) {
    uint8_t p[sizeof(WireClip) + CLIP_PART];
    for (size_t n; (n = clip_next(&S.clip.out, p, now));) send_msg(t, &S.ses, MSG_CLIP, p, n);
}

void server_clip(uint32_t kind, const uint8_t *data, uint32_t len) {
    if (!S.ses.active || !(S.ses.caps & CAP_CLIP) || !len || len > CLIP_MAX) return;
    uint8_t *d = must(malloc(len));
    memcpy(d, data, len);
    clip_offer(&S.clip.out, kind, d, len, now_us());
    clip_pump(&S.tx[TX_SOURCE], now_us());
    pthread_cond_signal(&S.wake);
}

const uint8_t *server_clip_last(uint32_t *kind, uint32_t *len) {
    if (!S.clip.sent || !S.clip.in.data || S.clip.in.next != S.clip.in.len) return NULL;
    *kind = S.clip.in.kind, *len = S.clip.in.len;
    return S.clip.in.data;
}

// A part from the client. Called with mu held.
static void on_clip(const uint8_t *body, size_t n) {
    WireClipAck a;
    bool whole = clip_take(&S.clip.in, body, n, &a);
    if (a.id) send_msg(&S.tx[TX_RX], &S.ses, MSG_CLIP_ACK, &a, sizeof a);
    if (!whole || S.clip.in.kind < CLIP_TEXT || S.clip.in.kind > CLIP_PNG) return;
    S.clip.sent = true;
    if (!S.cfg.clip) return;
    uint8_t *d = must(malloc(S.clip.in.len));
    memcpy(d, S.clip.in.data, S.clip.in.len);
    S.cfg.clip(S.clip.in.kind, d, S.clip.in.len);
}

// ---------------------------------------------------------------------------
// Loss and congestion

static void ack_one(uint64_t n, uint64_t *acked) {
    Pkt *p = &S.ring[n % RING];
    uint8_t was = PKT_SENT;
    if (atomic_compare_exchange_strong(&p->state, &was, PKT_DONE)) {
        atomic_fetch_sub(&S.inflight, p->size);
        *acked += p->size;
        Picture *pic = picture_of(S.vid.ref[n % RING]);
        if (pic && !--pic->left) {
            S.vid.open--;
            pthread_cond_signal(&S.vid.go);
        }
        if ((int32_t)(p->sent_us - S.rack_us) > 0) S.rack_us = p->sent_us;
    }
}

// Called with mu held.
static void on_ack(const WireAck *a, uint64_t now) {
    uint64_t top = atomic_load(&S.number), floor = atomic_load(&S.floor), acked = 0;
    if (a->largest >= top || a->base > a->largest + 1 || a->words > ACK_WORDS) return;
    if (a->largest > atomic_load(&S.largest)) {
        Pkt *p = &S.ring[a->largest % RING];
        if (atomic_load(&p->state) == PKT_SENT) {
            uint32_t rtt = (uint32_t)now - p->sent_us;
            S.srtt_us = S.srtt_us ? (S.srtt_us * 7 + rtt) / 8 : rtt;
            if (rtt < S.min_rtt_us || now - S.min_rtt_at > 10000000) S.min_rtt_us = rtt, S.min_rtt_at = now;
        }
        atomic_store(&S.largest, a->largest);
    }
    for (uint64_t n = floor; n < a->base; n++) ack_one(n, &acked);
    for (uint32_t w = 0; w < a->words; w++)
        for (uint64_t bits = a->bits[w]; bits; bits &= bits - 1) {
            uint64_t n = a->base + w * 64ull + (uint64_t)__builtin_ctzll(bits);
            if (n >= floor && n <= a->largest) ack_one(n, &acked);
        }
    uint32_t cwnd = atomic_load(&S.cwnd);
    if (S.srtt_us > S.min_rtt_us + 4000 && now - S.cut_at > S.srtt_us) {
        // A standing queue adds latency without adding throughput.
        cwnd = cwnd / 10 * 9;
        S.ssthresh = cwnd;
        S.cut_at = now;
    } else if (S.blocked || atomic_load(&S.limited)) {
        cwnd += cwnd < S.ssthresh ? (uint32_t)acked : (uint32_t)(acked * 65536 / cwnd);
    }
    atomic_store(&S.cwnd, cwnd < 65536 ? 65536 : cwnd > (32u << 20) ? (32u << 20) : cwnd);
    S.ses.mode_acked = a->mode_id;
    S.ses.cursor_acked = a->cursor_id;
}

// Turns lost packets into forced tiles. Called with mu held and the encoder idle.
static void find_losses(uint64_t now) {
    uint64_t top = atomic_load(&S.number), n = atomic_load(&S.floor);
    // Packets are numbered by several threads, so order says nothing. A packet is lost when one whose
    // send began this long after its own send ended has arrived.
    const int32_t reorder = 600;
    // Silence is not loss: Wi-Fi radios pause for up to 100 ms and then deliver everything. So ask
    // with a small packet. Its answer proves older packets lost; without one, wait.
    const uint32_t give_up = 300000, quiet = S.srtt_us * 2 > 8000 ? S.srtt_us * 2 : 8000;
    uint32_t oldest = 0;
    bool contiguous = true;
    uint64_t lost = 0, group = n;
    uint32_t count = 0;
    static VideoRef again[RING];
    uint32_t again_n = 0;
    for (; n < top; n++) {
        if (n - group == 64) {
            if (lost && S.tiles) vein_mark_lost(S.carrier, S.tiles, group, lost, S.state, S.tiles);
            group = n;
            lost = 0;
        }
        Pkt *p = &S.ring[n % RING];
        uint8_t st = atomic_load(&p->state);
        if (st == PKT_SENT) {
            uint32_t age = (uint32_t)now - p->sent_us;
            if ((int32_t)age > (int32_t)oldest) oldest = age;
            if ((atomic_load(&p->gone) && (int32_t)(S.rack_us - atomic_load(&p->gone_us)) > reorder) || age > give_up) {
                uint8_t was = PKT_SENT;
                if (atomic_compare_exchange_strong(&p->state, &was, PKT_DONE)) {
                    atomic_fetch_sub(&S.inflight, p->size);
                    VideoRef ref = S.vid.ref[n % RING];
                    if (!ref.picture) lost |= 1ull << (n - group);
                    else if (picture_of(ref) && again_n < RING) again[again_n++] = ref;
                    count++;
                }
            } else {
                contiguous = false;
            }
        } else if (st == PKT_NONE) {
            contiguous = false;
        }
        if (contiguous) {
            atomic_store(&p->state, PKT_NONE);
            atomic_store(&S.floor, n + 1);
        }
    }
    if (lost && S.tiles) vein_mark_lost(S.carrier, S.tiles, group, lost, S.state, S.tiles);
    if (oldest > quiet && now - S.probed_at > quiet) {
        WireInputAck a = {S.ses.input_next};
        send_msg(&S.tx[TX_ENCODER], &S.ses, MSG_INPUT_ACK, &a, sizeof a);
        S.probed_at = now;
    }
    // Every picture builds on the one before, so its parts must arrive: send them again.
    for (uint32_t i = 0; i < again_n; i++) send_parts(&S.tx[TX_ENCODER], &S.ses, picture_of(again[i]), again[i].part, 1);
    if (count) {
        atomic_fetch_add(&S.st.lost, count);
        if (now - S.cut_at > S.srtt_us) {
            uint32_t c = atomic_load(&S.cwnd) / 10 * 7;
            atomic_store(&S.cwnd, c < 65536 ? 65536 : c);
            S.ssthresh = c;
            S.cut_at = now;
        }
    }
}

// ---------------------------------------------------------------------------
// Frame passes

static void damage_rows(uint32_t r0, uint32_t r1, uint16_t x0, uint16_t x1) {
    for (uint32_t r = r0; r < r1; r++) {
        if (S.dx1[r] == 0) S.dx0[r] = x0, S.dx1[r] = x1;
        if (x0 < S.dx0[r]) S.dx0[r] = x0;
        if (x1 > S.dx1[r]) S.dx1[r] = x1;
    }
    S.damaged = true;
}

static uint32_t tile_w(const Pass *p, uint32_t c) { return p->width - c * TILE < TILE ? p->width - c * TILE : TILE; }
static uint32_t tile_h(const Pass *p, uint32_t r) { return p->height - r * TILE < TILE ? p->height - r * TILE : TILE; }

// Takes the new pixels of video tiles, so the tile encoder finds nothing to do there.
static void video_take(Pass *p, uint32_t r0, uint32_t n) {
    for (uint32_t r = r0; r < r0 + n; r++)
        for (uint32_t c = p->x0[r]; c < p->x1[r]; c++) {
            size_t i = (size_t)r * p->cols + c, at = (size_t)r * TILE * p->stride + c * TILE * 4;
            if (!S.vid.mask[i] || !tile_take(p->cur + at, S.prev + at, p->stride, tile_w(p, c), tile_h(p, r))) continue;
            S.vid.last[i] = p->ms;
            S.vid.fresh[i] = 1;
        }
    for (size_t i = (size_t)r0 * p->cols; i < (size_t)(r0 + n) * p->cols; i++)
        if (S.vid.mask[i]) S.state[i] = 0;
}

// Draws changed video tiles, and their neighbours, on the canvas.
static void video_draw(const Pass *p, uint32_t r0, uint32_t n) {
    bool any = false;
    for (uint32_t r = r0; r < r0 + n; r++)
        for (uint32_t c = 0; c < p->cols; c++) {
            size_t i = (size_t)r * p->cols + c;
            if (!S.vid.fresh[i] || !(S.vid.mask[i] || S.vid.near[i])) continue;
            uint8_t *y = S.vid.canvas + (size_t)r * TILE * S.vid.cw + c * TILE, *uv = S.vid.canvas + (size_t)S.vid.cw * S.vid.ch + (size_t)r * TILE / 2 * S.vid.cw + c * TILE;
            tile_nv12(S.prev + (size_t)r * TILE * p->stride + c * TILE * 4, p->stride, tile_w(p, c), tile_h(p, r), y, uv, S.vid.cw);
            S.vid.fresh[i] = 0;
            any |= S.vid.mask[i];
        }
    if (any) atomic_store(&S.vid.touched, true);
}

static void encode_tiles(Pass *p, uint32_t c, Tx *t);

static void encode_chunk(Pass *p, uint32_t c, Tx *t) {
    uint32_t r0 = p->first[c], n = p->count[c];
    if (p->video) video_take(p, r0, n);
    encode_tiles(p, c, t);
    if (p->video) video_draw(p, r0, n);
}

static void encode_tiles(Pass *p, uint32_t c, Tx *t) {
    uint32_t r0 = p->first[c], n = p->count[c];
    // Wait for room so the frame goes out whole, but not past the point where it is stale.
    bool room = true;
    while (atomic_load(&S.inflight) > (int64_t)atomic_load(&S.cwnd) && (room = now_us() < p->deadline)) {
        atomic_store(&S.limited, true);
        plat_nap(50);
    }
    if (!room) {
        // Out of window: keep the damage for the next pass, which will use newer pixels.
        pthread_mutex_lock(&S.mu);
        for (uint32_t r = r0; r < r0 + n; r++)
            if (p->x1[r]) damage_rows(r, r + 1, p->x0[r], p->x1[r]);
        S.next_row = r0;
        pthread_mutex_unlock(&S.mu);
        atomic_store(&p->cut, true);
        return;
    }
    uint32_t y = r0 * TILE, h = p->height - y < n * TILE ? p->height - y : n * TILE;
    size_t tile0 = (size_t)r0 * p->cols, tiles = (size_t)n * p->cols;
    uint32_t x0 = p->cols, x1 = 0, y0 = n, y1 = 0;
    for (uint32_t r = 0; r < n; r++)
        if (p->x1[r0 + r]) {
            if (p->x0[r0 + r] < x0) x0 = p->x0[r0 + r];
            if (p->x1[r0 + r] > x1) x1 = p->x1[r0 + r];
            if (r < y0) y0 = r;
            y1 = r + 1;
        }
    vein_Band b = {p->width, h, p->stride, (uint32_t)tile0, x0, y0, x1, y1, p->session.payload, p->lossy};
    size_t len = (size_t)(h - 1) * p->stride + p->width * 4ull;
    uint32_t *sent = S.sent + tile0;
    memset(sent, 0, tiles * sizeof *sent);
    uint32_t k = vein_encode_band(&b, p->cur + (size_t)y * p->stride, len, S.prev + (size_t)y * p->stride, len, S.state + tile0, tiles, sent, tiles,
                                  t->out, t->out_len, t->ends, t->ends_len);
    if (!k) {
        if (blood_last_trap_code()) server_say("encoder trap: %s", blood_last_trap_msg());
        return;
    }
    uint64_t base = atomic_fetch_add(&S.number, k), count = 0;
    for (size_t i = 0; i < tiles; i++)
        if (sent[i]) S.carrier[tile0 + i] = base + sent[i] - 1, count++;
    atomic_fetch_add_explicit(&S.st.tiles, count, memory_order_relaxed);
    if (p->watch)
        for (size_t i = 0; i < tiles; i++) S.vid.fresh[tile0 + i] |= sent[i] != 0;
    send_tiles(t, &p->session, base, k);
    atomic_fetch_add(&p->packets, k);
}

static void run_chunks(Pass *p, Tx *t) {
    uint32_t c;
    while ((c = atomic_fetch_add(&p->next, 1)) < p->chunks) {
        encode_chunk(p, c, t);
        if (atomic_fetch_sub(&p->left, 1) == 1) {
            pthread_mutex_lock(&S.pool_mu);
            pthread_cond_signal(&S.pool_done);
            pthread_mutex_unlock(&S.pool_mu);
        }
    }
}

static void *worker(void *arg) {
    Tx *t = arg;
    uint32_t seen = 0;
    blood_thread_enter();
    pthread_mutex_lock(&S.pool_mu);
    for (;;) {
        while (S.pool_epoch == seen) pthread_cond_wait(&S.pool_go, &S.pool_mu);
        seen = S.pool_epoch;
        pthread_mutex_unlock(&S.pool_mu);
        run_chunks(&S.pass, t);
        pthread_mutex_lock(&S.pool_mu);
    }
    return NULL;
}

// ---------------------------------------------------------------------------
// Video

static void wait_idle(void) {
    while (S.busy) pthread_cond_wait(&S.idle, &S.mu);
}

static bool video_ready(void) { return S.vid.enc && S.ses.active && (S.ses.caps & CAP_VIDEO); }

// Forgets the motion seen so far. Called with mu held and the encoder idle.
static void video_reset(void) {
    if (!S.vid.enc) return;
    for (size_t i = 0; i < S.tiles; i++)
        if (S.vid.mask[i]) S.state[i] |= ST_FORCE;
    memset(S.vid.mask, 0, S.tiles), memset(S.vid.near, 0, S.tiles), memset(S.vid.act, 0, S.tiles), memset(S.vid.photo, 0, S.tiles);
    memset(S.vid.fresh, 1, S.tiles);
    memset(S.vid.bits_sent, 0, S.vid.bits_len);
    for (int i = 0; i < VIDEO_KEEP; i++) S.vid.pic[i].id = S.vid.pic[i].left = 0;
    S.vid.count = S.vid.moving = S.vid.open = 0;
    S.vid.next = 1;
    S.vid.all = S.vid.full = false;
    S.vid.key = true;
    S.vid.rate = S.vid.cap < 40000000 ? S.vid.cap : 40000000;
    S.vid.gap_us = 16667, S.vid.taken = 0;
    S.vid.rate_at = 0, S.vid.bad = 0;
}

static void video_stop(const char *why) {
    server_say("video off: %s", why);
    video_reset();
    videnc_close(S.vid.enc);
    S.vid.enc = NULL;
}

// Opens the encoder for a new mode. The video thread is idle.
static void video_mode(uint32_t w, uint32_t h) {
    if (S.cfg.video_off) return;
    // A third of a bit per pixel at 60 pictures a second looks the same as the original.
    S.vid.cap = S.cfg.video_rate ? S.cfg.video_rate : w * h * 20u;
    videnc_close(S.vid.enc);
    char why[256];
    static char told[256];
    S.vid.enc = videnc_open(S.cfg.video_node, w, h, why, sizeof why);
    if (!S.vid.enc) {
        if (strcmp(why, told)) server_say("no video, tiles only: %s", why);
        memcpy(told, why, sizeof told);
        return;
    }
    videnc_size(S.vid.enc, &S.vid.cw, &S.vid.ch);
    size_t luma = (size_t)S.vid.cw * S.vid.ch;
    void **p[] = {(void **)&S.vid.canvas, (void **)&S.vid.mask, (void **)&S.vid.near, (void **)&S.vid.fresh, (void **)&S.vid.act, (void **)&S.vid.photo,
                  (void **)&S.vid.last, (void **)&S.vid.mark, (void **)&S.vid.still, (void **)&S.vid.bits, (void **)&S.vid.bits_sent};
    S.vid.bits_len = (S.tiles + 7) / 8;
    size_t n[] = {luma * 3 / 2, S.tiles, S.tiles, S.tiles, S.tiles, S.tiles, S.tiles * sizeof(uint32_t), S.tiles * sizeof(uint32_t), S.tiles * sizeof(uint16_t), S.vid.bits_len, S.vid.bits_len};
    for (size_t i = 0; i < sizeof n / sizeof *n; i++) free(*p[i]), *p[i] = must(calloc(1, n[i]));
    memset(S.vid.canvas, 128, luma * 3 / 2);
    video_reset();
    server_say("video on %s", videnc_name(S.vid.enc));
}

// Finds tiles that change, on the guest's screen itself: what a slow link lets out says little.
static void video_look(uint32_t ms) {
    typeof(S.vid) *v = &S.vid;
    uint64_t drawn = atomic_load(&S.st.flushes);
    if (drawn == v->drawn) return;
    v->drawn = drawn;
    uint32_t cols = (S.mode_w + TILE - 1) / TILE;
    const uint8_t *px = S.scan.px;
    for (size_t i = 0; i < S.tiles; i++) {
        uint32_t c = (uint32_t)(i % cols), r = (uint32_t)(i / cols), tw = S.mode_w - c * TILE, th = S.mode_h - r * TILE;
        if (tw > TILE) tw = TILE;
        if (th > TILE) th = TILE;
        const uint8_t *t = px + (size_t)r * TILE * S.mode_stride + c * TILE * 4;
        uint32_t m = tile_mark(t, S.mode_stride, tw, th);
        if (m == v->mark[i]) continue;
        v->mark[i] = m;
        v->act[i] = ms - v->last[i] > 120 ? 1 : v->act[i] < 200 ? v->act[i] + 1 : 200;
        v->last[i] = ms;
        if (v->mask[i] || v->act[i] < 2) continue;
        uint8_t q = v->photo[i];
        v->photo[i] = tile_photo(t, S.mode_stride, tw, th) ? (q < 4 ? q + 1 : q) : q ? q - 1 : 0;
    }
}

// How long the surroundings of each tile have been still.
static void video_still(uint32_t ms, uint32_t cols, uint32_t rows) {
    typeof(S.vid) *v = &S.vid;
    for (uint32_t r = 0; r < rows; r++) {
        uint32_t line[MAX_COLS + 4];
        for (uint32_t c = 0; c < cols + 4; c++) line[c] = 65535;
        for (uint32_t c = 0; c < cols; c++) {
            uint32_t q = ms - v->last[(size_t)r * cols + c];
            if (q < 65535) line[c + 2] = q;
        }
        for (uint32_t c = 0; c < cols; c++) {
            uint32_t q = 65535;
            for (uint32_t k = 0; k < 5; k++) q = line[c + k] < q ? line[c + k] : q;
            v->still[(size_t)r * cols + c] = (uint16_t)q;
        }
    }
    // Down the columns in place: a window of the rows above, as they were.
    for (uint32_t c = 0; c < cols; c++) {
        uint16_t above[2] = {65535, 65535};
        for (uint32_t r = 0; r < rows; r++) {
            uint16_t *t = &v->still[(size_t)r * cols + c], own = *t, q = own;
            for (int k = 0; k < 2; k++) q = above[k] < q ? above[k] : q;
            for (uint32_t k = 1; k < 3 && r + k < rows; k++) q = t[(size_t)k * cols] < q ? t[(size_t)k * cols] : q;
            above[0] = above[1], above[1] = own, *t = q;
        }
    }
}

// Chooses the tiles for video. Called with mu held and the encoder idle.
static void video_pick(uint64_t now) {
    typeof(S.vid) *v = &S.vid;
    if (now - v->looked < 8000) return;
    v->looked = now;
    uint32_t ms = (uint32_t)(now / 1000), cols = (S.mode_w + TILE - 1) / TILE, rows = (S.mode_h + TILE - 1) / TILE, moving = 0, photo = 0;
    video_look(ms);
    if (v->count) video_still(ms, cols, rows);
    bool changed = false;
    for (size_t i = 0; i < S.tiles; i++) {
        uint32_t quiet = ms - v->last[i];
        if (v->mask[i]) {
            // A patch that pauses in a moving picture stays, or it would run a frame ahead of the rest.
            if (quiet <= 2000 && v->still[i] <= (v->photo[i] ? 400 : 150)) continue;
            // Still again: back to exact pixels.
            v->mask[i] = 0, v->act[i] = 0, v->count--;
            S.state[i] |= ST_FORCE;
            changed = true;
        } else if (v->act[i] >= VIDEO_HOT && quiet < 100) {
            moving++, photo += v->photo[i] >= 2;
        }
    }
    v->moving = moving;
    if (!v->count) v->all = false;
    // Exact text at 40 frames a second reads better than blurred text at 60.
    if (moving + v->count >= VIDEO_ANY && S.soft.slow >= 6 && S.soft.gap_us > 25000) v->all = true;
    if (!v->count && S.soft.slow && S.srtt_us) {
        // Start below what a full link has just shown it can carry.
        uint64_t half = S.cwnd * 4000000ull / S.srtt_us, least = v->cap / 10;
        if (half < v->rate) v->rate = (uint32_t)(half < least ? least : half);
    }
    if (v->all || photo >= VIDEO_START || v->count >= VIDEO_START / 2) {
        for (uint32_t r = 0; r < rows; r++)
            for (uint32_t c = 0; c < cols; c++) {
                size_t i = (size_t)r * cols + c;
                if (v->mask[i] || !v->act[i] || ms - v->last[i] >= 100) continue;
                uint32_t beside = 0;
                for (int dr = -1; dr <= 1; dr++)
                    for (int dc = -1; dc <= 1; dc++) {
                        uint32_t rr = r + (uint32_t)dr, cc = c + (uint32_t)dc;
                        if (rr < rows && cc < cols) beside += v->mask[(size_t)rr * cols + cc] == 1;
                    }
                // Captions and dark patches inside a moving picture belong to it.
                if (beside < (v->act[i] < 3 ? 5 : 4) && (v->act[i] < VIDEO_HOT || !(v->photo[i] >= 2 || v->all))) continue;
                v->mask[i] = 2; // counts as a neighbour from the next look on
                v->count++;
                S.state[i] = 0;
                changed = true;
            }
    }
    if (!changed) return;
    memset(v->near, 0, S.tiles);
    for (uint32_t r = 0; r < rows; r++)
        for (uint32_t c = 0; c < cols; c++) {
            size_t i = (size_t)r * cols + c;
            if (!v->mask[i]) continue;
            bool added = v->mask[i] == 2;
            v->mask[i] = 1;
            for (int dr = -1; dr <= 1; dr++)
                for (int dc = -1; dc <= 1; dc++) {
                    uint32_t rr = r + (uint32_t)dr, cc = c + (uint32_t)dc;
                    if (rr >= rows || cc >= cols) continue;
                    size_t j = (size_t)rr * cols + cc;
                    v->near[j] = 1;
                    if (added) v->fresh[j] = 1;
                }
            // The canvas is drawn in rows that a pass visits.
            if (added) damage_rows(r ? r - 1 : 0, r + 2 < rows ? r + 2 : rows, (uint16_t)c, (uint16_t)(c + 1));
        }
}

// Hands the canvas to the video thread. Called with mu held after a pass.
static void video_hand_over(uint64_t now) {
    typeof(S.vid) *v = &S.vid;
    if (!v->count || (!atomic_load(&v->touched) && !v->key)) return;
    memset(v->bits, 0, v->bits_len);
    for (size_t i = 0; i < S.tiles; i++) v->bits[i / 8] |= (uint8_t)(v->mask[i] << (i % 8));
    v->shown = v->count;
    if (v->taken && now - v->taken < 200000) v->gap_us = (v->gap_us * 7 + (now - v->taken)) / 8;
    v->taken = now;
    v->full = true;
    pthread_cond_signal(&v->go);
}

// Follows the link: down when pictures queue or get lost, up slowly while they do not.
static void video_rate(uint64_t now) {
    typeof(S.vid) *v = &S.vid;
    if (now - v->rate_at < 100000) return;
    uint64_t lost = S.st.lost, number = atomic_load(&S.number);
    if (v->rate_at) {
        bool bad = S.srtt_us > S.min_rtt_us + 25000 || v->open >= VIDEO_OPEN / 2 || (lost - v->rate_lost) * 33 > number - v->rate_number;
        // Wi-Fi stops for up to 100 ms now and then. Fewer bits do not help that, so wait for it to last.
        v->bad = bad ? v->bad + 1 : 0;
        uint64_t next = v->bad > 2 ? (uint64_t)v->rate * 85 / 100 : bad ? v->rate : (uint64_t)v->rate * 115 / 100;
        uint32_t least = v->cap / 10;
        v->rate = (uint32_t)(next < least ? least : next > v->cap ? v->cap : next);
    }
    v->rate_at = now, v->rate_lost = lost, v->rate_number = number;
}

static void *video(void *arg) {
    (void)arg;
    typeof(S.vid) *v = &S.vid;
    plat_exact();
    pthread_mutex_lock(&S.mu);
    for (;;) {
        while (!v->full || (S.ses.active && v->open >= VIDEO_OPEN)) pthread_cond_wait(&v->go, &S.mu);
        if (!video_ready()) {
            v->full = false;
            pthread_cond_signal(&S.wake);
            continue;
        }
        v->busy = true;
        Session s = S.ses;
        bool key = v->key;
        v->key = false;
        bool same = !key && !memcmp(v->bits, v->bits_sent, v->bits_len);
        WireVideoHead head = {v->asof, S.mode_id, (uint16_t)((S.mode_w + TILE - 1) / TILE), (uint16_t)((S.mode_h + TILE - 1) / TILE), key, same ? 0 : (uint32_t)v->bits_len};
        memcpy(v->bits_sent, v->bits, v->bits_len);
        uint32_t rate = v->rate, fps = (uint32_t)(1000000 / (v->gap_us < 5000 ? 5000 : v->gap_us > 100000 ? 100000 : v->gap_us)), shown = v->shown;
        const uint8_t *y = v->canvas, *data = NULL;
        size_t len = 0;
        uint64_t began = now_us();
        pthread_mutex_unlock(&S.mu);
        bool ok = videnc_upload(v->enc, y, y + (size_t)v->cw * v->ch, v->cw);
        pthread_mutex_lock(&S.mu);
        v->full = false;
        pthread_cond_signal(&S.wake);
        pthread_mutex_unlock(&S.mu);
        ok = ok && videnc_encode(v->enc, key, rate, fps, &data, &len);
        uint64_t now = now_us();
        pthread_mutex_lock(&S.mu);
        v->busy = false;
        pthread_cond_broadcast(&v->done);
        v->encode_us = v->encode_us ? (uint32_t)((v->encode_us * 15ull + (now - began)) / 16) : (uint32_t)(now - began);
        if (s.epoch != S.ses.epoch || !S.ses.active) {
            v->key = true;
            continue;
        }
        if (!ok) {
            wait_idle();
            video_stop("the GPU failed to encode");
            continue;
        }
        Picture *pic = &v->pic[v->next % VIDEO_KEEP];
        pic->len = sizeof head + head.mask + len;
        if (pic->len > pic->cap) free(pic->data), pic->data = must(malloc(pic->cap = pic->len * 2));
        memcpy(pic->data, &head, sizeof head);
        memcpy(pic->data + sizeof head, v->bits_sent, head.mask);
        memcpy(pic->data + sizeof head + head.mask, data, len);
        pic->id = v->next++;
        pic->parts = pic->left = (uint32_t)((pic->len + part_size(&s) - 1) / part_size(&s));
        v->open++;
        atomic_fetch_add(&S.st.pictures, 1);
        atomic_fetch_add(&S.st.video_tiles, shown);
        video_rate(now);
        pthread_mutex_unlock(&S.mu);
        // Only this thread reuses a picture, so it can be read without the lock.
        send_parts(&S.tx[TX_VIDEO], &s, pic, 0, pic->parts);
        pthread_mutex_lock(&S.mu);
    }
    return NULL;
}

// Rebuilds tile state when the scanout size changes. Called with mu held and the encoder idle.
static void set_mode(uint32_t w, uint32_t h, uint32_t stride) {
    S.mode_w = w, S.mode_h = h, S.mode_stride = stride;
    S.mode_id++;
    uint32_t cols = (w + TILE - 1) / TILE, rows = (h + TILE - 1) / TILE;
    S.tiles = (size_t)cols * rows;
    free(S.prev), free(S.state), free(S.sent), free(S.carrier);
    S.prev = must(calloc(h, stride));
    S.state = must(malloc(S.tiles));
    S.sent = must(calloc(S.tiles, sizeof *S.sent));
    S.carrier = must(calloc(S.tiles, sizeof *S.carrier));
    memset(S.state, ST_FORCE, S.tiles);
    video_mode(w, h);
    memset(S.dx1, 0, sizeof S.dx1);
    S.next_row = 0;
    size_t out = (size_t)CHUNK_ROWS * cols * RECORD_MAX + 64;
    for (size_t i = 0; i < sizeof S.tx / sizeof *S.tx; i++) {
        Tx *t = &S.tx[i];
        if (i >= (size_t)S.workers && i != TX_ENCODER) continue;
        free(t->out), free(t->ends);
        t->out = must(malloc(t->out_len = out));
        t->ends = must(malloc((t->ends_len = CHUNK_ROWS * cols + 1) * sizeof *t->ends));
    }
}

// Collects the rows with damage or tile state into chunks, from `next_row` on.
static bool plan(Pass *p) {
    uint32_t cols = (S.mode_w + TILE - 1) / TILE, rows = (S.mode_h + TILE - 1) / TILE;
    p->chunks = 0;
    p->cols = cols, p->rows = rows;
    uint32_t start = S.next_row < rows ? S.next_row : 0;
    for (uint32_t i = 0; i < rows; i++) {
        uint32_t r = (start + i) % rows;
        bool on = S.dx1[r] != 0;
        for (uint32_t c = 0; !on && c < cols; c++) on = S.state[(size_t)r * cols + c] != 0;
        p->x0[r] = S.dx0[r], p->x1[r] = S.dx1[r];
        S.dx1[r] = 0;
        if (!on) continue;
        uint32_t k = p->chunks;
        if (k && p->first[k - 1] + p->count[k - 1] == r && p->count[k - 1] < CHUNK_ROWS) p->count[k - 1]++;
        else p->first[k] = (uint16_t)r, p->count[k] = 1, p->chunks++;
    }
    S.damaged = false;
    S.next_row = 0;
    return p->chunks != 0;
}

static void judge_lossy(uint64_t now) {
    typeof(S.soft) *f = &S.soft;
    uint64_t gap = now - f->last;
    f->last = now;
    if (gap > 250000) {
        // Motion stopped, so start again without it.
        f->on = f->judged = false, f->slow = 0;
        return;
    }
    f->gap_us = f->gap_us ? (f->gap_us * 7 + (uint32_t)gap) / 8 : (uint32_t)gap;
    f->slow = S.waited && gap > 16700 ? f->slow + 1 : f->slow / 2;
    if (!f->on) {
        // Video does better with this much motion.
        if (video_ready() && S.vid.moving + S.vid.count >= VIDEO_ANY) return;
        if (f->slow < 8 || now < f->hold) return;
        f->on = true, f->judged = false;
        f->lossless_us = f->gap_us, f->since = now, f->passes = 0;
        return;
    }
    f->passes++;
    uint64_t ran = now - f->since;
    if (!f->judged && ran > 700000) {
        f->judged = true;
        if (ran / f->passes * 6 / 5 > f->lossless_us) f->on = false, f->hold = now + 10000000;
    } else if (ran > 8000000) {
        // Conditions change: look at lossless again.
        f->on = false, f->slow = 0;
    }
}

// Runs one pass. Called with mu held; drops it while encoding.
static void frame_pass(uint64_t now) {
    static uint32_t frame;
    Pass *p = &S.pass;
    if (!plan(p)) return;
    p->cur = S.scan.px;
    p->stride = S.mode_stride, p->width = S.mode_w, p->height = S.mode_h;
    p->lossy = S.cfg.lossy > 0 || (S.cfg.lossy < 0 && S.soft.on);
    p->session = S.ses;
    p->deadline = now + 25000;
    p->watch = video_ready();
    p->video = p->watch && S.vid.count;
    p->ms = (uint32_t)(now / 1000);
    S.vid.asof = atomic_load(&S.number) - 1;
    atomic_store(&S.vid.touched, false);
    atomic_store(&S.limited, false);
    uint64_t flush = S.flush_us;
    S.busy = true;
    pthread_mutex_unlock(&S.mu);

    atomic_store(&p->packets, 0);
    atomic_store(&p->cut, false);
    atomic_store(&p->left, p->chunks);
    atomic_store(&p->next, 0);
    if (p->chunks > 1 && S.workers) {
        pthread_mutex_lock(&S.pool_mu);
        S.pool_epoch++;
        pthread_cond_broadcast(&S.pool_go);
        pthread_mutex_unlock(&S.pool_mu);
    }
    run_chunks(p, &S.tx[TX_ENCODER]);
    pthread_mutex_lock(&S.pool_mu);
    while (atomic_load(&p->left)) pthread_cond_wait(&S.pool_done, &S.pool_mu);
    pthread_mutex_unlock(&S.pool_mu);
    // A worker that wakes late must find no work.
    atomic_store(&p->next, UINT32_MAX / 2);

    uint64_t spent = now_us() - now;
    if (atomic_load(&p->packets)) {
        WireFrame f = {++frame, !atomic_load(&p->cut), (uint32_t)spent, flush};
        send_msg(&S.tx[TX_ENCODER], &p->session, MSG_FRAME, &f, sizeof f);
        atomic_fetch_add(&S.st.frames, 1);
    }
    atomic_fetch_add(&S.st.passes, 1);
    atomic_fetch_add(&S.st.encode_us, spent);
    pthread_mutex_lock(&S.mu);
    S.busy = false;
    if (atomic_load(&p->cut)) S.blocked = true;
    S.waited = S.blocked || atomic_load(&S.limited);
    judge_lossy(now);
    if (p->video && video_ready()) video_hand_over(now);
    pthread_cond_broadcast(&S.idle);
}

static void end_session(void) {
    S.ses.active = false;
    if (S.cfg.input_release) S.cfg.input_release();
    if (S.cfg.connected) S.cfg.connected(false, NULL);
}

static void *encoder(void *arg) {
    (void)arg;
    plat_exact();
    blood_thread_enter();
    uint64_t sync_at = 0, refine_at = 0, alive_at = 0, stats_at = 0;
    pthread_mutex_lock(&S.mu);
    for (;;) {
        uint64_t now = now_us(), next = now + 100000;
        if (S.cfg.taking) S.cfg.taking();
        bool on = S.ses.active && S.scan.px;
        if (S.ses.active && now - S.ses.heard_us > 5000000) {
            server_say("client timed out");
            end_session(), on = false;
        }
        // An idle screen sends nothing, so say something for the client's timeout.
        if (S.ses.active && now - alive_at > 1000000) {
            WireInputAck a = {S.ses.input_next};
            send_msg(&S.tx[TX_ENCODER], &S.ses, MSG_INPUT_ACK, &a, sizeof a);
            alive_at = now;
        }
        // Also while the guest's screen sleeps: sound and the clipboard go on.
        if (S.ses.active) {
            find_losses(now);
            if ((S.ses.caps & CAP_STATS) && now - stats_at > 250000) {
                send_stats(&S.tx[TX_ENCODER], &S.ses, now);
                stats_at = now;
            }
        }
        if (S.ses.active && clip_busy(&S.clip.out)) {
            clip_pump(&S.tx[TX_ENCODER], now);
            if (now + 20000 < next) next = now + 20000;
        }
        if (on) {
            if (S.scan.w != S.mode_w || S.scan.h != S.mode_h || S.scan.stride != S.mode_stride) {
                if (S.vid.busy) {
                    pthread_cond_wait(&S.vid.done, &S.mu);
                    continue;
                }
                set_mode(S.scan.w, S.scan.h, S.scan.stride);
                sync_at = 0;
            }
            bool synced = S.ses.mode_acked == S.mode_id && S.ses.cursor_acked == S.cursor_id;
            if (!synced && now >= sync_at) {
                if (S.ses.mode_acked != S.mode_id) send_mode(&S.tx[TX_ENCODER], &S.ses);
                if (S.ses.cursor_acked != S.cursor_id) send_cursor(&S.tx[TX_ENCODER], &S.ses);
                sync_at = now + 20000;
            }
            if (!synced && sync_at < next) next = sync_at;
            if (video_ready()) {
                if (!S.vid.full) video_pick(now);
                if (S.vid.count && now + 20000 < next) next = now + 20000;
            }
            bool room = atomic_load(&S.inflight) < (int64_t)atomic_load(&S.cwnd);
            // Tiles with state need a pass even with no new damage: repairs, and lossy tiles that cool.
            bool forced = false, warm = false;
            for (size_t i = 0; i < S.tiles && !forced; i++) forced = S.state[i] & ST_FORCE, warm |= (S.state[i] & ST_LOSSY) != 0;
            bool refine = warm && now >= refine_at;
            if (S.ses.mode_acked == S.mode_id && !S.vid.full && (S.damaged || forced || refine)) {
                if (room) {
                    S.blocked = false;
                    refine_at = now + 16000;
                    frame_pass(now);
                    now = now_us();
                } else {
                    S.blocked = S.waited = true;
                }
            }
            if (warm && refine_at < next) next = refine_at;
        }
        if (S.ses.active && atomic_load(&S.inflight) > 0 && now + 2000 < next) next = now + 2000;
        uint64_t due = S.cfg.taken ? S.cfg.taken(now) : UINT64_MAX;
        if (due < next) next = due;
        bool again = S.ses.active && S.scan.px && S.damaged && S.ses.mode_acked == S.mode_id && !S.blocked && !S.vid.full;
        if (again || !due) continue;
        plat_wait(&S.wake, &S.mu, next);
    }
    return NULL;
}

// ---------------------------------------------------------------------------
// Client packets

static void on_hello(const uint8_t *buf, size_t len, const struct sockaddr_storage *from, socklen_t from_len) {
    WireHello h;
    uint8_t mac[32];
    if (len != sizeof h) return;
    memcpy(&h, buf, sizeof h);
    if (h.version != VEIN_VERSION || atomic_load(&S.closed)) return;
    hello_mac(&h, S.cfg.psk, mac);
    if (!mac_equal(mac, h.mac)) return;

    static uint32_t epoch;
    Session s = {.id = 0, .epoch = ++epoch, .peer = *from, .peer_len = from_len};
    plat_random(&s.id, sizeof s.id);
    uint32_t mtu = h.mtu < 1200 ? 1200 : h.mtu > MAX_PACKET ? MAX_PACKET : h.mtu;
    // IPv6 and UDP headers, then ours.
    s.payload = mtu - 48 - sizeof(WireHead) - VEIN_TAG;

    WireWelcome w = {MSG_WELCOME, VEIN_VERSION, 0, s.id, {0}, {0}};
    Eph *mine = eph_new(w.pub);
    bool ok = keys_derive(&s.keys, mine, h.pub, S.cfg.psk, h.pub, w.pub);
    eph_free(mine);
    if (!ok) return;
    welcome_mac(&w, h.pub, S.cfg.psk, w.mac);
    pthread_mutex_lock(&S.mu);
    // Not active until the client proves it holds the keys with READY.
    pending = s;
    pthread_mutex_unlock(&S.mu);
    plat_send(S.udp, from, from_len, &(Datagram){&w, sizeof w}, 1);
}

static void start_session(uint32_t caps) {
    wait_idle();
    // Another client may have held keys down.
    if (S.ses.active) end_session();
    S.ses = pending;
    S.ses.caps = caps;
    pending = (Session){0};
    S.ses.active = true;
    S.ses.heard_us = now_us();
    uint64_t n = atomic_load(&S.number);
    for (size_t i = 0; i < RING; i++) atomic_store(&S.ring[i].state, PKT_NONE);
    atomic_store(&S.floor, n);
    atomic_store(&S.largest, n - 1);
    atomic_store(&S.inflight, 0);
    atomic_store(&S.cwnd, 512 * 1024);
    S.ssthresh = 16u << 20;
    S.rack_us = (uint32_t)now_us();
    S.srtt_us = 0, S.min_rtt_us = UINT32_MAX, S.min_rtt_at = 0, S.cut_at = 0;
    S.blocked = S.waited = false;
    memset(&S.soft, 0, sizeof S.soft);
    if (S.state) memset(S.state, ST_FORCE, S.tiles);
    if (S.carrier) memset(S.carrier, 0, S.tiles * sizeof *S.carrier);
    video_reset();
    clip_stop(&S.clip.out);
    free(S.clip.in.data);
    S.clip.in = (ClipIn){0}, S.clip.sent = false;
    char host[64] = "?";
    if (S.ses.peer.ss_family == AF_INET) inet_ntop(AF_INET, &((struct sockaddr_in *)&S.ses.peer)->sin_addr, host, sizeof host);
    else inet_ntop(AF_INET6, &((struct sockaddr_in6 *)&S.ses.peer)->sin6_addr, host, sizeof host);
    const char *who = strncmp(host, "::ffff:", 7) ? host : host + 7;   // IPv4 on a socket for both
    server_say("client connected from %s, payload %u%s", who, S.ses.payload, S.ses.caps & CAP_VIDEO ? ", takes video" : "");
    if (S.cfg.connected) S.cfg.connected(true, who);
}

// Accepts each packet number once, within a 64-packet window.
static bool fresh(Session *s, uint64_t n) {
    if (n > s->rx_top) {
        uint64_t d = n - s->rx_top;
        s->rx_seen = d > 63 ? 1 : s->rx_seen << d | 1;
        s->rx_top = n;
        return true;
    }
    uint64_t d = s->rx_top - n;
    if (d > 63 || (s->rx_seen >> d & 1)) return false;
    s->rx_seen |= 1ull << d;
    return true;
}

static void on_input(const uint8_t *body, size_t len) {
    WireInput in;
    if (len < 8 || len > sizeof in) return;
    memcpy(&in, body, len);
    if (in.count > INPUT_MAX || len != 8 + in.count * sizeof(WireEvent)) return;
    uint32_t skip = S.ses.input_next - in.first;
    for (uint32_t i = skip; i < in.count; i++) {
        if (in.events[i].dev < DEV_COUNT && S.cfg.input) S.cfg.input(&in.events[i]);
        S.ses.input_next++;
    }
    WireInputAck a = {S.ses.input_next};
    send_msg(&S.tx[TX_RX], &S.ses, MSG_INPUT_ACK, &a, sizeof a);
}

static void *rx(void *arg) {
    (void)arg;
    static uint8_t buf[MAX_PACKET];
    static Sealer open;
    uint32_t open_epoch = 0;
    for (;;) {
        struct sockaddr_storage from;
        socklen_t from_len = sizeof from;
        int n = plat_recv(S.udp, buf, sizeof buf, &from, &from_len);
        if (n < 2) continue;
        if (buf[0] == MSG_HELLO) {
            on_hello(buf, (size_t)n, &from, from_len);
            continue;
        }
        WireHead h;
        if ((size_t)n < sizeof h + VEIN_TAG) continue;
        memcpy(&h, buf, sizeof h);
        pthread_mutex_lock(&S.mu);
        bool ready = !atomic_load(&S.closed) && pending.epoch && h.session == pending.id && h.type == MSG_READY;
        Session *s = ready ? &pending : &S.ses;
        if (!s->epoch || h.session != s->id || (!ready && !s->active)) goto out;
        if (open_epoch != s->epoch) sealer_init(&open, s->keys.c2s, false), open_epoch = s->epoch;
        uint8_t *body;
        int len = unseal(&open, buf, (size_t)n, &body);
        if (len < 0 || !fresh(s, h.number)) goto out;
        if (ready) {
            WireReady w = {0};
            if ((size_t)len == sizeof w) memcpy(&w, body, sizeof w);
            start_session(w.caps), s = &S.ses;
        }
        uint64_t now = now_us();
        s->heard_us = now;
        // Follow the client if its address changes; the packet is authentic.
        s->peer = from, s->peer_len = from_len;
        if (h.type == MSG_ACK) {
            WireAck a;
            const size_t fixed = offsetof(WireAck, bits);
            if ((size_t)len >= fixed && (size_t)len <= sizeof a) {
                memcpy(&a, body, (size_t)len);
                if (a.words <= ACK_WORDS && (size_t)len == fixed + a.words * 8) on_ack(&a, now);
            }
        } else if (h.type == MSG_INPUT) {
            on_input(body, (size_t)len);
        } else if (h.type == MSG_KEY) {
            S.vid.key = true;
        } else if (h.type == MSG_CLIP) {
            on_clip(body, (size_t)len);
        } else if (h.type == MSG_CLIP_ACK && (size_t)len == sizeof(WireClipAck)) {
            WireClipAck a;
            memcpy(&a, body, sizeof a);
            clip_acked(&S.clip.out, &a, now);
            clip_pump(&S.tx[TX_RX], now);
        } else if (h.type == MSG_BYE) {
            server_say("client left");
            end_session();
        }
        if (S.blocked || h.type != MSG_INPUT) pthread_cond_signal(&S.wake);
    out:
        pthread_mutex_unlock(&S.mu);
    }
    return NULL;
}

static void *stats(void *arg) {
    (void)arg;
    uint64_t f0 = 0, p0 = 0, n0 = 0, b0 = 0, l0 = 0, e0 = 0, v0 = 0, w0 = 0;
    for (;;) {
        plat_nap(1000000);
        uint64_t f = S.st.flushes, p = S.st.frames, n = S.st.passes, b = S.st.bytes, l = S.st.lost, e = S.st.encode_us, v = S.st.pictures, w = S.st.video_bytes;
        if (S.ses.active && f != f0)
            server_say("flush %" PRIu64 "/s  frame %" PRIu64 "/s  %.1f Mb/s  pass %" PRIu64 " us  rtt %u us  cwnd %u KB  lost %" PRIu64 "  video %" PRIu64 "/s %.1f of %u Mb/s, %u%% of screen, %u us", f - f0, p - p0,
                (double)(b - b0) * 8e-6, n > n0 ? (e - e0) / (n - n0) : 0, S.srtt_us, S.cwnd / 1024, l - l0, v - v0, (double)(w - w0) * 8e-6,
                S.vid.rate / 1000000, S.tiles ? (uint32_t)(S.vid.count * 100ull / S.tiles) : 0, S.vid.encode_us);
        f0 = f, p0 = p, n0 = n, b0 = b, l0 = l, e0 = e, v0 = v, w0 = w;
    }
    return NULL;
}

// ---------------------------------------------------------------------------
// For the source

void server_allow(bool on) {
    pthread_mutex_lock(&S.mu);
    atomic_store(&S.closed, !on);
    if (!on) {
        wait_idle();
        pending = (Session){0};
        if (S.ses.active) end_session();
    }
    pthread_mutex_unlock(&S.mu);
}

void server_lock(void) { pthread_mutex_lock(&S.mu); }
void server_unlock(void) { pthread_mutex_unlock(&S.mu); }
void server_idle(void) { wait_idle(); }

void server_screen(const uint8_t *px, uint32_t w, uint32_t h, uint32_t stride) {
    if (!px) wait_idle();
    S.scan.px = px;
    if (px) S.scan.w = w, S.scan.h = h, S.scan.stride = stride;
}

void server_damage(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    if (x >= S.scan.w || y >= S.scan.h || !w || !h) return;
    uint32_t x1 = w < S.scan.w - x ? x + w : S.scan.w, y1 = h < S.scan.h - y ? y + h : S.scan.h;
    damage_rows(y / TILE, (y1 + TILE - 1) / TILE, (uint16_t)(x / TILE), (uint16_t)((x1 + TILE - 1) / TILE));
}

void server_frame(void) {
    atomic_fetch_add(&S.st.flushes, 1);
    S.flush_us = now_us();
    pthread_cond_signal(&S.wake);
}

void server_cursor(const uint8_t *bgra, uint32_t hot_x, uint32_t hot_y) {
    S.cursor_on = bgra != NULL;
    if (bgra) memcpy(S.cursor, bgra, CURSOR_BYTES);
    S.hot_x = (uint16_t)(hot_x < CURSOR_SIDE ? hot_x : 0);
    S.hot_y = (uint16_t)(hot_y < CURSOR_SIDE ? hot_y : 0);
    S.cursor_id++;
    if (S.ses.active) send_cursor(&S.tx[TX_SOURCE], &S.ses);
}

void server_cursor_at(int32_t x, int32_t y) {
    if (!S.ses.active) return;
    WireCursorPos p = {x, y};
    send_msg(&S.tx[TX_SOURCE], &S.ses, MSG_CURSOR_POS, &p, sizeof p);
}

bool server_start(const ServerConfig *c, char *why, size_t why_len) {
    S.cfg = *c;
    int cpus = plat_cpus();
    S.workers = c->workers >= 0 ? c->workers : cpus > 8 ? 7 : cpus - 1;
    if (S.workers > MAX_WORKERS) S.workers = MAX_WORKERS;
    pthread_mutex_init(&S.mu, NULL);
    pthread_cond_init(&S.wake, NULL);
    pthread_cond_init(&S.idle, NULL);
    pthread_mutex_init(&S.pool_mu, NULL);
    pthread_cond_init(&S.pool_go, NULL);
    pthread_cond_init(&S.pool_done, NULL);
    pthread_cond_init(&S.vid.go, NULL);
    pthread_cond_init(&S.vid.done, NULL);
    S.ring = must(calloc(RING, sizeof *S.ring));
    S.vid.ref = must(calloc(RING, sizeof *S.vid.ref));
    atomic_store(&S.number, 1);
    atomic_store(&S.floor, 1);
    S.cursor_id = 1;
    for (size_t i = 0; i < sizeof S.tx / sizeof *S.tx; i++)
        if (i < (size_t)S.workers || i == TX_ENCODER || i == TX_VIDEO) S.tx[i].wire = must(malloc((size_t)BATCH * MAX_PACKET));
    if (!plat_udp(&S.udp, c->host, c->port, why, why_len)) return false;
    pthread_t t;
    pthread_create(&t, NULL, encoder, NULL);
    pthread_create(&t, NULL, rx, NULL);
    if (!c->video_off) pthread_create(&t, NULL, video, NULL);
    for (int i = 0; i < S.workers; i++) pthread_create(&t, NULL, worker, &S.tx[i]);
    if (c->stats) pthread_create(&t, NULL, stats, NULL);
    server_say("listening on UDP %d, %d encoder threads", c->port, S.workers + 1);
    return true;
}

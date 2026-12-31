// veind: the Vein server as a VM's graphics card, keyboard, tablet and sound card, over vhost-user.
// The main thread serves the devices. server.c does the rest.
// Lock order: the server's lock, then a device's vu.lock or clip.mu.
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <getopt.h>
#include <linux/virtio_gpu.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

#include "edid.h"
#include "input.h"
#include "seal.h"
#include "devices.h"
#include "host.h"
#include "server.h"
#include "snd.h"
#include "vhost.h"

#define MAX_DIM SERVER_MAX_DIM
#define MAX_RES 512
#define MAX_FLUSH 64

typedef struct {
    uint32_t id, format, width, height, stride;
    struct virtio_gpu_mem_entry *mem;
    uint32_t mem_n;
    // Contiguous view of the pixels: guest pages mapped in order, or a private copy.
    uint8_t *pixels;
    size_t len;
    bool direct;
} Res;

// Guarded by the server's lock, except `clip`.
static struct {
    uint32_t width, height, hz;
    VuDev gpu;
    InputDev input[DEV_COUNT];
    SndDev snd;

    Res *res[MAX_RES];
    Res *scan;
    uint32_t x, y, w, h; // the part of `scan` that shows

    // Flush commands whose reply waits until the frame is taken.
    uint16_t flush[MAX_FLUSH];
    uint32_t flush_n;
    uint64_t last_reply_us;

    struct {
        pthread_mutex_t mu;
        pthread_cond_t go;
        int sock, lis; // the VM's serial port
        uint32_t kind, len, session;
        uint8_t *data; // for the VM
    } clip;
} Q;

static void *must(void *p) {
    if (!p) abort();
    return p;
}

static void input(const WireEvent *e) { input_event(&Q.input[e->dev], e); }

static void release(void) {
    for (int i = 0; i < DEV_COUNT; i++) input_release_all(&Q.input[i]);
}

// ---------------------------------------------------------------------------
// Clipboard

// The VM's agent and `veind` exchange these over a serial port, each followed by `len` bytes.
typedef struct __attribute__((packed)) {
    char magic[4]; // "VCLP"
    uint32_t kind, len; // kind 0: the agent has started
} ClipHead;

// Takes a clipboard for the VM.
static void clip_in(uint32_t kind, uint8_t *data, uint32_t len) {
    pthread_mutex_lock(&Q.clip.mu);
    free(Q.clip.data);
    Q.clip.session = server_clip_session();
    Q.clip.kind = kind, Q.clip.data = data, Q.clip.len = len;
    pthread_cond_signal(&Q.clip.go);
    pthread_mutex_unlock(&Q.clip.mu);
}

static void clip_guest(uint32_t session, uint32_t kind, const uint8_t *data, uint32_t len) {
    server_lock();
    if (!kind) {
        server_say("clipboard agent started in the VM");
        // It may have missed the last one.
        uint32_t k, n;
        const uint8_t *last = server_clip_last(&k, &n);
        pthread_mutex_lock(&Q.clip.mu);
        bool waiting = Q.clip.data != NULL;
        pthread_mutex_unlock(&Q.clip.mu);
        if (last && !waiting) clip_in(k, memcpy(must(malloc(n)), last, n), n);
    } else {
        server_clip(session, kind, data, len);
    }
    server_unlock();
}

// Reads what the VM's serial port has. Returns false when the VM closed it.
static bool clip_read(void) {
    static uint8_t *buf;
    static size_t n, cap;
    static uint32_t session;
    for (;;) {
        if (!n) session = server_clip_session();
        if (cap - n < 65536) buf = must(realloc(buf, cap = cap * 2 + 131072));
        ssize_t k = recv(Q.clip.sock, buf + n, cap - n, MSG_DONTWAIT);
        if (k < 0 && errno == EINTR) continue;
        if (k == 0 || (k < 0 && errno != EAGAIN)) {
            n = 0;
            return false;
        }
        if (k < 0) return true;
        n += (size_t)k;
        size_t at = 0;
        while (n - at >= sizeof(ClipHead)) {
            ClipHead h;
            memcpy(&h, buf + at, sizeof h);
            if (memcmp(h.magic, "VCLP", 4) || h.kind > CLIP_PNG || h.len > CLIP_MAX) {
                at++; // an agent that restarted in the middle of a message
                continue;
            }
            if (n - at < sizeof h + h.len) break;
            clip_guest(session, h.kind, buf + at + sizeof h, h.len);
            at += sizeof h + h.len;
        }
        memmove(buf, buf + at, n -= at);
        if (cap > 1 << 20 && n < 65536) buf = must(realloc(buf, cap = 262144));
    }
}

// Writes to the VM on its own thread, because a guest that does not read blocks it.
static void *clip_write(void *arg) {
    (void)arg;
    pthread_mutex_lock(&Q.clip.mu);
    for (;;) {
        if (!Q.clip.data) {
            pthread_cond_wait(&Q.clip.go, &Q.clip.mu);
            continue;
        }
        uint8_t *data = Q.clip.data;
        ClipHead h = {{'V', 'C', 'L', 'P'}, Q.clip.kind, Q.clip.len};
        Q.clip.data = NULL;
        int fd = Q.clip.sock < 0 || Q.clip.session != server_clip_session() ? -1 : fcntl(Q.clip.sock, F_DUPFD_CLOEXEC, 0);
        pthread_mutex_unlock(&Q.clip.mu);
        if (fd >= 0) {
            bool ok = send(fd, &h, sizeof h, MSG_NOSIGNAL) == sizeof h;
            for (uint32_t at = 0; ok && at < h.len;) {
                ssize_t k = send(fd, data + at, h.len - at, MSG_NOSIGNAL);
                ok = k > 0;
                if (ok) at += (uint32_t)k;
            }
            close(fd);
        }
        free(data);
        pthread_mutex_lock(&Q.clip.mu);
    }
    return NULL;
}

// ---------------------------------------------------------------------------
// GPU resources

static Res **slot_of(uint32_t id) {
    for (int i = 0; i < MAX_RES; i++)
        if (Q.res[i] && Q.res[i]->id == id) return &Q.res[i];
    return NULL;
}

static Res *res_of(uint32_t id) {
    Res **s = id ? slot_of(id) : NULL;
    return s ? *s : NULL;
}

static void drop_pixels(Res *r) {
    if (r->pixels) munmap(r->pixels, r->len);
    free(r->mem);
    r->pixels = NULL, r->mem = NULL, r->mem_n = 0, r->direct = false;
}

// Maps the guest pages of a resource back to back, so the encoder reads them in place.
static bool map_direct(Res *r) {
    size_t at = 0, page = (size_t)sysconf(_SC_PAGESIZE);
    for (uint32_t i = 0; i < r->mem_n && at < r->len;) {
        uint64_t gpa = r->mem[i].addr, len = r->mem[i].length;
        for (i++; i < r->mem_n && r->mem[i].addr == gpa + len; i++) len += r->mem[i].length;
        VuRegion *g = vu_region(&Q.gpu, gpa, len);
        if (!g) return false;
        off_t off = (off_t)(g->offset + (gpa - g->gpa));
        if (len > r->len - at) len = r->len - at;
        if ((off | len) & (page - 1)) return false;
        if (mmap(r->pixels + at, len, PROT_READ, MAP_SHARED | MAP_FIXED, g->fd, off) == MAP_FAILED) return false;
        at += len;
    }
    return at == r->len;
}

static uint32_t attach(Res *r, const VuElem *e, uint32_t count) {
    if (r->mem || !count || count > 65536) return VIRTIO_GPU_RESP_ERR_UNSPEC;
    size_t page = (size_t)sysconf(_SC_PAGESIZE), bytes = count * sizeof *r->mem;
    r->mem = must(malloc(bytes));
    r->mem_n = count;
    if (iov_get(e->out, e->out_n, sizeof(struct virtio_gpu_resource_attach_backing), r->mem, bytes) != bytes) goto bad;
    r->len = ((size_t)r->stride * r->height + page - 1) & ~(page - 1);
    r->pixels = mmap(NULL, r->len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (r->pixels == MAP_FAILED) {
        r->pixels = NULL;
        goto bad;
    }
    r->direct = map_direct(r);
    if (!r->direct && mmap(r->pixels, r->len, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0) == MAP_FAILED) abort();
    return VIRTIO_GPU_RESP_OK_NODATA;
bad:
    drop_pixels(r);
    return VIRTIO_GPU_RESP_ERR_OUT_OF_MEMORY;
}

// Copies guest rows into a resource that could not be mapped.
static void copy_rows(Res *r, uint32_t y0, uint32_t y1) {
    size_t from = (size_t)y0 * r->stride, to = (size_t)y1 * r->stride, at = 0;
    for (uint32_t i = 0; i < r->mem_n && at < to; i++) {
        size_t len = r->mem[i].length, a = from > at ? from : at, b = to < at + len ? to : at + len;
        uint8_t *g = a < b ? vu_guest(&Q.gpu, r->mem[i].addr + (a - at), b - a) : NULL;
        if (g) memcpy(r->pixels + a, g, b - a);
        at += len;
    }
}

static bool rect_in(const struct virtio_gpu_rect *q, uint32_t w, uint32_t h) {
    return q->x <= w && q->y <= h && q->width <= w - q->x && q->height <= h - q->y;
}

static void damage_rect(const struct virtio_gpu_rect *q) {
    uint32_t x0 = q->x > Q.x ? q->x - Q.x : 0, y0 = q->y > Q.y ? q->y - Q.y : 0;
    uint32_t x1 = q->x + q->width, y1 = q->y + q->height;
    if (x1 > Q.x + x0 && y1 > Q.y + y0) server_damage(x0, y0, x1 - Q.x - x0, y1 - Q.y - y0);
}

// Shows the part of the scanout's resource that the guest chose.
static void show(void) {
    const Res *r = Q.scan;
    if (r && r->pixels) server_screen(r->pixels + (size_t)Q.y * r->stride + Q.x * 4ull, Q.w, Q.h, r->stride);
    else server_screen(NULL, 0, 0, 0);
}

static uint32_t set_scanout(const struct virtio_gpu_set_scanout *c) {
    if (c->scanout_id) return VIRTIO_GPU_RESP_ERR_INVALID_SCANOUT_ID;
    if (!c->resource_id) {
        Q.scan = NULL;
        show();
        return VIRTIO_GPU_RESP_OK_NODATA;
    }
    Res *r = res_of(c->resource_id);
    if (!r) return VIRTIO_GPU_RESP_ERR_INVALID_RESOURCE_ID;
    if (!rect_in(&c->r, r->width, r->height) || c->r.width < 16 || c->r.height < 16) return VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER;
    Q.scan = r;
    Q.x = c->r.x, Q.y = c->r.y, Q.w = c->r.width, Q.h = c->r.height;
    show();
    damage_rect(&c->r);
    return VIRTIO_GPU_RESP_OK_NODATA;
}

static void drop_res(Res **slot) {
    if (Q.scan == *slot) {
        Q.scan = NULL;
        show();
    }
    // A flip can leave the encoder on the old buffer.
    server_idle();
    drop_pixels(*slot);
    free(*slot);
    *slot = NULL;
}

union Cmd {
    struct virtio_gpu_ctrl_hdr hdr;
    struct virtio_gpu_resource_create_2d create;
    struct virtio_gpu_resource_unref unref;
    struct virtio_gpu_set_scanout scanout;
    struct virtio_gpu_resource_flush flush;
    struct virtio_gpu_transfer_to_host_2d transfer;
    struct virtio_gpu_resource_attach_backing attach;
    struct virtio_gpu_resource_detach_backing detach;
    struct virtio_gpu_cmd_get_edid edid;
    struct virtio_gpu_update_cursor cursor;
};

// Runs one control command. Returns false when the reply is held back as a flush.
static bool control(VuElem *e) {
    union Cmd c = {0};
    union {
        struct virtio_gpu_ctrl_hdr hdr;
        struct virtio_gpu_resp_display_info info;
        struct virtio_gpu_resp_edid edid;
    } r = {0};
    size_t len = sizeof r.hdr;
    uint32_t type = VIRTIO_GPU_RESP_ERR_UNSPEC;
    bool hold = false;
    iov_get(e->out, e->out_n, 0, &c, sizeof c);
    Res **slot;
    switch (c.hdr.type) {
    case VIRTIO_GPU_CMD_GET_DISPLAY_INFO:
        r.info.pmodes[0].enabled = 1;
        r.info.pmodes[0].r.width = Q.width;
        r.info.pmodes[0].r.height = Q.height;
        len = sizeof r.info;
        type = VIRTIO_GPU_RESP_OK_DISPLAY_INFO;
        break;
    case VIRTIO_GPU_CMD_GET_EDID:
        if (c.edid.scanout) break;
        r.edid.size = (uint32_t)edid_build(r.edid.edid, Q.width, Q.height, Q.hz);
        len = sizeof r.edid;
        type = VIRTIO_GPU_RESP_OK_EDID;
        break;
    case VIRTIO_GPU_CMD_RESOURCE_CREATE_2D: {
        uint32_t f = c.create.format, w = c.create.width, h = c.create.height;
        type = VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER;
        if (f != VIRTIO_GPU_FORMAT_B8G8R8A8_UNORM && f != VIRTIO_GPU_FORMAT_B8G8R8X8_UNORM) break;
        if (!w || !h || w > MAX_DIM || h > MAX_DIM || !c.create.resource_id) break;
        if (res_of(c.create.resource_id)) break;
        type = VIRTIO_GPU_RESP_ERR_OUT_OF_MEMORY;
        for (int i = 0; i < MAX_RES; i++)
            if (!Q.res[i]) {
                Q.res[i] = must(calloc(1, sizeof(Res)));
                *Q.res[i] = (Res){.id = c.create.resource_id, .format = f, .width = w, .height = h, .stride = w * 4};
                type = VIRTIO_GPU_RESP_OK_NODATA;
                break;
            }
        break;
    }
    case VIRTIO_GPU_CMD_RESOURCE_UNREF:
        type = VIRTIO_GPU_RESP_ERR_INVALID_RESOURCE_ID;
        if (!(slot = slot_of(c.unref.resource_id))) break;
        drop_res(slot);
        type = VIRTIO_GPU_RESP_OK_NODATA;
        break;
    case VIRTIO_GPU_CMD_RESOURCE_ATTACH_BACKING:
        type = VIRTIO_GPU_RESP_ERR_INVALID_RESOURCE_ID;
        if ((slot = slot_of(c.attach.resource_id))) {
            type = attach(*slot, e, c.attach.nr_entries);
            if (*slot == Q.scan) show();
        }
        break;
    case VIRTIO_GPU_CMD_RESOURCE_DETACH_BACKING:
        type = VIRTIO_GPU_RESP_ERR_INVALID_RESOURCE_ID;
        if (!(slot = slot_of(c.detach.resource_id))) break;
        if (*slot == Q.scan) server_screen(NULL, 0, 0, 0);
        server_idle();
        drop_pixels(*slot);
        type = VIRTIO_GPU_RESP_OK_NODATA;
        break;
    case VIRTIO_GPU_CMD_SET_SCANOUT:
        type = set_scanout(&c.scanout);
        break;
    case VIRTIO_GPU_CMD_TRANSFER_TO_HOST_2D: {
        Res *t = res_of(c.transfer.resource_id);
        type = VIRTIO_GPU_RESP_ERR_INVALID_RESOURCE_ID;
        if (!t || !t->pixels) break;
        type = VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER;
        if (!rect_in(&c.transfer.r, t->width, t->height)) break;
        // Mapped resources already show the guest's pixels.
        if (!t->direct) copy_rows(t, c.transfer.r.y, c.transfer.r.y + c.transfer.r.height);
        type = VIRTIO_GPU_RESP_OK_NODATA;
        break;
    }
    case VIRTIO_GPU_CMD_RESOURCE_FLUSH: {
        Res *t = res_of(c.flush.resource_id);
        type = VIRTIO_GPU_RESP_ERR_INVALID_RESOURCE_ID;
        if (!t) break;
        type = VIRTIO_GPU_RESP_ERR_INVALID_PARAMETER;
        if (!rect_in(&c.flush.r, t->width, t->height)) break;
        type = VIRTIO_GPU_RESP_OK_NODATA;
        if (t != Q.scan) break;
        damage_rect(&c.flush.r);
        hold = Q.flush_n < MAX_FLUSH;
        server_frame();
        break;
    }
    default:
        break;
    }
    r.hdr.type = type;
    if (c.hdr.flags & VIRTIO_GPU_FLAG_FENCE) {
        r.hdr.flags = VIRTIO_GPU_FLAG_FENCE;
        r.hdr.fence_id = c.hdr.fence_id;
        r.hdr.ctx_id = c.hdr.ctx_id;
    }
    len = iov_put(e->in, e->in_n, &r, len);
    if (hold) {
        Q.flush[Q.flush_n++] = e->head;
        return false;
    }
    pthread_mutex_lock(&Q.gpu.lock);
    vu_push(&Q.gpu, 0, e->head, (uint32_t)len);
    pthread_mutex_unlock(&Q.gpu.lock);
    return true;
}

static void cursor(const VuElem *e) {
    struct virtio_gpu_update_cursor c = {0};
    iov_get(e->out, e->out_n, 0, &c, sizeof c);
    if (c.hdr.type == VIRTIO_GPU_CMD_UPDATE_CURSOR) {
        Res *r = res_of(c.resource_id);
        bool on = r && r->pixels && r->width == CURSOR_SIDE && r->height == CURSOR_SIDE;
        server_cursor(on ? r->pixels : NULL, c.hot_x, c.hot_y);
    }
    server_cursor_at((int32_t)c.pos.x, (int32_t)c.pos.y);
}

static void gpu_kick(int q) {
    static VuElem e;
    bool notify = false;
    server_lock();
    for (;;) {
        pthread_mutex_lock(&Q.gpu.lock);
        bool ok = vu_pop(&Q.gpu, q, &e);
        pthread_mutex_unlock(&Q.gpu.lock);
        if (!ok) break;
        if (q == 0) {
            notify |= control(&e);
        } else {
            cursor(&e);
            pthread_mutex_lock(&Q.gpu.lock);
            vu_push(&Q.gpu, 1, e.head, 0);
            pthread_mutex_unlock(&Q.gpu.lock);
            notify = true;
        }
    }
    if (notify) {
        pthread_mutex_lock(&Q.gpu.lock);
        vu_notify(&Q.gpu, q);
        pthread_mutex_unlock(&Q.gpu.lock);
    }
    server_unlock();
}

static void gpu_config(VuDev *d, uint8_t *buf, uint32_t offset, uint32_t size) {
    (void)d;
    struct virtio_gpu_config c = {.num_scanouts = 1};
    if (offset < sizeof c) memcpy(buf, (uint8_t *)&c + offset, size < sizeof c - offset ? size : sizeof c - offset);
}

// ---------------------------------------------------------------------------
// Frames

static uint32_t held;

static void taking(void) { held = Q.flush_n; }

static void reply_flushes(uint32_t n, uint64_t now) {
    pthread_mutex_lock(&Q.gpu.lock);
    for (uint32_t i = 0; i < n; i++) vu_push(&Q.gpu, 0, Q.flush[i], sizeof(struct virtio_gpu_ctrl_hdr));
    vu_notify(&Q.gpu, 0);
    pthread_mutex_unlock(&Q.gpu.lock);
    memmove(Q.flush, Q.flush + n, (Q.flush_n - n) * sizeof *Q.flush);
    Q.flush_n -= n;
    Q.last_reply_us = now;
}

static uint64_t taken(uint64_t now) {
    if (!held) return Q.flush_n ? 0 : UINT64_MAX;
    // The reply lets the guest draw its next frame, so this sets the guest's frame rate.
    uint64_t due = Q.last_reply_us + 1000000 / Q.hz;
    bool more = Q.flush_n > held;
    if (due <= now) reply_flushes(held, now), held = 0, due = UINT64_MAX;
    return more ? 0 : due;
}

// The guest reset the device, as an operating system does when it takes over from the firmware.
static void gpu_reset(void) {
    server_lock();
    Q.scan = NULL;
    show();
    server_cursor(NULL, 0, 0);
    server_idle();
    for (int i = 0; i < MAX_RES; i++)
        if (Q.res[i]) drop_res(&Q.res[i]);
    Q.flush_n = held = 0;
    server_unlock();
}

// ---------------------------------------------------------------------------
// Sound from a card that QEMU emulates, for guests without a virtio-snd driver, such as Windows.
// QEMU's "wav" output writes 48 kHz stereo into a pipe, at the pace of its own clock.

static int wave = -1;

static void *wave_run(void *arg) {
    enum { FRAME = 4, HEAD = 44, CHUNK = AUDIO_FRAMES * FRAME };
    static uint8_t in[65536];
    int16_t pcm[AUDIO_FRAMES * 2];
    size_t n = 0, have = 0;
    bool playing = false;
    uint32_t generation = server_media_generation();
    (void)arg;
    for (;;) {
        struct pollfd p = {wave, POLLIN, 0};
        bool late = !poll(&p, 1, playing || n ? 60 : -1);
        uint32_t current = server_media_generation();
        if (generation != current) generation = current, have = 0, playing = false;
        ssize_t k = late ? 0 : read(wave, in + n, sizeof in - n);
        if (k > 0) n += (size_t)k;
        size_t at = 0;
        for (; n - at >= FRAME; at += FRAME) {
            // QEMU writes a file header each time the guest opens the sound card.
            if (!memcmp(in + at, "RIFF", 4)) {
                if (n - at < HEAD && !late) break;
                if (n - at >= HEAD && !memcmp(in + at + 8, "WAVEfmt ", 8)) {
                    at += HEAD - FRAME;
                    continue;
                }
            }
            memcpy((uint8_t *)pcm + have, in + at, FRAME);
            if ((have += FRAME) < CHUNK) continue;
            have = 0, playing = true;
            server_sound_for(generation, pcm, 0);
        }
        memmove(in, in + at, n -= at);
        if (late) {
            if (playing) server_sound_for(generation, NULL, AUDIO_END);
            playing = false, have = n = 0;
        }
    }
    return NULL;
}

// ---------------------------------------------------------------------------
// Start-up

static int listen_unix(const char *path) {
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    if (strlen(path) >= sizeof a.sun_path) return -1;
    strcpy(a.sun_path, path);
    unlink(path);
    int s = socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (s < 0 || bind(s, (struct sockaddr *)&a, sizeof a) || chmod(path, 0660) || listen(s, 1)) {
        perror(path);
        exit(1);
    }
    return s;
}

// The names of the sockets in --dir, and of those that systemd passes.
static const char *const SOCKETS[5] = {"gpu.sock", "keyboard.sock", "tablet.sock", "sound.sock", "clip.sock"};

// Finds the listening sockets that systemd passed, by file name. Returns how many there are.
static int from_systemd(int lis[5]) {
    const char *pid = getenv("LISTEN_PID"), *n = getenv("LISTEN_FDS");
    int found = 0;
    if (!pid || !n || atoi(pid) != getpid()) return 0;
    for (int fd = 3; fd < 3 + atoi(n); fd++) {
        struct sockaddr_un a = {0};
        socklen_t len = sizeof a - 1;
        struct stat st;
        fcntl(fd, F_SETFD, FD_CLOEXEC);
        if (!fstat(fd, &st) && S_ISFIFO(st.st_mode)) wave = fd;
        if (getsockname(fd, (struct sockaddr *)&a, &len) || a.sun_family != AF_UNIX) continue;
        const char *name = strrchr(a.sun_path, '/');
        for (int i = 0; name && i < 5; i++)
            if (!strcmp(name + 1, SOCKETS[i])) lis[i] = fd, found++;
    }
    return found;
}

// Tells systemd who is connected, for `vein list`.
static void connected(bool on, const char *who) {
    const char *to = getenv("NOTIFY_SOCKET");
    struct sockaddr_un a = {.sun_family = AF_UNIX};
    char text[160];
    if (!to || strlen(to) >= sizeof a.sun_path) return;
    strcpy(a.sun_path, to);
    if (*to == '@') a.sun_path[0] = 0;
    int n = snprintf(text, sizeof text, "STATUS=%s", on ? who : "nobody connected"), s = socket(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0);
    if (s < 0) return;
    sendto(s, text, (size_t)n, MSG_NOSIGNAL | MSG_DONTWAIT, (struct sockaddr *)&a, (socklen_t)(offsetof(struct sockaddr_un, sun_path) + strlen(to)));
    close(s);
}

static const char USAGE[] =
    "usage: veind --key FILE (--dir DIR | --gpu SOCK [--keyboard SOCK] [--tablet SOCK] | --fd N) [options]\n"
    "  Without --dir, --gpu and --fd it takes its sockets from systemd.\n"
    "  --dir DIR            create gpu.sock, keyboard.sock, tablet.sock, sound.sock, clip.sock and wave.fifo in DIR\n"
    "  --fd N               use a connected vhost-user GPU socket, as libvirt passes\n"
    "  --listen ADDR        bind address (default: all)\n"
    "  --port N             UDP port (default 4900)\n"
    "  --mode WxH@HZ        guest mode (default 1920x1080@240)\n"
    "  --threads N          extra encoder threads (default: CPUs - 1, at most 7)\n"
    "  --lossy auto|on|off  let fast motion use lossy tiles (default auto: only when the link is full)\n"
    "  --video auto|off     send moving pictures as HEVC when the host's GPU can (default auto)\n"
    "  --video-node PATH    render node to use (default: the first that can)\n"
    "  --video-rate MBITS   most the video may use (default: by picture size)\n"
    "  --stats              print rates every second\n"
    "  --genkey FILE        write a new key and exit\n"
    "  --qr                 show the text from stdin as a QR code and exit\n"
    "  --devices DIR        private device directory (invite NAME, devices, revoke ID)\n"
    "  --discoverable NAME  advertise this display on the trusted LAN\n";

int main(int argc, char **argv) {
    enum { O_KEY = 1, O_DIR, O_GPU, O_KBD, O_TAB, O_FD, O_LISTEN, O_PORT, O_MODE, O_THREADS, O_LOSSY, O_VIDEO, O_NODE, O_RATE, O_STATS, O_GENKEY, O_CAPS, O_QR, O_IGNORE, O_DEVICES, O_DISCOVER, O_PUBLISH, O_VIEW, O_VERSION, O_HELP };
    static const struct option opts[] = {
        {"key", 1, 0, O_KEY}, {"dir", 1, 0, O_DIR}, {"gpu", 1, 0, O_GPU}, {"keyboard", 1, 0, O_KBD}, {"tablet", 1, 0, O_TAB},
        {"fd", 1, 0, O_FD}, {"listen", 1, 0, O_LISTEN}, {"port", 1, 0, O_PORT}, {"mode", 1, 0, O_MODE}, {"threads", 1, 0, O_THREADS},
        {"lossy", 1, 0, O_LOSSY}, {"video", 1, 0, O_VIDEO}, {"video-node", 1, 0, O_NODE}, {"video-rate", 1, 0, O_RATE}, {"stats", 0, 0, O_STATS}, {"genkey", 1, 0, O_GENKEY}, {"print-capabilities", 0, 0, O_CAPS}, {"qr", 0, 0, O_QR},
        {"devices", 1, 0, O_DEVICES}, {"discoverable", 1, 0, O_DISCOVER}, {"publish-only", 0, 0, O_PUBLISH}, {"view-only", 0, 0, O_VIEW},
        {"version", 0, 0, O_VERSION}, {"help", 0, 0, O_HELP}, {"render-node", 1, 0, O_IGNORE}, {0},
    };
    const char *key = NULL, *host = NULL;
    const char *discovery = NULL;
    bool control = true, publish_only = false;
    char path[5][128] = {{0}}, pipe_path[128] = "";
    int fd = -1, port = VEIN_PORT, o;
    Q.width = 1920, Q.height = 1080, Q.hz = 240;
    ServerConfig c = {.workers = -1, .lossy = -1, .input = input, .input_release = release, .clip = clip_in, .taking = taking, .taken = taken, .connected = connected};
    while ((o = getopt_long(argc, argv, "", opts, NULL)) != -1) switch (o) {
        case O_KEY: key = optarg; break;
        case O_DIR:
            for (int i = 0; i < 5; i++) snprintf(path[i], sizeof *path, "%s/%s", optarg, SOCKETS[i]);
            snprintf(pipe_path, sizeof pipe_path, "%s/wave.fifo", optarg);
            break;
        case O_GPU: snprintf(path[0], sizeof *path, "%s", optarg); break;
        case O_KBD: snprintf(path[1], sizeof *path, "%s", optarg); break;
        case O_TAB: snprintf(path[2], sizeof *path, "%s", optarg); break;
        case O_FD: fd = atoi(optarg); break;
        case O_LISTEN: host = optarg; break;
        case O_PORT: port = atoi(optarg); break;
        case O_MODE:
            if (sscanf(optarg, "%ux%u@%u", &Q.width, &Q.height, &Q.hz) != 3 || Q.width < 640 || Q.height < 480 || Q.width > MAX_DIM || Q.height > MAX_DIM || !Q.hz || Q.hz > 1000) {
                server_say("bad mode %s", optarg);
                return 2;
            }
            break;
        case O_THREADS: c.workers = atoi(optarg); break;
        case O_LOSSY: c.lossy = !strcmp(optarg, "on") ? 1 : !strcmp(optarg, "off") ? 0 : -1; break;
        case O_VIDEO: c.video_off = !strcmp(optarg, "off"); break;
        case O_NODE: c.video_node = optarg; break;
        case O_QR: return show_qr();
        case O_DEVICES: c.devices = optarg; break;
        case O_VIEW: control = false; break;
        case O_DISCOVER: discovery = optarg; break;
        case O_PUBLISH: publish_only = true; break;
        case O_VERSION: puts(VEIN_RELEASE); return 0;
        case O_HELP: fputs(USAGE, stdout); return 0;
        case O_RATE: c.video_rate = (uint32_t)atoi(optarg) * 1000000u; break;
        case O_STATS: c.stats = true; break;
        case O_GENKEY:
            if (key_create(optarg)) return 0;
            perror(optarg);
            return 1;
        case O_CAPS: puts("{\"type\":\"gpu\",\"features\":[]}"); return 0;
        case O_IGNORE: break;
        default: fputs(USAGE, stderr); return 2;
        }
    if (optind < argc) {
        if (!c.devices || optind + (!strcmp(argv[optind], "devices") ? 1 : 2) != argc)
            return fputs(USAGE, stderr), 2;
        return devices_command(c.devices, argv[optind], argv[optind+1], control);
    }
    if (port < 1 || port > 65535) return fputs(USAGE, stderr), 2;
    // Debian's system bus can refuse DynamicUser clients. The companion
    // parses the same options, but receives neither sockets nor credentials.
    if (publish_only) return discovery && *discovery ? host_publish(discovery, port, host) : 0;
    int lis[5] = {-1, -1, -1, -1, -1};
    bool service = false;
    if (!key || (fd < 0 && !path[0][0] && (!(service = from_systemd(lis)) || lis[0] < 0))) {
        fputs(USAGE, stderr);
        return 2;
    }
    if (!key_load(key, c.psk)) {
        server_say("cannot read a key from %s", key);
        return 1;
    }
    if (c.workers < -1) c.workers = 0;
    signal(SIGPIPE, SIG_IGN);

    vu_init(&Q.gpu, fd);
    Q.gpu.device_features = 1ull << VIRTIO_GPU_F_EDID;
    Q.gpu.get_config = gpu_config;
    input_init(&Q.input[0], -1, DEV_KEYBOARD);
    input_init(&Q.input[1], -1, DEV_TABLET);
    snd_init(&Q.snd, -1, server_sound);
    pthread_mutex_init(&Q.clip.mu, NULL);
    pthread_cond_init(&Q.clip.go, NULL);
    enum { DEVS = 4, SLOTS = 2 + VU_QUEUES };
    static const char *const names[DEVS] = {"GPU", "keyboard", "tablet", "sound card"};
    VuDev *dev[DEVS] = {&Q.gpu, &Q.input[0].vu, &Q.input[1].vu, &Q.snd.vu};
    for (int i = 0; i < 5; i++)
        if (path[i][0]) lis[i] = listen_unix(path[i]);
    if (pipe_path[0]) {
        unlink(pipe_path);
        // Also open for writing, so that it never ends.
        if (mkfifo(pipe_path, 0660) || chmod(pipe_path, 0660) || (wave = open(pipe_path, O_RDWR | O_NONBLOCK | O_CLOEXEC)) < 0) {
            perror(pipe_path);
            return 1;
        }
    }
    Q.clip.sock = -1, Q.clip.lis = lis[4];

    c.host = host, c.port = port, c.hz = Q.hz;
    char why[256];
    if (!server_start(&c, why, sizeof why)) {
        server_say("%s", why);
        return 1;
    }
    char active_mode[64];
    snprintf(active_mode, sizeof active_mode, "%ux%u@%u", Q.width, Q.height, Q.hz);
    host_start(&c, active_mode, discovery, service && getenv("VEIN_DISCOVERY_UNIT"));
    connected(false, NULL);
    server_say("mode %ux%u@%u", Q.width, Q.height, Q.hz);
    pthread_t t;
    pthread_create(&t, NULL, snd_run, &Q.snd);
    pthread_create(&t, NULL, clip_write, NULL);
    if (wave >= 0) pthread_create(&t, NULL, wave_run, NULL);

    for (;;) {
        struct pollfd p[DEVS * SLOTS + 1];
        for (int i = 0; i < DEVS; i++) {
            struct pollfd *d = p + i * SLOTS;
            d[0] = (struct pollfd){dev[i]->sock, POLLIN, 0};
            d[1] = (struct pollfd){lis[i], POLLIN, 0};
            for (int q = 0; q < VU_QUEUES; q++) d[2 + q] = (struct pollfd){dev[i]->q[q].kick, POLLIN, 0};
        }
        p[DEVS * SLOTS] = (struct pollfd){Q.clip.sock < 0 ? Q.clip.lis : Q.clip.sock, POLLIN, 0};
        int got = poll(p, DEVS * SLOTS + 1, service && Q.gpu.sock < 0 ? 10000 : -1);
        // The last sound of a VM that stopped can wake us, with no VM to come.
        if (!got) return 0;
        if (got < 0) continue;
        // Queue kicks come before requests, which can close the kick descriptors.
        for (int i = 0; i < DEVS; i++)
            for (int q = 0; q < VU_QUEUES; q++) {
                struct pollfd *k = &p[i * SLOTS + 2 + q];
                if (!k->revents) continue;
                eventfd_t v;
                eventfd_read(k->fd, &v);
                if (i == 0) gpu_kick(q);
                else if (i < 3) input_kick(&Q.input[i - 1], q);
                else snd_kick(&Q.snd, q);
            }
        for (int i = 0; i < DEVS; i++) {
            if (p[i * SLOTS + 1].revents) {
                int s = accept4(lis[i], NULL, NULL, SOCK_CLOEXEC);
                if (dev[i]->sock < 0) {
                    dev[i]->sock = s;
                } else if (s >= 0) {
                    // Without this, that VM would hang at its start.
                    server_say("a second VM asked for the %s; refused", names[i]);
                    close(s);
                }
                continue; // p[] is older than this connection
            }
            if (p[i * SLOTS].revents && !vu_serve(dev[i])) {
                server_say("VM closed the %s", names[i]);
                if (i == 0) return 0;
                if (i == 3) snd_gone(&Q.snd);
                close(dev[i]->sock);
                dev[i]->sock = -1;
            }
            if (i == 0 && Q.gpu.fresh) Q.gpu.fresh = false, gpu_reset();
        }
        if (p[DEVS * SLOTS].revents) {
            int was = Q.clip.sock, now = was;
            if (was < 0) now = accept4(Q.clip.lis, NULL, NULL, SOCK_CLOEXEC);
            else if (!clip_read()) now = -1;
            if (now != was) {
                pthread_mutex_lock(&Q.clip.mu);
                if (was >= 0) close(was);
                Q.clip.sock = now;
                pthread_mutex_unlock(&Q.clip.mu);
            }
        }
    }
}

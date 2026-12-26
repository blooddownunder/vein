#define _GNU_SOURCE
#include "vhost.h"
#include <errno.h>
#include <linux/virtio_config.h>
#include <linux/virtio_ring.h>
#include <stdio.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/mman.h>
#include <sys/socket.h>
#include <unistd.h>

enum {
    GET_FEATURES = 1, SET_FEATURES, SET_OWNER, RESET_OWNER, SET_MEM_TABLE, SET_LOG_BASE, SET_LOG_FD,
    SET_VRING_NUM, SET_VRING_ADDR, SET_VRING_BASE, GET_VRING_BASE, SET_VRING_KICK, SET_VRING_CALL,
    SET_VRING_ERR, GET_PROTOCOL_FEATURES, SET_PROTOCOL_FEATURES, GET_QUEUE_NUM, SET_VRING_ENABLE,
    GET_CONFIG = 24, SET_CONFIG = 25, GPU_SET_SOCKET = 33,
    GET_MAX_MEM_SLOTS = 36, ADD_MEM_REG = 37, REM_MEM_REG = 38,
};
#define F_PROTOCOL (1ull << 30)
#define PF_REPLY_ACK (1ull << 3)
#define PF_CONFIG (1ull << 9)
#define PF_MEM_SLOTS (1ull << 15)
#define FLAG_REPLY 4u
#define FLAG_NEED_REPLY 8u

typedef struct __attribute__((packed)) {
    uint32_t request, flags, size;
} Head;

typedef struct __attribute__((packed)) {
    uint64_t gpa, size, qva, offset;
} MemRegion;

typedef union {
    uint64_t u64;
    struct { uint32_t index, num; } state;
    struct { uint32_t index, flags; uint64_t desc, used, avail, log; } addr;
    struct { uint32_t n, pad; MemRegion r[8]; } mem;
    struct { uint64_t pad; MemRegion r; } one;
    struct { uint32_t offset, size, flags; uint8_t data[256]; } config;
    uint8_t raw[1024];
} Body;

void vu_init(VuDev *d, int sock) {
    d->sock = sock;
    pthread_mutex_init(&d->lock, NULL);
    for (int i = 0; i < VU_QUEUES; i++) d->q[i].kick = d->q[i].call = -1;
}

static void region_drop(VuRegion *r) {
    if (r->map) munmap(r->map, r->map_len);
    if (r->fd >= 0) close(r->fd);
    memset(r, 0, sizeof *r);
    r->fd = -1;
}

static bool region_add(VuDev *d, const MemRegion *m, int fd) {
    if (d->region_n == VU_REGIONS || fd < 0) return false;
    VuRegion *r = &d->regions[d->region_n];
    *r = (VuRegion){m->gpa, m->size, m->qva, m->offset, NULL, m->size + m->offset, fd};
    r->map = mmap(NULL, r->map_len, PROT_READ | PROT_WRITE, MAP_SHARED | MAP_NORESERVE, fd, 0);
    if (r->map == MAP_FAILED) {
        perror("veind: map guest memory");
        r->map = NULL;
        region_drop(r);
        return false;
    }
    madvise(r->map, r->map_len, MADV_DONTDUMP);
    d->region_n++;
    return true;
}

VuRegion *vu_region(VuDev *d, uint64_t gpa, uint64_t len) {
    for (int i = 0; i < d->region_n; i++) {
        VuRegion *r = &d->regions[i];
        if (gpa >= r->gpa && gpa - r->gpa < r->size && len <= r->size - (gpa - r->gpa)) return r;
    }
    return NULL;
}

void *vu_guest(VuDev *d, uint64_t gpa, uint64_t len) {
    VuRegion *r = vu_region(d, gpa, len);
    return r ? r->map + r->offset + (gpa - r->gpa) : NULL;
}

static void *from_qva(VuDev *d, uint64_t qva, uint64_t len) {
    for (int i = 0; i < d->region_n; i++) {
        VuRegion *r = &d->regions[i];
        if (qva >= r->qva && qva - r->qva < r->size && len <= r->size - (qva - r->qva)) return r->map + r->offset + (qva - r->qva);
    }
    return NULL;
}

static bool recv_all(int s, void *buf, size_t n) {
    for (size_t k = 0; k < n;) {
        ssize_t r = recv(s, (char *)buf + k, n - k, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return false;
        k += (size_t)r;
    }
    return true;
}

static bool reply(VuDev *d, Head h, const void *body, uint32_t size) {
    h.flags = 1 | FLAG_REPLY;
    h.size = size;
    struct iovec v[2] = {{&h, sizeof h}, {(void *)body, size}};
    struct msghdr m = {.msg_iov = v, .msg_iovlen = 2};
    return sendmsg(d->sock, &m, MSG_NOSIGNAL) == (ssize_t)(sizeof h + size);
}

static void swap_fd(int *slot, int fd) {
    if (*slot >= 0) close(*slot);
    *slot = fd;
}

bool vu_serve(VuDev *d) {
    Head h;
    Body b = {0};
    int fds[8], nfd = 0;
    char ctl[CMSG_SPACE(sizeof fds)];
    struct iovec v = {&h, sizeof h};
    struct msghdr m = {.msg_iov = &v, .msg_iovlen = 1, .msg_control = ctl, .msg_controllen = sizeof ctl};
    ssize_t n;
    do n = recvmsg(d->sock, &m, MSG_CMSG_CLOEXEC);
    while (n < 0 && errno == EINTR);
    if (n <= 0) return false;
    for (struct cmsghdr *c = CMSG_FIRSTHDR(&m); c; c = CMSG_NXTHDR(&m, c))
        if (c->cmsg_level == SOL_SOCKET && c->cmsg_type == SCM_RIGHTS) {
            nfd = (int)((c->cmsg_len - CMSG_LEN(0)) / sizeof(int));
            memcpy(fds, CMSG_DATA(c), (size_t)nfd * sizeof(int));
        }
    if ((size_t)n < sizeof h && !recv_all(d->sock, (char *)&h + n, sizeof h - (size_t)n)) return false;
    if (h.size > sizeof b || !recv_all(d->sock, &b, h.size)) return false;

    pthread_mutex_lock(&d->lock);
    bool ok = true, replied = false;
    int used = 0;
    uint32_t qi = b.state.index;
    switch (h.request) {
    case GET_FEATURES: {
        uint64_t f = d->device_features | F_PROTOCOL | (1ull << VIRTIO_F_VERSION_1) | (1ull << VIRTIO_RING_F_INDIRECT_DESC) | (1ull << VIRTIO_RING_F_EVENT_IDX);
        ok = reply(d, h, &f, 8), replied = true;
        break;
    }
    case SET_FEATURES:
        // QEMU can accept EVENT_IDX for the guest without asking the back end.
        d->event_idx = b.u64 >> VIRTIO_RING_F_EVENT_IDX & 1;
        break;
    case GET_PROTOCOL_FEATURES: {
        uint64_t f = PF_REPLY_ACK | PF_CONFIG | PF_MEM_SLOTS;
        ok = reply(d, h, &f, 8), replied = true;
        break;
    }
    case GET_MAX_MEM_SLOTS: {
        uint64_t f = VU_REGIONS;
        ok = reply(d, h, &f, 8), replied = true;
        break;
    }
    case GET_QUEUE_NUM: {
        uint64_t f = VU_QUEUES;
        ok = reply(d, h, &f, 8), replied = true;
        break;
    }
    case SET_MEM_TABLE:
        for (int i = 0; i < d->region_n; i++) region_drop(&d->regions[i]);
        d->region_n = 0;
        if (b.mem.n > 8 || (int)b.mem.n > nfd) {
            ok = false;
            break;
        }
        for (; used < (int)b.mem.n; used++) ok = region_add(d, &b.mem.r[used], fds[used]) && ok;
        break;
    case ADD_MEM_REG:
        if (nfd == 1) ok = region_add(d, &b.one.r, fds[used++]);
        break;
    case REM_MEM_REG:
        for (int i = 0; i < d->region_n; i++)
            if (d->regions[i].gpa == b.one.r.gpa && d->regions[i].size == b.one.r.size) {
                region_drop(&d->regions[i]);
                d->regions[i] = d->regions[--d->region_n];
                break;
            }
        break;
    case SET_VRING_NUM:
        ok = qi < VU_QUEUES && b.state.num <= 32768;
        if (ok) d->q[qi].num = b.state.num;
        break;
    case SET_VRING_BASE:
        ok = qi < VU_QUEUES;
        if (ok) d->q[qi].last_avail = (uint16_t)b.state.num;
        // A VM that was only paused goes on from where it was.
        if (ok && !qi && !b.state.num) d->fresh = true;
        break;
    case SET_VRING_ADDR:
        ok = qi < VU_QUEUES;
        if (ok) {
            VuQueue *q = &d->q[qi];
            q->desc = from_qva(d, b.addr.desc, q->num * sizeof(struct vring_desc));
            q->avail = from_qva(d, b.addr.avail, 6 + q->num * 2ull);
            q->used_ring = from_qva(d, b.addr.used, 6 + q->num * sizeof(struct vring_used_elem));
            ok = q->desc && q->avail && q->used_ring;
            if (ok) q->used = q->signalled = ((struct vring_used *)q->used_ring)->idx;
        }
        break;
    case GET_VRING_BASE:
        ok = qi < VU_QUEUES;
        if (ok) {
            if (d->stopping) d->stopping(d, (int)qi);
            VuQueue *q = &d->q[qi];
            b.state.num = q->last_avail;
            swap_fd(&q->kick, -1);
            q->enabled = false;
            ok = reply(d, h, &b, 8), replied = true;
        }
        break;
    case SET_VRING_KICK:
    case SET_VRING_CALL:
    case SET_VRING_ERR:
        qi = (uint32_t)(b.u64 & 0xff);
        ok = qi < VU_QUEUES;
        if (ok && h.request != SET_VRING_ERR) {
            int fd = nfd ? fds[used++] : -1;
            swap_fd(h.request == SET_VRING_KICK ? &d->q[qi].kick : &d->q[qi].call, fd);
        }
        break;
    case SET_VRING_ENABLE:
        ok = qi < VU_QUEUES;
        if (ok) d->q[qi].enabled = b.state.num != 0;
        break;
    case GET_CONFIG:
        ok = b.config.size <= sizeof b.config.data;
        if (ok) {
            memset(b.config.data, 0, sizeof b.config.data);
            d->get_config(d, b.config.data, b.config.offset, b.config.size);
            ok = reply(d, h, &b, 12 + b.config.size), replied = true;
        }
        break;
    case GPU_SET_SOCKET:
        // QEMU's own display channel. Unused, but QEMU logs an error if it closes.
        if (nfd) d->aux = fds[used++];
        break;
    case SET_CONFIG:
        if (d->set_config && b.config.size <= sizeof b.config.data) d->set_config(d, b.config.data, b.config.offset, b.config.size);
        break;
    default:
        break;
    }
    for (; used < nfd; used++) close(fds[used]);
    if (!replied && (h.flags & FLAG_NEED_REPLY)) {
        uint64_t status = !ok;
        ok = reply(d, h, &status, 8);
    }
    pthread_mutex_unlock(&d->lock);
    if (!ok) fprintf(stderr, "veind: vhost-user request %u failed\n", h.request);
    return true;
}

bool vu_ready(VuDev *d, int i) {
    VuQueue *q = &d->q[i];
    return q->enabled && q->num && q->desc && q->avail && q->used_ring && d->region_n;
}

static bool add_desc(VuDev *d, VuElem *e, const struct vring_desc *s) {
    bool in = s->flags & VRING_DESC_F_WRITE;
    uint32_t *n = in ? &e->in_n : &e->out_n;
    void *p = vu_guest(d, s->addr, s->len);
    if (!p || *n == VU_IOV) return false;
    (in ? e->in : e->out)[(*n)++] = (struct iovec){p, s->len};
    return true;
}

// True when the guest has posted a buffer. If not, asks for a kick on the next one.
static bool has_avail(VuDev *d, VuQueue *q) {
    const struct vring_avail *av = q->avail;
    if (__atomic_load_n(&av->idx, __ATOMIC_ACQUIRE) != q->last_avail) return true;
    if (!d->event_idx) return false;
    struct vring_used *u = q->used_ring;
    // The avail_event field follows the used ring.
    __atomic_store_n((uint16_t *)((char *)u + 4 + q->num * sizeof(struct vring_used_elem)), q->last_avail, __ATOMIC_RELAXED);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return __atomic_load_n(&av->idx, __ATOMIC_ACQUIRE) != q->last_avail;
}

bool vu_pop(VuDev *d, int i, VuElem *e) {
    VuQueue *q = &d->q[i];
    if (!vu_ready(d, i)) return false;
    struct vring_avail *av = q->avail;
    for (;;) {
        if (!has_avail(d, q)) return false;
        uint16_t head = av->ring[q->last_avail % q->num];
        q->last_avail++;
        e->head = head;
        e->in_n = e->out_n = 0;
        const struct vring_desc *t = q->desc;
        uint32_t size = q->num, at = head, left = q->num;
        bool ok = head < size;
        if (ok && (t[head].flags & VRING_DESC_F_INDIRECT)) {
            struct vring_desc top = t[head];
            size = top.len / sizeof *t;
            t = vu_guest(d, top.addr, top.len);
            at = 0;
            left = size;
            ok = t && size;
        }
        // Copy each descriptor once: the guest can change it under us.
        while (ok) {
            struct vring_desc s = t[at];
            ok = left-- && !(s.flags & VRING_DESC_F_INDIRECT) && add_desc(d, e, &s);
            if (!(s.flags & VRING_DESC_F_NEXT)) break;
            at = s.next;
            ok = ok && at < size;
        }
        if (ok) return true;
        fprintf(stderr, "veind: bad descriptor chain on queue %d\n", i);
        vu_push(d, i, head, 0);
    }
}

void vu_push(VuDev *d, int i, uint16_t head, uint32_t written) {
    VuQueue *q = &d->q[i];
    if (!q->used_ring || !q->num) return;
    struct vring_used *u = q->used_ring;
    u->ring[q->used % q->num] = (struct vring_used_elem){head, written};
    q->used++;
    __atomic_store_n(&u->idx, q->used, __ATOMIC_RELEASE);
}

void vu_notify(VuDev *d, int i) {
    VuQueue *q = &d->q[i];
    if (!q->avail || q->used == q->signalled) return;
    const struct vring_avail *av = q->avail;
    uint16_t old = q->signalled;
    q->signalled = q->used;
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (d->event_idx) {
        if (!vring_need_event(__atomic_load_n(&av->ring[q->num], __ATOMIC_RELAXED), q->used, old)) return;
    } else if (__atomic_load_n(&av->flags, __ATOMIC_RELAXED) & VRING_AVAIL_F_NO_INTERRUPT) {
        return;
    }
    if (q->call >= 0) eventfd_write(q->call, 1);
}

size_t iov_get(const struct iovec *v, uint32_t n, size_t off, void *buf, size_t len) {
    size_t done = 0;
    for (uint32_t i = 0; i < n && done < len; i++) {
        if (off >= v[i].iov_len) {
            off -= v[i].iov_len;
            continue;
        }
        size_t k = v[i].iov_len - off;
        if (k > len - done) k = len - done;
        memcpy((char *)buf + done, (char *)v[i].iov_base + off, k);
        done += k;
        off = 0;
    }
    return done;
}

size_t iov_put(const struct iovec *v, uint32_t n, const void *buf, size_t len) {
    size_t done = 0;
    for (uint32_t i = 0; i < n && done < len; i++) {
        size_t k = v[i].iov_len < len - done ? v[i].iov_len : len - done;
        memcpy(v[i].iov_base, (const char *)buf + done, k);
        done += k;
    }
    return done;
}

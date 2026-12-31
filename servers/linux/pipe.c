// Clipboard contents through pipes to and from other programs.
#define _GNU_SOURCE
#include <errno.h>
#include <poll.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "desk.h"

typedef struct {
    int fd;
    uint32_t kind, len, id;
    void (*done)(uint32_t, bool);
    uint8_t *data;
} Pipe;

static void *drain(void *arg) {
    Pipe *p = arg;
    size_t cap = 65536, n = 0;
    uint8_t *d = malloc(cap);
    for (;;) {
        struct pollfd w = {p->fd, POLLIN, 0};
        if (!d || poll(&w, 1, 10000) <= 0) break;
        ssize_t k = read(p->fd, d + n, cap - n);
        if (k < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (k <= 0) {
            if (!k && n) server_lock(), server_clip(p->id, p->kind, d, (uint32_t)n), server_unlock();
            break;
        }
        n += (size_t)k;
        if (n > CLIP_MAX) break;
        if (n == cap) {
            uint8_t *more = realloc(d, cap *= 2);
            if (!more) break;
            d = more;
        }
    }
    free(d);
    close(p->fd);
    free(p);
    return NULL;
}

static void *fill(void *arg) {
    Pipe *p = arg;
    uint32_t at = 0;
    while (at < p->len) {
        struct pollfd w = {p->fd, POLLOUT, 0};
        if (poll(&w, 1, 10000) <= 0) break;
        ssize_t k = write(p->fd, p->data + at, p->len - at);
        if (k < 0 && (errno == EINTR || errno == EAGAIN)) continue;
        if (k <= 0) break;
        at += (uint32_t)k;
    }
    close(p->fd);
    if (p->done) p->done(p->id, at == p->len);
    free(p->data);
    free(p);
    return NULL;
}

static bool go(void *(*f)(void *), Pipe v) {
    Pipe *p = malloc(sizeof *p);
    pthread_t t;
    if (!p) abort();
    *p = v;
    if (!pthread_create(&t, NULL, f, p)) return pthread_detach(t), true;
    close(p->fd), free(p->data), free(p);
    return false;
}

void pipe_read(int fd, uint32_t kind, uint32_t session) { go(drain, (Pipe){.fd = fd, .kind = kind, .id = session}); }

void pipe_write(int fd, const uint8_t *data, uint32_t len, void (*done)(uint32_t, bool), uint32_t id) {
    uint8_t *copy = malloc(len ? len : 1);
    if (!copy) abort();
    memcpy(copy, data, len);
    if (!go(fill, (Pipe){fd, 0, len, id, done, copy}) && done) done(id, false);
}

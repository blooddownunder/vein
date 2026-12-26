#define _GNU_SOURCE
// UDP relay that behaves like a bad or slow link.
// usage: relay LISTEN_PORT SERVER_PORT LOSS_PERCENT DELAY_US MBITS (0 = no limit)
#include <arpa/inet.h>
#include <poll.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <time.h>
#include <unistd.h>

#define SLOTS 65536
#define QUEUE_BYTES (1 << 20)
typedef struct { uint64_t due; int len; uint8_t data[1600]; } Slot;
typedef struct { Slot *s; uint32_t head, tail; uint64_t free_at; int64_t queued; } Pipe;

static uint64_t now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000 + (uint64_t)t.tv_nsec;
}

int main(int c, char **v) {
    if (c != 6) return 2;
    double loss = atof(v[3]) / 100, ns_per_byte = atof(v[5]) > 0 ? 8000 / atof(v[5]) : 0;
    uint64_t delay = strtoull(v[4], 0, 10) * 1000, dropped = 0, passed = 0;
    struct sockaddr_in in = {.sin_family = AF_INET, .sin_port = htons((uint16_t)atoi(v[1])), .sin_addr.s_addr = htonl(INADDR_LOOPBACK)}, to = in, peer = {0};
    to.sin_port = htons((uint16_t)atoi(v[2]));
    int a = socket(AF_INET, SOCK_DGRAM, 0), b = socket(AF_INET, SOCK_DGRAM, 0), big = 8 << 20;
    for (int i = 0; i < 2; i++) setsockopt(i ? a : b, SOL_SOCKET, SO_RCVBUFFORCE, &big, sizeof big), setsockopt(i ? a : b, SOL_SOCKET, SO_SNDBUFFORCE, &big, sizeof big);
    if (bind(a, (void *)&in, sizeof in) || connect(b, (void *)&to, sizeof to)) return 1;
    Pipe p[2] = {0};
    p[0].s = malloc(SLOTS * sizeof(Slot)), p[1].s = malloc(SLOTS * sizeof(Slot));
    socklen_t pl = sizeof peer;
    for (uint64_t said = now();;) {
        struct pollfd q[2] = {{a, POLLIN, 0}, {b, POLLIN, 0}};
        int waiting = p[0].head != p[0].tail || p[1].head != p[1].tail;
        struct timespec ts = {0, waiting ? 20000 : 50000000};
        ppoll(q, 2, &ts, NULL);
        for (int d = 0; d < 2; d++) {
            for (int k = 0; q[d].revents && k < 256; k++) {
                Pipe *x = &p[d];
                Slot *s = &x->s[x->tail % SLOTS];
                s->len = (int)(d ? recv(b, s->data, sizeof s->data, MSG_DONTWAIT) : recvfrom(a, s->data, sizeof s->data, MSG_DONTWAIT, (void *)&peer, &pl));
                if (s->len <= 0) break;
                uint64_t t = now();
                // Tail drop, like a switch port.
                double backlog = ns_per_byte && x->free_at > t ? (double)(x->free_at - t) / ns_per_byte : 0;
                if (drand48() < loss || backlog > QUEUE_BYTES || x->tail - x->head == SLOTS - 1) { dropped++; continue; }
                if (x->free_at < t) x->free_at = t;
                x->free_at += (uint64_t)((s->len + 42) * ns_per_byte);
                s->due = x->free_at + delay;
                x->tail++, passed++;
            }
            while (p[d].head != p[d].tail && p[d].s[p[d].head % SLOTS].due <= now()) {
                Slot *s = &p[d].s[p[d].head++ % SLOTS];
                if (d) sendto(a, s->data, (size_t)s->len, 0, (void *)&peer, pl);
                else send(b, s->data, (size_t)s->len, 0);
            }
        }
        if (now() - said > 2000000000ull) fprintf(stderr, "relay: passed %lu dropped %lu\n", passed, dropped), said = now();
    }
}

// Connected UDP only selects a local route. Try the next address from the
// same hostname when a display doesn't answer on the first one.
#pragma once
#include <netdb.h>
#include <sys/socket.h>
#include <unistd.h>

typedef struct {
    struct addrinfo *list, *next;
} UdpTargets;

static inline void udp_targets_free(UdpTargets *t) {
    if (t->list) freeaddrinfo(t->list);
    *t = (UdpTargets){0};
}

static inline int udp_resolve(UdpTargets *t, const char *host, const char *port) {
    udp_targets_free(t);
    struct addrinfo hint = {.ai_socktype = SOCK_DGRAM}, *list;
    int error = getaddrinfo(host, port, &hint, &list);
    if (!error) t->list = t->next = list;
    return error;
}

static inline int udp_next(UdpTargets *t) {
    struct addrinfo *start = t->next;
    if (!start) return -1;
    do {
        struct addrinfo *a = t->next;
        t->next = a->ai_next ? a->ai_next : t->list;
        int fd = socket(a->ai_family, SOCK_DGRAM, 0);
        if (fd < 0) continue;
        if (connect(fd, a->ai_addr, a->ai_addrlen) == 0) return fd;
        close(fd);
    } while (t->next != start);
    return -1;
}
